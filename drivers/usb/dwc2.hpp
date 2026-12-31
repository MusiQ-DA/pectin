#pragma once
/* Synopsys DesignWare USB 2.0 OTG (DWC2) host engine for BCM2712's internal
 * controller at 0x1000480000, which carries the uConsole keyboard and trackball.
 *
 * Buffer DMA, one stage (SETUP, DATA or STATUS) or one interrupt poll per host
 * channel. Low and full speed devices behind the high-speed hub use split
 * transactions. The engine only touches registers: the caller owns buffers,
 * locking and scheduling, and calls service() from the interrupt handler, because
 * a periodic complete-split must follow its start-split within the same frame.
 *
 * Register layout checked against raspberrypi/linux drivers/usb/dwc2/{hw.h,
 * params.c,core.c}. Split rules follow USB 2.0, section 11.18.
 *
 * Isochronous endpoints of full-speed devices use streams instead: each owns one
 * host channel and a ring of frame slots. The caller arms a slot for a frame, and
 * the interrupt handler sends it in that frame and leaves the result in the slot.
 *
 * Pure freestanding header: no kernel dependencies, host-testable. */

#include <stdint.h>

namespace pectin::dwc2 {

inline constexpr uint32_t kGahbcfg = 0x008u;
inline constexpr uint32_t kGusbcfg = 0x00cu;
inline constexpr uint32_t kGrstctl = 0x010u;
inline constexpr uint32_t kGintsts = 0x014u;
inline constexpr uint32_t kGintmsk = 0x018u;
inline constexpr uint32_t kGrxfsiz = 0x024u;
inline constexpr uint32_t kGnptxfsiz = 0x028u;
inline constexpr uint32_t kGsnpsid = 0x040u;
inline constexpr uint32_t kGhwcfg2 = 0x048u;
inline constexpr uint32_t kGhwcfg3 = 0x04cu;
inline constexpr uint32_t kHptxfsiz = 0x100u;
inline constexpr uint32_t kHcfg = 0x400u;
inline constexpr uint32_t kHfir = 0x404u;
inline constexpr uint32_t kHfnum = 0x408u;
inline constexpr uint32_t kHaint = 0x414u;
inline constexpr uint32_t kHaintmsk = 0x418u;
inline constexpr uint32_t kHprt = 0x440u;
inline constexpr uint32_t kPcgctl = 0xe00u;
constexpr uint32_t hcchar(unsigned ch) noexcept { return 0x500u + 0x20u * ch; }
constexpr uint32_t hcsplt(unsigned ch) noexcept { return 0x504u + 0x20u * ch; }
constexpr uint32_t hcint(unsigned ch) noexcept { return 0x508u + 0x20u * ch; }
constexpr uint32_t hcintmsk(unsigned ch) noexcept { return 0x50cu + 0x20u * ch; }
constexpr uint32_t hctsiz(unsigned ch) noexcept { return 0x510u + 0x20u * ch; }
constexpr uint32_t hcdma(unsigned ch) noexcept { return 0x514u + 0x20u * ch; }

/* GAHBCFG: BCM283x and later use the burst field for AXI settings; bit 4 waits
 * for outstanding AXI writes (Linux dwc2_set_bcm_params). */
inline constexpr uint32_t kAhbGlobalInt = 1u << 0;
inline constexpr uint32_t kAhbWaitAxiWrites = 1u << 4;
inline constexpr uint32_t kAhbDma = 1u << 5;
inline constexpr uint32_t kUsbcfgPhyIf16 = 1u << 3;
inline constexpr uint32_t kUsbcfgUlpi = 1u << 4;
inline constexpr uint32_t kUsbcfgFsPhy = 1u << 6;
inline constexpr uint32_t kUsbcfgForceHost = 1u << 29;
inline constexpr uint32_t kUsbcfgForceDevice = 1u << 30;
inline constexpr uint32_t kRstCore = 1u << 0;
inline constexpr uint32_t kRstRxFlush = 1u << 4;
inline constexpr uint32_t kRstTxFlushAll = (1u << 5) | (0x10u << 6);
inline constexpr uint32_t kRstCoreDone = 1u << 29;
inline constexpr uint32_t kRstAhbIdle = 1u << 31;
inline constexpr uint32_t kIntHostMode = 1u << 0;
inline constexpr uint32_t kIntSof = 1u << 3;
inline constexpr uint32_t kIntPort = 1u << 24;
inline constexpr uint32_t kIntChannels = 1u << 25;
inline constexpr uint32_t kIntDisconnect = 1u << 29;

inline constexpr uint32_t kPortConnected = 1u << 0;
inline constexpr uint32_t kPortConnectChange = 1u << 1;
inline constexpr uint32_t kPortEnabled = 1u << 2; /* write 1 disables the port */
inline constexpr uint32_t kPortEnableChange = 1u << 3;
inline constexpr uint32_t kPortOvercurrentChange = 1u << 5;
inline constexpr uint32_t kPortReset = 1u << 8;
inline constexpr uint32_t kPortPower = 1u << 12;
inline constexpr uint32_t kPortWriteOneClear =
    kPortConnectChange | kPortEnabled | kPortEnableChange | kPortOvercurrentChange;

inline constexpr uint32_t kChTransferDone = 1u << 0;
inline constexpr uint32_t kChHalted = 1u << 1;
inline constexpr uint32_t kChAhbError = 1u << 2;
inline constexpr uint32_t kChStall = 1u << 3;
inline constexpr uint32_t kChNak = 1u << 4;
inline constexpr uint32_t kChAck = 1u << 5;
inline constexpr uint32_t kChNyet = 1u << 6;
inline constexpr uint32_t kChXactError = 1u << 7;
inline constexpr uint32_t kChBabble = 1u << 8;
inline constexpr uint32_t kChFrameOverrun = 1u << 9;
inline constexpr uint32_t kChToggleError = 1u << 10;
inline constexpr uint32_t kCharDisable = 1u << 30;
inline constexpr uint32_t kCharEnable = 1u << 31;
inline constexpr uint32_t kCharOddFrame = 1u << 29;
inline constexpr uint32_t kSplitComplete = 1u << 16;
inline constexpr uint32_t kSplitEnable = 1u << 31;

inline constexpr unsigned kMaxChannels = 16u;

/* Isochronous splits. A start-split carries what the full-speed bus moves in one
 * microframe. Parts of an IN packet land apart, because HCDMA is DWORD aligned. */
inline constexpr unsigned kStreams = 3u;
inline constexpr uint32_t kSplitBytes = 188u;
inline constexpr uint32_t kPartStride = 192u;
inline constexpr uint32_t kParts = 6u;           /* 1,023 bytes */
inline constexpr uint32_t kFrameSlots = 8u;
inline constexpr uint32_t kFrameStride = 2048u;  /* a stream owns kFrameSlots of these */
static_assert(kParts * kPartStride <= kFrameStride);

enum class Speed : uint8_t { Full = 0, Low = 1, High = 2 };

enum class Type : uint8_t { Control = 0, Isochronous = 1, Bulk = 2, Interrupt = 3 };
enum class Pid : uint8_t { Data0 = 0, Data1 = 2, Setup = 3 };
enum class Status : uint8_t { Busy, Done, Nak, Stall, Error, Babble, BusError, Aborted, Missed };

struct Target {
    uint8_t address = 0u;
    uint8_t endpoint = 0u;
    uint16_t max_packet = 8u;
    Speed speed = Speed::High;
    Type type = Type::Control;
    uint8_t hub = 0u;      /* high-speed hub whose TT serves a slower device */
    uint8_t hub_port = 0u;
};

struct Transfer {
    Target target;
    bool in = false;
    Pid pid = Pid::Data0;
    uint32_t dma = 0u;     /* DWORD aligned; IN buffers hold whole packets */
    uint32_t length = 0u;
};

struct Result {
    uint32_t why = 0u;             /* HCINT of the last halt */
    bool completing = false;       /* it was a complete-split */
    Status status = Status::Aborted;
    uint32_t actual = 0u;
    Pid next = Pid::Data0;
};

/* What became of one frame of a stream. */
struct FrameResult {
    Status status = Status::Aborted;
    uint8_t parts = 0u;            /* IN: pieces, kPartStride apart */
    uint16_t part[kParts] = {};
    uint16_t actual = 0u;
    uint16_t microframe = 0u;      /* 14 bits, when the frame was over */
    uint32_t why = 0u;             /* HCINT, for diagnostics */
};

enum class SlotState : uint8_t { Free, Armed, Running, Done };

/* HFNUM counts 14 bits of microframes, about two seconds. Time tells which wrap
 * it is in, so nothing needs to run in between. The result never goes back,
 * although a port reset restarts the hardware counter. */
class FrameClock {
public:
    static constexpr uint64_t kWrap = 0x4000u;
    uint64_t extend(uint32_t counter, uint64_t now_us) noexcept {
        const uint64_t expected = last_ + (now_us - last_us_) / 125u;
        uint64_t value = (expected & ~(kWrap - 1u)) | (counter & (kWrap - 1u));
        if (value > expected + kWrap / 2u && value >= kWrap) value -= kWrap;
        else if (value + kWrap / 2u < expected) value += kWrap;
        if (value < last_) value += kWrap;
        last_ = value;
        last_us_ = now_us;
        return value;
    }
private:
    uint64_t last_ = 0u, last_us_ = 0u;
};

constexpr uint32_t splitCount(uint32_t bytes) noexcept {
    return bytes ? (bytes + kSplitBytes - 1u) / kSplitBytes : 1u;
}

/* HCSPLT XactPos: which part of an isochronous OUT packet this is. */
constexpr uint32_t splitPosition(uint32_t part, uint32_t parts) noexcept {
    const uint32_t position = parts == 1u ? 3u : part == 0u ? 2u : part + 1u == parts ? 1u : 0u;
    return position << 14;
}

constexpr uint32_t characteristics(const Target &t, bool in) noexcept {
    return (t.max_packet & 0x7ffu) | ((t.endpoint & 15u) << 11) | (in ? 1u << 15 : 0u) |
           (t.speed == Speed::Low ? 1u << 17 : 0u) | (static_cast<uint32_t>(t.type) << 18) |
           (1u << 20) | ((t.address & 0x7fu) << 22);
}

constexpr uint32_t splitControl(const Target &t) noexcept {
    return kSplitEnable | (3u << 14) | ((t.hub & 0x7fu) << 7) | (t.hub_port & 0x7fu);
}

constexpr Pid flip(Pid pid) noexcept { return pid == Pid::Data1 ? Pid::Data0 : Pid::Data1; }

/* Bus: rd32(offset), wr32(offset, value), sleep_us(us). */
template <class Bus>
class Host {
public:
    explicit constexpr Host(Bus &bus) noexcept : bus_(&bus) {}

    bool present() const noexcept {
        const uint32_t id = bus_->rd32(kGsnpsid);
        return (id >> 16) == 0x4f54u && ((bus_->rd32(kGhwcfg2) >> 3) & 3u) == 2u; /* "OT", internal DMA */
    }

    /* Reset the core into host mode and power the root port. Interrupts stay off. */
    bool reset() noexcept {
        if (!present()) return false;
        bus_->wr32(kGahbcfg, 0u);
        bus_->wr32(kGintmsk, 0u);
        bus_->wr32(kPcgctl, 0u);
        if (!coreReset()) return false;
        uint32_t cfg = bus_->rd32(kGusbcfg);
        cfg &= ~(kUsbcfgPhyIf16 | kUsbcfgUlpi | kUsbcfgFsPhy | kUsbcfgForceDevice);
        bus_->wr32(kGusbcfg, cfg | kUsbcfgForceHost);
        if (!coreReset()) return false; /* the PHY selection takes effect on reset */
        if (!waitFor(kGintsts, kIntHostMode, kIntHostMode, 200000u)) return false;

        const uint32_t hw2 = bus_->rd32(kGhwcfg2);
        channels_ = ((hw2 >> 14) & 15u) + 1u;
        bus_->wr32(kHcfg, bus_->rd32(kHcfg) & ~7u); /* 30/60 MHz UTMI clock, high speed allowed */
        /* FIFO words, as Linux sizes them for this controller. */
        bus_->wr32(kGrxfsiz, kRxWords);
        bus_->wr32(kGnptxfsiz, (kNonPeriodicWords << 16) | kRxWords);
        bus_->wr32(kHptxfsiz, (kPeriodicWords << 16) | (kRxWords + kNonPeriodicWords));
        bus_->wr32(kGrstctl, kRstTxFlushAll);
        if (!waitFor(kGrstctl, 1u << 5, 0u, 10000u)) return false;
        bus_->wr32(kGrstctl, kRstRxFlush);
        if (!waitFor(kGrstctl, kRstRxFlush, 0u, 10000u)) return false;
        for (unsigned i = 0u; i < channels_; ++i) {
            bus_->wr32(hcintmsk(i), 0u);
            bus_->wr32(hcint(i), 0xffffffffu);
            ch_[i] = {};
        }
        for (auto &s : streams_) s = {};
        bus_->wr32(kGahbcfg, kAhbDma | kAhbWaitAxiWrites);
        bus_->wr32(kGintsts, 0xffffffffu);
        writePort(kPortPower, 0u);
        return true;
    }

    void enableInterrupts() noexcept {
        bus_->wr32(kHaintmsk, (1u << channels_) - 1u);
        bus_->wr32(kGintmsk, kIntPort | kIntChannels | kIntDisconnect);
        bus_->wr32(kGahbcfg, bus_->rd32(kGahbcfg) | kAhbGlobalInt);
    }
    void disableInterrupts() noexcept {
        bus_->wr32(kGahbcfg, bus_->rd32(kGahbcfg) & ~kAhbGlobalInt);
        bus_->wr32(kGintmsk, 0u);
    }

    unsigned channels() const noexcept { return channels_; }
    uint32_t port() const noexcept { return bus_->rd32(kHprt); }
    bool connected() const noexcept { return port() & kPortConnected; }
    bool enabled() const noexcept { return port() & kPortEnabled; }
    Speed portSpeed() const noexcept {
        const uint32_t s = (port() >> 17) & 3u;
        return s == 0u ? Speed::High : s == 1u ? Speed::Full : Speed::Low;
    }

    /* Drive reset, then wait for the port to enable itself. Sleeps. */
    bool resetPort() noexcept {
        writePort(kPortReset, 0u);
        bus_->sleep_us(60000u);
        writePort(0u, kPortReset);
        for (unsigned i = 0u; i < 100u; ++i) {
            bus_->sleep_us(1000u);
            if (!enabled()) continue;
            /* Microframe length in 60 MHz PHY clocks; writable once enabled. */
            if (portSpeed() == Speed::High) bus_->wr32(kHfir, 7500u - 1u);
            writePort(kPortConnectChange | kPortEnableChange, 0u); /* our own doing */
            return true;
        }
        return false;
    }

    bool idle(unsigned ch) const noexcept { return ch < channels_ && ch_[ch].phase == Phase::Idle; }
    const Result &result(unsigned ch) const noexcept { return ch_[ch].result; }
    uint32_t frame() const noexcept { return bus_->rd32(kHfnum) & 0x3fffu; }

    bool start(unsigned ch, const Transfer &t) noexcept {
        if (!idle(ch) || (t.dma & 3u) || !t.target.max_packet ||
            t.target.type == Type::Isochronous) return false;
        const uint32_t packets = packetCount(t.length, t.target.max_packet);
        if (packets > 1023u || packets * t.target.max_packet > 0x7ffffu) return false;
        auto &c = ch_[ch];
        c = {};
        c.transfer = t;
        c.pid = t.pid;
        c.result.status = Status::Busy;
        c.split = t.target.speed != Speed::High && t.target.hub != 0u;
        if (c.split && t.target.type == Type::Interrupt) {
            wait(ch, Phase::WaitStart);
        } else {
            launch(ch, false);
        }
        return true;
    }

    /* Ask the core to stop a channel. service() reports it once it has halted. */
    void abort(unsigned ch) noexcept {
        if (ch >= channels_) return;
        auto &c = ch_[ch];
        if (c.phase == Phase::Idle) return;
        if (c.phase != Phase::Running) {
            /* Nothing is on the bus: no halt will come. */
            finish(ch, Status::Aborted);
            finished_ |= 1u << ch;
            return;
        }
        c.aborting = true;
        disable(ch);
    }

    /* Give up on a channel that does not halt, as after a disconnect. */
    void drop(unsigned ch) noexcept {
        if (ch < channels_ && ch_[ch].phase != Phase::Idle) finish(ch, Status::Aborted);
    }

    /* ---- Isochronous streams ---- */

    /* Take an idle channel for a full-speed endpoint behind a high-speed hub.
     * `dma` is the start of kFrameSlots buffers of kFrameStride bytes. */
    bool openStream(unsigned index, unsigned ch, const Target &t, bool in, uint32_t dma) noexcept {
        if (index >= kStreams || streams_[index].open || !idle(ch) || (dma & 3u) ||
            t.type != Type::Isochronous || t.speed != Speed::Full || !t.hub ||
            !validPacket(t.max_packet)) return false;
        auto &s = streams_[index];
        s = {};
        s.open = true;
        s.channel = static_cast<uint8_t>(ch);
        s.target = t;
        s.in = in;
        s.dma = dma;
        ch_[ch] = {};
        ch_[ch].phase = Phase::Stream;
        return true;
    }

    /* The stream must be quiet. */
    void closeStream(unsigned index) noexcept {
        auto &s = streams_[index];
        if (!s.open) return;
        dropStream(index);
        ch_[s.channel].phase = Phase::Idle;
        s = {};
    }

    bool resizeStream(unsigned index, uint16_t max_packet) noexcept {
        if (!validPacket(max_packet) || !quiet(index) || streams_[index].used) return false;
        streams_[index].target.max_packet = max_packet;
        return true;
    }

    /* Queue a packet for one frame (milliseconds, any wrap). OUT data is at
     * frameOffset(frame) already, but may still be replaced until it is sent. */
    bool arm(unsigned index, uint32_t frame, uint32_t length) noexcept {
        auto &s = streams_[index];
        auto &slot = s.slots[frame % kFrameSlots];
        if (!s.open || s.stopping || slot.state != SlotState::Free ||
            length > s.target.max_packet) return false;
        slot = {};
        slot.frame = frame;
        slot.length = static_cast<uint16_t>(length);
        slot.state = SlotState::Armed;
        ++s.used;
        watchFrames();
        return true;
    }
    static constexpr uint32_t frameOffset(uint32_t frame) noexcept {
        return frame % kFrameSlots * kFrameStride;
    }
    SlotState slotState(unsigned index, uint32_t frame) const noexcept {
        const auto &slot = streams_[index].slots[frame % kFrameSlots];
        return slot.frame == frame ? slot.state : SlotState::Free;
    }

    /* Collect a finished frame and free its slot. */
    bool take(unsigned index, uint32_t frame, FrameResult &out) noexcept {
        auto &s = streams_[index];
        auto &slot = s.slots[frame % kFrameSlots];
        if (slot.state != SlotState::Done || slot.frame != frame) return false;
        out = slot.result;
        release(s, slot);
        return true;
    }

    /* The frame has passed. If nothing was sent for it, count it as missed. */
    void expire(unsigned index, uint32_t frame) noexcept {
        auto &slot = streams_[index].slots[frame % kFrameSlots];
        if (slot.state != SlotState::Armed || slot.frame != frame) return;
        miss(slot, static_cast<uint16_t>(this->frame()));
    }

    /* Forget all frames. The stream is quiet once a running transaction halts. */
    void stopStream(unsigned index) noexcept {
        auto &s = streams_[index];
        if (!s.open) return;
        for (auto &slot : s.slots)
            if (slot.state != SlotState::Free) release(s, slot);
        s.slot = nullptr;
        if (s.phase != StreamPhase::Running) {
            s.phase = StreamPhase::Idle;
            return;
        }
        s.stopping = true;
        disable(s.channel);
    }
    bool quiet(unsigned index) const noexcept { return streams_[index].phase == StreamPhase::Idle; }

    /* Give up on a channel that does not halt. */
    void dropStream(unsigned index) noexcept {
        auto &s = streams_[index];
        bus_->wr32(hcintmsk(s.channel), 0u);
        for (auto &slot : s.slots)
            if (slot.state != SlotState::Free) release(s, slot);
        s.slot = nullptr;
        s.stopping = false;
        s.phase = StreamPhase::Idle;
    }

    /* Once a frame, late enough for its transactions to be over. */
    bool takeTick() noexcept {
        const bool tick = tick_;
        tick_ = false;
        return tick;
    }

    /* The interrupt handler. Returns the channels that finished. */
    uint32_t service() noexcept {
        uint32_t finished = finished_;
        finished_ = 0u;
        const uint32_t pending = bus_->rd32(kGintsts) & bus_->rd32(kGintmsk);
        if (pending & (kIntPort | kIntDisconnect)) {
            const uint32_t changes = port() & (kPortConnectChange | kPortEnableChange | kPortOvercurrentChange);
            writePort(changes, 0u);
            bus_->wr32(kGintsts, kIntDisconnect);
            port_changed_ = true;
        }
        if (pending & kIntChannels) {
            const uint32_t halted = bus_->rd32(kHaint);
            for (unsigned i = 0u; i < channels_; ++i) {
                if (!(halted & (1u << i))) continue;
                if (ch_[i].phase == Phase::Stream) haltStream(i);
                else if (halt(i)) finished |= 1u << i;
            }
        }
        if (pending & kIntSof) {
            bus_->wr32(kGintsts, kIntSof);
            microframe();
        }
        return finished;
    }

    bool takePortChange() noexcept {
        const bool changed = port_changed_;
        port_changed_ = false;
        return changed;
    }

private:
    static constexpr uint32_t kRxWords = 774u, kNonPeriodicWords = 256u, kPeriodicWords = 512u;
    static constexpr unsigned kErrorLimit = 3u;

    enum class Phase : uint8_t { Idle, Running, WaitStart, WaitRetry, WaitComplete, Stream };

    struct Channel {
        Transfer transfer{};
        Result result{};
        Pid pid = Pid::Data0;
        Phase phase = Phase::Idle;
        bool split = false;
        bool completing = false; /* the running transaction is a complete-split */
        bool aborting = false;
        uint8_t errors = 0u;
        uint16_t not_yet = 0u;
        uint8_t complete_at = 0u; /* microframe of the next periodic complete-split */
        uint32_t packets = 0u;   /* programmed for the running transaction */
        uint32_t bytes = 0u;
    };

    enum class StreamPhase : uint8_t { Idle, Running, WaitComplete };

    struct FrameSlot {
        uint32_t frame = 0u;
        uint16_t length = 0u;
        SlotState state = SlotState::Free;
        FrameResult result{};
    };

    struct Stream {
        bool open = false, in = false;
        bool completing = false;  /* the running transaction is a complete-split */
        bool stopping = false;
        uint8_t channel = 0u;
        uint8_t used = 0u;        /* slots that are not free */
        uint8_t completes = 0u;   /* complete-splits so far */
        StreamPhase phase = StreamPhase::Idle;
        uint16_t at = 0u;         /* microframe of the running or next transaction */
        Target target{};
        uint32_t dma = 0u;
        FrameSlot *slot = nullptr; /* the frame on the bus */
        FrameSlot slots[kFrameSlots]{};
    };

    static constexpr uint32_t kFrameMask = 0x3fffu;
    /* The transactions of a frame are over by this microframe. */
    static constexpr uint32_t kTickMicroframe = 6u;

    static constexpr bool validPacket(uint32_t bytes) noexcept { return bytes && bytes <= 1023u; }

    static constexpr uint32_t packetCount(uint32_t length, uint32_t mps) noexcept {
        return length ? (length + mps - 1u) / mps : 1u;
    }

    bool waitFor(uint32_t reg, uint32_t mask, uint32_t want, uint32_t us) noexcept {
        for (uint32_t spent = 0u;; spent += 10u) {
            if ((bus_->rd32(reg) & mask) == want) return true;
            if (spent >= us) return false;
            bus_->sleep_us(10u);
        }
    }

    bool coreReset() noexcept {
        if (!waitFor(kGrstctl, kRstAhbIdle, kRstAhbIdle, 10000u)) return false;
        bus_->wr32(kGrstctl, kRstCore);
        if ((bus_->rd32(kGsnpsid) & 0xffffu) < 0x420au) {
            if (!waitFor(kGrstctl, kRstCore, 0u, 10000u)) return false;
        } else {
            if (!waitFor(kGrstctl, kRstCoreDone, kRstCoreDone, 10000u)) return false;
            bus_->wr32(kGrstctl, (bus_->rd32(kGrstctl) & ~kRstCore) | kRstCoreDone);
        }
        bus_->sleep_us(1000u);
        return waitFor(kGrstctl, kRstAhbIdle, kRstAhbIdle, 10000u);
    }

    void writePort(uint32_t set, uint32_t clear) noexcept {
        bus_->wr32(kHprt, (bus_->rd32(kHprt) & ~(kPortWriteOneClear | clear)) | set);
    }

    void disable(unsigned ch) noexcept {
        bus_->wr32(hcchar(ch), bus_->rd32(hcchar(ch)) | kCharDisable | kCharEnable);
    }

    void wait(unsigned ch, Phase phase) noexcept {
        ch_[ch].phase = phase;
        watchFrames();
    }

    void watchFrames() noexcept {
        const uint32_t mask = bus_->rd32(kGintmsk);
        if (!(mask & kIntSof)) {
            bus_->wr32(kGintsts, kIntSof);
            bus_->wr32(kGintmsk, mask | kIntSof);
        }
    }

    void launch(unsigned ch, bool complete) noexcept {
        auto &c = ch_[ch];
        const auto &t = c.transfer;
        const uint32_t mps = t.target.max_packet;
        const uint32_t left = t.length - c.result.actual;
        c.packets = c.split ? 1u : packetCount(left, mps);
        /* IN always asks for whole packets; a short one ends the transfer. */
        c.bytes = t.in ? c.packets * mps : (c.split && left > mps ? mps : left);
        if (t.in && !t.length) c.bytes = 0u;
        c.completing = complete;
        c.phase = Phase::Running;

        uint32_t split = 0u;
        if (c.split) split = splitControl(t.target) | (complete ? kSplitComplete : 0u);
        /* The data of an OUT goes with the start-split. */
        const uint32_t size = complete && !t.in ? 0u : c.bytes;
        bus_->wr32(hcint(ch), 0xffffffffu);
        bus_->wr32(hcintmsk(ch), kChHalted);
        bus_->wr32(hcsplt(ch), split);
        bus_->wr32(hctsiz(ch), size | (c.packets << 19) | (static_cast<uint32_t>(c.pid) << 29));
        bus_->wr32(hcdma(ch), t.dma + c.result.actual);
        uint32_t character = characteristics(t.target, t.in) | kCharEnable;
        /* Periodic transactions go out in the next microframe. */
        if (t.target.type == Type::Interrupt) {
            const uint32_t now = frame();
            if (!(now & 1u)) character |= kCharOddFrame;
            /* The hub talks to the device in the microframe after the start-split, and holds the answer
             * for the next one only. */
            if (c.split && !complete) c.complete_at = static_cast<uint8_t>((now + 3u) & 7u);
        }
        bus_->wr32(hcchar(ch), character);
    }

    bool finish(unsigned ch, Status status) noexcept {
        auto &c = ch_[ch];
        bus_->wr32(hcintmsk(ch), 0u);
        c.phase = Phase::Idle;
        c.result.status = status;
        c.result.next = c.pid;
        c.result.completing = c.completing;
        return true;
    }

    bool failed(unsigned ch) noexcept {
        auto &c = ch_[ch];
        if (++c.errors >= kErrorLimit) return finish(ch, Status::Error);
        if (c.split) {
            c.not_yet = 0u;
            wait(ch, c.transfer.target.type == Type::Interrupt ? Phase::WaitStart : Phase::WaitRetry);
        } else {
            launch(ch, false);
        }
        return false;
    }

    /* A channel has halted. Returns true when its transfer is over. */
    bool halt(unsigned ch) noexcept {
        auto &c = ch_[ch];
        const uint32_t why = bus_->rd32(hcint(ch));
        bus_->wr32(hcint(ch), why);
        if (c.phase != Phase::Running || !(why & kChHalted)) return false;
        const uint32_t size = bus_->rd32(hctsiz(ch));
        c.result.why = why;
        if (why & kChAhbError) return finish(ch, Status::BusError);
        if (c.aborting && !(why & kChTransferDone)) return finish(ch, Status::Aborted);
        if (why & kChStall) return finish(ch, Status::Stall);
        if (why & kChBabble) return finish(ch, Status::Babble);
        return c.split ? haltSplit(ch, why, size) : haltDirect(ch, why, size);
    }

    bool haltDirect(unsigned ch, uint32_t why, uint32_t size) noexcept {
        auto &c = ch_[ch];
        const auto &t = c.transfer;
        const uint32_t mps = t.target.max_packet;
        const Pid next = static_cast<Pid>((size >> 29) & 3u);
        if (why & kChTransferDone) {
            const uint32_t moved = t.in ? c.bytes - (size & 0x7ffffu) : c.bytes;
            c.result.actual += moved;
            if (c.result.actual > t.length) c.result.actual = t.length;
            c.pid = t.pid == Pid::Setup ? Pid::Data1 : next;
            return finish(ch, Status::Done);
        }
        /* Keep the packets that did get through before the halt. */
        const uint32_t remaining = (size >> 19) & 0x3ffu;
        if (remaining < c.packets) {
            c.result.actual += (c.packets - remaining) * mps;
            if (c.result.actual > t.length) c.result.actual = t.length;
            c.pid = next;
            c.errors = 0u;
        }
        if (why & (kChXactError | kChToggleError)) return failed(ch);
        if (t.target.type == Type::Interrupt) return finish(ch, Status::Nak); /* NAK or frame overrun */
        if (why & (kChNak | kChNyet | kChFrameOverrun)) {
            wait(ch, Phase::WaitRetry);
            return false;
        }
        return failed(ch);
    }

    /* Under load the last halt may be seen so late that the next start of frame is too late. */
    void completeSoon(unsigned ch) noexcept {
        if (due(ch, frame())) launch(ch, true);
        else wait(ch, Phase::WaitComplete);
    }
    bool due(unsigned ch, uint32_t now) const noexcept {
        return ch_[ch].transfer.target.type != Type::Interrupt || ((now + 1u - ch_[ch].complete_at) & 7u) < 4u;
    }

    bool haltSplit(unsigned ch, uint32_t why, uint32_t size) noexcept {
        auto &c = ch_[ch];
        const auto &t = c.transfer;
        const bool periodic = t.target.type == Type::Interrupt;
        if (why & (kChXactError | kChToggleError)) return failed(ch);
        if (why & kChFrameOverrun) {
            /* The microframe was missed. The transaction never went out. */
            if (periodic) return finish(ch, Status::Nak);
            wait(ch, Phase::WaitRetry);
            return false;
        }
        if (!c.completing) {
            if (why & kChNak) { /* the TT has no free buffer */
                wait(ch, periodic ? Phase::WaitStart : Phase::WaitRetry);
                return false;
            }
            if (!(why & (kChAck | kChTransferDone))) return failed(ch);
            c.not_yet = 0u;
            if (periodic) {
                completeSoon(ch);
            } else {
                launch(ch, true);
            }
            return false;
        }
        if (why & kChNak) {
            if (periodic) return finish(ch, Status::Nak);
            c.errors = 0u;
            wait(ch, Phase::WaitRetry);
            return false;
        }
        if (why & kChNyet) {
            /* Periodic: at most three complete-splits, then the frame is over. As on Linux that is not an
             * error: under load an answer may come too late. Others: give the device time. */
            if (++c.not_yet >= (periodic ? 3u : 400u)) return periodic ? finish(ch, Status::Nak) : failed(ch);
            if (!periodic) {
                wait(ch, Phase::WaitComplete);
                return false;
            }
            c.complete_at = static_cast<uint8_t>((c.complete_at + 1u) & 7u);
            completeSoon(ch);
            return false;
        }
        if (!(why & (kChAck | kChTransferDone))) return failed(ch);

        const uint32_t moved = t.in ? c.bytes - (size & 0x7ffffu) : c.bytes;
        c.result.actual += moved;
        if (c.result.actual > t.length) c.result.actual = t.length;
        c.pid = t.pid == Pid::Setup ? Pid::Data1 : flip(c.pid);
        c.errors = 0u;
        if (c.result.actual >= t.length || moved < t.target.max_packet) return finish(ch, Status::Done);
        if (periodic) wait(ch, Phase::WaitStart);
        else launch(ch, false);
        return false;
    }

    static void release(Stream &s, FrameSlot &slot) noexcept {
        slot.state = SlotState::Free;
        --s.used;
    }

    static void miss(FrameSlot &slot, uint16_t microframe) noexcept {
        slot.result = {};
        slot.result.status = Status::Missed;
        slot.result.microframe = microframe;
        slot.state = SlotState::Done;
    }

    /* Program one split transaction of the current slot for microframe `at`. */
    void launchStream(Stream &s, bool complete, uint32_t at) noexcept {
        const unsigned ch = s.channel;
        const auto &slot = *s.slot;
        const uint32_t part = slot.result.parts;
        uint32_t size = s.target.max_packet, position = 3u << 14, stride = kPartStride;
        if (!s.in) {
            const uint32_t left = slot.length - part * kSplitBytes;
            size = left < kSplitBytes ? left : kSplitBytes;
            position = splitPosition(part, splitCount(slot.length));
            stride = kSplitBytes;
        }
        s.completing = complete;
        s.completes = static_cast<uint8_t>(complete ? s.completes + 1u : 0u);
        s.at = static_cast<uint16_t>(at & kFrameMask);
        s.phase = StreamPhase::Running;

        const uint32_t split = (splitControl(s.target) & ~(3u << 14)) | position;
        bus_->wr32(hcint(ch), 0xffffffffu);
        bus_->wr32(hcintmsk(ch), kChHalted);
        bus_->wr32(hcsplt(ch), split | (complete ? kSplitComplete : 0u));
        bus_->wr32(hctsiz(ch), size | (1u << 19) | (static_cast<uint32_t>(Pid::Data0) << 29));
        bus_->wr32(hcdma(ch), s.dma + frameOffset(slot.frame) + part * stride);
        bus_->wr32(hcchar(ch), characteristics(s.target, s.in) | kCharEnable |
                                   ((at & 1u) ? kCharOddFrame : 0u));
    }

    void endFrame(Stream &s, Status status, uint32_t why, uint32_t now) noexcept {
        bus_->wr32(hcintmsk(s.channel), 0u);
        s.phase = StreamPhase::Idle;
        auto &slot = *s.slot;
        s.slot = nullptr;
        slot.result.status = status;
        slot.result.why = why;
        slot.result.microframe = static_cast<uint16_t>(now);
        slot.state = SlotState::Done;
    }

    /* A stream's transaction is over. The next part has to go out in the very next
     * microframe, so it is launched here rather than at the next start of frame. */
    void haltStream(unsigned ch) noexcept {
        const uint32_t why = bus_->rd32(hcint(ch));
        bus_->wr32(hcint(ch), why);
        Stream *owner = nullptr;
        for (auto &s : streams_)
            if (s.open && s.channel == ch) owner = &s;
        if (!owner || owner->phase != StreamPhase::Running || !(why & kChHalted)) return;
        auto &s = *owner;
        if (s.stopping || !s.slot) {
            bus_->wr32(hcintmsk(ch), 0u);
            s.stopping = false;
            s.phase = StreamPhase::Idle;
            return;
        }
        const uint32_t size = bus_->rd32(hctsiz(ch));
        const uint32_t now = frame();
        const bool moved = why & (kChAck | kChTransferDone);
        auto &result = s.slot->result;
        if (why & kChAhbError) return endFrame(s, Status::BusError, why, now);
        if (why & kChBabble) return endFrame(s, Status::Babble, why, now);
        if (why & (kChXactError | kChToggleError | kChStall)) return endFrame(s, Status::Error, why, now);
        if (why & kChFrameOverrun) return endFrame(s, Status::Missed, why, now);

        if (!s.in) {
            if (!moved) return endFrame(s, Status::Missed, why, now);
            if (++result.parts == splitCount(s.slot->length)) {
                result.actual = s.slot->length;
                return endFrame(s, Status::Done, why, now);
            }
            /* The hub drops a packet with a gap in it. */
            if (now != s.at) return endFrame(s, Status::Missed, why, now);
            return launchStream(s, false, now + 1u);
        }
        if (!s.completing) {
            if (!moved) return endFrame(s, Status::Missed, why, now);
            s.at = static_cast<uint16_t>((s.at + 2u) & kFrameMask);
            s.phase = StreamPhase::WaitComplete;
            return;
        }
        if (moved) {
            const uint32_t left = size & 0x7ffffu;
            uint32_t bytes = left < s.target.max_packet ? s.target.max_packet - left : 0u;
            if (bytes > kPartStride) return endFrame(s, Status::Babble, why, now);
            result.part[result.parts++] = static_cast<uint16_t>(bytes);
            result.actual = static_cast<uint16_t>(result.actual + bytes);
            /* DATA0 ends the packet. MDATA says the hub has more of it. */
            if ((size >> 29) == static_cast<uint32_t>(Pid::Data0) || result.actual >= s.target.max_packet)
                return endFrame(s, Status::Done, why, now);
        } else if (!(why & kChNyet)) {
            return endFrame(s, why & kChNak ? Status::Error : Status::Missed, why, now);
        }
        if (result.parts == kParts || s.completes >= splitCount(s.target.max_packet) + 2u ||
            (now & 7u) == 7u || ((now ^ s.at) & ~7u))
            return endFrame(s, Status::Error, why, now);
        launchStream(s, true, now + 1u);
    }

    /* Start-of-frame work of one stream; `next` is the microframe to fill. */
    void streamMicroframe(Stream &s, uint32_t next) noexcept {
        const uint32_t frame = next >> 3, microframe = next & 7u;
        if (s.phase == StreamPhase::WaitComplete) {
            const uint32_t late = (next - s.at) & kFrameMask;
            if (late >= kFrameMask / 2u) return; /* not yet */
            if ((next ^ s.at) & ~7u) endFrame(s, Status::Missed, 0u, next);
            else return launchStream(s, true, next);
        }
        if (s.phase == StreamPhase::Running) {
            /* The core halts a transaction it could not send. If not, do it here. */
            if (!s.stopping && ((next - s.at) & kFrameMask) > 8u && ((next - s.at) & kFrameMask) < 0x2000u) {
                auto &slot = *s.slot;
                s.slot = nullptr;
                miss(slot, static_cast<uint16_t>(next));
                s.stopping = true;
                disable(s.channel);
            }
            return;
        }
        auto &slot = s.slots[frame % kFrameSlots];
        /* Eleven bits are all the hardware has. The caller expires old slots. */
        if (slot.state != SlotState::Armed || (slot.frame & 0x7ffu) != frame) return;
        /* An IN packet goes first, so that its complete-splits fit into the frame.
         * An OUT packet follows the start-splits of interrupt endpoints. Its last
         * part goes out in microframe 5 at the latest. */
        const uint32_t parts = splitCount(s.in ? s.target.max_packet : slot.length);
        const uint32_t limit = 6u - parts;
        const uint32_t last = s.in && limit > 2u ? 2u : limit;
        const uint32_t first = s.in ? 0u : limit < 2u ? limit : 2u;
        if (microframe < first) return;
        if (microframe > last) return miss(slot, static_cast<uint16_t>(next));
        slot.state = SlotState::Running;
        s.slot = &slot;
        launchStream(s, false, next);
    }

    /* Start-of-frame work. Runs only while a channel waits for a microframe or a
     * stream has frames to send. */
    void microframe() noexcept {
        const uint32_t count = frame();
        const uint32_t now = count & 7u;
        bool waiting = false;
        for (auto &s : streams_) {
            if (!s.open || (!s.used && s.phase == StreamPhase::Idle)) continue;
            waiting = true;
            streamMicroframe(s, (count + 1u) & kFrameMask);
        }
        if (waiting) {
            const uint32_t over = ((count - kTickMicroframe) & kFrameMask) >> 3;
            if (over != ticked_) tick_ = true;
            ticked_ = over;
        }
        for (unsigned i = 0u; i < channels_; ++i) {
            auto &c = ch_[i];
            switch (c.phase) {
            case Phase::WaitStart:
                /* The start-split goes out in microframe 0 to 2, so that its
                 * complete-splits still fit into the same frame. */
                if (now == 7u || now <= 1u) launch(i, false);
                else waiting = true;
                break;
            case Phase::WaitRetry:
                launch(i, false);
                break;
            case Phase::WaitComplete:
                if (due(i, now)) launch(i, true);
                else waiting = true;
                break;
            default:
                break;
            }
        }
        if (!waiting) bus_->wr32(kGintmsk, bus_->rd32(kGintmsk) & ~kIntSof);
    }

    Bus *bus_;
    unsigned channels_ = 0u;
    uint32_t finished_ = 0u;
    uint32_t ticked_ = 0u;
    bool port_changed_ = false;
    bool tick_ = false;
    Stream streams_[kStreams]{};
    Channel ch_[kMaxChannels]{};
};

} // namespace pectin::dwc2
