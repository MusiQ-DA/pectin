#pragma once
/* uConsole panel brightness as macOS's built-in backlight control.
 *
 * BrightnessControl looks for a service with `backlight-control` and reads its range
 * and level from `IODisplayParameters`. It binds that service to the framebuffer whose
 * `external` property is false. The level to show arrives with the frames, in the
 * swap request.
 * The first half of this header is pure and host-tested: the mapping between nits
 * and the OCP8178 levels.
 */

#include "backlight_ocp8178.hpp"

#include <stdint.h>

namespace pectin::brightness {

/* Nominal scale, not a measurement: no luminance figure for the panel is known.
 * 500 is what QuartzCore assumes for a display that does not state its maximum. */
inline constexpr uint32_t kMaxNits = 500u;
inline constexpr uint32_t kMinNits = 16u; /* level 1 */
/* IODisplayParameters states the range and the level in thousandths of a nit. */
inline constexpr uint32_t kUnitsPerNit = 1000u;
inline constexpr uint32_t kMaxUnits = kMaxNits * kUnitsPerNit;
inline constexpr uint32_t kMinUnits = kMinNits * kUnitsPerNit;

/* 16.16 fixed point. The panel shows nothing brighter than SDR white. */
inline constexpr uint32_t kEdrHeadroom = 1u << 16;

/* IOMobileFramebufferSwapSetBrightness of 26B131 sets a flag byte and an unaligned
 * binary64 number of nits in the 0x6e0-byte swap request. */
inline constexpr uint32_t kSwapSize = 0x6e0u;
inline constexpr uint32_t kSwapHasBrightness = 0x354u;
inline constexpr uint32_t kSwapBrightness = 0x35eu;

/* From the bits of a binary64 number of nits. The kernel may not use FP registers. */
inline constexpr uint32_t units_from_double(uint64_t bits) noexcept {
    constexpr uint64_t fraction = (uint64_t{1} << 52) - 1u;
    if (bits >> 63) return 0u;
    const uint32_t exponent = static_cast<uint32_t>(bits >> 52);
    if (exponent == 2047u && (bits & fraction)) return 0u; /* NaN */
    if (exponent >= 1023u + 9u) return kMaxUnits;          /* 512 and up */
    if (exponent < 1023u - 10u) return 0u;
    /* 53 bits of mantissa and 10 of the factor fit. */
    const uint64_t units = (((bits & fraction) | (uint64_t{1} << 52)) * kUnitsPerNit) >> (1075u - exponent);
    return units > kMaxUnits ? kMaxUnits : static_cast<uint32_t>(units);
}

/* False if the swap leaves the brightness as it is. */
inline bool read_swap(const void *swap, uint32_t size, uint32_t &units) noexcept {
    const auto *bytes = static_cast<const uint8_t *>(swap);
    if (!bytes || size != kSwapSize || bytes[kSwapHasBrightness] != 1u) return false;
    uint64_t bits = 0u;
    for (uint32_t i = 0; i < 8u; ++i) bits |= uint64_t{bytes[kSwapBrightness + i]} << (8u * i);
    const uint32_t read = units_from_double(bits);
    if (!read) return false;
    units = read;
    return true;
}

/* Level 0 switches the backlight off. Only blanking uses it, so the slider and
 * the brightness keys always leave a readable picture. */
inline constexpr uint32_t units_for_level(uint32_t level) noexcept {
    if (level < 1u) level = 1u;
    if (level > backlight::kMaxLevel) level = backlight::kMaxLevel;
    constexpr uint32_t top = backlight::kLevelTable[backlight::kMaxLevel];
    return static_cast<uint32_t>((uint64_t{kMaxUnits} * backlight::kLevelTable[level] + top / 2u) / top);
}

inline constexpr uint32_t level_for_units(uint32_t units) noexcept {
    uint32_t best = 1u;
    uint32_t best_distance = ~0u;
    for (uint32_t level = 1u; level <= backlight::kMaxLevel; ++level) {
        const uint32_t at = units_for_level(level);
        const uint32_t distance = at > units ? at - units : units - at;
        if (distance < best_distance) {
            best_distance = distance;
            best = level;
        }
    }
    return best;
}

/* Keeps the user's level while the display is blanked. */
struct Level {
    uint8_t user = 0u; /* 0: not known yet */
    bool blanked = false;

    constexpr uint32_t output() const noexcept { return blanked ? 0u : user; }
};

/* Publish the backlight service. Does nothing on boards other than the uConsole. */
void start() noexcept;
/* Show the brightness of a swap request, if it has one. */
void show(const void *swap, uint32_t size) noexcept;
/* Switch the backlight off, or back on at the user's level. */
void set_blanked(bool blanked) noexcept;
bool blanked() noexcept;
/* The panel is back after a sleep, with its backlight off. */
void panel_woke() noexcept;

}  // namespace pectin::brightness
