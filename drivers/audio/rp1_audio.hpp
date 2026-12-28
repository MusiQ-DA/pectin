#pragma once

#include "volume.hpp"

#include <stddef.h>
#include <stdint.h>

/* RP1's stereo PWM audio output, the DMA channel that feeds it and their clocks.
 * No kernel dependency, so the host tests can check values and write order.
 *
 * Independent implementation. Register facts and the operating point were checked
 * against raspberrypi/linux rpi-6.12.y: sound/soc/raspberrypi/rp1_aout.c,
 * drivers/dma/dw-axi-dmac, drivers/clk/clk-rp1.c and rp1.dtsi. The clock plan, the
 * DMA block and the pins are in the RP1 Peripherals datasheet (2.5.4, 3.1.1, 9). */
namespace pectin::rp1_audio {

inline constexpr uint32_t kRate = 48000u;       /* the only rate the filter is made for */
inline constexpr uint32_t kFrameBytes = 4u;     /* 16-bit left, then right */
inline constexpr uint32_t kBlocks = 8u;
inline constexpr uint32_t kBlockFrames = 1024u; /* one interrupt per 21 ms */
inline constexpr uint32_t kRingFrames = kBlocks * kBlockFrames;
inline constexpr uint32_t kRingBytes = kRingFrames * kFrameBytes;

/* ---- Clocks, relative to RP1's clock manager ---- */
namespace clock {
inline constexpr uint64_t kOffset = 0x18000u;
inline constexpr uint32_t kDmaCtrl = 0x44u, kDmaDiv = 0x48u;
inline constexpr uint32_t kOutCtrl = 0xa4u, kOutDiv = 0xa8u;
inline constexpr uint32_t kSysPrimary = 0x8010u; /* read only here: the display depends on it */
inline constexpr uint32_t kPllCs = 0xc000u, kPllPower = 0xc004u, kPllInt = 0xc008u,
                          kPllFrac = 0xc00cu, kPllSecondary = 0xc014u;
inline constexpr uint32_t kEnable = 1u << 11, kAuxShift = 5u, kSourceMask = 0x3ffu, kUseAux = 1u;
inline constexpr uint32_t kLock = 1u << 31, kAllDown = 0x3fu, kPhaseEnable = 1u << 4;
inline constexpr uint32_t kDividerReset = 1u << 16, kDividerMask = 0x1f00u;

inline constexpr uint64_t kCrystalHz = 50000000u, kVcoHz = 1536000000u;
inline constexpr uint32_t kSecondaryDivider = 10u;
/* 48 kHz x 40 (oversampling) x 80 (two-sided 40-level PWM) */
static_assert(kVcoHz / kSecondaryDivider == uint64_t{kRate} * 40u * 80u);

inline constexpr uint32_t kMultiplier = static_cast<uint32_t>(kVcoHz / kCrystalHz);
inline constexpr uint32_t kFraction =
    static_cast<uint32_t>((((kVcoHz % kCrystalHz) << 24) + kCrystalHz / 2u) / kCrystalHz);

template <class IO>
void select(IO &io, uint32_t ctrl, uint32_t div, uint32_t aux) noexcept {
    const uint32_t old = io.rd32(ctrl) & ~kEnable;
    io.wr32(ctrl, old);
    io.wr32(div, 1u);
    io.wr32(ctrl, (old & ~kSourceMask) | aux << kAuxShift | kUseAux | kEnable);
}

/* Only the audio PLL is programmed, and only if it does not run at the right rate. */
template <class IO, class Sleep>
bool start(IO &io, Sleep sleep_us) noexcept {
    io.wr32(kOutCtrl, io.rd32(kOutCtrl) & ~kEnable);
    if (!(io.rd32(kPllCs) & kLock) || io.rd32(kPllInt) != kMultiplier || io.rd32(kPllFrac) != kFraction) {
        io.wr32(kPllPower, kAllDown);
        io.wr32(kPllCs, 1u); /* reference divider */
        io.wr32(kPllInt, kMultiplier);
        io.wr32(kPllFrac, kFraction);
        io.wr32(kPllPower, 0u);
        for (unsigned i = 0u; !(io.rd32(kPllCs) & kLock); ++i) {
            if (i == 100u) return false;
            sleep_us(1000u);
        }
    }
    const uint32_t secondary = (io.rd32(kPllSecondary) & ~(kDividerMask | kDividerReset)) | kSecondaryDivider << 8;
    io.wr32(kPllSecondary, secondary | kDividerReset);
    sleep_us(1u);
    io.wr32(kPllSecondary, secondary);
    select(io, kOutCtrl, kOutDiv, 1u); /* the secondary output of the audio PLL */

    /* The DMA controller runs from half the system PLL's primary output, at 100 MHz.
     * If neither runs, use the crystal rather than touch a register that the
     * display's pixel clock depends on. Audio needs 0.2 MB/s. */
    if (!(io.rd32(kDmaCtrl) & kEnable))
        select(io, kDmaCtrl, kDmaDiv, (io.rd32(kSysPrimary) & kPhaseEnable) ? 0u : 2u);
    return true;
}
} // namespace clock

/* ---- The output block ---- */
namespace out {
inline constexpr uint64_t kOffset = 0x94000u;
inline constexpr uint64_t kDmaAddress = 0xc040000000u + kOffset + 0x38u; /* the FIFO, on RP1's bus */
inline constexpr uint32_t kCtrl = 0x00u, kFifoCtrl = 0x34u, kFifo = 0x38u;
/* One register each for left and right. */
inline constexpr uint32_t kModulator[2] = {0x04u, 0x08u}, kClamp[2] = {0x0cu, 0x10u}, kMute[2] = {0x14u, 0x18u},
                          kPwmCtrl[2] = {0x1cu, 0x28u}, kPwmRange[2] = {0x20u, 0x2cu};

inline constexpr uint32_t kRun = 1u << 31, kSwap = 1u << 2, kBoth = 3u;
inline constexpr uint32_t kUnmute = 1u << 5;
inline constexpr uint32_t kRequests = 1u << 31;

inline constexpr uint32_t kLevels = 40u;
/* Full scale leaves the filter at 40/64 of the 16-bit range. */
inline constexpr uint32_t kLimit = 32767u * 40u / 64u;
inline constexpr uint32_t kClampValue = kLimit << 16 | (0x10000u - kLimit);
/* Centre the output, clamp, dither, and quantize to 5 bits and sign. */
inline constexpr uint32_t kModulatorValue = kLevels / 2u << 16 | 1u << 5 | 1u << 4 | 5u;
/* Fade in and out by one step per 13 samples, about 0.3 s. */
inline constexpr uint32_t kFade = 13u << 16 | 1u << 8;
/* Ask for data below half of the 32-word FIFO. */
inline constexpr uint32_t kFifoValue = kRequests | 2u << 16 | 16u;
/* RP1 sends left to GPIO12 and right to GPIO13. The uConsole's schematic (V3.14)
 * has them the other way round: GPIO13 is AUDIO_L. */
inline constexpr uint32_t kCtrlValue = 10u << 8 | kSwap | kBoth;

/* Leaves the output muted: both pins low. */
template <class IO>
void configure(IO &io) noexcept {
    io.wr32(kCtrl, 0u);
    for (unsigned i = 0u; i < 2u; ++i) {
        io.wr32(kClamp[i], kClampValue);
        io.wr32(kPwmCtrl[i], 0u);
        io.wr32(kPwmRange[i], kLevels - 1u);
        io.wr32(kModulator[i], kModulatorValue);
        io.wr32(kMute[i], kFade);
    }
    io.wr32(kFifoCtrl, kFifoValue);
    io.wr32(kCtrl, kCtrlValue);
    (void)io.rd32(kCtrl); /* let it reach the block's clock domain */
    io.wr32(kCtrl, kCtrlValue | kRun);
    (void)io.rd32(kCtrl);
    io.wr32(kFifo, 0u);
}

/* Fade in to the centre level, which then stays between playbacks. */
template <class IO>
void unmute(IO &io) noexcept {
    for (uint32_t mute : kMute) io.wr32(mute, kFade | kUnmute);
    (void)io.rd32(kMute[1]);
}

/* The block repeats its last sample when it runs dry. */
template <class IO>
void silence(IO &io) noexcept { io.wr32(kFifo, 0u); }
} // namespace out

/* ---- The DMA controller, a Synopsys DW_axi_dmac with eight channels ---- */
namespace dma {
inline constexpr uint64_t kOffset = 0x188000u;
inline constexpr uint32_t kRequest = 0x1du; /* the handshake of the output block */
inline constexpr unsigned kChannels = 8u, kChannel = 2u;

inline constexpr uint32_t kId = 0x00u, kConfig = 0x10u, kEnable = 0x18u, kAbort = 0x1cu, kReset = 0x58u;
inline constexpr uint32_t channel(unsigned n) noexcept { return 0x100u * (n + 1u); }
inline constexpr uint32_t kSource = 0x00u, kChannelConfig = 0x20u, kList = 0x28u, kStatusEnable = 0x80u,
                          kStatus = 0x88u, kSignalEnable = 0x90u, kClear = 0x98u;

inline constexpr uint32_t kBlockDone = 1u << 0;
inline constexpr uint32_t kErrors = 0x003f7fe0u; /* bits 5 to 14 and 16 to 21 */

/* A linked list item. The controller fetches it, and writes back the second half. */
struct Item {
    uint64_t source, destination;
    uint32_t count, count_high;
    uint64_t next;
    uint32_t control, control_high;
    uint32_t written_back[6];
};
static_assert(sizeof(Item) == 64u && offsetof(Item, control) == 32u);

inline constexpr uint32_t kValid = 1u << 31, kInterruptOnDone = 1u << 26;
/* 128-bit reads of increasing addresses, 32-bit writes to one address, four at a time. */
inline constexpr uint32_t kControl = 1u << 18 | 1u << 14 | 2u << 11 | 4u << 8 | 1u << 6;
/* This channel's buffer holds four beats: do not read more at once. */
inline constexpr uint32_t kControlHigh = kValid | kInterruptOnDone | 3u << 16 | 1u << 15 | 3u << 7 | 1u << 6;

/* A ring without an end. The controller marks each finished item invalid, and
 * rearm() makes it valid again long before its next turn. So playback does not
 * wait for the interrupt handler, unlike with one transfer per period. */
inline void build(Item (&items)[kBlocks], uint64_t items_at, uint64_t samples_at) noexcept {
    for (uint32_t i = 0u; i < kBlocks; ++i) {
        items[i] = {};
        items[i].source = samples_at + uint64_t{i} * kBlockFrames * kFrameBytes;
        items[i].destination = out::kDmaAddress;
        items[i].count = kBlockFrames * kFrameBytes / 16u - 1u;
        items[i].next = items_at + uint64_t{(i + 1u) % kBlocks} * sizeof(Item);
        items[i].control = kControl;
        items[i].control_high = kControlHigh;
    }
}

inline uint32_t rearm(volatile Item (&items)[kBlocks]) noexcept {
    uint32_t finished = 0u;
    for (auto &item : items) {
        if (item.control_high & kValid) continue;
        item.control_high = kControlHigh;
        ++finished;
    }
    return finished;
}

/* The frame that the controller reads next. Only the low address word changes. */
constexpr bool position(uint32_t source, uint64_t samples_at, uint32_t &frame) noexcept {
    const uint32_t bytes = source - static_cast<uint32_t>(samples_at);
    if (bytes > kRingBytes) return false;
    frame = bytes % kRingBytes / kFrameBytes;
    return true;
}

template <class IO>
struct Controller {
    IO &io;
    static constexpr uint32_t base = channel(kChannel);

    bool busy() const noexcept { return (io.rd32(kEnable) & (1u << kChannel)) != 0u; }

    /* Nothing else in Pectin uses this controller. */
    template <class Sleep>
    bool reset(Sleep sleep_us) noexcept {
        const uint32_t id = io.rd32(kId);
        if (!id || id == 0xffffffffu) return false;
        io.wr32(kReset, 1u);
        for (unsigned i = 0u; io.rd32(kReset) & 1u; ++i) {
            if (i == 100u) return false;
            sleep_us(10u);
        }
        for (unsigned i = 0u; i < kChannels; ++i) io.wr32(channel(i) + kStatusEnable, 0u);
        return true;
    }

    bool start(uint64_t items_at) noexcept {
        if (busy()) return false;
        io.wr32(kConfig, 3u); /* the controller and its interrupt */
        io.wr32(base + kChannelConfig, kRequest << 11 | 3u << 2 | 3u); /* both ends follow the list */
        io.wr32(base + kChannelConfig + 4u, kChannel << 15 | 1u);      /* memory to peripheral */
        io.wr32(base + kList, static_cast<uint32_t>(items_at));
        io.wr32(base + kList + 4u, static_cast<uint32_t>(items_at >> 32));
        io.wr32(base + kClear, 0xffffffffu);
        io.wr32(base + kSignalEnable, kBlockDone | kErrors);
        io.wr32(base + kStatusEnable, kBlockDone | kErrors);
        io.wr32(kEnable, 0x101u << kChannel);
        return true;
    }

    /* Read back, so that the interrupt line is down before RP1 looks at it again. */
    uint32_t acknowledge() noexcept {
        const uint32_t status = io.rd32(base + kStatus);
        io.wr32(base + kClear, status);
        (void)io.rd32(base + kStatus);
        return status;
    }

    template <class Sleep>
    bool stop(Sleep sleep_us) noexcept {
        io.wr32(base + kStatusEnable, 0u);
        io.wr32(kEnable, 0x100u << kChannel);
        for (unsigned i = 0u; busy(); ++i) {
            if (i == 50u) io.wr32(kAbort, 0x101u << kChannel);
            if (i == 100u) return false;
            sleep_us(100u);
        }
        (void)acknowledge();
        return true;
    }
};
} // namespace dma

/* Convert CoreAudio's mix, stereo binary32, into words of the ring. Returns the gain
 * at the end, for the next call to go on from. */
inline uint32_t convert(const uint8_t *mix, uint32_t *ring, uint32_t frames, uint32_t gain, uint32_t target) noexcept {
    for (uint32_t frame = 0u; frame < frames; ++frame) {
        gain = volume::approach(gain, target);
        uint32_t word[2];
        for (uint32_t i = 0u; i < 8u; ++i)
            reinterpret_cast<uint8_t *>(word)[i] = mix[frame * 8u + i];
        ring[frame] = (static_cast<uint32_t>(volume::to_pcm(word[1], gain, 16u)) << 16) |
                      (static_cast<uint32_t>(volume::to_pcm(word[0], gain, 16u)) & 0xffffu);
    }
    return gain;
}

/* The jack's contact pulls the pin to the left channel while nothing is plugged in, so
 * loud sound can read as high now and then. A plug leaves only the pull-up: always high. */
template <class Read, class Sleep>
bool plugged(Read read, Sleep sleep_us) noexcept {
    for (unsigned i = 0u; i < 16u; ++i) {
        if (!read()) return false;
        sleep_us(2000u);
    }
    return true;
}

/* How long ago the ring wrapped, for a handler that sees it at this frame. The
 * position moves in steps of 16 frames, so small values mean "just now". */
constexpr uint64_t wrap_age_ns(uint32_t frame) noexcept {
    return frame < 64u ? 0u : uint64_t{frame} * 1000000000u / kRate;
}

} // namespace pectin::rp1_audio
