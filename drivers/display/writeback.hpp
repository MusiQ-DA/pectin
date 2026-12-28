// SPDX-License-Identifier: MIT
#pragma once

/* Compose a landscape desktop and its cursor with the BCM2712 HVS, and write the
 * picture to memory turned by 90 degrees for a portrait panel.
 *
 * The MOP is the write-back block behind HVS channel 2. It can store columns as
 * rows, which mirrors the picture along its diagonal. The planes are mirrored
 * on one axis before that, and both together are a rotation.
 *
 * No kernel dependencies: geometry, register words and register order only.
 * Registers follow Linux's vc4 driver, see ACKNOWLEDGMENTS.md. */

#include <stdint.h>
#include "board_planes.hpp"
#include "cursor.hpp"
#include "hvs_plane.hpp"
#include "transfer.hpp"

namespace pectin::display::writeback {

// How the picture has to be turned to stand upright on the panel.
enum class Turn : uint8_t { clockwise, counterclockwise };

// The uConsole's panel is mounted with its right edge up. Linux describes it with
// rotation = <90> and turns its console with fbcon=rotate:1, also clockwise.
inline constexpr Turn panel_turn = Turn::clockwise;

struct Size {
    uint32_t width, height;
};
struct Point {
    uint32_t x, y;
    constexpr bool operator==(const Point &) const = default;
};

constexpr Size turned(Size s) noexcept { return {s.height, s.width}; }

// Where a pixel of the desktop ends up on the panel.
constexpr Point turned(Point p, Size desktop, Turn turn) noexcept {
    return turn == Turn::clockwise ? Point{desktop.height - 1 - p.y, p.x}
                                   : Point{p.y, desktop.width - 1 - p.x};
}

// The same rectangle on the mirrored picture that the HVS composes. Empty if it cannot be on it.
constexpr scanout::Rect mirrored(scanout::Rect r, Size desktop, Turn turn) noexcept {
    const bool rows = turn == Turn::clockwise;
    const int64_t start = rows ? int64_t(desktop.height) - r.y - r.height
                               : int64_t(desktop.width) - r.x - r.width;
    if (start != static_cast<int32_t>(start)) return {};
    (rows ? r.y : r.x) = static_cast<int32_t>(start);
    return r;
}

// `plane` was laid out for an image in mirrored order at `base`. Let it read the image that is
// really there. A vertical flip reads upwards from the address of the last line. A horizontal
// flip keeps the address of the leftmost pixel.
constexpr void mirror(hvs::Plane &plane, uint64_t base, Size image, Turn turn) noexcept {
    constexpr uint32_t horizontal_flip = 1u << 15, vertical_flip = 1u << 31;
    if (!plane.size) return;
    const unsigned pointer = hvs::pointer_word(plane.words[0]);
    const uint32_t pitch = plane.words[pointer + 2] & 0x1ffffu;
    const uint32_t columns = (plane.words[pointer - 2] & 0x1fffu) + 1;
    const uint64_t skipped = ((uint64_t(plane.words[pointer] & 0xffu) << 32) | plane.words[pointer + 1]) - base;
    uint64_t row = skipped / pitch, column = skipped % pitch / 4;
    if (turn == Turn::clockwise) {
        row = image.height - 1 - row;
        plane.words[pointer] |= vertical_flip;
    } else {
        column = image.width - columns - column;
        plane.words[1] |= horizontal_flip;
    }
    const uint64_t address = base + row * pitch + column * 4;
    plane.words[pointer] = (plane.words[pointer] & ~0xffu) | uint32_t((address >> 32) & 0xff);
    plane.words[pointer + 1] = uint32_t(address);
}

// The desktop, the cursor over it and an end marker, which `size` does not count.
struct List {
    uint32_t words[2 * hvs::Plane::limit + 1];
    unsigned size = 0;

    // A plane's own end marker stays: its length, which leads to the next plane, includes it.
    constexpr void add(const hvs::Plane &plane) noexcept {
        for (unsigned i = 0; i < plane.size; ++i) words[size + i] = plane.words[i];
        size += plane.size;
        words[size] = hvs::end;
    }
};

// One of the two shares of the HVS's prefetch and line memory. The firmware's HDMI0 list, if
// there is one, is the most likely user of the other.
inline constexpr unsigned share = 1;

struct Scene {
    const uint32_t (&primary)[8]; // the desktop's plane as on HDMI, with the address of its buffer
    Raster layout;                // of a desktop that the HVS scales, empty at the display's own size
    scanout::Rect area;           // for underscan, empty for the whole display
    const cursor::Snapshot &pointer;
    uint64_t pointer_address;
    Size desktop;
    unsigned filter_address;
};

inline List compose(const Scene &s, Turn turn) noexcept {
    List list{};
    // hvs::Desktop centers what does not fill the display, so its layout is its own mirror image.
    hvs::Desktop desktop(s.primary, s.layout, s.desktop.width, s.desktop.height, share, s.filter_address, s.area);
    const Size source = s.layout.width ? Size{s.layout.width, s.layout.height} : s.desktop;
    mirror(desktop, (uint64_t(s.primary[5] & 0xffu) << 32) | s.primary[6], source, turn);
    list.add(desktop);

    // Clip and scale on the mirrored picture: the edge that cuts the cursor changes sides.
    cursor::Snapshot image = s.pointer;
    image.rect = mirrored(image.rect, s.desktop, turn);
    if (image.rect.width <= 0 || image.rect.height <= 0 || image.width <= 0 || image.height <= 0) return list;
    cursor::Plane pointer(image, s.desktop.width, s.desktop.height, s.pointer_address, s.primary[0], share,
                          s.filter_address);
    mirror(pointer, s.pointer_address, {uint32_t(image.width), uint32_t(image.height)}, turn);
    list.add(pointer);
    return list;
}

/* ---- MOP ------------------------------------------------------------------ */

inline constexpr uint64_t mop_base = 0x107c500000;
inline constexpr uint32_t mop_bytes = 0x28;
inline constexpr uint32_t channel = 2;         // the only HVS channel that the MOP takes
inline constexpr uint32_t interrupt = 1u << 1; // of the display interrupt controller

namespace reg {
inline constexpr uint32_t address = 0x00, pitch = 0x04, size = 0x08, control = 0x0c,
                          progress = 0x10, address_high = 0x24;
}

namespace bit {
inline constexpr uint32_t go = 1u << 0, busy = 1u << 1, interrupt = 1u << 2, transpose = 1u << 6,
                          bgra8888 = 13u << 8, // blue in the lowest byte, as in macOS's buffers and the panel's
                          opaque = 1u << 12,   // store alpha as 255
                          abort = 1u << 14, all_bytes = 15u << 16;
}

inline constexpr uint32_t start_word =
    bit::go | bit::interrupt | bit::transpose | bit::bgra8888 | bit::opaque | bit::all_bytes;

// Acknowledges the interrupt. The start and abort bits must not be written back.
constexpr uint32_t quiet_word(uint32_t control) noexcept {
    return control & ~(bit::go | bit::interrupt | bit::abort);
}

// The size before the rotation, minus one.
constexpr uint32_t size_word(Size desktop) noexcept {
    return ((desktop.height - 1) << 16) | (desktop.width - 1);
}

struct Target {
    uint64_t address;
    uint32_t pitch;
};

// The transposing store takes lines of up to 1920 pixels.
constexpr bool valid(Target t, Size desktop) noexcept {
    return desktop.width && desktop.height && desktop.width <= 1920 && desktop.height <= 4088 &&
           t.address && !(t.address & 15) && !(t.pitch & 15) && t.pitch >= turned(desktop).width * 4 &&
           t.address + uint64_t(t.pitch) * turned(desktop).height <= 1ull << 40;
}

/* ---- HVS channel ---------------------------------------------------------- */

inline constexpr uint32_t channel_enable = 1u << 31, channel_reset = 1u << 30, channel_oneshot = 1u << 15;
inline constexpr uint32_t channel_interlace = 1u << 0, channel_background = 1u << 8;

// One frame each time the MOP asks for one.
constexpr uint32_t channel_word(Size desktop) noexcept {
    return channel_enable | channel_oneshot | ((desktop.width - 1) << 16) | (desktop.height - 1);
}

// Without an HDMI output nobody has set up the HVS. The same words as the HDMI driver's.
constexpr void prepare(auto &hvs, bool later) noexcept {
    constexpr auto &setup = hvs_layout::setup;
    if (!(hvs.rd32(scanout_image::global_offset) & (1u << 31))) hvs.wr32(scanout_image::global_offset, setup.global);
    const auto priority = scanout_image::priority_offset(later);
    hvs.wr32(priority, setup.priority_0);
    hvs.wr32(priority + 4, setup.priority_1);
    hvs.wr32(scanout_image::channel(later, 2).buffer, setup.composite_buffer_2);
    hvs.wr32(scanout_image::channel(later, 1).buffer, setup.composite_buffer_1);
    hvs.wr32(scanout_image::channel(later, 0).buffer, setup.composite_buffer_0);
}

// Only while the channel and the MOP are idle. The channel is set up again for every frame, so
// that each one starts like the first, also after a frame that did not finish.
constexpr void start(auto &hvs, auto &mop, bool later, uint32_t slot, const List &list, Size desktop,
                     Target target, auto &&fence) noexcept {
    const auto c = scanout_image::channel(later, channel);
    for (unsigned i = 0; i <= list.size; ++i) hvs.wr32(scanout_image::list_position(slot + i), list.words[i]);
    fence();
    hvs.wr32(c.head, slot);
    hvs.wr32(c.control0, channel_reset);
    hvs.wr32(c.control1, (hvs.rd32(c.control1) & ~channel_interlace) | channel_background);
    hvs.wr32(c.control0, channel_word(desktop));
    mop.wr32(reg::address, uint32_t(target.address));
    mop.wr32(reg::address_high, uint32_t(target.address >> 32) & 0xff);
    mop.wr32(reg::pitch, target.pitch);
    mop.wr32(reg::size, size_word(desktop));
    fence();
    mop.wr32(reg::control, start_word);
}

// False if the MOP is still busy. It may then write to its last target at any time.
constexpr bool stop(auto &hvs, auto &mop, bool later, auto &&pause) noexcept {
    if (mop.rd32(reg::control) & bit::busy) {
        mop.wr32(reg::control, bit::abort);
        for (unsigned i = 0; i < 100 && (mop.rd32(reg::control) & bit::busy); ++i) pause();
    }
    const auto control0 = scanout_image::channel(later, channel).control0;
    const auto word = hvs.rd32(control0);
    if (word & channel_enable) {
        hvs.wr32(control0, word | channel_reset);
        hvs.wr32(control0, (word | channel_reset) & ~channel_enable);
    }
    return !(mop.rd32(reg::control) & bit::busy);
}

/* ---- Buffers and requests ------------------------------------------------- */

// Two portrait buffers. The panel reads one all the time. It takes over the other at the start of
// a frame, and only then may the first be written again.
class Outputs {
    uint8_t front_ = 0;
    bool pending_ = false;

public:
    constexpr unsigned front() const noexcept { return front_; } // the one that was shown last
    constexpr bool writable() const noexcept { return !pending_; }
    constexpr unsigned back() const noexcept { return front_ ^ 1u; } // only while writable()
    constexpr void shown() noexcept {
        front_ ^= 1u;
        pending_ = true;
    }
    constexpr void taken() noexcept { pending_ = false; }
};

// Everything that has changed since the last frame. Any number of changes is one composition.
struct Requests {
    bool picture = false, pointer_image = false;

    constexpr void add(bool image) noexcept {
        picture = true;
        pointer_image |= image;
    }
    constexpr Requests take() noexcept {
        const Requests all = *this;
        *this = {};
        return all;
    }
};

// Try the next frame again at once, but do not spend every frame on a block that never answers.
struct Failures {
    static constexpr unsigned patience = 3;
    unsigned in_a_row = 0;

    constexpr void record(bool good) noexcept { in_a_row = good ? 0 : in_a_row < patience ? in_a_row + 1 : patience; }
    constexpr bool rest() const noexcept { return in_a_row == patience; }
};

/* ---- Check before macOS learns the display's shape -------------------------- */

// One color for each corner of the desktop, clockwise from the top left. None is black, which a
// buffer that nobody has written holds as well.
inline constexpr uint32_t corner_colors[4] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffff00};

constexpr Point corner(unsigned i, Size s) noexcept {
    return {i == 1 || i == 2 ? s.width - 1 : 0, i >= 2 ? s.height - 1 : 0};
}

// `read` returns a pixel of the panel's picture. One bit for each corner that is right. The
// composer may round a channel, but not across half of its range. The panel ignores alpha.
constexpr unsigned right_corners(Size desktop, Turn turn, auto &&read) noexcept {
    unsigned right = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const uint32_t seen = read(turned(corner(i, desktop), desktop, turn));
        if (!((seen ^ corner_colors[i]) & 0x00808080u)) right |= 1u << i;
    }
    return right;
}

} // namespace pectin::display::writeback
