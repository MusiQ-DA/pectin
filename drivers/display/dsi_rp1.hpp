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

/* Before the board sleeps: backlight, panel and scanout off. wake() starts them as at boot, as the sleep may
 * have taken their power, and shows the buffer that present() got last. The backlight stays off. The caller
 * makes sure that nothing else uses the panel meanwhile, except for the backlight, which then ignores it. */
void sleep() noexcept;
bool wake() noexcept;

/* 0..9 brightness level; 0 turns the backlight off. */
void set_backlight(uint32_t level) noexcept;
uint32_t backlight_level() noexcept;

/* Point the DSI DMA at a scanout buffer (latched at the next frame boundary) and
 * wait for a frame-start event (used for tear-free double-buffered flips).
 * wait_frame() returns false if the DMA did not take the buffer within 25 ms. */
bool present(uint64_t fb_phys, uint32_t stride_bytes) noexcept;
bool wait_frame() noexcept;

}  // namespace pectin::uconsole_display
