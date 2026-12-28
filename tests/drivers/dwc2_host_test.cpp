// Host test for the DWC2 engine against a small register model. The test
// scripts how each launched transaction halts and inspects what was programmed.
#include "dwc2.hpp"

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

    // The complete-split never succeeds: give up after three tries.
    CHECK(e.start(3, interrupt()));
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        m.sof(7); CHECK(e.service() == 0);
        m.r[kHfnum] = 0;
        CHECK(halted(m, e, 3, kChAck) == 0);
        for (uint32_t u = 1; u <= 3; ++u) {
            m.sof(u); CHECK(e.service() == 0);
            m.r[kHfnum] = u + 1;
            CHECK(halted(m, e, 3, kChNyet) == (attempt == 2 && u == 3 ? 8u : 0u));
        }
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

} // namespace

int main() {
    reset_and_port();
    direct();
    split_control();
    split_interrupt();
    cancel();
    std::puts("dwc2 host tests: OK");
}
