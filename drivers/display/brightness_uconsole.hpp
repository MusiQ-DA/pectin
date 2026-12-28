#pragma once
/* uConsole panel brightness as a USB Monitor Control HID device.
 *
 * macOS drives the brightness of an external display through BrightnessControl's
 * standard HID back end: a device with usage 0x80/0x01 and a feature element
 * 0x82/0x10 whose container ID equals the framebuffer's DisplayContainerID.
 * The first half of this header is pure and host-tested: the report descriptor
 * and the mapping between its nits and the OCP8178 levels.
 */

#include "backlight_ocp8178.hpp"

#include <stddef.h>
#include <stdint.h>

namespace pectin::brightness {

/* Nominal scale, not a measurement: no luminance figure for the panel is known.
 * 500 is what QuartzCore assumes for a display that does not state its maximum. */
inline constexpr uint32_t kMaxNits = 500u;
inline constexpr uint32_t kMinNits = 16u; /* level 1 */
/* macOS writes this element in hundredths of a nit. */
inline constexpr uint32_t kUnitsPerNit = 100u;
inline constexpr uint32_t kMaxUnits = kMaxNits * kUnitsPerNit;
inline constexpr uint32_t kMinUnits = kMinNits * kUnitsPerNit;
static_assert(kMaxUnits <= 0xffffu);

inline constexpr uint32_t kFeatureReport = 2u; /* kIOHIDReportTypeFeature */
inline constexpr size_t kReportBytes = 2u;     /* no report ID */

inline constexpr uint8_t byte_of(uint32_t value, unsigned index) noexcept {
    return static_cast<uint8_t>(value >> (8u * index));
}

inline constexpr uint8_t kReportDescriptor[] = {
    0x05, 0x80,                                     /* Usage Page (Monitor) */
    0x09, 0x01,                                     /* Usage (Monitor Control) */
    0xa1, 0x01,                                     /* Collection (Application) */
    0x05, 0x82,                                     /*   Usage Page (VESA Virtual Controls) */
    0x09, 0x10,                                     /*   Usage (Brightness) */
    /* Four-byte items: HID limits are signed and the maximum needs 17 bits. */
    0x17, byte_of(kMinUnits, 0), byte_of(kMinUnits, 1), byte_of(kMinUnits, 2), byte_of(kMinUnits, 3),
    0x27, byte_of(kMaxUnits, 0), byte_of(kMaxUnits, 1), byte_of(kMaxUnits, 2), byte_of(kMaxUnits, 3),
    0x36, byte_of(kMinNits, 0), byte_of(kMinNits, 1), /* Physical Minimum */
    0x46, byte_of(kMaxNits, 0), byte_of(kMaxNits, 1), /* Physical Maximum */
    0x55, 0x00,                                     /*   Unit Exponent (0) */
    0x75, 0x10,                                     /*   Report Size (16) */
    0x95, 0x01,                                     /*   Report Count (1) */
    0xb1, 0x02,                                     /*   Feature (Data, Variable, Absolute) */
    0xc0,                                           /* End Collection */
};

/* Level 0 switches the backlight off. Only blanking uses it, so the slider and
 * the brightness keys always leave a readable picture. */
inline constexpr uint32_t units_for_level(uint32_t level) noexcept {
    if (level < 1u) level = 1u;
    if (level > backlight::kMaxLevel) level = backlight::kMaxLevel;
    constexpr uint32_t top = backlight::kLevelTable[backlight::kMaxLevel];
    return (kMaxUnits * backlight::kLevelTable[level] + top / 2u) / top;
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

inline constexpr uint32_t decode_report(const uint8_t (&report)[kReportBytes]) noexcept {
    return static_cast<uint32_t>(report[0]) | (static_cast<uint32_t>(report[1]) << 8);
}

inline constexpr void encode_report(uint32_t units, uint8_t (&report)[kReportBytes]) noexcept {
    report[0] = byte_of(units, 0);
    report[1] = byte_of(units, 1);
}

/* Keeps the user's level while the display is blanked. */
struct Level {
    uint8_t user = 0u; /* 0: not known yet */
    bool blanked = false;

    constexpr uint32_t output() const noexcept { return blanked ? 0u : user; }
};

/* Publish the HID device. Does nothing on boards other than the uConsole. */
void start() noexcept;
/* Switch the backlight off, or back on at the user's level. */
void set_blanked(bool blanked) noexcept;

}  // namespace pectin::brightness
