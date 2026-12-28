// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Decodes platform/bcm2712/pectin.rle, which tools/graphics/boot_logo.swift writes: width, height and
// palette size as 16-bit numbers, 16 unused bits, the BGRA palette, then pairs of a count and a palette
// index that run across rows. A count of zero ends them. Stage 1 draws the same file in kernel/pack.py.
namespace pectin::boot_logo {

/* Clears a frame to black and draws the logo in its center. The stride counts pixels.
 * False: the data is damaged or does not fit. The frame is black then, or has a part of the logo. */
inline bool draw(const uint8_t *data, size_t bytes, uint32_t *pixels,
                 uint32_t width, uint32_t height, uint32_t stride) noexcept {
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) pixels[size_t(y) * stride + x] = 0xff000000u;

    const auto half = [=](size_t at) noexcept { return uint32_t(data[at]) | uint32_t(data[at + 1u]) << 8; };
    if (bytes < 8u) return false;
    const uint32_t w = half(0), h = half(2), colors = half(4);
    size_t at = 8u + size_t(colors) * 4u;
    if (!w || !h || w > width || h > height || at > bytes) return false;

    uint32_t *const origin = pixels + size_t((height - h) / 2u) * stride + (width - w) / 2u;
    const uint32_t total = w * h;
    uint32_t done = 0u;
    for (; at + 1u < bytes && data[at]; at += 2u) {
        const uint32_t count = data[at], index = data[at + 1u];
        if (index >= colors || count > total - done) return false;
        const uint32_t color = half(8u + index * 4u) | half(10u + index * 4u) << 16;
        for (const uint32_t end = done + count; done < end; ++done)
            origin[size_t(done / w) * stride + done % w] = color;
    }
    return done == total;
}

}  // namespace pectin::boot_logo
