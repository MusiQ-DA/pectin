// Host test for the DWC2 engine against a small register model. The test
// scripts how each launched transaction halts and inspects what was programmed.
#include "dwc2_uconsole.hpp"

#include <cstdio>
#include <cstdlib>
#include <map>

using namespace pectin::dwc2;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

namespace {

struct Model {
    std::map<uint32_t, uint32_t> r;
    unsigned launches = 0;
    bool never_idle = false;

    Model() {
        r[kGsnpsid] = 0x4f54280au;
        r[kGhwcfg2] = (2u << 3) | (7u << 14);
        r[kGrstctl] = kRstAhbIdle;
        r[kGintsts] = kIntHostMode;
        r[kHprt] = kPortConnected | kPortConnectChange;
    }
    uint32_t rd32(uint32_t o) { return r[o]; }
    void wr32(uint32_t o, uint32_t v) {
        if (o == kGrstctl) { r[o] = never_idle ? 0u : kRstAhbIdle; return; }
        if (o == kGintsts) { r[o] &= ~(v & ~(kIntHostMode | kIntChannels | kIntPort)); return; }
        if (o == kHprt) {
            uint32_t p = r[o];
            p &= ~(v & (kPortConnectChange | kPortEnableChange | kPortOvercurrentChange));
            if (v & kPortEnabled) p &= ~kPortEnabled;
            if ((p & kPortReset) && !(v & kPortReset)) p |= kPortEnabled | kPortEnableChange;
            p = (p & ~(kPortReset | kPortPower)) | (v & (kPortReset | kPortPower));
            r[o] = p;
            return;
        }
        if (o >= 0x500u && o < 0x700u && (o & 0x1fu) == 8u) { r[o] &= ~v; return; }
        if (o >= 0x500u && o < 0x700u && (o & 0x1fu) == 0u && (v & kCharEnable) && !(v & kCharDisable)) ++launches;
        r[o] = v;
    }
    void sleep_us(uint32_t) {}

    // Halt a channel for a reason, leaving `bytes` and `packets` untransferred.
    void halt(unsigned ch, uint32_t why, uint32_t bytes = 0, uint32_t packets = 0, Pid pid = Pid::Data0) {
        r[hcint(ch)] = why | kChHalted;
        r[hctsiz(ch)] = bytes | (packets << 19) | (static_cast<uint32_t>(pid) << 29);
        r[kHaint] = 1u << ch;
        r[kGintsts] |= kIntChannels;
    }
    void sof(uint32_t microframe) {
        r[kHaint] = 0;
        r[kGintsts] = kIntHostMode | kIntSof;
        r[kHfnum] = microframe;
    }
};

using Engine = Host<Model>;

Transfer control(bool in, Pid pid, uint32_t length, Speed speed = Speed::High) {
    Transfer t;
    t.target = {5, 0, 64, speed, Type::Control, uint8_t(speed == Speed::High ? 0 : 2), 1};
    t.in = in; t.pid = pid; t.dma = 0x1000; t.length = length;
    return t;
}

Transfer interrupt(Speed speed = Speed::Full) {
    Transfer t;
    t.target = {6, 1, 8, speed, Type::Interrupt, 2, 3};
    t.in = true; t.pid = Pid::Data1; t.dma = 0x2000; t.length = 8;
    return t;
}

void setup(Model &m, Engine &e) {
    CHECK(e.reset());
    CHECK(e.channels() == 8);
    e.enableInterrupts();
    m.r[kGintsts] = kIntHostMode;
}

uint32_t halted(Model &m, Engine &e, unsigned ch, uint32_t why, uint32_t bytes = 0,
                uint32_t packets = 0, Pid pid = Pid::Data0) {
    m.r[kGintsts] = kIntHostMode;
    m.halt(ch, why, bytes, packets, pid);
    return e.service();
}

void reset_and_port() {
    Model m; Engine e(m);
    CHECK(e.reset());
    CHECK(m.r[kGusbcfg] & kUsbcfgForceHost);
    CHECK(m.r[kGahbcfg] == (kAhbDma | kAhbWaitAxiWrites));
    CHECK(m.r[kHprt] & kPortPower);
    CHECK(m.r[kHprt] & kPortConnectChange); // powering the port must not eat the change
    CHECK(e.connected() && !e.enabled());
    CHECK(e.resetPort());
    CHECK(e.enabled() && e.portSpeed() == Speed::High);
    e.enableInterrupts();
    m.r[kGintsts] = kIntHostMode | kIntPort;
    m.r[kHaint] = 0;
    CHECK(e.service() == 0 && e.takePortChange() && !e.takePortChange());
    CHECK(e.enabled()); // acknowledging changes must not disable the port
    CHECK(!(m.r[kHprt] & (kPortConnectChange | kPortEnableChange)));

    Model absent; absent.r[kGsnpsid] = 0;
    CHECK(!Engine(absent).reset());
    Model stuck; stuck.never_idle = true; stuck.r[kGrstctl] = 0;
    CHECK(!Engine(stuck).reset());
}

void direct() {
    Model m; Engine e(m); setup(m, e);
    // SETUP, then an IN data stage that ends in a short packet.
    CHECK(e.start(0, control(false, Pid::Setup, 8)));
    CHECK(!e.idle(0) && !e.start(0, control(false, Pid::Setup, 8)));
    CHECK(m.r[hctsiz(0)] == (8u | (1u << 19) | (3u << 29)));
    CHECK(m.r[hcsplt(0)] == 0);
    CHECK(((m.r[hcchar(0)] >> 22) & 0x7f) == 5 && (m.r[hcchar(0)] & 0x7ff) == 64);
    CHECK(halted(m, e, 0, kChTransferDone | kChAck) == 1);
    CHECK(e.result(0).status == Status::Done && e.result(0).next == Pid::Data1);

    CHECK(e.start(0, control(true, Pid::Data1, 200)));
    CHECK((m.r[hctsiz(0)] & 0x7ffff) == 256 && ((m.r[hctsiz(0)] >> 19) & 0x3ff) == 4);
    CHECK(halted(m, e, 0, kChTransferDone, 256 - 82, 2, Pid::Data1) == 1);
    CHECK(e.result(0).actual == 82);

    // Errors keep the packets that got through and resume behind them.
    CHECK(e.start(1, control(true, Pid::Data1, 256)));
    CHECK(halted(m, e, 1, kChXactError, 192, 3, Pid::Data0) == 0);
    CHECK(m.r[hcdma(1)] == 0x1000 + 64 && ((m.r[hctsiz(1)] >> 19) & 0x3ff) == 3);
    CHECK((m.r[hctsiz(1)] >> 29) == uint32_t(Pid::Data0));
    CHECK(halted(m, e, 1, kChXactError, 192, 3) == 0);
    CHECK(halted(m, e, 1, kChXactError, 192, 3) == 2);
    CHECK(e.result(1).status == Status::Error && e.result(1).actual == 64);

    CHECK(e.start(2, control(true, Pid::Data1, 0)));
    CHECK(m.r[hctsiz(2)] == ((1u << 19) | (2u << 29)));
    CHECK(halted(m, e, 2, kChStall) == 4 && e.result(2).status == Status::Stall);

    auto odd = control(true, Pid::Data1, 8); odd.dma = 2;
    CHECK(!e.start(2, odd));
}

void split_control() {
    Model m; Engine e(m); setup(m, e);
    CHECK(e.start(0, control(true, Pid::Data1, 100, Speed::Full)));
    CHECK(m.r[hcsplt(0)] == (kSplitEnable | (3u << 14) | (2u << 7) | 1u));
    CHECK((m.r[hctsiz(0)] & 0x7ffff) == 64);
    CHECK(halted(m, e, 0, kChAck, 64, 1) == 0);
    CHECK(m.r[hcsplt(0)] & kSplitComplete);
    // Not ready yet: ask again in the next microframe.
    CHECK(halted(m, e, 0, kChNyet, 64, 1) == 0);
    CHECK(m.r[kGintmsk] & kIntSof);
    unsigned before = m.launches;
    m.sof(3); CHECK(e.service() == 0);
    CHECK(m.launches == before + 1 && (m.r[hcsplt(0)] & kSplitComplete));
    CHECK(!(m.r[kGintmsk] & kIntSof)); // nobody waits, so no more SOF interrupts
    CHECK(halted(m, e, 0, kChTransferDone | kChAck, 0, 0) == 0);
    // Second packet: new start-split, flipped toggle, advanced address.
    CHECK(!(m.r[hcsplt(0)] & kSplitComplete));
    CHECK(m.r[hcdma(0)] == 0x1040 && (m.r[hctsiz(0)] >> 29) == uint32_t(Pid::Data0));
    CHECK(halted(m, e, 0, kChAck, 64, 1) == 0);
    CHECK(halted(m, e, 0, kChTransferDone | kChAck, 28, 0) == 1);
    CHECK(e.result(0).status == Status::Done && e.result(0).actual == 100);

    // A NAK restarts the pair and is not an error.
    CHECK(e.start(0, control(false, Pid::Setup, 8, Speed::Low)));
    CHECK(m.r[hcchar(0)] & (1u << 17));
    for (int i = 0; i < 10; ++i) {
        CHECK(halted(m, e, 0, kChAck) == 0);
        CHECK((m.r[hctsiz(0)] & 0x7ffff) == 0); // OUT data went with the start-split
        CHECK(halted(m, e, 0, kChNak) == 0);
        m.sof(2); CHECK(e.service() == 0);
        CHECK(!(m.r[hcsplt(0)] & kSplitComplete) && (m.r[hctsiz(0)] & 0x7ffff) == 8);
    }
    CHECK(halted(m, e, 0, kChAck) == 0);
    CHECK(halted(m, e, 0, kChTransferDone | kChAck) == 1);
    CHECK(e.result(0).next == Pid::Data1 && e.result(0).actual == 8);
}

void split_interrupt() {
    Model m; Engine e(m); setup(m, e);
    unsigned before = m.launches;
    CHECK(e.start(3, interrupt()));
    CHECK(m.launches == before);
    m.sof(4); CHECK(e.service() == 0); CHECK(m.launches == before); // too late in this frame
    m.sof(7); CHECK(e.service() == 0); CHECK(m.launches == before + 1);
    CHECK(!(m.r[hcchar(3)] & kCharOddFrame)); // goes out in microframe 0
    m.r[kHfnum] = 8;
    CHECK(halted(m, e, 3, kChAck, 8, 1) == 0);
    m.sof(8); CHECK(e.service() == 0); CHECK(m.launches == before + 1);
    m.sof(9); CHECK(e.service() == 0); CHECK(m.launches == before + 2); // for microframe 2
    CHECK(m.r[hcsplt(3)] & kSplitComplete);
    CHECK(halted(m, e, 3, kChTransferDone | kChAck, 3, 0) == 8);
    CHECK(e.result(3).status == Status::Done && e.result(3).actual == 5 && e.result(3).next == Pid::Data0);

    // Nothing to report: a NAK ends the poll and keeps the toggle.
    CHECK(e.start(3, interrupt()));
    m.sof(0); CHECK(e.service() == 0);
    CHECK(halted(m, e, 3, kChAck) == 0);
    m.sof(2); CHECK(e.service() == 0);
    CHECK(halted(m, e, 3, kChNak, 8, 1) == 8);
    CHECK(e.result(3).status == Status::Nak && e.result(3).next == Pid::Data1);

    // Three complete-splits without an answer end the poll. That is no error, however often it happens.
    for (unsigned attempt = 0; attempt < 5; ++attempt) {
        CHECK(e.start(3, interrupt()));
        m.sof(7); CHECK(e.service() == 0);
        m.r[kHfnum] = 0;
        CHECK(halted(m, e, 3, kChAck) == 0);
        for (uint32_t u = 1; u <= 3; ++u) {
            m.sof(u); CHECK(e.service() == 0);
            m.r[kHfnum] = u + 1;
            CHECK(halted(m, e, 3, kChNyet) == (u == 3 ? 8u : 0u));
        }
        CHECK(e.result(3).status == Status::Nak && e.result(3).next == Pid::Data1);
    }

    // The start-split's halt is seen a microframe late: the hub's answer is still fetched in time.
    CHECK(e.start(3, interrupt()));
    m.sof(7); CHECK(e.service() == 0);
    m.r[kHfnum] = 9;
    before = m.launches;
    CHECK(halted(m, e, 3, kChAck) == 0);
    CHECK(m.launches == before + 1 && (m.r[hcsplt(3)] & kSplitComplete));
    CHECK(!(m.r[hcchar(3)] & kCharOddFrame)); // goes out in microframe 2
    CHECK(halted(m, e, 3, kChNak, 8, 1) == 8);

    // A device that answers with errors does fail.
    CHECK(e.start(3, interrupt()));
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        m.sof(7); CHECK(e.service() == 0);
        m.r[kHfnum] = 0;
        CHECK(halted(m, e, 3, kChXactError) == (attempt == 2 ? 8u : 0u));
    }
    CHECK(e.result(3).status == Status::Error);
}

void cancel() {
    Model m; Engine e(m); setup(m, e);
    CHECK(e.start(0, control(true, Pid::Data1, 64)));
    e.abort(0);
    CHECK(m.r[hcchar(0)] & kCharDisable);
    CHECK(!e.idle(0));
    CHECK(halted(m, e, 0, 0, 64, 1) == 1 && e.result(0).status == Status::Aborted);
    CHECK(e.start(1, interrupt())); // still waiting for its microframe
    e.abort(1);
    m.r[kGintsts] = kIntHostMode;
    CHECK(e.service() == 2 && e.result(1).status == Status::Aborted && e.idle(1));
}

constexpr uint32_t kStreamDma = 0x8000u;

Target isochronous(uint8_t endpoint, uint16_t max_packet) {
    return {7, endpoint, max_packet, Speed::Full, Type::Isochronous, 2, 2};
}

uint32_t start_of(Model &m, Engine &e, uint32_t microframe) {
    m.sof(microframe & 0x3fffu);
    return e.service();
}

uint32_t position(Model &m, unsigned ch) { return (m.r[hcsplt(ch)] >> 14) & 3u; }
uint32_t size(Model &m, unsigned ch) { return m.r[hctsiz(ch)] & 0x7ffffu; }

void stream_setup() {
    Model m; Engine e(m); setup(m, e);
    auto fast = isochronous(1, 192); fast.speed = Speed::High; fast.hub = 0;
    CHECK(!e.openStream(0, 7, fast, false, kStreamDma));
    CHECK(!e.openStream(0, 7, isochronous(1, 0), false, kStreamDma));
    CHECK(!e.openStream(0, 7, isochronous(1, 1024), false, kStreamDma));
    CHECK(!e.openStream(0, 7, isochronous(1, 192), false, kStreamDma + 2));
    CHECK(e.openStream(0, 7, isochronous(1, 192), false, kStreamDma));
    CHECK(!e.idle(7) && !e.start(7, interrupt()));
    CHECK(!e.openStream(1, 7, isochronous(2, 192), true, kStreamDma));
    CHECK(!(m.r[kGintmsk] & kIntSof)); // an open stream without frames costs nothing
    CHECK(!e.arm(0, 10, 193));
    CHECK(e.arm(0, 10, 192) && !e.arm(0, 10, 192));
    CHECK(!e.arm(0, 10 + kFrameSlots, 192)); // same slot
    CHECK(!e.resizeStream(0, 96));
    CHECK(m.r[kGintmsk] & kIntSof);
    e.closeStream(0);
    CHECK(e.idle(7));
    start_of(m, e, 0);
    CHECK(!(m.r[kGintmsk] & kIntSof));
}

void stream_out() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(0, 7, isochronous(1, 1023), false, kStreamDma));

    // One start-split, no complete-split.
    CHECK(e.arm(0, 10, 188));
    unsigned before = m.launches;
    start_of(m, e, 79); start_of(m, e, 80);
    CHECK(m.launches == before);
    start_of(m, e, 81);
    CHECK(m.launches == before + 1 && position(m, 7) == 3 && size(m, 7) == 188);
    CHECK(!(m.r[hcchar(7)] & kCharOddFrame)); // for microframe 2
    CHECK(m.r[hcdma(7)] == kStreamDma + Engine::frameOffset(10));
    CHECK(!e.take(0, 10, f));
    m.r[kHfnum] = 82;
    CHECK(halted(m, e, 7, kChTransferDone) == 0);
    CHECK(m.launches == before + 1);
    CHECK(e.take(0, 10, f) && f.status == Status::Done && f.actual == 188 && f.microframe == 82);
    CHECK(!e.take(0, 10, f));

    // 1,023 bytes: six parts in microframes 0 to 5.
    CHECK(e.arm(0, 11, 1023));
    start_of(m, e, 87);
    for (uint32_t part = 0; part < 6; ++part) {
        CHECK(position(m, 7) == (part == 0 ? 2u : part == 5 ? 1u : 0u));
        CHECK(size(m, 7) == (part == 5 ? 83u : 188u));
        CHECK(m.r[hcdma(7)] == kStreamDma + Engine::frameOffset(11) + part * 188);
        CHECK(!!(m.r[hcchar(7)] & kCharOddFrame) == !!(part & 1));
        CHECK(!(m.r[hcsplt(7)] & kSplitComplete));
        m.r[kHfnum] = 88 + part;
        CHECK(halted(m, e, 7, kChTransferDone | kChAck) == 0);
    }
    CHECK(e.take(0, 11, f) && f.status == Status::Done && f.actual == 1023);

    // 192 bytes, 48 kHz stereo: begin and end.
    CHECK(e.arm(0, 12, 192));
    start_of(m, e, 97);
    CHECK(position(m, 7) == 2 && size(m, 7) == 188);
    m.r[kHfnum] = 98; halted(m, e, 7, kChTransferDone);
    CHECK(position(m, 7) == 1 && size(m, 7) == 4);
    m.r[kHfnum] = 99; halted(m, e, 7, kChTransferDone);
    CHECK(e.take(0, 12, f) && f.status == Status::Done && f.actual == 192);

    // An empty packet still goes out.
    CHECK(e.arm(0, 13, 0));
    start_of(m, e, 105);
    CHECK(position(m, 7) == 3 && size(m, 7) == 0);
    m.r[kHfnum] = 106; halted(m, e, 7, kChTransferDone);
    CHECK(e.take(0, 13, f) && f.status == Status::Done && f.actual == 0);
}

void stream_in() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(1, 6, isochronous(2, 200), true, kStreamDma));
    CHECK(e.arm(1, 20, 0));
    start_of(m, e, 159);
    CHECK((m.r[hcchar(6)] & (1u << 15)) && !(m.r[hcsplt(6)] & kSplitComplete));
    m.r[kHfnum] = 160;
    unsigned before = m.launches;
    halted(m, e, 6, kChAck);
    start_of(m, e, 160);
    CHECK(m.launches == before);
    start_of(m, e, 161); // for microframe 2
    CHECK(m.launches == before + 1 && (m.r[hcsplt(6)] & kSplitComplete) && size(m, 6) == 200);
    m.r[kHfnum] = 162; halted(m, e, 6, kChNyet);
    CHECK(m.launches == before + 2);
    m.r[kHfnum] = 163; halted(m, e, 6, kChTransferDone | kChAck, 200 - 188, 0, Pid::Setup); // MDATA
    CHECK(m.launches == before + 3);
    CHECK(m.r[hcdma(6)] == kStreamDma + Engine::frameOffset(20) + kPartStride);
    m.r[kHfnum] = 164; halted(m, e, 6, kChTransferDone | kChAck, 200 - 4, 0, Pid::Data0);
    CHECK(e.take(1, 20, f) && f.status == Status::Done && f.actual == 192);
    CHECK(f.parts == 2 && f.part[0] == 188 && f.part[1] == 4);

    // The hub never has it: stop inside the frame.
    CHECK(e.arm(1, 21, 0));
    start_of(m, e, 167);
    m.r[kHfnum] = 168; halted(m, e, 6, kChAck);
    start_of(m, e, 169);
    uint32_t u = 170;
    while (!e.take(1, 21, f)) {
        CHECK(u < 176);
        m.r[kHfnum] = u++;
        halted(m, e, 6, kChNyet);
    }
    CHECK(f.status == Status::Error);

    const struct { uint32_t why; Status status; } errors[] = {
        {kChXactError, Status::Error}, {kChBabble, Status::Babble},
        {kChAhbError, Status::BusError}, {kChFrameOverrun, Status::Missed}};
    uint32_t frame = 22;
    for (const auto &x : errors) {
        CHECK(e.arm(1, frame, 0));
        start_of(m, e, frame * 8 - 1);
        m.r[kHfnum] = frame * 8;
        halted(m, e, 6, x.why);
        CHECK(e.take(1, frame, f) && f.status == x.status && (f.why & x.why)); // never retried
        ++frame;
    }
}

void stream_missed() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(0, 7, isochronous(1, 192), false, kStreamDma));
    CHECK(e.arm(0, 10, 192) && e.arm(0, 11, 192) && e.arm(0, 12, 192));
    // Interrupts come back too late for two parts in frame 10.
    unsigned before = m.launches;
    start_of(m, e, 84);
    CHECK(m.launches == before && e.take(0, 10, f) && f.status == Status::Missed);
    // The second part of frame 11 misses its microframe.
    start_of(m, e, 89);
    m.r[kHfnum] = 91; halted(m, e, 7, kChTransferDone);
    CHECK(m.launches == before + 1);
    CHECK(e.take(0, 11, f) && f.status == Status::Missed);
    // Frame 12 passes without any interrupt.
    CHECK(!e.take(0, 12, f));
    m.r[kHfnum] = 110; e.expire(0, 12);
    CHECK(e.take(0, 12, f) && f.status == Status::Missed);
    // Later frames are fine.
    CHECK(e.arm(0, 14, 100));
    start_of(m, e, 113); m.r[kHfnum] = 114; halted(m, e, 7, kChTransferDone);
    CHECK(e.take(0, 14, f) && f.status == Status::Done);

    // A transaction that never halts is disabled, and the stream recovers.
    CHECK(e.arm(0, 15, 100));
    start_of(m, e, 121);
    start_of(m, e, 131);
    CHECK((m.r[hcchar(7)] & kCharDisable) && e.take(0, 15, f) && f.status == Status::Missed);
    CHECK(!e.arm(0, 17, 100));
    halted(m, e, 7, 0);
    CHECK(e.arm(0, 17, 100));

    // An IN complete-split does not leak into the next frame.
    CHECK(e.openStream(1, 6, isochronous(2, 100), true, 0x10000));
    CHECK(e.arm(1, 30, 0));
    start_of(m, e, 239); m.r[kHfnum] = 240; halted(m, e, 6, kChAck);
    start_of(m, e, 248);
    CHECK(e.take(1, 30, f) && f.status == Status::Missed);
}

void stream_abort() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(0, 7, isochronous(1, 192), false, kStreamDma));
    CHECK(e.arm(0, 10, 192) && e.arm(0, 11, 192));
    e.stopStream(0); // nothing on the bus
    CHECK(e.quiet(0) && e.slotState(0, 10) == SlotState::Free);
    start_of(m, e, 81);
    CHECK(!(m.r[kGintmsk] & kIntSof));

    CHECK(e.arm(0, 12, 192) && e.arm(0, 13, 192));
    start_of(m, e, 97);
    e.stopStream(0); // mid-packet
    CHECK(!e.quiet(0) && (m.r[hcchar(7)] & kCharDisable));
    const unsigned before = m.launches;
    m.r[kHfnum] = 98; halted(m, e, 7, 0);
    CHECK(e.quiet(0) && m.launches == before && !e.take(0, 12, f) && !e.take(0, 13, f));

    CHECK(e.arm(0, 14, 192));
    start_of(m, e, 113);
    e.stopStream(0);
    e.dropStream(0); // the channel never halted
    CHECK(e.quiet(0));
    e.closeStream(0);
    CHECK(e.idle(7) && e.start(7, control(true, Pid::Data1, 8)));
}

void stream_wrap() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(0, 7, isochronous(1, 192), false, kStreamDma));
    // Frame 2047 is the last one before HFNUM wraps; 2048 is the first after it.
    CHECK(e.arm(0, 2047, 100) && e.arm(0, 2048, 100));
    for (uint32_t frame : {2047u, 2048u}) {
        const unsigned before = m.launches;
        start_of(m, e, frame * 8 + 1);
        CHECK(m.launches == before + 1);
        m.r[kHfnum] = (frame * 8 + 2) & 0x3fffu; halted(m, e, 7, kChTransferDone);
        CHECK(e.take(0, frame, f) && f.status == Status::Done);
    }
    // An IN packet for the frame after the wrap starts in the microframe before it.
    CHECK(e.openStream(1, 6, isochronous(2, 100), true, 0x10000) && e.arm(1, 4096, 0));
    const unsigned before = m.launches;
    start_of(m, e, 0x3fff);
    CHECK(m.launches == before + 1 && !(m.r[hcchar(6)] & kCharOddFrame));

    FrameClock clock;
    uint64_t us = 5'000'000, last = clock.extend(100, us);
    CHECK((last & 0x3fff) == 100);
    uint64_t count = last;
    for (uint64_t step : {1u, 8u, 5000u, 8000u, 16000u, 16384u, 50000u, 800000u}) {
        count += step; us += step * 125;
        CHECK(clock.extend(uint32_t(count & 0x3fff), us) == count);
    }
    // Clocks that disagree a little around the wrap do not add or lose one.
    count = (count | 0x3fff); us += 125000;
    const uint64_t a = clock.extend(0x3fff, us), b = clock.extend(0, us + 1);
    CHECK(b == a + 1);
    CHECK(clock.extend(3, us + 1000) == a + 4);
    // A port reset restarts the counter. The number still goes up.
    const uint64_t reset = clock.extend(0, us + 2000);
    CHECK(reset > a && (reset & 0x3fff) == 0);
}

void stream_shares_the_bus() {
    Model m; Engine e(m); setup(m, e);
    FrameResult f;
    CHECK(e.openStream(0, 7, isochronous(1, 192), false, kStreamDma));
    CHECK(e.openStream(1, 6, isochronous(2, 100), true, 0x10000));
    CHECK(e.start(0, interrupt()));
    CHECK(e.arm(0, 1, 192) && e.arm(1, 1, 0));
    unsigned before = m.launches;
    start_of(m, e, 7); // the IN packet and the keyboard, both for microframe 0
    CHECK(m.launches == before + 2);
    m.r[kHfnum] = 8;
    CHECK(halted(m, e, 0, kChAck, 8, 1) == 0);
    halted(m, e, 6, kChAck);
    start_of(m, e, 8);
    CHECK(m.launches == before + 2);
    start_of(m, e, 9); // microframe 2: both complete-splits and the OUT packet
    CHECK(m.launches == before + 5);
    CHECK((m.r[hcsplt(0)] & kSplitComplete) && (m.r[hcsplt(6)] & kSplitComplete));
    CHECK(position(m, 7) == 2);
    m.r[kHfnum] = 10;
    // All three halt at once. Only the interrupt endpoint is reported.
    m.r[kGintsts] = kIntHostMode;
    m.halt(0, kChTransferDone | kChAck, 3, 0);
    m.halt(6, kChTransferDone | kChAck, 4, 0);
    m.halt(7, kChTransferDone, 0, 0);
    m.r[kHaint] = 0xc1;
    CHECK(e.service() == 1);
    CHECK(e.result(0).status == Status::Done && e.result(0).actual == 5);
    CHECK(e.take(1, 1, f) && f.actual == 96);
    CHECK(position(m, 7) == 1);
    m.r[kHfnum] = 11; halted(m, e, 7, kChTransferDone);
    CHECK(e.take(0, 1, f) && f.status == Status::Done);

    // The worker is called once a frame while frames are queued.
    CHECK(e.arm(0, 6, 192));
    e.takeTick();
    unsigned ticks = 0;
    for (uint32_t u = 22; u < 46; ++u) { start_of(m, e, u); ticks += e.takeTick(); }
    CHECK(ticks == 3);
}

} // namespace

int main() {
    reset_and_port();
    direct();
    split_control();
    split_interrupt();
    cancel();
    stream_setup();
    stream_out();
    stream_in();
    stream_missed();
    stream_abort();
    stream_wrap();
    stream_shares_the_bus();
    std::puts("dwc2 host tests: OK");
}
