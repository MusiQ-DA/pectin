#pragma once
/* The uConsole's keyboard and trackball on Apple's HID drivers inside the kernel. */

namespace pectin::uconsole {

/* Before the USB controller of the keyboard starts. */
void use_kernel_input() noexcept;

}  // namespace pectin::uconsole
