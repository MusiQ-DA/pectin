// SPDX-License-Identifier: MIT
#include "boot_logo.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
using namespace pectin;

int main(int, char **argv) {
    std::ifstream file(argv[1], std::ios::binary);
    const std::vector<uint8_t> logo{std::istreambuf_iterator<char>(file), {}};
    assert(logo.size() > 8);
    constexpr uint32_t black = 0xff000000u, guard = 0x12345678u;
    // Landscape through the MOP, and the portrait panel without it.
    for (const auto &[w, h] : {std::pair{1280u, 720u}, std::pair{720u, 1280u}}) {
        const uint32_t stride = w + 16u;
        std::vector<uint32_t> frame(size_t(stride) * h, guard);
        assert(boot_logo::draw(logo.data(), logo.size(), frame.data(), w, h, stride));
        uint32_t left = w, right = 0, top = h, bottom = 0;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < stride; ++x) {
                const auto p = frame[size_t(y) * stride + x];
                if (x >= w) { assert(p == guard); continue; }
                assert(p >> 24 == 255);
                if (p == black) continue;
                left = std::min(left, x); right = std::max(right, x);
                top = std::min(top, y); bottom = std::max(bottom, y);
            }
        assert(left >= (w - 336) / 2 && right < (w + 336) / 2 && right > left + 100);
        assert(top >= (h - 224) / 2 && bottom < (h + 224) / 2 && bottom > top + 20);
    }
    std::vector<uint32_t> frame(1280 * 720);
    const auto draw = [&](const std::vector<uint8_t> &d, uint32_t w = 1280, uint32_t h = 720) {
        return boot_logo::draw(d.data(), d.size(), frame.data(), w, h, w);
    };
    assert(!draw(logo, 320, 240) && !draw({}) && !draw({1, 0, 1, 0}));
    assert(!draw({logo.begin(), logo.begin() + 100}) && !draw({logo.begin(), logo.end() - 101}));
    // One color, 2 x 1 pixels: right, too long, an unknown color, too short.
    std::vector<uint8_t> tiny{2, 0, 1, 0, 1, 0, 0, 0, 1, 2, 3, 255, 2, 0, 0};
    assert(draw(tiny, 2, 1) && frame[0] == 0xff030201u && frame[1] == 0xff030201u);
    auto bad = tiny; bad[12] = 3; assert(!draw(bad, 2, 1));
    bad = tiny; bad[13] = 1; assert(!draw(bad, 2, 1));
    bad = tiny; bad[12] = 1; assert(!draw(bad, 2, 1));
    puts("boot logo: ok");
}
