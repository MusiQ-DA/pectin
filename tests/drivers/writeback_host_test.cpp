// SPDX-License-Identifier: MIT
// The uConsole's composition: rotation, cursor clipping, register words and buffer states. A small
// model of the HVS and the MOP reads the display list that the driver writes, so that a flip, an
// address or a position that does not fit the others shows up as a wrong picture.
#include "dsi_rp1_regs.hpp"
#include "panel_cwu50.hpp"
#include "writeback.hpp"

#include <cassert>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

using namespace pectin::display;
using namespace pectin::display::writeback;
using scanout::Rect;
namespace scanout_image = pectin::scanout_image;

namespace {

constexpr Size desktop{1280, 720};
constexpr uint64_t desktop_address = 0x123456000, pointer_address = 0x1fffff000;
constexpr unsigned filter = 0x690;

struct Memory {
    std::vector<uint32_t> desktop_pixels, pointer_pixels;
    Size pointer;

    uint32_t read(uint64_t address) const {
        const bool cursor = address >= pointer_address;
        const auto &pixels = cursor ? pointer_pixels : desktop_pixels;
        const uint64_t offset = address - (cursor ? pointer_address : desktop_address);
        assert(!(offset & 3) && offset / 4 < pixels.size());
        return pixels[offset / 4];
    }
};

uint32_t desktop_pixel(uint32_t x, uint32_t y) { return 0xff000000u | (x << 11) | y; }

Memory memory(Size pointer) {
    Memory m{std::vector<uint32_t>(desktop.width * desktop.height), {}, pointer};
    for (uint32_t y = 0; y < desktop.height; ++y)
        for (uint32_t x = 0; x < desktop.width; ++x) m.desktop_pixels[y * desktop.width + x] = desktop_pixel(x, y);
    const uint32_t row = cursor::row_bytes(pointer.width) / 4;
    m.pointer_pixels.assign(row * pointer.height, 0xdeadbeef);
    for (uint32_t y = 0; y < pointer.height; ++y)
        for (uint32_t x = 0; x < pointer.width; ++x) m.pointer_pixels[y * row + x] = 0xff800000u | (x << 8) | y;
    return m;
}

struct Primary {
    uint32_t words[8];
    explicit Primary(bool later) {
        scanout_image::Image image{};
        assert(scanout_image::compose(later, share, desktop.width, desktop.height, desktop_address, 5120,
                                      hvs::context, false, image));
        for (unsigned i = 0; i < 8; ++i) words[i] = image.words[i];
    }
};

// Unscaled planes only: what the HVS puts out, written the way the transposing MOP does.
std::vector<uint32_t> model(const List &list, const Memory &m) {
    std::vector<uint32_t> composed(desktop.width * desktop.height), panel(composed.size());
    unsigned at = 0, planes = 0;
    while (!(list.words[at] & hvs::end)) {
        const uint32_t *w = list.words + at;
        assert((w[0] & (1u << 30)) && (w[0] & hvs::unity));
        const uint32_t left = w[1] & 0x1fff, top = (w[1] >> 16) & 0x1fff;
        const uint32_t width = (w[3] & 0x1fff) + 1, height = ((w[3] >> 16) & 0x1fff) + 1, pitch = w[7] & 0x1ffff;
        const uint64_t base = (uint64_t(w[5] & 0xff) << 32) | w[6];
        const bool upwards = w[5] >> 31, backwards = w[1] & 0x8000;
        assert(left + width <= desktop.width && top + height <= desktop.height);
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
                const uint64_t line = upwards ? base - uint64_t(y) * pitch : base + uint64_t(y) * pitch;
                composed[(top + y) * desktop.width + left + x] = m.read(line + 4 * (backwards ? width - 1 - x : x));
            }
        const uint32_t next = (w[0] >> 24) & 63;
        assert(next == 9 && w[next - 1] == hvs::end);
        at += next;
        assert(++planes <= 2);
    }
    assert(at == list.size);
    for (uint32_t y = 0; y < desktop.height; ++y)
        for (uint32_t x = 0; x < desktop.width; ++x) panel[x * desktop.height + y] = composed[y * desktop.width + x];
    return panel;
}

void rotation() {
    // The desktop's top left corner is at the top right of a panel whose right edge points up.
    static_assert(panel_turn == Turn::clockwise);
    static_assert(turned(Point{0, 0}, desktop, Turn::clockwise) == Point{719, 0});
    static_assert(turned(Point{1279, 0}, desktop, Turn::clockwise) == Point{719, 1279});
    static_assert(turned(Point{1279, 719}, desktop, Turn::clockwise) == Point{0, 1279});
    static_assert(turned(Point{0, 719}, desktop, Turn::clockwise) == Point{0, 0});
    static_assert(turned(Point{0, 0}, desktop, Turn::counterclockwise) == Point{0, 1279});
    static_assert(turned(Point{1279, 0}, desktop, Turn::counterclockwise) == Point{0, 0});
    static_assert(turned(desktop).width == 720 && turned(desktop).height == 1280);
    for (auto turn : {Turn::clockwise, Turn::counterclockwise}) {
        const Rect r{10, 20, 30, 40};
        const auto back = mirrored(mirrored(r, desktop, turn), desktop, turn);
        assert(back.x == r.x && back.y == r.y && back.width == r.width && back.height == r.height);
    }
    const auto up = mirrored({10, 20, 30, 40}, desktop, Turn::clockwise);
    assert(up.x == 10 && up.y == 660);
    assert(!mirrored({0, INT32_MIN, 1, 1}, desktop, Turn::clockwise).width);
    assert(!mirrored({INT32_MIN, 0, 1, 1}, desktop, Turn::counterclockwise).width);

    const auto timing = pectin::dsi::turnedTiming(pectin::panel_cwu50::kTiming);
    assert(timing.width == 1280 && timing.height == 720);
    assert(timing.hsync_start == 1288 && timing.hsync_end == 1290 && timing.htotal == 1306);
    assert(timing.vsync_start == 750 && timing.vsync_end == 765 && timing.vtotal == 780);
    assert(pectin::dsi::refreshMilliHz(timing) == pectin::dsi::refreshMilliHz(pectin::panel_cwu50::kTiming));
    puts("PASS rotation of points, rectangles and the panel's timing");
}

void pictures() {
    const Size image{32, 48};
    const auto m = memory(image);
    const int w = int(image.width), h = int(image.height);
    const Rect places[] = {
        {600, 300, w, h},                             // free
        {0, 0, w, h}, {1280 - w, 720 - h, w, h},      // in the corners, not clipped
        {-7, 300, w, h}, {600, -9, w, h},             // left, top
        {1280 - 5, 300, w, h}, {600, 720 - 11, w, h}, // right, bottom
        {-31, -47, w, h}, {1279, 719, w, h},          // one pixel left
        {1279, -47, w, h}, {-31, 719, w, h},
        {-w, 10, w, h}, {10, -h, w, h}, {1280, 10, w, h}, {10, 720, w, h}, // gone
        {-40000, 10, w, h}, {10, 2000000000, w, h}, {0, 0, 0, 0},
    };
    for (bool later : {false, true}) {
        const Primary primary(later);
        for (auto turn : {Turn::clockwise, Turn::counterclockwise}) {
            for (const Rect &place : places) {
                const cursor::Snapshot pointer{nullptr, place, w, h};
                const auto panel = model(compose({primary.words, {}, {}, pointer, pointer_address, desktop, filter}, turn), m);
                for (uint32_t y = 0; y < desktop.height; ++y)
                    for (uint32_t x = 0; x < desktop.width; ++x) {
                        const int64_t cx = int64_t(x) - place.x, cy = int64_t(y) - place.y;
                        const bool on = cx >= 0 && cy >= 0 && cx < place.width && cy < place.height;
                        const uint32_t expected = on ? 0xff800000u | uint32_t(cx) << 8 | uint32_t(cy) : desktop_pixel(x, y);
                        const auto p = turned(Point{x, y}, desktop, turn);
                        assert(panel[p.y * desktop.height + p.x] == expected);
                    }
            }
        }
    }
    puts("PASS desktop and cursor arrive upright, at every edge, for both directions and steppings");
}

void scaled() {
    const Primary primary(true);
    // A cursor of 64x64 shown at 128x128, 28 lines below the end of the screen: 100 lines of output.
    const cursor::Snapshot low{nullptr, {100, 620, 128, 128}, 64, 64};
    const auto list = compose({primary.words, {}, {}, low, pointer_address, desktop, filter}, Turn::clockwise);
    const uint32_t *w = list.words + 9;
    assert(!(w[0] & hvs::unity) && w[1] == 100);              // at the top of the mirrored picture
    assert(w[3] == (99u << 16 | 127));
    // The mirrored image lost 28 lines at its start, 14 of the source. The filter may begin one line early.
    const uint32_t lines = (w[4] >> 16) + 1;
    assert(lines == 50 || lines == 51);
    const uint64_t address = (uint64_t(w[6] & 0xff) << 32) | w[7];
    assert((w[6] >> 31) && address == pointer_address + uint64_t(lines - 1) * cursor::row_bytes(64));
    assert(list.size <= 2 * hvs::Plane::limit);

    // The same cursor over the top edge keeps its last lines, and the plane reaches the bottom.
    const cursor::Snapshot high{nullptr, {100, -28, 128, 128}, 64, 64};
    const auto top = compose({primary.words, {}, {}, high, pointer_address, desktop, filter}, Turn::clockwise);
    const uint32_t *t = top.words + 9;
    assert(t[1] == (620u << 16 | 100) && t[3] == (99u << 16 | 127));
    assert(((uint64_t(t[6] & 0xff) << 32) | t[7]) == pointer_address + 63 * cursor::row_bytes(64));

    // A desktop that the HVS scales, and one with borders.
    const Raster small{1024, 576, 4096};
    const cursor::Snapshot none{};
    const auto scaled = compose({primary.words, small, {}, none, 0, desktop, filter}, Turn::clockwise);
    assert(scaled.words[3] == (719u << 16 | 1279) && scaled.words[4] == (575u << 16 | 1023));
    assert(((uint64_t(scaled.words[6] & 0xff) << 32) | scaled.words[7]) == desktop_address + 575 * 4096);
    assert((scaled.words[6] >> 31) && scaled.words[8] == 4096);
    const auto inset = compose({primary.words, {}, {40, 20, 1200, 680}, none, 0, desktop, filter}, Turn::clockwise);
    assert(inset.words[1] == (20u << 16 | 40) && inset.words[3] == (679u << 16 | 1199));
    assert(((uint64_t(inset.words[6] & 0xff) << 32) | inset.words[7]) == desktop_address + 719 * 5120);

    // Everything scaled still fits in a display list slot, with the final end marker.
    const cursor::Snapshot big{nullptr, {-10, -10, 200, 200}, 64, 64};
    const auto longest = compose({primary.words, small, {}, big, pointer_address, desktop, filter}, Turn::clockwise);
    assert(longest.size + 1 <= 0x30 && longest.words[longest.size] == hvs::end);
    puts("PASS scaled planes begin at the right line of the source");
}

struct Region {
    std::map<uint32_t, uint32_t> words;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    unsigned busy_reads = 0;
    uint32_t rd32(uint32_t offset) {
        if (busy_reads && offset == reg::control) return --busy_reads ? words[offset] | bit::busy : words[offset] &= ~bit::busy;
        return words[offset];
    }
    void wr32(uint32_t offset, uint32_t value) {
        words[offset] = value;
        writes.push_back({offset, value});
    }
};

void registers() {
    static_assert(start_word == 0x000f1d45);
    static_assert(size_word(desktop) == (719u << 16 | 1279));
    static_assert(channel_word(desktop) == (0x80008000u | 1279u << 16 | 719));
    static_assert(quiet_word(start_word) == 0x000f1d40 && quiet_word(bit::abort) == 0);
    static_assert(valid({0x1000, 2880}, desktop) && !valid({0x1000, 2888}, desktop) && !valid({0x1008, 2880}, desktop));
    static_assert(!valid({0, 2880}, desktop) && !valid({0x1000, 2864}, desktop));
    static_assert(!valid({0x1000, 2880}, {1936, 720}) && !valid({(1ull << 40) - 4096, 2880}, desktop));

    List list{};
    list.words[0] = 1;
    list.words[1] = hvs::end;
    list.size = 1;
    for (bool later : {false, true}) {
        Region hvs, mop;
        unsigned fences = 0;
        const uint32_t base = later ? 0x180 : 0x70;
        hvs.words[base + 4] = 1;
        start(hvs, mop, later, 0x600, list, desktop, {0x1234567000, 2880}, [&] {
            // The list is in place before the channel, and everything else before the MOP starts.
            if (!fences++) assert(hvs.writes.size() == 2 && mop.writes.empty());
            else assert(hvs.writes.size() == 6 && mop.writes.size() == 4);
        });
        const std::vector<std::pair<uint32_t, uint32_t>> expected{
            {0x5800, 1}, {0x5804, hvs::end},
            {later ? 0x190u : 0x7cu, 0x600}, {base, channel_reset}, {base + 4, channel_background},
            {base, channel_word(desktop)}};
        assert(fences == 2 && hvs.writes == expected);
        const std::vector<std::pair<uint32_t, uint32_t>> target{
            {0, 0x34567000}, {0x24, 0x12}, {4, 2880}, {8, size_word(desktop)}, {0xc, start_word}};
        assert(mop.writes == target);

        // An idle block is not aborted, but its channel is turned off.
        mop.writes.clear();
        hvs.writes.clear();
        mop.words[reg::control] = 0;
        assert(stop(hvs, mop, later, [] {}));
        assert(mop.writes.empty() && hvs.writes.size() == 2 && !(hvs.words[base] & channel_enable));
        mop.words[reg::control] = bit::busy;
        mop.busy_reads = 5;
        assert(stop(hvs, mop, later, [] {}) && mop.writes.size() == 1 && mop.writes[0].second == bit::abort);
        // It never ends: give up after a while and say so.
        mop.busy_reads = 1000000;
        unsigned pauses = 0;
        assert(!stop(hvs, mop, later, [&] { ++pauses; }) && pauses == 100);

        Region fresh;
        prepare(fresh, later);
        assert(fresh.writes.size() == 6 && fresh.words[0x20] == 0x802000f0 && fresh.words[later ? 0x194 : 0x80] == 0x0f000000);
        Region running;
        running.words[0x20] = 0x80000000;
        prepare(running, later);
        assert(running.writes.size() == 5 && running.words[0x20] == 0x80000000);
    }
    puts("PASS register words and their order");
}

void states() {
    Outputs outputs;
    unsigned scanned = 0; // by the panel
    assert(outputs.front() == 0 && outputs.back() == 1 && outputs.writable());
    for (unsigned i = 0; i < 5; ++i) {
        const unsigned written = outputs.back();
        assert(written != scanned);
        outputs.shown();
        assert(!outputs.writable() && outputs.front() == written);
        scanned = written;
        outputs.taken();
        assert(outputs.writable() && outputs.back() != scanned);
    }
    // A failed composition does not change which buffer comes next.
    assert(outputs.back() == (scanned ^ 1));

    Requests requests;
    assert(!requests.take().picture);
    requests.add(true);
    for (unsigned i = 0; i < 1000; ++i) requests.add(false);
    const auto all = requests.take();
    assert(all.picture && all.pointer_image && !requests.picture && !requests.pointer_image);

    Failures failures;
    for (unsigned i = 0; i < 3; ++i) {
        assert(!failures.rest());
        failures.record(false);
    }
    assert(failures.rest());
    failures.record(false);
    assert(failures.rest());
    failures.record(true);
    assert(!failures.rest());
    puts("PASS buffers, requests and failures");
}

void corners() {
    const cursor::Snapshot none{};
    for (auto turn : {Turn::clockwise, Turn::counterclockwise}) {
        auto m = memory({1, 1});
        for (unsigned i = 0; i < 4; ++i) {
            const auto p = corner(i, desktop);
            m.desktop_pixels[p.y * desktop.width + p.x] = corner_colors[i];
        }
        const Primary primary(true);
        auto panel = model(compose({primary.words, {}, {}, none, 0, desktop, filter}, turn), m);
        const auto read = [&](Point p) { return panel[p.y * desktop.height + p.x]; };
        assert(right_corners(desktop, turn, read) == 15);
        assert(right_corners(desktop, turn == Turn::clockwise ? Turn::counterclockwise : Turn::clockwise, read) != 15);
        panel.assign(panel.size(), 0);
        assert(right_corners(desktop, turn, read) == 0);
    }
    puts("PASS a buffer that was not written or was turned the other way is noticed");
}

} // namespace

int main() {
    rotation();
    pictures();
    scaled();
    registers();
    states();
    corners();
}
