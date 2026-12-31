#pragma once
/* uConsole AXP228 battery -> native macOS power source.
 *
 * The first half is pure and host-tested: it turns one AXP228 snapshot into the
 * values that macOS's own AppleCallbackPowerSource (an IOPMPowerSource) accepts.
 * Voltage and current are measured. The percentage is the AXP228's own estimate.
 * Cycle count, temperature, health and design capacity are left out, and the time
 * remaining is sent as unknown, because the AXP228 does not report them.
 */

#include "uconsole.hpp"

#include <stdint.h>

namespace pectin::battery {

inline constexpr uint32_t kPollMs = 5000u;
/* Voltage and current move all the time. Refresh them this often while the
 * charge state and percentage stay the same. */
inline constexpr uint32_t kElectricalMs = 30000u;
/* TimeRemaining in minutes, or this when it is not known: macOS then shows "no estimate". It does not work the
 * time out by itself, and takes a missing value for 0 minutes. */
inline constexpr uint32_t kTimeUnknown = 0xffffu;

struct Report {
    bool installed = false;
    bool external = false;
    bool charging = false;
    bool full = false;
    bool has_electrical = false;
    uint8_t percent = 0u;       /* only meaningful when installed */
    uint32_t voltage_mv = 0u;
    int32_t amperage_ma = 0;    /* positive into the battery, negative out of it */
};

/* False when there is nothing trustworthy to say. A present battery whose fuel
 * gauge has no valid reading must not become "0 %": macOS would shut down. */
inline constexpr bool make_report(const uconsole::BatterySnapshot &s, Report &out) noexcept {
    out = Report{};
    if (!s.valid) return false;
    if (!s.battery_present) {
        out.external = s.ac_available;
        return true;
    }
    if (!s.fg_valid) return false;
    out.installed = true;
    out.charging = s.charging;
    /* The charger cannot run without an input, whatever the AC bit says. */
    out.external = s.ac_available || s.charging;
    out.percent = s.percent > 100u ? uint8_t{100u} : s.percent;
    out.full = out.external && !out.charging && out.percent == 100u;
    /* 0 V from a present battery means that the ADC has not converted yet. */
    if (s.voltage_uv != 0u) {
        const auto ma = static_cast<int32_t>(s.current_ua / 1000u);
        out.has_electrical = true;
        out.voltage_mv = s.voltage_uv / 1000u;
        out.amperage_ma = s.charging ? ma : -ma;
    }
    return true;
}

/* A change that the battery menu shows, as opposed to ADC jitter. */
inline constexpr bool state_changed(const Report &a, const Report &b) noexcept {
    return a.installed != b.installed || a.external != b.external || a.charging != b.charging ||
           a.full != b.full || a.percent != b.percent;
}

/* Start the battery worker. Does nothing on boards other than the uConsole. */
void start() noexcept;

}  // namespace pectin::battery
