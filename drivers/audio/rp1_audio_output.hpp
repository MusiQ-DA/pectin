#pragma once

namespace pectin::rp1_audio {
/* The built-in output of the uConsole. Does nothing on other boards. */
void init() noexcept;
/* Around a deep sleep, with RP1 back at the end */
void system_sleep() noexcept;
void system_wake() noexcept;
} // namespace pectin::rp1_audio
