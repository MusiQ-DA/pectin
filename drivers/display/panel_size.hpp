#pragma once
/* A display's visible area as IOMobileFramebufferGetDisplayArea reports it: two
 * binary32 numbers, in inches. For a built-in panel this is the only size that
 * macOS reads. An external display's size comes from `DisplayAttributes`. */

#include <stdint.h>

namespace pectin::panel_size {

/* The kernel may not use FP registers. Rounds down. */
inline constexpr uint32_t float_bits(uint32_t numerator, uint32_t denominator) noexcept {
    if (!numerator || !denominator) return 0u;
    uint64_t mantissa = (uint64_t{numerator} << 31) / denominator;
    int32_t exponent = 127 + 23 - 31;
    while (mantissa >= 1u << 24) { mantissa >>= 1; ++exponent; }
    while (mantissa < 1u << 23) { mantissa <<= 1; --exponent; }
    return static_cast<uint32_t>(exponent) << 23 | (static_cast<uint32_t>(mantissa) & 0x7fffffu);
}

struct Size {
    uint32_t width_mm = 0u;
    uint32_t height_mm = 0u;

    constexpr uint32_t width_inches() const noexcept { return float_bits(width_mm * 10u, 254u); }
    constexpr uint32_t height_inches() const noexcept { return float_bits(height_mm * 10u, 254u); }
};

/* ClockworkPi gives a 5-inch diagonal and 1280x720 square pixels, not the two sides. */
inline constexpr Size kUconsole{111u, 62u};

}  // namespace pectin::panel_size
