#include "rp1_audio.hpp"

#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <utility>
#include <vector>

using namespace pectin::rp1_audio;

namespace {
struct Registers {
    std::map<uint32_t, uint32_t> values;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    std::function<void(uint32_t, uint32_t)> on_write;
    uint32_t rd32(uint32_t at) { return values[at]; }
    void wr32(uint32_t at, uint32_t value) {
        writes.push_back({at, value});
        values[at] = value;
        if (on_write) on_write(at, value);
    }
    size_t first(uint32_t at, uint32_t value) const {
        for (size_t i = 0; i < writes.size(); ++i)
            if (writes[i] == std::pair{at, value}) return i;
        assert(!"missing write");
        return 0;
    }
    bool wrote(uint32_t at) const {
        for (auto &w : writes) if (w.first == at) return true;
        return false;
    }
};
uint64_t slept;
void sleep_us(uint32_t us) { slept += us; }

void clocks() {
    static_assert(clock::kMultiplier == 30 && clock::kFraction == 0xb851ec);
    // The rate that the rounded fraction really gives is within one part per million.
    const double vco = 50e6 * (clock::kMultiplier + clock::kFraction / 16777216.0);
    assert(std::fabs(vco / 10 / 80 / 40 / 48000 - 1) < 1e-6);

    Registers io;
    io.on_write = [&](uint32_t at, uint32_t value) {
        if (at == clock::kPllPower) io.values[clock::kPllCs] = value ? 1u : 1u | clock::kLock;
    };
    io.values[clock::kPllSecondary] = 0x80001300u; // another divider, and a bit to keep
    io.values[clock::kSysPrimary] = clock::kPhaseEnable;
    assert(clock::start(io, sleep_us));
    assert(io.first(clock::kPllPower, clock::kAllDown) < io.first(clock::kPllInt, 30));
    assert(io.first(clock::kPllFrac, 0xb851ec) < io.first(clock::kPllPower, 0));
    assert(io.first(clock::kPllSecondary, 0x80010a00u) + 1 == io.first(clock::kPllSecondary, 0x80000a00u));
    assert(io.values[clock::kOutCtrl] == (clock::kEnable | 1u << 5 | 1u) && io.values[clock::kOutDiv] == 1);
    assert(io.first(clock::kPllSecondary, 0x80000a00u) < io.first(clock::kOutCtrl, io.values[clock::kOutCtrl]));
    assert(io.values[clock::kDmaCtrl] == (clock::kEnable | 1u));
    // The display's PLL and dividers stay as they are.
    for (auto &w : io.writes)
        assert((w.first >= 0xc000u && w.first < 0xc018u) || w.first == clock::kOutCtrl || w.first == clock::kOutDiv ||
               w.first == clock::kDmaCtrl || w.first == clock::kDmaDiv);

    // A PLL at the right rate and a running DMA clock are left alone.
    io.writes.clear();
    assert(clock::start(io, sleep_us));
    assert(!io.wrote(clock::kPllPower) && !io.wrote(clock::kPllInt) && !io.wrote(clock::kDmaCtrl));

    // Without the system PLL's phase output, the DMA clock comes from the crystal.
    io.values[clock::kDmaCtrl] = io.values[clock::kSysPrimary] = 0;
    assert(clock::start(io, sleep_us) && io.values[clock::kDmaCtrl] == (clock::kEnable | 2u << 5 | 1u));

    Registers dead;
    slept = 0;
    assert(!clock::start(dead, sleep_us) && slept == 100000u);
    assert(!dead.wrote(clock::kDmaCtrl));
}

void output() {
    Registers io;
    out::configure(io);
    assert(io.writes.front() == std::pair(out::kCtrl, 0u));
    const size_t set = io.first(out::kCtrl, 0xa07u), run = io.first(out::kCtrl, 0x80000a07u);
    assert(set < run);
    for (uint32_t at : {0x04u, 0x08u, 0x0cu, 0x10u, 0x14u, 0x18u, 0x1cu, 0x20u, 0x28u, 0x2cu, 0x34u}) {
        size_t i = 0;
        while (io.writes[i].first != at) ++i;
        assert(i < set);
    }
    assert(io.writes.back() == std::pair(out::kFifo, 0u));
    assert(io.values[0x0c] == 0x4fffb001u && io.values[0x04] == 0x00140035u);
    assert(io.values[0x20] == 39 && io.values[0x34] == 0x80020010u);
    assert(io.values[0x14] == 0x000d0100u); // still muted
    out::unmute(io);
    assert(io.values[0x14] == 0x000d0120u && io.values[0x18] == 0x000d0120u);
}

void ring() {
    dma::Item items[kBlocks];
    const uint64_t samples = 0x1012340000u, at = samples + kRingBytes;
    dma::build(items, at, samples);
    uint64_t next = at, expected = samples;
    for (unsigned turn = 0; turn < 2 * kBlocks; ++turn) {
        assert(!(next & 63));
        auto &item = items[(next - at) / sizeof(dma::Item)];
        assert(item.source == expected && item.destination == 0xc040094038u);
        assert((item.count + 1) * 16 == kBlockFrames * kFrameBytes);
        assert(item.control == 0x00045440u);
        assert(item.control_high == 0x840381c0u); // valid, interrupt, bursts of four, not last
        next = item.next;
        expected = samples + (expected - samples + kBlockFrames * kFrameBytes) % kRingBytes;
    }
    assert(next == at);

    assert(dma::rearm(items) == 0);
    items[7].control_high &= ~dma::kValid;
    items[0].control_high &= ~dma::kValid;
    assert(dma::rearm(items) == 2 && items[7].control_high == dma::kControlHigh);

    uint32_t frame = 99;
    const auto low = static_cast<uint32_t>(samples);
    assert(dma::position(low, samples, frame) && frame == 0);
    assert(dma::position(low + 4096, samples, frame) && frame == 1024);
    assert(dma::position(low + kRingBytes, samples, frame) && frame == 0);
    assert(!dma::position(low + kRingBytes + 16, samples, frame) && !dma::position(low - 16, samples, frame));
    assert(dma::position(0x10u, 0x10fffffff0u, frame) && frame == 8);

    assert(wrap_age_ns(0) == 0 && wrap_age_ns(48) == 0 && wrap_age_ns(480) == 10000000u);
}

void controller() {
    Registers io;
    dma::Controller<Registers> c{io};
    assert(!c.reset(sleep_us)); // no controller there
    io.values[dma::kId] = 1;
    assert(!c.reset(sleep_us)); // the reset never ends
    io.on_write = [&](uint32_t at, uint32_t value) {
        if (at == dma::kReset) io.values[at] = 0;
        if (at == dma::kEnable) io.values[at] = value & value >> 8 & 0xffu;
    };
    assert(c.reset(sleep_us));

    io.writes.clear();
    const uint32_t base = 0x300; // channel 2
    assert(c.start(0x1012348000u) && c.busy());
    assert(io.values[base + 0x20] == (0x1du << 11 | 15u) && io.values[base + 0x24] == (2u << 15 | 1u));
    assert(io.values[base + 0x28] == 0x12348000u && io.values[base + 0x2c] == 0x10u);
    assert(io.first(base + dma::kClear, ~0u) < io.first(base + dma::kStatusEnable, dma::kBlockDone | dma::kErrors));
    assert(io.writes.back() == std::pair(dma::kEnable, 0x404u));
    assert(!c.start(0x1012348000u)); // busy

    io.values[base + dma::kStatus] = dma::kBlockDone;
    assert(c.acknowledge() == dma::kBlockDone && io.values[base + dma::kClear] == dma::kBlockDone);
    assert(c.stop(sleep_us) && !c.busy());

    // A channel that does not stop is aborted, and then given up.
    assert(c.start(0x1012348000u));
    io.on_write = [&](uint32_t at, uint32_t) { if (at == dma::kEnable) io.values[at] = 4; };
    io.writes.clear();
    assert(!c.stop(sleep_us) && io.values[dma::kAbort] == 0x404u);
}

void samples() {
    namespace volume = pectin::volume;
    const float mix[] = {1.0f, -1.0f, 0.5f, -0.5f, 2.0f, -2.0f, 0.0f, 1.0f / 32768};
    uint32_t words[5] = {0, 0, 0, 0, 0xdeadbeef};
    const auto *bytes = reinterpret_cast<const uint8_t *>(mix);
    assert(convert(bytes, words, 4, volume::kUnity, volume::kUnity) == volume::kUnity);
    // Left in the low half, right in the high half.
    assert(words[0] == 0x80007fffu && words[1] == 0xc0004000u && words[2] == 0x80007fffu && words[3] == 0x00010000u);
    assert(words[4] == 0xdeadbeefu);
    // Mute fades instead of cutting off, and the next call goes on from there.
    std::vector<float> loud(2 * 300, 1.0f);
    std::vector<uint32_t> out(300);
    bytes = reinterpret_cast<const uint8_t *>(loud.data());
    const uint32_t gain = convert(bytes, out.data(), 100, volume::kUnity, 0);
    assert(gain && gain < volume::kUnity);
    assert(convert(bytes, out.data() + 100, 200, gain, 0) == 0 && out[299] == 0);
    for (size_t i = 1; i < out.size(); ++i) assert((out[i] & 0xffffu) <= (out[i - 1] & 0xffffu));
}

void jack() {
    unsigned reads = 0;
    assert(plugged([&] { ++reads; return true; }, sleep_us) && reads == 16);
    reads = 0;
    assert(!plugged([&] { return ++reads != 9; }, sleep_us) && reads == 9); // a loud left channel
}
} // namespace

int main() {
    clocks();
    output();
    ring();
    controller();
    samples();
    jack();
    std::puts("PASS RP1 audio clocks, output, DMA ring, controller, samples and jack");
}
