#pragma once
/* OCP8178 EasyScale 1-wire backlight on RP1 GPIO9 (ClockworkPi uConsole).
 *
 * Ten brightness levels are sent as a two-byte EasyScale frame (0x72 and a
 * 5-bit level code). Timing and level table follow the ClockworkPi ocp8178
 * backlight reference: bits are 10/50 us wide, and entering one-wire mode
 * needs a shutdown/re-detect pulse. Pure freestanding header with a Bus
 * callback (`set(bool high)`) and DelayUs callback for host tests.
 */

#include <stdint.h>

namespace pectin::backlight {

inline constexpr uint32_t kMaxLevel = 9u;
inline constexpr uint32_t kDefaultLevel = 5u;
inline constexpr uint8_t kFrameAddress = 0x72u;
inline constexpr uint8_t kLevelTable[kMaxLevel + 1u] = {
    0u, 1u, 4u, 8u, 12u, 16u, 20u, 24u, 28u, 31u,
};

inline constexpr uint32_t kShutdownUs = 3000u;
inline constexpr uint32_t kDetectUs = 200u;
inline constexpr uint32_t kDetectTimeUs = 500u;
inline constexpr uint32_t kDetectWindowUs = 1000u;
inline constexpr uint32_t kStartUs = 10u;
inline constexpr uint32_t kEndUs = 10u;
inline constexpr uint32_t kLowBitHighUs = 10u;
inline constexpr uint32_t kLowBitLowUs = 50u;
inline constexpr uint32_t kHighBitHighUs = 50u;
inline constexpr uint32_t kHighBitLowUs = 10u;

/* Map a 0..1 fixed-point 16.16 brightness to 0..9, rounding to nearest. */
inline constexpr uint32_t levelFromFixed(uint32_t fixed_16_16) noexcept {
    if (fixed_16_16 >= 0x10000u) return kMaxLevel;
    const uint32_t level = (fixed_16_16 * kMaxLevel + 0x8000u) / 0x10000u;
    return level > kMaxLevel ? kMaxLevel : level;
}

template <class Bus, class DelayUs>
inline void enterOneWire(Bus &bus, DelayUs &delay) noexcept {
    bus.set(false);
    delay(kShutdownUs);
    bus.set(true);
    delay(kDetectUs);
    bus.set(false);
    delay(kDetectTimeUs);
    bus.set(true);
    delay(kDetectWindowUs);
}

template <class Bus, class DelayUs>
inline void writeBit(Bus &bus, bool bit, DelayUs &delay) noexcept {
    if (bit) {
        bus.set(false);
        delay(kHighBitLowUs);
        bus.set(true);
        delay(kHighBitHighUs);
    } else {
        bus.set(false);
        delay(kLowBitLowUs);
        bus.set(true);
        delay(kLowBitHighUs);
    }
}

template <class Bus, class DelayUs>
inline void writeByte(Bus &bus, uint8_t value, DelayUs &delay) noexcept {
    bus.set(true);
    delay(kStartUs);
    for (int i = 7; i >= 0; --i) {
        writeBit(bus, ((value >> i) & 1u) != 0u, delay);
    }
    bus.set(false);
    delay(kEndUs);
}

/* Send the address byte (0x72) followed by the 5-bit level byte. */
template <class Bus, class DelayUs>
inline void writeFrame(Bus &bus, uint8_t level, DelayUs &delay) noexcept {
    writeByte(bus, kFrameAddress, delay);
    writeByte(bus, static_cast<uint8_t>(level & 0x1fu), delay);
    bus.set(true);
}

/* Cold start or coming back from level 0 needs the re-detect sequence; steady
 * state changes only stream a frame (no visible LED-off flash). */
template <class Bus, class DelayUs>
inline void applyLevel(Bus &bus, uint32_t level, bool &onewire_ready, uint8_t &current,
                       DelayUs &delay) noexcept {
    if (level > kMaxLevel) level = kMaxLevel;
    const uint8_t code = kLevelTable[level];
    if (!onewire_ready || (current == 0u && level != 0u)) {
        enterOneWire(bus, delay);
        writeFrame(bus, code, delay);
        enterOneWire(bus, delay);
        writeFrame(bus, code, delay);
        onewire_ready = true;
    } else {
        writeFrame(bus, code, delay);
    }
    current = static_cast<uint8_t>(level);
}

}  // namespace pectin::backlight
