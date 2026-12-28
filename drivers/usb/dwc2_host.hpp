#pragma once
/* BCM2712's internal USB 2.0 controller (DWC2) on Apple's USB host stack.
 * On the uConsole it carries the keyboard, trackball and the internal hub. */

namespace pectin::dwc2_host {

/* Starts the controller on the uConsole. Does nothing on other boards. */
void init() noexcept;

}  // namespace pectin::dwc2_host
