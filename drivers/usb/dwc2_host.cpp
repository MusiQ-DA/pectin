/* AppleUSB20HostController subclass for BCM2712's internal DWC2 controller.
 *
 * Apple's class assigns device addresses, sends SET_ADDRESS and announces which
 * hub port serves each slower device. This file supplies the transfers. The
 * register work is in dwc2.hpp.
 *
 * A worker thread owns the request queues, copies the data and completes the
 * requests. The interrupt handler only advances the engine and wakes it.
 *   lock  (IOLock)       queues, pipes, routes and channel ownership
 *   spin  (IOSimpleLock) engine and registers, with interrupts off
 * Take lock before spin. Never sleep while holding spin. Apple's code may take
 * its own locks when a request completes, so requests that are over wait in a
 * list until flush() completes them without either lock.
 *
 * Data goes through one bounce buffer per host channel: the controller only
 * addresses the first 4 GB, and IN transfers need room for whole packets.
 *
 * Interrupt endpoints are polled at most every 4 ms, although the uConsole's
 * keyboard asks for 1 ms on three endpoints. Each split transaction needs
 * start-of-frame interrupts, about 8,000 a second at that rate.
 *
 * Isochronous endpoints (USB audio) are supported for full-speed devices behind
 * the hub. A pipe keeps one host channel and its bounce buffer, which holds eight
 * frames. Audio software writes its samples into the buffer of a queued request as
 * little as 1.5 ms before they play, so OUT data is copied again in each of the two
 * frames before its own. The interrupt handler wakes the worker once a frame. */

#include "dwc2_host.hpp"

#include "dwc2.hpp"
#include "restore.hpp"
#include "io_sync.hpp"
#include "power_plane.hpp"
#include "keyboard_uconsole.hpp"
#include "uart_log.hpp"
#include "uconsole.hpp"
#include "pwrbtn_bcm2712.hpp"
#include "suspend_bcm2712.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"

inline void *operator new(size_t, void *memory) noexcept { return memory; }

namespace pectin::dwc2_host {

struct AppleUSBHostController;
struct AppleUSBHostPort;
struct IOUSBHostDevice;
struct IOUSBHostInterface;
struct IOUSBHostPipe;
struct IOUSBHostStream;
struct AppleUSBHostRequest;
struct IOFilterInterruptEventSource;
struct IOInterruptEventSource;

/* As passed by AppleUSBHostController::createPipe. */
struct CreatePipeArgs {
    const uint8_t *endpoint;
    const void *configuration;
    IOUSBHostDevice *device;
    IOUSBHostInterface *interface;
};

/* IOUSBHostPipe::StandardUSBDescriptors, as read by adjustPipeGatedV2. */
struct PipeDescriptors {
    uint64_t version;
    const uint8_t *endpoint;
};

extern "C" {
extern const uint64_t kpi_vtable_AppleUSB20HostController[];
extern const uint64_t kpi_vtable_AppleUSBHostPort[];
extern const OSMetaClass kpi_gMetaClass_AppleUSB20HostController;
extern const OSMetaClass kpi_gMetaClass_AppleUSBHostPort;
uint32_t kpi_OSMetaClass_getClassSize(const OSMetaClass *);
uint64_t kpi_mach_absolute_time();

IOBufferMemoryDescriptor *kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(
    task_t, IOOptionBits, uint64_t capacity, uint64_t mask);

uint64_t kpi_IOPMrootDomain_createPMAssertion(void *root, uint64_t type, uint32_t level, IOService *owner, const char *name);
IOReturn kpi_IOService_changePowerStateTo(IOService *, unsigned long);

void kpi_AppleUSB20HostController_ctor(AppleUSBHostController *, const OSMetaClass *);
void kpi_AppleUSB20HostController_dtor(AppleUSBHostController *);
bool kpi_AppleUSB20HostController_start(AppleUSBHostController *, IOService *);
IOReturn kpi_AppleUSB20HostController_closePipeGated(AppleUSBHostController *, IOUSBHostPipe *);
bool kpi_AppleUSBHostController_init(AppleUSBHostController *, OSDictionary *);
bool kpi_AppleUSBHostController_attach(AppleUSBHostController *, IOService *);
void kpi_AppleUSBHostController_registerService(AppleUSBHostController *, IOOptionBits);

void kpi_AppleUSBHostPort_ctor(AppleUSBHostPort *, const OSMetaClass *);
void kpi_AppleUSBHostPort_dtor(AppleUSBHostPort *);
bool kpi_AppleUSBHostPort_init(AppleUSBHostPort *, OSDictionary *);
bool kpi_AppleUSBHostPort_start(AppleUSBHostPort *, IOService *);
void kpi_AppleUSBHostPort_registerService(AppleUSBHostPort *, IOOptionBits);
void kpi_AppleUSBHostPort_signalInterrupt(AppleUSBHostPort *, uint32_t);
void kpi_AppleUSBHostPort_setDeferredInterrupt(AppleUSBHostPort *, bool);
IOReturn kpi_AppleUSBHostPort_setPowerFloor(AppleUSBHostPort *, unsigned long);
IOReturn kpi_AppleUSBHostPort_reset(AppleUSBHostPort *, uint32_t reason);
void kpi_AppleUSBHostPort_interruptOccurred(AppleUSBHostPort *, IOInterruptEventSource *, int);
IOReturn kpi_AppleUSBHostPort_acquireAddressLock(AppleUSBHostPort *);
void kpi_AppleUSBHostPort_releaseAddressLock(AppleUSBHostPort *);
IOUSBHostDevice *kpi_AppleUSBHostPort_createDevice(AppleUSBHostPort *, uint32_t options);
uint32_t kpi_AppleUSBHostPort_getPortType(AppleUSBHostPort *);
IOReturn kpi_AppleUSBRequestCompleter_completeRequestChain(AppleUSBHostRequest *);

uint16_t kpi_IOUSBHostDevice_getAddress(const IOUSBHostDevice *);
uint8_t kpi_IOUSBHostDevice_getSpeed(const IOUSBHostDevice *);
IOUSBHostPipe *kpi_IOUSBHostPipe_withDescriptorsAndOwners(
    const void *endpoint, const void *configuration, AppleUSBHostController *,
    IOUSBHostDevice *, IOUSBHostInterface *, uint8_t speed, uint16_t address);
}

namespace {

using dwc2::Pid;
using dwc2::Speed;
using dwc2::Status;
using dwc2::Type;

constexpr uint64_t kRegisters = 0x1000480000ULL;
constexpr uint32_t kIntId = 105u; /* GIC SPI 73, level high */

/* Class sizes of 26B131, checked against the metaclasses at run time. */
constexpr uint32_t kProviderSize = 0x90u;
constexpr uint32_t kControllerSize = 0xe08u;
constexpr uint32_t kPortBaseSize = 0x3f8u;
constexpr uint32_t kPortSize = kPortBaseSize + 8u;

/* tInternalUSBHostConnectionSpeed, from AppleUSB20HubPort::getPortSpeed. */
constexpr uint32_t kAppleLow = 0u, kAppleFull = 1u, kAppleHigh = 2u;
constexpr uint32_t kPortConnected = 0x1000u, kPortEnabled = 0x0800u, kPortHighSpeed = 0x0300u;
constexpr uint32_t kResetForConnect = 5u;
constexpr uint32_t kPortPowerOn = 3u;
/* AppleUSBHostPort::signalInterrupt: the device is gone, whatever the port's status says. */
constexpr uint32_t kPortDisconnected = 4u;
constexpr uint64_t kReplugRetryUs = 100000u;

constexpr IOReturn kNotResponding = static_cast<IOReturn>(0xe00002edU);
constexpr IOReturn kOverrun = static_cast<IOReturn>(0xe00002e8U);
constexpr IOReturn kPipeStalled = static_cast<IOReturn>(0xe000404fU);
constexpr IOReturn kCannotRaisePower = static_cast<IOReturn>(0xe00002e3U);

/* As AppleUSBXHCI reports them for isochronous transfers. */
constexpr IOReturn kMissedFrame = static_cast<IOReturn>(0xe00002beU);
constexpr IOReturn kTooOld = static_cast<IOReturn>(0xe00002eeU);
constexpr IOReturn kTooNew = static_cast<IOReturn>(0xe00002efU);

/* AppleUSBAudio keeps up to 64 requests queued on a pipe. */
constexpr uint32_t kPipes = 48u, kQueue = 128u, kChannels = 8u;
constexpr uint32_t kBounce = 16384u;
constexpr uint64_t kPollFloorUs = 4000u;
constexpr uint64_t kIdleUs = 1000000u;
static_assert(dwc2::kFrameSlots * dwc2::kFrameStride <= kBounce);
constexpr uint64_t kFramesAhead = 4u, kFramesFresh = 2u;
constexpr uint64_t kFrameHorizon = 895u; /* the limit of AppleUSBXHCI */

using usb_restore::Setup;

struct Bus {
    MmioRegion mmio;
    uint32_t rd32(uint32_t offset) const noexcept { return mmio.rd32(offset); }
    void wr32(uint32_t offset, uint32_t value) const noexcept { mmio.wr32(offset, value); }
    void sleep_us(uint32_t us) const noexcept {
        if (us >= 1000u) kpi_IOSleep((us + 999u) / 1000u);
        else udelay(us);
    }
};

/* IOUSBHostIsochronousTransaction of the macOS SDK (IOUSBHostIOSource.h). */
struct Transaction {
    IOReturn status;
    uint32_t requested, offset, completed;
    uint64_t time;
    uint32_t options;
} __attribute__((packed));
static_assert(sizeof(Transaction) == 28u);
constexpr uint32_t kTransactionWraps = 1u;
/* A caller that stores this as the time wants it left alone (AppleUSBXHCI). */
constexpr uint64_t kKeepTime = 0xe0005108u;

enum class Stage : uint8_t { Setup, Data, Status };

struct Pipe {
    IOUSBHostPipe *pipe;
    dwc2::Target target;
    Pid toggle;
    Stage stage;
    bool in, halted, suspended;
    bool gone;                /* its device lost its address in a sleep of the board */
    int8_t channel;           /* the host channel in use, or -1 */
    uint8_t head, count;
    uint32_t period_us;
    uint32_t done, chunk;     /* bytes moved for the first request; the running transfer */
    uint64_t due_us;
    AppleUSBHostRequest *queue[kQueue];
};

/* An isochronous pipe. The index is also the engine's stream index. */
struct Stream {
    Pipe *pipe;
    uint32_t channel, interval; /* interval in frames */
    uint32_t transaction;     /* the next one of the first request to complete */
    uint64_t free_from;       /* first frame after the queued requests */
    uint64_t start[kQueue];   /* first frame of each queued request */
    IOReturn failure;
    bool moved;               /* a frame of the first request succeeded */
};

struct Moment {
    uint64_t microframe, time; /* time is when the microframe began */
};

struct Finished {
    AppleUSBHostRequest *request;
    IOReturn status;
    uint32_t bytes;
};

struct Route {
    Speed speed;
    uint8_t hub, port;
};

struct State {
    IOLock *lock;
    IOSimpleLock *spin;
    Bus bus;
    dwc2::Host<Bus> host{bus};
    uint8_t *bounce;
    uint32_t bounce_dma;
    Pipe pipes[kPipes];
    Route routes[128];
    usb_restore::Memory memory; /* how to bring each device back */
    uint8_t paper[usb_restore::kPaper];
    Pipe *owner[kChannels];
    uint32_t reserved;        /* channels that belong to streams */
    Stream streams[dwc2::kStreams];
    dwc2::FrameClock clock;   /* under spin */
    Finished finished[kPipes * kQueue];
    uint32_t finished_head, finished_count;
    uint32_t signalled;       /* also the address the worker sleeps on */
    uint32_t port_changed;
    uint32_t replug;          /* macOS has to drop the devices from before a sleep */
    uint32_t inputs;          /* interrupt transfers reported so far */
    uint32_t errors;          /* transfer errors reported so far */
    CustomMetaClass provider_meta, controller_meta, port_meta;
    uint64_t *provider_methods, *controller_methods, *port_methods;
    AppleUSBHostPort *port;
    bool port_connected, port_held;
};

State *g = nullptr;

class Spin {
    bool enabled_;
public:
    Spin() noexcept : enabled_(kpi_ml_set_interrupts_enabled(false)) { kpi_IOSimpleLockLock(g->spin); }
    ~Spin() {
        kpi_IOSimpleLockUnlock(g->spin);
        (void)kpi_ml_set_interrupts_enabled(enabled_);
    }
    Spin(const Spin &) = delete;
    Spin &operator=(const Spin &) = delete;
};

void trace(const char *label, uint32_t a, uint32_t b) noexcept {
    klog("[pectin:usb] %s 0x%x 0x%x\n", label, a, b);
}

/* Methods of Apple's request class. */
template <typename Ret, typename... Args>
Ret call(const void *object, uint32_t slot, Args... args) noexcept {
    const auto *methods = *static_cast<const uint64_t *const *>(object);
    return reinterpret_cast<Ret (*)(const void *, Args...)>(methods[slot])(object, args...);
}
IOMemoryDescriptor *buffer_of(const AppleUSBHostRequest *r) noexcept {
    return call<IOMemoryDescriptor *>(r, kpi::kSlotUsbReqGetBuffer);
}
const Setup *setup_of(const AppleUSBHostRequest *r) noexcept {
    return call<const Setup *>(r, kpi::kSlotUsbReqGetRequest);
}
void complete(AppleUSBHostRequest *r, IOReturn status, uint32_t bytes) noexcept {
    call<void>(r, kpi::kSlotUsbReqSetStatus, status);
    call<void>(r, kpi::kSlotUsbReqSetBytesTransferred, bytes);
    call<void>(r, kpi::kSlotUsbReqSetTimeStamp, kpi_mach_absolute_time());
    (void)kpi_AppleUSBRequestCompleter_completeRequestChain(r);
}

void kick() noexcept {
    __atomic_store_n(&g->signalled, 1u, __ATOMIC_SEQ_CST);
    (void)kpi_thread_wakeup_prim(&g->signalled, false, 0);
}

void interrupt(OSObject *, void *, IOService *, int) noexcept {
    kpi_IOSimpleLockLock(g->spin);
    const bool finished = g->host.service() != 0u;
    const bool port = g->host.takePortChange();
    const bool tick = g->host.takeTick();
    kpi_IOSimpleLockUnlock(g->spin);
    if (port) __atomic_store_n(&g->port_changed, 1u, __ATOMIC_SEQ_CST);
    if (finished || port || tick) kick();
}

/* The bus's microframe number, extended to 64 bits, and when it began. */
Moment moment() noexcept {
    uint32_t counter;
    uint64_t time, value;
    {
        Spin held;
        counter = g->bus.rd32(dwc2::kHfnum);
        time = kpi_mach_absolute_time();
        value = g->clock.extend(counter, now_usec());
    }
    /* The upper half counts the 60 MHz clocks left in the microframe. */
    const uint32_t left = counter >> 16;
    uint64_t age = 0u;
    kpi_nanoseconds_to_absolutetime(left < 7500u ? (7500u - left) * 1000u / 60u : 0u, &age);
    return {value, time - age};
}

/* The caller holds no lock. */
void flush() noexcept {
    for (;;) {
        Finished f;
        {
            platform::ScopedIoLock held(g->lock);
            if (!g->finished_count) return;
            f = g->finished[g->finished_head];
            g->finished_head = (g->finished_head + 1u) % (kPipes * kQueue);
            --g->finished_count;
        }
        complete(f.request, f.status, f.bytes);
    }
}

/* ---- Requests. The caller holds lock, and calls flush() after releasing it. ---- */

Pipe *find(const IOUSBHostPipe *pipe) noexcept {
    if (pipe)
        for (auto &p : g->pipes)
            if (p.pipe == pipe) return &p;
    return nullptr;
}

/* Bytes the first request of a pipe moves in its data stage. */
uint32_t request_length(const Pipe &p) noexcept {
    const auto *r = p.queue[p.head];
    if (!buffer_of(r)) return 0u;
    return p.target.type == Type::Control ? setup_of(r)->length
                                          : call<uint32_t>(r, kpi::kSlotUsbReqGetIOLength);
}

/* A control request that succeeded may be needed again after a sleep. */
void remember(const Pipe &p, const AppleUSBHostRequest *r) noexcept {
    const uint32_t bytes = p.done < usb_restore::kPaper ? p.done : usb_restore::kPaper;
    if (bytes) (void)kpi_IOMemoryDescriptor_readBytes(buffer_of(r), 0u, g->paper, bytes);
    g->memory.saw(p.target.address, *setup_of(r), g->paper, p.done);
}

void finish(Pipe &p, IOReturn status) noexcept {
    auto *r = p.queue[p.head];
    if (status == kIOReturnSuccess && p.target.type == Type::Control && p.target.address) remember(p, r);
    p.head = static_cast<uint8_t>((p.head + 1u) % kQueue);
    --p.count;
    const uint32_t bytes = p.done;
    p.done = 0u;
    p.stage = Stage::Setup;
    p.due_us = 0u;
    if (status == kIOReturnSuccess && p.target.type == Type::Control && setup_of(r)->type == 0u &&
        setup_of(r)->request == 5u)
        kpi_IOSleep(3u); /* USB 2.0, 9.2.6.3: 2 ms for the device to take its new address */
    /* Never full: abort() empties a pipe's queue at most once per flush(). */
    g->finished[(g->finished_head + g->finished_count++) % (kPipes * kQueue)] = {r, status, bytes};
}

void begin(Pipe &p, unsigned channel) noexcept {
    const auto *r = p.queue[p.head];
    uint8_t *bounce = g->bounce + channel * kBounce;
    dwc2::Transfer t;
    t.target = p.target;
    t.dma = g->bounce_dma + channel * kBounce;
    t.in = p.in;
    t.pid = p.toggle;

    const uint32_t mps = p.target.max_packet;
    const uint32_t left = request_length(p) - p.done;
    /* One packet per poll. Otherwise as many whole packets as the buffer holds. */
    const uint32_t room = p.target.type == Type::Interrupt ? mps : kBounce / mps * mps;
    t.length = left < room ? left : room;
    if (p.target.type == Type::Control) {
        const Setup &s = *setup_of(r);
        const bool device_to_host = (s.type & 0x80u) != 0u;
        if (p.stage == Stage::Setup) {
            t.in = false;
            t.pid = Pid::Setup;
            t.length = sizeof(Setup);
            mem_copy(bounce, &s, sizeof(Setup));
        } else if (p.stage == Stage::Data) {
            t.in = device_to_host;
        } else {
            t.in = !(device_to_host && request_length(p));
            t.pid = Pid::Data1;
            t.length = 0u;
        }
    }
    if (!t.in && t.length && t.pid != Pid::Setup)
        (void)kpi_IOMemoryDescriptor_readBytes(buffer_of(r), p.done, bounce, t.length);
    __asm__ volatile("dsb sy" ::: "memory");

    p.chunk = t.length;
    p.channel = static_cast<int8_t>(channel);
    g->owner[channel] = &p;
    bool started;
    {
        Spin held;
        started = g->host.start(channel, t);
    }
    if (!started) {
        p.channel = -1;
        g->owner[channel] = nullptr;
        finish(p, kIOReturnBadArgument);
    }
}

/* The data stage moved `bytes`. */
void moved(Pipe &p, unsigned channel, uint32_t bytes) noexcept {
    auto *r = p.queue[p.head];
    const bool in = p.target.type == Type::Control ? (setup_of(r)->type & 0x80u) != 0u : p.in;
    __asm__ volatile("dsb sy" ::: "memory");
    if (in && bytes)
        (void)kpi_IOMemoryDescriptor_writeBytes(buffer_of(r), p.done, g->bounce + channel * kBounce, bytes);
    p.done += bytes;
}

/* A host channel has stopped. */
void settle(unsigned channel) noexcept {
    Pipe &p = *g->owner[channel];
    dwc2::Result result;
    {
        Spin held;
        result = g->host.result(channel);
    }
    g->owner[channel] = nullptr;
    p.channel = -1;

    const bool control = p.target.type == Type::Control;
    if (!control) p.toggle = result.next;
    switch (result.status) {
    case Status::Aborted:
        return; /* abort() disposes of the request */
    case Status::Nak:
        p.due_us = (now_usec() / kPollFloorUs) * kPollFloorUs + p.period_us;
        return;
    case Status::Stall:
        if (g->errors < 8u) {
            ++g->errors;
            trace("usb: stall", (static_cast<uint32_t>(p.target.address) << 8) | p.target.endpoint,
                  control ? *reinterpret_cast<const uint32_t *>(setup_of(p.queue[p.head])) : 0u);
        }
        p.halted = !control;
        return finish(p, kPipeStalled);
    case Status::Babble:
        return finish(p, kOverrun);
    case Status::Done:
        break;
    default:
        if (g->errors < 8u) {
            ++g->errors;
            trace("usb: transfer error", (static_cast<uint32_t>(p.target.address) << 8) | p.target.endpoint,
                  static_cast<uint32_t>(result.status) << 24 | (result.completing ? 1u << 16 : 0u) | result.why);
        }
        return finish(p, kNotResponding);
    }

    const uint32_t total = request_length(p);
    if (control && p.stage == Stage::Setup) {
        p.toggle = Pid::Data1;
        p.stage = total ? Stage::Data : Stage::Status;
        return;
    }
    if (control && p.stage == Stage::Status) return finish(p, kIOReturnSuccess);
    moved(p, channel, result.actual);
    if (control) p.toggle = result.next;
    if (result.actual == p.chunk && p.done < total) return; /* more to come */
    if (control) {
        p.stage = Stage::Status;
        return;
    }
    if (g->inputs < 6u) {
        ++g->inputs;
        trace("usb: input", (static_cast<uint32_t>(p.target.address) << 8) | p.target.endpoint, p.done);
    }
    finish(p, kIOReturnSuccess);
}

void stop_channel(Pipe &p) noexcept {
    if (p.channel < 0) return;
    const auto channel = static_cast<unsigned>(p.channel);
    bool idle = false;
    {
        Spin held;
        if (!g->host.idle(channel)) g->host.abort(channel);
    }
    for (unsigned i = 0u; i < 20u && !idle; ++i) {
        {
            Spin held;
            idle = g->host.idle(channel);
        }
        if (!idle) kpi_IOSleep(1u);
    }
    if (!idle) {
        trace("usb: channel did not halt", channel, p.target.address);
        Spin held;
        g->host.drop(channel);
    }
    settle(channel);
}

/* ---- Isochronous pipes. The caller holds lock. ---- */

Stream *stream_of(const Pipe &p) noexcept {
    for (auto &s : g->streams)
        if (s.pipe == &p) return &s;
    return nullptr;
}
unsigned index_of(const Stream &s) noexcept { return static_cast<unsigned>(&s - g->streams); }

Transaction *transactions_of(const AppleUSBHostRequest *r) noexcept {
    return call<Transaction *>(r, kpi::kSlotUsbReqGetTransactionList);
}
uint32_t count_of(const AppleUSBHostRequest *r) noexcept {
    return call<uint32_t>(r, kpi::kSlotUsbReqGetNumTransactions);
}

/* Copy one piece between a transaction, `at` bytes into it, and the bounce buffer. */
void copy(const Pipe &p, const AppleUSBHostRequest *r, const Transaction &t, uint32_t at,
          uint8_t *bounce, uint32_t bytes) noexcept {
    auto *memory = buffer_of(r);
    uint64_t offset = static_cast<uint64_t>(t.offset) + at;
    /* For a wrapping request the I/O length is the length of the descriptor. */
    /* prepare() limits it to that. */
    const uint64_t end = (t.options & kTransactionWraps) ? call<uint64_t>(r, kpi::kSlotUsbReqGetIOLength) : 0u;
    while (bytes) {
        if (end && offset >= end) offset -= end;
        const uint32_t size = end && bytes > end - offset ? static_cast<uint32_t>(end - offset) : bytes;
        if (p.in) (void)kpi_IOMemoryDescriptor_writeBytes(memory, offset, bounce, size);
        else (void)kpi_IOMemoryDescriptor_readBytes(memory, offset, bounce, size);
        offset += size;
        bounce += size;
        bytes -= size;
    }
}

/* Fill in the next transaction. update() copies it to the frame list of older
 * clients, one entry per call, and AppleUSBAudio reads that while a request runs. */
void report(Stream &s, IOReturn status, uint32_t bytes, uint64_t time) noexcept {
    const auto *r = s.pipe->queue[s.pipe->head];
    Transaction &t = transactions_of(r)[s.transaction++];
    t.completed = bytes;
    if (t.time != kKeepTime) t.time = time;
    __asm__ volatile("dmb ish" ::: "memory");
    t.status = status;
    s.pipe->done += bytes;
    if (status == kIOReturnSuccess) s.moved = true;
    else s.failure = status;
    (void)call<IOReturn>(r, kpi::kSlotUsbReqUpdate);
}

void finish_stream(Stream &s, IOReturn status) noexcept {
    s.transaction = 0u;
    s.moved = false;
    s.failure = kIOReturnSuccess;
    finish(*s.pipe, status);
}

void settle_frame(Stream &s, uint64_t frame, const dwc2::FrameResult &result, const Moment &now) noexcept {
    const Pipe &p = *s.pipe;
    const auto *r = p.queue[p.head];
    const Transaction &t = transactions_of(r)[s.transaction];
    IOReturn status = result.status == Status::Done     ? kIOReturnSuccess
                      : result.status == Status::Missed ? kMissedFrame
                      : result.status == Status::Babble ? kOverrun
                                                        : kNotResponding;
    uint32_t bytes = 0u;
    if (status == kIOReturnSuccess && p.in) {
        const uint8_t *bounce = g->bounce + s.channel * kBounce +
                                dwc2::Host<Bus>::frameOffset(static_cast<uint32_t>(frame));
        for (unsigned i = 0u; i < result.parts; ++i) {
            uint32_t size = result.part[i];
            if (size > t.requested - bytes) {
                size = t.requested - bytes;
                status = kOverrun;
            }
            copy(p, r, t, bytes, const_cast<uint8_t *>(bounce) + i * dwc2::kPartStride, size);
            bytes += size;
        }
    } else if (status == kIOReturnSuccess) {
        bytes = result.actual;
    }
    /* The end of the microframe in which the frame was over. */
    const uint64_t began = frame * 8u;
    const uint64_t over = began + ((result.microframe - began) & 0x3fffu) + 1u;
    uint64_t ago = 0u;
    if (now.microframe > over) kpi_nanoseconds_to_absolutetime((now.microframe - over) * 125000u, &ago);

    report(s, status, bytes, now.time - ago);
}

/* Complete the frames that are over, in order. */
void harvest(Stream &s, const Moment &now) noexcept {
    Pipe &p = *s.pipe;
    const unsigned index = index_of(s);
    const uint64_t current = now.microframe >> 3;
    while (p.count) {
        const uint64_t frame = s.start[p.head] + static_cast<uint64_t>(s.transaction) * s.interval;
        const auto number = static_cast<uint32_t>(frame);
        dwc2::FrameResult result;
        bool over;
        {
            Spin held;
            if (frame < current) g->host.expire(index, number);
            over = g->host.take(index, number, result);
            __asm__ volatile("dsb sy" ::: "memory"); /* the interrupt's registers before the data */
            if (!over && frame < current && g->host.slotState(index, number) == dwc2::SlotState::Free) {
                result = {};
                result.status = Status::Missed;
                result.microframe = static_cast<uint16_t>((frame * 8u + 7u) & 0x3fffu);
                over = true;
            }
        }
        if (!over) return;
        settle_frame(s, frame, result, now);
        if (s.transaction < count_of(p.queue[p.head])) continue;
        /* A lost frame shows in its own status. AppleUSBAudio restarts the stream
         * when the request fails, so that is for requests that moved nothing. */
        finish_stream(s, s.moved ? kIOReturnSuccess : s.failure);
    }
}

/* Hand the next frames to the engine, with fresh data. */
void feed(Stream &s, const Moment &now) noexcept {
    const Pipe &p = *s.pipe;
    const unsigned index = index_of(s);
    const uint64_t current = now.microframe >> 3;
    uint32_t transaction = s.transaction;
    for (uint32_t n = 0u; n < p.count;) {
        const uint32_t entry = (p.head + n) % kQueue;
        const auto *r = p.queue[entry];
        if (transaction >= count_of(r)) {
            transaction = 0u;
            ++n;
            continue;
        }
        const uint64_t frame = s.start[entry] + static_cast<uint64_t>(transaction) * s.interval;
        if (frame > current + kFramesAhead) return;
        const Transaction &t = transactions_of(r)[transaction++];
        if (frame <= current) continue;
        const auto number = static_cast<uint32_t>(frame);
        dwc2::SlotState state;
        {
            Spin held;
            state = g->host.slotState(index, number);
        }
        const bool armed = state == dwc2::SlotState::Armed;
        if (state != dwc2::SlotState::Free && !armed) continue;
        if (!p.in && (!armed || frame <= current + kFramesFresh)) {
            copy(p, r, t, 0u, g->bounce + s.channel * kBounce + dwc2::Host<Bus>::frameOffset(number),
                 t.requested);
            __asm__ volatile("dsb sy" ::: "memory");
        }
        if (armed) continue;
        Spin held;
        (void)g->host.arm(index, number, p.in ? 0u : t.requested);
    }
}

/* Queue a request. An error goes back to the pipe, which completes the request. */
IOReturn admit(Stream &s, AppleUSBHostRequest *r) noexcept {
    Pipe &p = *s.pipe;
    const auto *list = transactions_of(r);
    const uint32_t count = count_of(r);
    if (!list || !count || !buffer_of(r)) return kIOReturnBadArgument;
    if (!p.in)
        for (uint32_t i = 0u; i < count; ++i)
            if (list[i].requested > p.target.max_packet) return kIOReturnBadArgument;
    const uint64_t current = moment().microframe >> 3;
    uint64_t start = call<uint64_t>(r, kpi::kSlotUsbReqGetStartFrame);
    if (!start) start = s.free_from > current + 1u ? s.free_from : current + 2u;
    const uint64_t end = start + static_cast<uint64_t>(count) * s.interval;
    if (start < s.free_from || end <= current) return kTooOld;
    if (start > current + kFrameHorizon) return kTooNew;
    const uint32_t entry = (p.head + p.count++) % kQueue;
    p.queue[entry] = r;
    s.start[entry] = start;
    s.free_from = end;
    return kIOReturnSuccess;
}

/* Take the pipe off the bus. Its requests stay queued. */
void stop_stream(Stream &s) noexcept {
    const unsigned index = index_of(s);
    {
        Spin held;
        g->host.stopStream(index);
    }
    for (unsigned i = 0u; i < 20u; ++i) {
        {
            Spin held;
            if (g->host.quiet(index)) return;
        }
        kpi_IOSleep(1u);
    }
    Spin held;
    g->host.dropStream(index);
}

void fail_stream(Stream &s, IOReturn status, uint64_t time) noexcept {
    while (s.pipe->count) {
        const uint32_t count = count_of(s.pipe->queue[s.pipe->head]);
        while (s.transaction < count) report(s, status, 0u, time);
        finish_stream(s, status);
    }
    s.free_from = 0u;
}

void abort_stream(Stream &s, IOReturn status) noexcept {
    const Moment now = moment();
    harvest(s, now);
    stop_stream(s);
    fail_stream(s, status, now.time);
}

void run_streams() noexcept {
    for (auto &s : g->streams) {
        if (!s.pipe || !s.pipe->count || s.pipe->suspended) continue;
        const Moment now = moment();
        harvest(s, now);
        feed(s, now);
    }
}

/* Claims a host channel, the highest free one. The caller holds no lock. */
Stream *open_stream(const dwc2::Target &target, bool in, uint8_t interval) noexcept {
    for (unsigned attempt = 0u; attempt < 50u; ++attempt) {
        {
            platform::ScopedIoLock held(g->lock);
            Stream *s = nullptr;
            for (auto &candidate : g->streams)
                if (!candidate.pipe && !candidate.interval) s = &candidate;
            if (!s) return nullptr;
            for (unsigned channel = kChannels; channel-- > 0u;) {
                if (g->owner[channel] || (g->reserved & (1u << channel))) continue;
                {
                    Spin spin;
                    if (!g->host.openStream(index_of(*s), channel, target, in,
                                            g->bounce_dma + channel * kBounce)) return nullptr;
                }
                *s = {};
                s->channel = channel;
                s->interval = 1u << (interval > 6u ? 5u : interval ? interval - 1u : 0u);
                g->reserved |= 1u << channel;
                return s;
            }
        }
        kpi_IOSleep(1u);
    }
    return nullptr;
}

void close_stream(Stream &s) noexcept {
    {
        Spin held;
        g->host.closeStream(index_of(s));
    }
    g->reserved &= ~(1u << s.channel);
    s = {};
}

void abort(Pipe &p, IOReturn status) noexcept {
    if (Stream *s = stream_of(p)) return abort_stream(*s, status);
    stop_channel(p);
    while (p.count) finish(p, status);
}

/* Starts what can run now. Returns when to look again. */
uint64_t schedule() noexcept {
    const uint64_t now = now_usec();
    uint64_t next = now + kIdleUs;
    unsigned channel = 0u;
    for (auto &p : g->pipes) {
        if (!p.pipe || !p.count || p.channel >= 0 || p.halted || p.suspended) continue;
        if (p.target.type == Type::Isochronous) {
            if (next > now + 1000u) next = now + 1000u; /* start-of-frame ticks begin with the first frame */
            continue;
        }
        if (p.due_us > now) {
            if (p.due_us < next) next = p.due_us;
            continue;
        }
        while (channel < kChannels && (g->owner[channel] || (g->reserved & (1u << channel)))) ++channel;
        if (channel == kChannels) break; /* a finished channel wakes the worker */
        begin(p, channel);
    }
    return next;
}

void worker(void *) noexcept {
    for (;;) {
        __atomic_store_n(&g->signalled, 0u, __ATOMIC_SEQ_CST);
        uint64_t next;
        {
            platform::ScopedIoLock held(g->lock);
            run_streams();
            for (unsigned i = 0u; i < kChannels; ++i) {
                if (!g->owner[i]) continue;
                bool idle;
                {
                    Spin spin;
                    idle = g->host.idle(i);
                }
                if (idle) settle(i);
            }
            next = schedule();
        }
        flush();
        if (__atomic_load_n(&g->replug, __ATOMIC_ACQUIRE) && g->port) {
            /* The port ignores this until its controller is awake too. */
            kpi_AppleUSBHostPort_signalInterrupt(g->port, 0u);
            const uint64_t retry = now_usec() + kReplugRetryUs;
            if (next > retry) next = retry;
        }
        if (__atomic_exchange_n(&g->port_changed, 0u, __ATOMIC_SEQ_CST) && g->port)
            kpi_AppleUSBHostPort_signalInterrupt(g->port, 0u);

        uint64_t deadline = 0u;
        kpi_nanoseconds_to_absolutetime(next * 1000u, &deadline);
        (void)kpi_assert_wait_deadline(&g->signalled, kThreadUnint, deadline);
        /* A kick between the scan and the wait would otherwise be lost. */
        if (__atomic_load_n(&g->signalled, __ATOMIC_SEQ_CST))
            (void)kpi_thread_wakeup_prim(&g->signalled, false, 0);
        (void)kpi_thread_block(nullptr);
    }
}

/* ---- Root port ---- */

struct PortTail {
    uint32_t announced;
};
PortTail &tail(AppleUSBHostPort *port) noexcept {
    return *reinterpret_cast<PortTail *>(reinterpret_cast<uint8_t *>(port) + kPortBaseSize);
}

IOReturn port_ok(AppleUSBHostPort *) noexcept { return kIOReturnSuccess; }

IOReturn port_power_on(AppleUSBHostPort *self) noexcept {
    if (g->bus.rd32(dwc2::kHprt) & dwc2::kPortConnected) kpi_AppleUSBHostPort_signalInterrupt(self, 0u);
    return kIOReturnSuccess;
}

/* The base class handles a disconnect. As in AppleUSBVHCIPort, a new connection
 * is up to the subclass. */
void port_interrupt(AppleUSBHostPort *self, IOInterruptEventSource *source, int count) noexcept {
    /* Keep the port powered for good: the hub is soldered on, and the engine
     * cannot suspend the bus or see a remote wakeup. */
    if (!g->port_held) {
        if (kpi_AppleUSBHostPort_setPowerFloor(self, kPortPowerOn) != kIOReturnSuccess) {
            kpi_AppleUSBHostPort_setDeferredInterrupt(self, true);
            return;
        }
        g->port_held = true;
    }
    if (__atomic_exchange_n(&g->replug, 0u, __ATOMIC_ACQ_REL)) {
        tail(self).announced = 0u;
        kpi_AppleUSBHostPort_signalInterrupt(self, kPortDisconnected);
    }
    kpi_AppleUSBHostPort_interruptOccurred(self, source, count);

    if (!(g->bus.rd32(dwc2::kHprt) & dwc2::kPortConnected)) {
        tail(self).announced = 0u;
        return;
    }
    if (tail(self).announced) return;
    tail(self).announced = 1u;
    const IOReturn result = kpi_AppleUSBHostPort_reset(self, kResetForConnect);
    trace("usb: root port reset", static_cast<uint32_t>(result), g->bus.rd32(dwc2::kHprt));
    if (result == kCannotRaisePower || result == kIOReturnNotReady) {
        tail(self).announced = 0u;
        kpi_AppleUSBHostPort_setDeferredInterrupt(self, true);
    }
}

IOUSBHostDevice *port_reset_and_create_device(AppleUSBHostPort *self, uint32_t) noexcept {
    (void)kpi_AppleUSBHostPort_acquireAddressLock(self);
    {
        Spin held;
        g->host.disableInterrupts();
    }
    /* No transfer runs during a reset, and the handler is off: no spin lock. */
    const bool ready = g->host.resetPort();
    const Speed speed = g->host.portSpeed();
    {
        Spin held;
        g->host.enableInterrupts();
    }
    IOUSBHostDevice *device = nullptr;
    if (ready && speed == Speed::High) device = kpi_AppleUSBHostPort_createDevice(self, 0u);
    kpi_AppleUSBHostPort_releaseAddressLock(self);
    trace("usb: root device", device != nullptr, g->bus.rd32(dwc2::kHprt));
    return device;
}

IOReturn port_status(AppleUSBHostPort *self, uint32_t &out) noexcept {
    const uint32_t port = g->bus.rd32(dwc2::kHprt);
    out = kpi_AppleUSBHostPort_getPortType(self);
    if (port & dwc2::kPortConnected) out |= kPortConnected;
    if (port & dwc2::kPortEnabled) out |= kPortEnabled | kPortHighSpeed;
    return kIOReturnSuccess;
}

uint32_t port_speed(AppleUSBHostPort *) noexcept { return kAppleHigh; }

/* ---- Controller ---- */

Speed engine_speed(uint32_t apple) noexcept {
    return apple == kAppleLow ? Speed::Low : apple == kAppleFull ? Speed::Full : Speed::High;
}

/* AppleUSB20HostController::createDevice announces each device here, first for
 * address 0 and then for its own address. */
IOReturn set_route(AppleUSBHostController *, uint16_t address, uint32_t speed, uint16_t hub,
                   uint32_t port) noexcept {
    if (address >= 128u || hub >= 128u) return kIOReturnBadArgument;
    platform::ScopedIoLock held(g->lock);
    Route route{engine_speed(speed), 0u, 0u};
    if (route.speed != Speed::High && hub) {
        /* Below a slower hub, the nearest high-speed hub does the splitting. */
        if (g->routes[hub].speed == Speed::High) {
            route.hub = static_cast<uint8_t>(hub);
            route.port = static_cast<uint8_t>(port);
        } else {
            route.hub = g->routes[hub].hub;
            route.port = g->routes[hub].port;
        }
    }
    g->routes[address] = route;
    if (address) g->memory.attach(static_cast<uint8_t>(address), static_cast<uint8_t>(hub), static_cast<uint8_t>(port), route.speed);
    if (address) trace("usb: device", address, (speed << 16) | (route.hub << 8) | route.port);
    return kIOReturnSuccess;
}

IOReturn add_pipe(AppleUSBHostController *self, const uint8_t *endpoint, const void *configuration,
                  IOUSBHostDevice *device, IOUSBHostInterface *interface, uint8_t speed,
                  uint16_t address, IOUSBHostPipe *&out) noexcept {
    out = nullptr;
    if (!endpoint || address >= 128u) return kIOReturnBadArgument;
    const auto type = static_cast<Type>(endpoint[3] & 3u);
    const auto max_packet = static_cast<uint16_t>((endpoint[4] | endpoint[5] << 8) & 0x7ff);
    if (!max_packet) return kIOReturnBadArgument;
    dwc2::Target target;
    {
        platform::ScopedIoLock held(g->lock);
        const Route &route = g->routes[address];
        target.address = static_cast<uint8_t>(address);
        target.endpoint = endpoint[2] & 15u;
        target.max_packet = max_packet;
        target.speed = engine_speed(speed);
        target.type = type;
        target.hub = route.hub;
        target.hub_port = route.port;
    }
    const bool in = (endpoint[2] & 0x80u) != 0u;
    Stream *stream = nullptr;
    if (type == Type::Isochronous) {
        /* High-speed isochronous endpoints need no splits, but other scheduling. */
        if (target.speed != Speed::Full || !target.hub) return kIOReturnUnsupported;
        stream = open_stream(target, in, endpoint[6]);
        if (!stream) return kIOReturnNoResources;
    }
    auto *pipe = kpi_IOUSBHostPipe_withDescriptorsAndOwners(endpoint, configuration, self, device,
                                                           interface, speed, address);

    platform::ScopedIoLock held(g->lock);
    if (!pipe) {
        if (stream) close_stream(*stream);
        return kIOReturnNoMemory;
    }
    for (auto &p : g->pipes) {
        if (p.pipe) continue;
        p = {};
        p.target = target;
        p.toggle = Pid::Data0;
        p.in = in;
        p.channel = -1;
        if (type == Type::Interrupt) {
            uint32_t interval = endpoint[6] ? endpoint[6] : 1u;
            if (p.target.speed == Speed::High) {
                if (interval > 16u) interval = 16u;
                p.period_us = 125u << (interval - 1u);
            } else {
                p.period_us = interval * 1000u;
            }
            if (p.period_us < kPollFloorUs) p.period_us = kPollFloorUs;
        }
        p.pipe = pipe;
        out = pipe;
        if (stream) {
            stream->pipe = &p;
        }
        return kIOReturnSuccess;
    }
    if (stream) close_stream(*stream);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(pipe));
    return kIOReturnNoResources;
}

IOReturn create_pipe(AppleUSBHostController *self, CreatePipeArgs *args, IOUSBHostPipe *&out) noexcept {
    out = nullptr;
    if (!args || !args->device) return kIOReturnBadArgument;
    const uint8_t speed = kpi_IOUSBHostDevice_getSpeed(args->device);
    const uint16_t address = kpi_IOUSBHostDevice_getAddress(args->device);
    const IOReturn result = add_pipe(self, args->endpoint, args->configuration, args->device,
                                     args->interface, speed, address, out);
    if (args->endpoint)
        trace("usb: pipe", (static_cast<uint32_t>(address) << 16) | (args->endpoint[2] << 8) |
              args->endpoint[3], static_cast<uint32_t>(result));
    return result;
}

IOReturn create_set_address_pipe(AppleUSBHostController *self, const uint8_t *endpoint, uint8_t speed,
                                 IOUSBHostPipe *&out) noexcept {
    return add_pipe(self, endpoint, nullptr, nullptr, nullptr, speed, 0u, out);
}

/* destroyDevice keeps the address reserved while this holds. */
bool address_in_use(AppleUSBHostController *, uint32_t address) noexcept {
    platform::ScopedIoLock held(g->lock);
    for (const auto &p : g->pipes)
        if (p.pipe && p.target.address == address) return true;
    return false;
}

IOReturn io(AppleUSBHostController *, AppleUSBHostRequest *request) noexcept {
    if (!request) return kIOReturnBadArgument;
    IOReturn refused = kIOReturnSuccess;
    {
        platform::ScopedIoLock held(g->lock);
        Pipe *p = find(call<const IOUSBHostPipe *>(request, kpi::kSlotUsbReqGetPipe));
        if (!p) refused = kIOReturnNoDevice;
        else if (p->gone) refused = kNotResponding;
        else if (p->target.type == Type::Control && !setup_of(request)) refused = kIOReturnBadArgument;
        else if (p->count == kQueue) refused = kIOReturnBusy;
        else if (Stream *s = stream_of(*p)) {
            const IOReturn result = admit(*s, request);
            if (result != kIOReturnSuccess) return result;
        }
        else p->queue[(p->head + p->count++) % kQueue] = request;
    }
    if (refused != kIOReturnSuccess) complete(request, refused, 0u);
    else kick();
    return kIOReturnSuccess;
}

IOReturn abort_pipe(AppleUSBHostController *, IOUSBHostPipe *pipe, IOReturn status, IOService *) noexcept {
    {
        platform::ScopedIoLock held(g->lock);
        if (Pipe *p = find(pipe)) abort(*p, status != kIOReturnSuccess ? status : kIOReturnAborted);
    }
    flush();
    return kIOReturnSuccess;
}

IOReturn close_pipe(AppleUSBHostController *self, IOUSBHostPipe *pipe) noexcept {
    {
        platform::ScopedIoLock held(g->lock);
        if (Pipe *p = find(pipe)) {
            abort(*p, kIOReturnAborted);
            if (Stream *s = stream_of(*p)) close_stream(*s);
            *p = {};
        }
    }
    flush();
    return kpi_AppleUSB20HostController_closePipeGated(self, pipe);
}

IOReturn clear_stall(AppleUSBHostController *, IOUSBHostPipe *pipe) noexcept {
    platform::ScopedIoLock held(g->lock);
    if (Pipe *p = find(pipe)) {
        p->halted = false;
        p->toggle = Pid::Data0;
        kick();
    }
    return kIOReturnSuccess;
}

IOReturn adjust_pipe(AppleUSBHostController *, IOUSBHostPipe *pipe, PipeDescriptors *wanted) noexcept {
    if (!wanted || !wanted->endpoint) return kIOReturnBadArgument;
    const uint8_t *endpoint = wanted->endpoint;
    const auto max_packet = static_cast<uint16_t>((endpoint[4] | endpoint[5] << 8) & 0x7ff);
    platform::ScopedIoLock held(g->lock);
    Pipe *p = find(pipe);
    if (!p || !max_packet) return kIOReturnBadArgument;
    if (const Stream *s = stream_of(*p)) {
        Spin spin;
        if (max_packet != p->target.max_packet && !g->host.resizeStream(index_of(*s), max_packet))
            return kIOReturnBusy;
    }
    p->target.max_packet = max_packet;
    return kIOReturnSuccess;
}

void suspend(IOUSBHostDevice *device, bool stop) noexcept {
    const uint16_t address = kpi_IOUSBHostDevice_getAddress(device);
    platform::ScopedIoLock held(g->lock);
    for (auto &p : g->pipes) {
        if (!p.pipe || !p.target.address || p.target.address != address) continue;
        p.suspended = stop;
        if (!stop) continue;
        if (Stream *s = stream_of(p)) stop_stream(*s);
        else stop_channel(p); /* the request stays queued */
    }
    if (!stop) kick();
}
IOReturn suspend_pipes(AppleUSBHostController *, IOUSBHostDevice *device) noexcept {
    suspend(device, true);
    flush(); /* a transfer may have ended before it could be stopped */
    return kIOReturnSuccess;
}
IOReturn resume_pipes(AppleUSBHostController *, IOUSBHostDevice *device) noexcept {
    suspend(device, false);
    return kIOReturnSuccess;
}

/* USB 3 streams do not exist here. */
IOReturn no_streams(AppleUSBHostController *, void *) noexcept { return kIOReturnUnsupported; }
IOReturn no_stream(AppleUSBHostController *, IOUSBHostDevice *, IOUSBHostPipe *, uint32_t,
                   IOUSBHostStream *&out) noexcept {
    out = nullptr;
    return kIOReturnUnsupported;
}
void *no_dma_command(AppleUSBHostController *, uint32_t, uint32_t) noexcept { return nullptr; }

/* The interrupt is taken from the device tree node, not from Apple's event source. */
bool no_filter(AppleUSBHostController *, IOFilterInterruptEventSource *) noexcept { return false; }
void no_interrupt(AppleUSBHostController *, IOInterruptEventSource *, int) noexcept {}

/* The counter is extended here, so Apple's count of its wraps is not needed. */
uint64_t microframes(AppleUSBHostController *) noexcept { return moment().microframe; }
uint64_t microframe_number(AppleUSBHostController *, uint64_t, uint64_t raw) noexcept { return raw; }
uint64_t reference_microframe(AppleUSBHostController *, uint64_t *time) noexcept {
    const Moment now = moment();
    if (time) *time = now.time;
    return now.microframe;
}

/* AppleUSBHostController computes the time from a reference taken when the
 * controller powers on, before the port reset that restarts the counter. AppleUSBXHCI
 * renews it at each wrap of its counter. Read the hardware each time instead. */
IOReturn current_microframe(AppleUSBHostController *, uint64_t &microframe, uint64_t &time) noexcept {
    microframe = time = 0u;
    if (!(g->bus.rd32(dwc2::kHprt) & dwc2::kPortEnabled)) return kCannotRaisePower; /* as Apple's */
    const Moment now = moment();
    microframe = now.microframe;
    time = now.time;
    return kIOReturnSuccess;
}

IOReturn create_ports(AppleUSBHostController *self) noexcept {
    if (g->port) return kIOReturnSuccess;
    auto *port = static_cast<AppleUSBHostPort *>(kpi_IOMallocData(kPortSize));
    if (!port) return kIOReturnNoMemory;
    mem_zero(port, kPortSize);
    kpi_AppleUSBHostPort_ctor(port, g->port_meta.as_meta());
    install_vptr(port, g->port_methods);
    kpi_OSMetaClass_instanceConstructed(g->port_meta.as_meta());

    /* AppleUSBHostPort takes the number as data and the connector as a number.
     * Connector 255 is an internal one. */
    OSDictionary *properties = kpi_OSDictionary_withCapacity(4u);
    if (properties) {
        const uint32_t number = 1u;
        if (OSData *data = kpi_OSData_withBytes(&number, sizeof number)) {
            const auto *object = reinterpret_cast<const OSObject *>(data);
            kpi_OSDictionary_setObject(properties, "usb-port-number", object);
            kpi_OSDictionary_setObject(properties, "port", object);
            kpi_OSObject_release(object);
        }
        if (OSObject *connector = kpi_OSNumber_withNumber(255u, 32u)) {
            kpi_OSDictionary_setObject(properties, "UsbConnector", connector);
            kpi_OSObject_release(connector);
        }
    }
    auto *service = reinterpret_cast<IOService *>(port);
    auto *parent = reinterpret_cast<IOService *>(self);
    const bool started = kpi_AppleUSBHostPort_init(port, properties) &&
                         kpi_IOService_attach(service, parent) && kpi_AppleUSBHostPort_start(port, parent);
    if (properties) kpi_OSObject_release(reinterpret_cast<const OSObject *>(properties));
    trace("usb: root port", started, g->bus.rd32(dwc2::kHprt));
    if (!started) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(port));
        return kIOReturnNoResources;
    }
    kpi_IORegistryEntry_setName(service, "usb-internal-port", nullptr);
    kpi_AppleUSBHostPort_registerService(port, 0u);
    g->port = port;
    kpi_AppleUSBHostPort_signalInterrupt(port, 0u);
    return kIOReturnSuccess;
}

/* ---- Classes and startup ---- */

OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
const OSMetaClass *provider_meta(IOService *) noexcept { return g->provider_meta.as_meta(); }
const OSMetaClass *controller_meta(AppleUSBHostController *) noexcept { return g->controller_meta.as_meta(); }
const OSMetaClass *port_meta(AppleUSBHostPort *) noexcept { return g->port_meta.as_meta(); }
void provider_destroy(IOService *self) noexcept { kpi_IOFreeData(self, kProviderSize); }
void controller_destroy(AppleUSBHostController *self) noexcept {
    kpi_AppleUSB20HostController_dtor(self);
    kpi_IOFreeData(self, kControllerSize);
}
void port_destroy(AppleUSBHostPort *self) noexcept {
    kpi_AppleUSBHostPort_dtor(self);
    kpi_IOFreeData(self, kPortSize);
}

bool make_classes() noexcept {
    constexpr const char *family = "com.apple.iokit.IOUSBHostFamily";
    (void)kpi_OSKextLoadKextWithIdentifier(family);
    (void)kpi_OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBHostCompositeDevice");
    const uint32_t controller = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_AppleUSB20HostController);
    const uint32_t port = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_AppleUSBHostPort);
    if (controller != kControllerSize || port != kPortBaseSize) {
        trace("usb: class sizes differ", controller, port);
        return false;
    }
    void *module = kpi_OSMetaClass_preModLoad(family);
    if (!module) return false;
    const bool named =
        g->provider_meta.init("PectinDWC2Provider", &kpi_gMetaClass_IOService, kProviderSize, no_factory) &&
        g->controller_meta.init("PectinDWC2Controller", &kpi_gMetaClass_AppleUSB20HostController,
                                kControllerSize, no_factory) &&
        g->port_meta.init("PectinDWC2Port", &kpi_gMetaClass_AppleUSBHostPort, kPortSize, no_factory);
    if (kpi_OSMetaClass_postModLoad(module) != 0 || !named) return false;

    auto *p = g->provider_methods = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    auto *c = g->controller_methods =
        clone_vtable(kpi_vtable_AppleUSB20HostController, kpi::kVtableSlotsAppleUSB20HostController);
    auto *r = g->port_methods = clone_vtable(kpi_vtable_AppleUSBHostPort, kpi::kVtableSlotsAppleUSBHostPort);
    if (!p || !c || !r) return false;

    set_vslot(p, kpi::kSlotDtorD0, provider_destroy);
    set_vslot(p, kpi::kSlotGetMetaClass, provider_meta);

    set_vslot(c, kpi::kSlotDtorD0, controller_destroy);
    set_vslot(c, kpi::kSlotGetMetaClass, controller_meta);
    set_vslot(c, kpi::kSlotUsbHcCreatePipeGated, create_pipe);
    set_vslot(c, kpi::kSlotUsbHcIoGated, io);
    set_vslot(c, kpi::kSlotUsbHcAbortPipeGated, abort_pipe);
    set_vslot(c, kpi::kSlotUsbHcClearPipeStallGated, clear_stall);
    set_vslot(c, kpi::kSlotUsbHcSuspendPipesGated, suspend_pipes);
    set_vslot(c, kpi::kSlotUsbHcResumePipesGated, resume_pipes);
    set_vslot(c, kpi::kSlotUsbHcAdjustPipeGated, adjust_pipe);
    set_vslot(c, kpi::kSlotUsb20ClosePipeGated, close_pipe);
    set_vslot(c, kpi::kSlotUsbHcEnableStreamsGated, no_streams);
    set_vslot(c, kpi::kSlotUsbHcDisableStreamsGated, no_streams);
    set_vslot(c, kpi::kSlotUsbHcCreateStreamGated, no_stream);
    set_vslot(c, kpi::kSlotUsbHcAbortStreamGated, no_streams);
    set_vslot(c, kpi::kSlotUsbHcCloseStreamGated, no_streams);
    set_vslot(c, kpi::kSlotUsbHcGetDMACommand, no_dma_command);
    set_vslot(c, kpi::kSlotUsbHcCreatePorts, create_ports);
    set_vslot(c, kpi::kSlotUsbHcFilterOccurred, no_filter);
    set_vslot(c, kpi::kSlotUsbHcInterruptOccurred, no_interrupt);
    set_vslot(c, kpi::kSlotUsbHcGetRawMicroFrameCount, microframes);
    set_vslot(c, kpi::kSlotUsbHcMakeMicroframeNumber, microframe_number);
    set_vslot(c, kpi::kSlotUsbHcGenerateRawRefMicroframe, reference_microframe);
    set_vslot(c, kpi::kSlotUsbHcCurrentMicroframe, current_microframe);
    set_vslot(c, kpi::kSlotUsbHcReferenceMicroframe, current_microframe);
    set_vslot(c, kpi::kSlotUsb20SetupSplitRouting, set_route);
    set_vslot(c, kpi::kSlotUsb20CreateSetAddressPipeGated, create_set_address_pipe);
    set_vslot(c, kpi::kSlotUsb20AddressInUse, address_in_use);

    set_vslot(r, kpi::kSlotDtorD0, port_destroy);
    set_vslot(r, kpi::kSlotGetMetaClass, port_meta);
    set_vslot(r, kpi::kSlotUsbPortPowerOff, port_ok);
    set_vslot(r, kpi::kSlotUsbPortPowerOn, port_power_on);
    set_vslot(r, kpi::kSlotUsbPortSuspend, port_ok);
    set_vslot(r, kpi::kSlotUsbPortResume, port_ok);
    set_vslot(r, kpi::kSlotUsbPortResetAndCreateDevice, port_reset_and_create_device);
    set_vslot(r, kpi::kSlotUsbPortInterruptOccurred, port_interrupt);
    set_vslot(r, kpi::kSlotUsbPortGetPortStatusGated, port_status);
    set_vslot(r, kpi::kSlotUsbPortGetPortSpeed, port_speed);
    return true;
}

/* Write-combined, so the controller and the CPU need no cache maintenance. */
bool allocate_bounce() noexcept {
    constexpr IOOptionBits contiguous = 0x10u, write_combine = 0x400u;
    auto *storage = kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(
        kpi_kernel_task, contiguous | write_combine | kIODirectionInOut, kChannels * kBounce, 0xffffc000u);
    if (!storage) return false;
    auto *memory = reinterpret_cast<IOMemoryDescriptor *>(storage);
    if (kpi_IOGeneralMemoryDescriptor_prepare(memory, kIODirectionInOut) != kIOReturnSuccess) return false;
    IOByteCount span = 0u;
    const uint64_t physical = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(memory, 0u, &span, 0u);
    if (!physical || span < kChannels * kBounce || (physical + kChannels * kBounce) >> 32) return false;
    g->bounce = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(storage));
    g->bounce_dma = static_cast<uint32_t>(physical);
    return g->bounce != nullptr;
}

bool connect_interrupt() noexcept {
    IORegistryEntry *entry = kpi_IOBSDRegistryEntryForDeviceTree("/arm-io/usb-otg");
    if (!entry) return false;
    auto *node = static_cast<IOService *>(kpi_OSMetaClassBase_metaCast(entry, "IOService"));
    if (!node) return false;
    if (kpi_IOService_registerInterrupt(node, 0, reinterpret_cast<OSObject *>(node), interrupt, nullptr) !=
        kIOReturnSuccess) return false;
    if (kpi_IOService_enableInterrupt(node, 0) != kIOReturnSuccess) return false;
    register uint64_t x0 __asm__("x0") = 0x77770008ULL; /* PECTIN_HVC_SPI_ROUTE */
    register uint64_t x1 __asm__("x1") = kIntId;
    register uint64_t x2 __asm__("x2") = 1u;
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2) : "memory");
    return x0 == 0u;
}

IOService *make_provider() noexcept {
    IOService *platform = kpi_IOService_getPlatform();
    if (!platform) return nullptr;
    auto *provider = static_cast<IOService *>(kpi_IOMallocData(kProviderSize));
    if (!provider) return nullptr;
    mem_zero(provider, kProviderSize);
    kpi_IOService_ctor(provider, g->provider_meta.as_meta());
    install_vptr(provider, g->provider_methods);
    kpi_OSMetaClass_instanceConstructed(g->provider_meta.as_meta());
    if (!kpi_IOService_init(provider, nullptr) || !kpi_IOService_attach(provider, platform)) return nullptr;
    kpi_IORegistryEntry_setName(provider, "usb-otg", nullptr);
    kpi_IORegistryEntry_setPropBool(provider, "built-in", true);
    kpi_IORegistryEntry_setPropU64(provider, "USBBusNumber", 0x56u, 32u); /* the camera has 0x55 */
    kpi_IORegistryEntry_setPropU64(provider, "AAPL,current-available", 500u, 32u);
    kpi_IORegistryEntry_setPropU64(provider, "AAPL,current-extra", 500u, 32u);
    kpi_IORegistryEntry_setPropU64(provider, "AAPL,max-port-current-in-sleep", 500u, 32u);

    /* The controller only powers on below a provider that supplies power. This one needs none from the
     * system (inputPowerRequirement 0), so macOS leaves it on in sleep. restart() deals
     * with a sleep that took the power anyway. */
    (void)power::join(provider, true);
    (void)kpi_IOService_changePowerStateTo(provider, 1u);
    kpi_IOService_registerService(provider, 0u);
    return provider;
}

bool start_controller(IOService *provider) noexcept {
    auto *controller = static_cast<AppleUSBHostController *>(kpi_IOMallocData(kControllerSize));
    if (!controller) return false;
    mem_zero(controller, kControllerSize);
    kpi_AppleUSB20HostController_ctor(controller, g->controller_meta.as_meta());
    install_vptr(controller, g->controller_methods);
    kpi_OSMetaClass_instanceConstructed(g->controller_meta.as_meta());
    if (!kpi_AppleUSBHostController_init(controller, nullptr) ||
        !kpi_AppleUSBHostController_attach(controller, provider) ||
        !kpi_AppleUSB20HostController_start(controller, provider)) return false;
    kpi_IORegistryEntry_setName(reinterpret_cast<IOService *>(controller), "PectinDWC2Controller", nullptr);
    kpi_AppleUSBHostController_registerService(controller, 0u);
    return true;
}

bool present(uint8_t address) noexcept {
    for (const auto &p : g->pipes)
        if (p.pipe && !p.gone && p.target.address == address) return true;
    return false;
}

/* Every drive can be brought back after a loss of power. If not, the sleep has to leave the power on. */
bool drives_survive() noexcept {
    platform::ScopedIoLock held(g->lock);
    for (const auto &p : g->pipes) {
        const uint8_t address = p.target.address;
        if (!p.pipe || p.gone || !address) continue;
        const auto *d = g->memory.find(address);
        if (d && (!d->storage || g->memory.sure(address))) continue;
        trace("usb: a device needs its power in sleep", address, d ? d->foreign << 1 | !d->serial : 0xffu);
        return false;
    }
    return true;
}

/* One control request, start to end, while nothing else runs. The caller holds lock and has the channel. */
struct Wire {
    unsigned channel;

    uint8_t *paper() const noexcept { return g->paper; }
    void sleep_ms(uint32_t ms) const noexcept { kpi_IOSleep(ms); }
    uint64_t now_ms() const noexcept { return now_usec() / 1000u; }

    bool stage(dwc2::Transfer &t, dwc2::Result &result, uint64_t deadline) const noexcept {
        t.dma = g->bounce_dma + channel * kBounce;
        for (;;) {
            __asm__ volatile("dsb sy" ::: "memory");
            {
                Spin held;
                if (!g->host.start(channel, t)) return false;
            }
            for (unsigned spins = 0u;; ++spins) {
                bool idle;
                {
                    Spin held;
                    idle = g->host.idle(channel);
                    if (idle) result = g->host.result(channel);
                    else if (now_usec() >= deadline) g->host.drop(channel);
                }
                if (idle) break;
                if (now_usec() >= deadline) return false;
                if (spins < 50u) udelay(10u);
                else kpi_IOSleep(1u);
            }
            __asm__ volatile("dsb sy" ::: "memory");
            if (result.status != Status::Nak) return result.status == Status::Done;
            if (now_usec() >= deadline) return false;
            kpi_IOSleep(1u);
        }
    }

    bool control(uint8_t address, const usb_restore::Device &d, const Setup &s, uint8_t *data,
                 uint32_t &actual) const noexcept {
        const Route &route = g->routes[d.address];
        const uint64_t deadline = now_usec() + 500000u;
        uint8_t *bounce = g->bounce + channel * kBounce;
        const bool in = (s.type & 0x80u) != 0u;
        if (s.length > usb_restore::kPaper) return false;
        dwc2::Transfer t;
        dwc2::Result result;
        t.target = {address, 0u, d.packet, d.speed, Type::Control, route.hub, route.port};
        t.pid = Pid::Setup;
        t.length = sizeof(Setup);
        mem_copy(bounce, &s, sizeof(Setup));
        if (!stage(t, result, deadline)) return false;
        actual = 0u;
        t.pid = Pid::Data1;
        t.in = in;
        while (actual < s.length) {
            const uint32_t left = s.length - actual;
            t.length = left;
            if (!in) mem_copy(bounce, data + actual, left);
            if (!stage(t, result, deadline) || result.actual > left) return false;
            if (in) mem_copy(data + actual, bounce, result.actual);
            actual += result.actual;
            t.pid = result.next;
            if (result.actual < left) break; /* a short packet ends the data */
        }
        t.in = !(in && s.length);
        t.pid = Pid::Data1;
        t.length = 0u;
        return stage(t, result, deadline);
    }
};

/* What a request had moved so far is lost with the power. */
void begin_again(Pipe &p) noexcept {
    p.channel = -1;
    p.toggle = Pid::Data0;
    p.due_us = 0u;
    if (Stream *s = stream_of(p)) {
        fail_stream(*s, kNotResponding, kpi_mach_absolute_time());
        Spin held;
        (void)g->host.openStream(index_of(*s), s->channel, p.target, p.in, g->bounce_dma + s->channel * kBounce);
    } else if (p.target.type == Type::Control) {
        p.done = 0u;
        p.stage = Stage::Setup;
    } else if (p.target.type == Type::Bulk || p.done) {
        while (p.count) finish(p, kNotResponding); /* the drive has forgotten the command it belongs to */
    }
}

void give_up(Pipe &p) noexcept {
    p.gone = true;
    p.channel = -1;
    if (Stream *s = stream_of(p)) fail_stream(*s, kNotResponding, kpi_mach_absolute_time());
    else while (p.count) finish(p, kNotResponding);
}

/* The board's sleep took the power from the controller, the hub and everything behind it, and no device has its
 * address any more. Give each the address and settings from before, so that macOS goes on with it, see restore.hpp.
 * What does not come back looks unplugged to macOS. */
void restart() noexcept {
    power::Doing step(power::usb);
    const uint64_t begin = now_usec();
    uint32_t status = 0u, state = 0u, back = 0u, lost = 0u;
    (void)mbox::set_usb_power(true, status, state);
    power::note(0x21u);
    bool ready;
    {
        platform::ScopedIoLock held(g->lock);
        {
            Spin spin;
            g->host.disableInterrupts();
        }
        /* No transfer runs during a reset, and the handler is off: no spin lock. */
        ready = g->host.reset();
        power::note(0x22u);
        for (auto &owner : g->owner) owner = nullptr;
        for (auto &d : g->memory)
            if (d.address && !present(d.address)) g->memory.detach(d.address);
        for (const auto &p : g->pipes)
            if (p.pipe && p.target.type == Type::Control)
                if (auto *d = p.target.address ? g->memory.find(p.target.address) : nullptr)
                    d->packet = static_cast<uint8_t>(p.target.max_packet);

        unsigned channel = 0u;
        while (channel < kChannels && g->reserved & (1u << channel)) ++channel;
        Wire wire{channel};
        usb_restore::Restorer restorer(g->memory, wire);
        for (unsigned i = 0u; ready && i < 50u && !g->host.connected(); ++i) kpi_IOSleep(10u);
        if (ready) kpi_IOSleep(100u); /* USB 2.0, 7.1.7.3: the connection settles */
        bool whole = ready && channel < kChannels && g->host.resetPort() && g->host.portSpeed() == Speed::High;
        if (ready) {
            Spin spin;
            g->host.enableInterrupts();
        }
        if (whole) {
            kpi_IOSleep(10u);
            whole = restorer.run();
        }
        power::note(0x24u);
        for (auto &p : g->pipes) {
            if (!p.pipe || p.gone) continue;
            const bool good = whole && restorer.back(p.target.address);
            if (p.target.type == Type::Control) ++(good ? back : lost);
            if (good) begin_again(p);
            else give_up(p);
        }
        if (!whole) __atomic_store_n(&g->replug, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g->port_changed, 0u, __ATOMIC_RELEASE);
    }
    power::note(0x23u);
    kick();
    klog("[pectin:usb] wake: DWC2 %s in %llu ms, %u devices restored, %u lost\n", ready ? "back" : "NOT back",
         static_cast<unsigned long long>((now_usec() - begin) / 1000u), back, lost);
}

/* The first message of a sleep and the first after it, before macOS turns off or on a device. */
IOReturn system_power(void *, void *, uint32_t type, IOService *, void *argument, unsigned long) noexcept {
    const auto event = power::event(type, argument);
    if (event == power::Event::falls_asleep) suspend::can_resume(suspend::usb, drives_survive());
    if (event != power::Event::wakes) return kIOReturnSuccess;
    if (!power::lost_power() && g->host.enabled()) klog("[pectin:usb] wake: devices kept\n");
    else restart();
    return kIOReturnSuccess;
}

/* Returns the step that failed, or 0. */
uint32_t bring_up() noexcept {
    /* As on Linux, the reply does not decide: the controller stays accessible
     * after its power is requested off. present() has the last word. */
    uint32_t status = 0u, state = 0u;
    const bool sent = mbox::set_usb_power(true, status, state);
    trace(sent ? "usb: power" : "usb: power refused", status, state);
    if (!g->bus.mmio.map(kRegisters, 0x10000u)) return 2u;
    if (!g->host.present()) return 3u;
    if (!allocate_bounce()) return 4u;
    if (!g->host.reset() || g->host.channels() < kChannels) return 5u;
    if (!make_classes()) return 6u;
    if (!connect_interrupt()) return 7u;
    {
        Spin held;
        g->host.enableInterrupts();
    }
    if (!kpi_IOCreateThread(worker, nullptr)) return 8u;
    uconsole::use_kernel_input();
    auto *provider = make_provider();
    if (!provider) return 9u;
    if (!start_controller(provider)) return 10u;
    return kpi_registerPrioritySleepWakeInterest(system_power, nullptr, nullptr) ? 0u : 11u;
}

/* The keyboard behind this controller cannot end a sleep of the board, and RP1's USB controllers would
 * let one begin. Without the power key, keep the system running with the display off. */
void stay_awake() noexcept {
    constexpr uint64_t kCpuAssertion = 1u; /* kIOPMDriverAssertionCPUBit, IOPM.h */
    constexpr uint32_t kLevelOn = 255u;    /* kIOPMDriverAssertionLevelOn */
    auto *root = kpi_IOService_getPMRootDomain();
    const uint64_t id = root ? kpi_IOPMrootDomain_createPMAssertion(root, kCpuAssertion, kLevelOn, nullptr,
                                                                    "org.pectin.uconsole") : 0u;
    trace("sleep: held off", id != 0u, 0u);
}

void start(void *) noexcept {
    if (!pwrbtn::ends_sleep()) stay_awake();
    const uint32_t failed = bring_up();
    trace("usb: started", failed, g->bounce_dma);
}

} // namespace

void init() noexcept {
    if (g || !uconsole::present()) return;
    auto *state = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    if (!state) return;
    mem_zero(state, sizeof(State));
    new (state) State;
    state->lock = kpi_IOLockAlloc();
    state->spin = kpi_IOSimpleLockAlloc();
    if (!state->lock || !state->spin) return;
    g = state;
    (void)kpi_IOCreateThread(start, nullptr);
}

} // namespace pectin::dwc2_host
