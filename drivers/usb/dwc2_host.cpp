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
 * Isochronous endpoints (USB audio) are refused: the engine has no support. */

#include "dwc2_host.hpp"

#include "dwc2.hpp"
#include "io_sync.hpp"
#include "uart_log.hpp"
#include "uconsole.hpp"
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

struct IOPMPowerState {
    uint64_t version, capabilityFlags, outputPowerCharacter, inputPowerRequirement;
    uint64_t rest[8];
};
static_assert(sizeof(IOPMPowerState) == 0x60u);

extern "C" {
extern const uint64_t kpi_vtable_AppleUSB20HostController[];
extern const uint64_t kpi_vtable_AppleUSBHostPort[];
extern const OSMetaClass kpi_gMetaClass_AppleUSB20HostController;
extern const OSMetaClass kpi_gMetaClass_AppleUSBHostPort;
uint32_t kpi_OSMetaClass_getClassSize(const OSMetaClass *);
uint64_t kpi_mach_absolute_time();

IOBufferMemoryDescriptor *kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(
    task_t, IOOptionBits, uint64_t capacity, uint64_t mask);

void kpi_IOService_PMinit(IOService *);
void kpi_IOService_joinPMtree(IOService *parent, IOService *child);
IOService *kpi_IOService_getPMRootDomain();
IOReturn kpi_IOService_registerPowerDriver(IOService *, IOService *, IOPMPowerState *, unsigned long);
void kpi_IOService_makeUsable(IOService *);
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

constexpr IOReturn kNotResponding = static_cast<IOReturn>(0xe00002edU);
constexpr IOReturn kOverrun = static_cast<IOReturn>(0xe00002e8U);
constexpr IOReturn kPipeStalled = static_cast<IOReturn>(0xe000404fU);
constexpr IOReturn kCannotRaisePower = static_cast<IOReturn>(0xe00002e3U);

constexpr uint32_t kPipes = 48u, kQueue = 16u, kChannels = 8u;
constexpr uint32_t kBounce = 16384u;
constexpr uint64_t kPollFloorUs = 4000u;
constexpr uint64_t kIdleUs = 1000000u;

struct Setup {
    uint8_t type, request;
    uint16_t value, index, length;
};
static_assert(sizeof(Setup) == 8u);

struct Bus {
    MmioRegion mmio;
    uint32_t rd32(uint32_t offset) const noexcept { return mmio.rd32(offset); }
    void wr32(uint32_t offset, uint32_t value) const noexcept { mmio.wr32(offset, value); }
    void sleep_us(uint32_t us) const noexcept {
        if (us >= 1000u) kpi_IOSleep((us + 999u) / 1000u);
        else udelay(us);
    }
};

enum class Stage : uint8_t { Setup, Data, Status };

struct Pipe {
    IOUSBHostPipe *pipe;
    dwc2::Target target;
    Pid toggle;
    Stage stage;
    bool in, halted, suspended;
    int8_t channel;           /* the host channel in use, or -1 */
    uint8_t head, count;
    uint32_t period_us;
    uint32_t done, chunk;     /* bytes moved for the first request; the running transfer */
    uint64_t due_us;
    AppleUSBHostRequest *queue[kQueue];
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
    Pipe *owner[kChannels];
    Finished finished[kPipes * kQueue];
    uint32_t finished_head, finished_count;
    uint32_t signalled;       /* also the address the worker sleeps on */
    uint32_t port_changed;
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
    uconsole::debug_event(label, a, b);
    uconsole::debug_flush();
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
    kpi_IOSimpleLockUnlock(g->spin);
    if (port) __atomic_store_n(&g->port_changed, 1u, __ATOMIC_SEQ_CST);
    if (finished || port) kick();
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

void finish(Pipe &p, IOReturn status) noexcept {
    auto *r = p.queue[p.head];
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
                  static_cast<uint32_t>(result.status));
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

void abort(Pipe &p, IOReturn status) noexcept {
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
        if (p.due_us > now) {
            if (p.due_us < next) next = p.due_us;
            continue;
        }
        while (channel < kChannels && g->owner[channel]) ++channel;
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
    if (type == Type::Isochronous) return kIOReturnUnsupported;
    if (!max_packet) return kIOReturnBadArgument;
    auto *pipe = kpi_IOUSBHostPipe_withDescriptorsAndOwners(endpoint, configuration, self, device,
                                                           interface, speed, address);
    if (!pipe) return kIOReturnNoMemory;

    platform::ScopedIoLock held(g->lock);
    for (auto &p : g->pipes) {
        if (p.pipe) continue;
        p = {};
        const Route &route = g->routes[address];
        p.target.address = static_cast<uint8_t>(address);
        p.target.endpoint = endpoint[2] & 15u;
        p.target.max_packet = max_packet;
        p.target.speed = engine_speed(speed);
        p.target.type = type;
        p.target.hub = route.hub;
        p.target.hub_port = route.port;
        p.toggle = Pid::Data0;
        p.in = (endpoint[2] & 0x80u) != 0u;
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
        return kIOReturnSuccess;
    }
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
        else if (p->target.type == Type::Control && !setup_of(request)) refused = kIOReturnBadArgument;
        else if (p->count == kQueue) refused = kIOReturnBusy;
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
    p->target.max_packet = max_packet;
    return kIOReturnSuccess;
}

void suspend(IOUSBHostDevice *device, bool stop) noexcept {
    const uint16_t address = kpi_IOUSBHostDevice_getAddress(device);
    platform::ScopedIoLock held(g->lock);
    for (auto &p : g->pipes) {
        if (!p.pipe || !p.target.address || p.target.address != address) continue;
        p.suspended = stop;
        if (stop) stop_channel(p); /* the request stays queued */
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

uint64_t microframes(AppleUSBHostController *) noexcept { return now_usec() / 125u; }
uint64_t microframe_number(AppleUSBHostController *, uint64_t, uint64_t raw) noexcept { return raw; }
uint64_t reference_microframe(AppleUSBHostController *self, uint64_t *time) noexcept {
    if (time) *time = kpi_mach_absolute_time();
    return microframes(self);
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

    /* The controller only powers on below a provider that supplies power. */
    static constexpr IOPMPowerState states[2] = {
        {1u, 0u, 0u, 0u, {}},
        {1u, 0x8002u, 2u, 2u, {}},
    };
    kpi_IOService_PMinit(provider);
    IOService *root = kpi_IOService_getPMRootDomain();
    kpi_IOService_joinPMtree(root ? root : platform, provider);
    (void)kpi_IOService_registerPowerDriver(provider, provider, const_cast<IOPMPowerState *>(states), 2u);
    kpi_IOService_makeUsable(provider);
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
    auto *provider = make_provider();
    if (!provider) return 9u;
    return start_controller(provider) ? 0u : 10u;
}

void start(void *) noexcept {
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
