#pragma once
/* uConsole panel brightness as macOS's built-in backlight control.
 *
 * BrightnessControl looks for a service with `backlight-control`, reads its range
 * and level from `IODisplayParameters`, and writes `brightness-nits` to it. It binds
 * that service to the framebuffer whose `external` property is false.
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

inline constexpr uint8_t kForceControl = 1u;
/* 16.16 fixed point. The panel shows nothing brighter than SDR white. */
inline constexpr uint32_t kEdrHeadroom = 1u << 16;

/* `brightness-nits` is a signed 16.16 fixed-point number of nits. */
inline constexpr uint32_t units_from_fixed(uint64_t number) noexcept {
    const auto fixed = static_cast<int32_t>(static_cast<uint32_t>(number));
    if (fixed <= 0) return 0u;
    const uint64_t units = (static_cast<uint64_t>(fixed) * kUnitsPerNit) >> 16;
    return units > kMaxUnits ? kMaxUnits : static_cast<uint32_t>(units);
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
/* Switch the backlight off, or back on at the user's level. */
void set_blanked(bool blanked) noexcept;

}  // namespace pectin::brightness
