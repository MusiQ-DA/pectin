#pragma once
/* ClockworkPi uConsole (CM5) board wiring and RP1 bank-0 GPIO constants.
 *
 * Pure freestanding header: safe to include from the macOS kext and from host
 * tests. Register layout verified against raspberrypi/linux
 * drivers/pinctrl/pinctrl-rp1.c and the ClockworkPi clockworkpi-uconsole-cm5
 * device-tree overlay. All pins below are RP1 GPIO bank 0 (GPIO 0..27).
 */

#include <stdint.h>

namespace pectin::uconsole {

inline constexpr uint32_t kSdaPin = 0u;        /* AXP228 I2C SDA */
inline constexpr uint32_t kSclPin = 1u;        /* AXP228 I2C SCL */
inline constexpr uint32_t kIrqPin = 2u;        /* AXP228 IRQ, active low */
inline constexpr uint32_t kReservedI2c1SclPin = 3u; /* Linux overlay muxes 2/3 to I2C1 */
inline constexpr uint32_t kPanelResetPin = 8u; /* cwu50 RESX, active low */
inline constexpr uint32_t kBacklightPin = 9u;  /* OCP8178 EasyScale, active high */
inline constexpr uint32_t kHpDetPin = 10u;     /* headphone detect, high = inserted */
inline constexpr uint32_t kPaEnablePin = 11u;  /* enables both speaker amplifiers */
inline constexpr uint32_t kPwm0Pin = 12u;      /* RP1 audio output, to AUDIO_R */
inline constexpr uint32_t kPwm1Pin = 13u;      /* RP1 audio output, to AUDIO_L */

/* Pins owned by the uConsole carrier and hidden from the 40-pin header API. */
inline constexpr uint32_t pinBit(uint32_t n) noexcept { return n < 32u ? (1u << n) : 0u; }
inline constexpr uint32_t kReservedMask =
    pinBit(kSdaPin) | pinBit(kSclPin) | pinBit(kIrqPin) | pinBit(kReservedI2c1SclPin) |
    pinBit(kPanelResetPin) | pinBit(kBacklightPin) | pinBit(kHpDetPin) | pinBit(kPaEnablePin) |
    pinBit(kPwm0Pin) | pinBit(kPwm1Pin);
static_assert(kReservedMask == 0x00003f0fu);

/* RP1 bank-0 GPIO / RIO / PADS offsets relative to RP1 BAR1. */
inline constexpr uint64_t kGpioBank0Offset = 0x0d0000ULL;
inline constexpr uint64_t kRioBank0Offset = 0x0e0000ULL;
inline constexpr uint64_t kPadsBank0Offset = 0x0f0000ULL;
inline constexpr uint64_t kClocksOffset = 0x018000ULL;

inline constexpr uint32_t kGpioStatusOff(uint32_t n) noexcept { return 8u * n; }
inline constexpr uint32_t kGpioCtrlOff(uint32_t n) noexcept { return 8u * n + 4u; }
inline constexpr uint32_t kPadOff(uint32_t n) noexcept { return 4u + 4u * n; }
inline constexpr uint32_t kRioOut = 0x00u;
inline constexpr uint32_t kRioOe = 0x04u;
inline constexpr uint32_t kRioIn = 0x08u;
inline constexpr uint32_t kRioSetAlias = 0x2000u;
inline constexpr uint32_t kRioClrAlias = 0x3000u;
inline constexpr uint32_t kRioBit(uint32_t n) noexcept { return 1u << n; }

/* RP1 GPIO control/pad bits (pinctrl-rp1.c). */
inline constexpr uint32_t kCtrlFuncselMask = 0x1fu;
inline constexpr uint32_t kCtrlFuncselGpio = 5u; /* SYS_RIO */
inline constexpr uint32_t kCtrlIrqReset = 1u << 28;
inline constexpr uint32_t kCtrlIrqFalling = 1u << 20;
inline constexpr uint32_t kCtrlIrqRising = 1u << 21;
inline constexpr uint32_t kCtrlIrqLow = 1u << 22;
inline constexpr uint32_t kCtrlIrqHigh = 1u << 23;
inline constexpr uint32_t kPadOutDisable = 1u << 7;
inline constexpr uint32_t kPadInputEnable = 1u << 6;
inline constexpr uint32_t kPadDriveMask = 3u << 4;
inline constexpr uint32_t kPadDrive4mA = 1u << 4;
inline constexpr uint32_t kPadPullUpEnable = 1u << 3;
inline constexpr uint32_t kPadPullDownEnable = 1u << 2;
inline constexpr uint32_t kPadSchmittEnable = 1u << 1;
inline constexpr uint32_t kPadSlewFast = 1u << 0;

/* Board profile facts confirmed on the reference uConsole. */
inline constexpr uint8_t kAxpI2cAddress = 0x34u;
inline constexpr uint32_t kPanelWidth = 720u;
inline constexpr uint32_t kPanelHeight = 1280u;
inline constexpr uint32_t kPanelRotation = 90u;
inline constexpr uint32_t kBacklightMaxLevel = 9u;
inline constexpr uint32_t kBacklightDefaultLevel = 5u;

/* Boot argument that disables runtime uConsole probing. */
inline constexpr const char *kDisableBootArg = "pectin_uconsole";

/* ---- Runtime integration (uconsole.cpp) --------------------------------- */
/* Probe the AXP228 and, on success, enable the uConsole rails and reserve the
 * internal GPIOs from the 40-pin header API. Returns true when this is a
 * uConsole; safe to call once during board discovery. */
bool init() noexcept;
bool present() noexcept;

struct BatterySnapshot {
    bool valid = false;
    bool ac_present = false;
    bool ac_available = false;
    bool charging = false;
    bool battery_present = false;
    bool fg_valid = false;
    uint8_t percent = 0u;
    uint32_t voltage_uv = 0u;
    uint32_t current_ua = 0u;
};

/* Cached snapshot from the last refresh (no I2C in the caller). */
bool battery(BatterySnapshot &out) noexcept;
/* Read the AXP228 status/ADC registers and update the cached snapshot. */
bool refresh_battery() noexcept;

/* Acknowledge and decode the AXP228 PEK edge latches. */
bool read_pek(bool &press, bool &release) noexcept;

/* Request power-off via AXP228 OFF_CTRL bit 7 (preserves other bits). */
bool power_off() noexcept;

/* Bring-up diagnostic log: appends to a 4 KiB in-memory buffer and writes it to
 * the unallocated gap near the end of the startup SD card (visible from a Mac
 * with read-pectin-log.sh even when the panel and UART are unavailable). */
void debug_log(const char *text) noexcept;
void debug_flush() noexcept;
void debug_log_hex(const char *label, uint32_t value) noexcept;
/* Bring-up trace of the display hand-over: uptime in ms, a label and two
 * values. Stops after a fixed number of events to keep the start of the log. */
void debug_event(const char *label, uint32_t a, uint32_t b) noexcept;
void signal_stage(uint32_t blinks) noexcept;

}  // namespace pectin::uconsole
