#pragma once
/* RP1 DSI1 + cwu50 panel + OCP8178 backlight bring-up for the uConsole.
 *
 * Standalone panel path used for M2 bring-up (static test pattern); the
 * IOMobileFramebuffer backend integration builds on the same primitives.
 */

#include <stdint.h>

namespace pectin::uconsole_display {

/* Configure clocks/D-PHY/DSI host, initialise the panel, start DSI DMA on a
 * linear BGRA8888 framebuffer, and turn on the backlight. The framebuffer must
 * be physically contiguous, 4 KiB aligned, and at least stride * 1280 bytes. */
bool init(uint64_t fb_phys, uint32_t stride_bytes) noexcept;

/* Stop DMA/panel output and release the panel (best effort). */
void shutdown() noexcept;

/* 0..9 brightness level; 0 turns the backlight off. */
void set_backlight(uint32_t level) noexcept;
uint32_t backlight_level() noexcept;

/* Point the DSI DMA at a scanout buffer (latched at the next frame boundary) and
 * wait for a frame-start event (used for tear-free double-buffered flips).
 * wait_frame() returns false if the DMA did not take the buffer within 25 ms. */
bool present(uint64_t fb_phys, uint32_t stride_bytes) noexcept;
bool wait_frame() noexcept;

/* Bring-up trace: log the live scanout, link and backlight-pin state. */
void trace_state() noexcept;

/* Standalone test-pattern bring-up (allocates the framebuffer). */
bool bringup() noexcept;

/* Diagnostic: pulse the backlight `count` times (visible even if the panel
 * has no image). Used to signal bring-up progress during hardware debug. */
void debug_blink(uint32_t count) noexcept;

}  // namespace pectin::uconsole_display
