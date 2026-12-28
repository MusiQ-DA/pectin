#pragma once
/* ClockworkPi uConsole cwu50 (JD9365) panel description.
 *
 * The reference uConsole has the old panel variant (confirmed by Linux's
 * panel-cwu50 driver). Variant selection is confirmed by reading DCS register
 * 0x04 while the panel is still asleep (0x39 = new panel). Timing and delays follow the
 * ClockworkPi panel reference.
 */

#include <stddef.h>
#include <stdint.h>

#include "dsi_rp1_regs.hpp"
#include "panel_cwu50_init.hpp"

namespace pectin::panel_cwu50 {

using dsi::PanelTiming;

inline constexpr PanelTiming kTiming = dsi::kCwu50Timing;
inline constexpr uint32_t kWidth = kTiming.width;
inline constexpr uint32_t kHeight = kTiming.height;
inline constexpr uint32_t kRotation = 90u;

inline constexpr uint32_t kClockStopMs = 20u;
inline constexpr uint32_t kResetPulseMs = 10u;
inline constexpr uint32_t kResetHoldMs = 5u;
inline constexpr uint32_t kIdReadWaitMs = 120u;
inline constexpr uint32_t kSlpOutWaitMs = 120u;
inline constexpr uint32_t kDisplayOnWaitMs = 20u;

enum class Variant : uint8_t { old_panel = 0u, new_panel = 1u };

inline constexpr Variant variantFromId(uint8_t dcs_id) noexcept {
    return dsi::isNewPanel(dcs_id) ? Variant::new_panel : Variant::old_panel;
}

/* Only the old panel has its reset pin cycled as an output by Linux. */
inline constexpr bool resetPinCycled(Variant v) noexcept {
    return v == Variant::old_panel;
}

inline constexpr const DcsWrite *initSequence(Variant v, size_t &count) noexcept {
    if (v == Variant::new_panel) {
        count = kNewPanelInitCount;
        return kNewPanelInit;
    }
    count = kOldPanelInitCount;
    return kOldPanelInit;
}

/* Check that an initialisation table is well formed (only delays and
 * 1- or 2-byte DCS writes). Useful for host tests and build-time sanity checks. */
inline constexpr bool validSequence(const DcsWrite *seq, size_t count) noexcept {
    if (!seq && count) return false;
    for (size_t i = 0; i < count; ++i) {
        if (seq[i].len > 2u) return false;
    }
    return true;
}

}  // namespace pectin::panel_cwu50
