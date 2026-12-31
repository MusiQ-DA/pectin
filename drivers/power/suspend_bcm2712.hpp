#pragma once
/* Suspend to RAM: whether the next sleep may take the power from the board, and what the last one reached.
 * The work itself is in kernel/shim. EL2 looks at the power key every few seconds meanwhile. */

#include <stdint.h>

#include "suspend_trace.h"

namespace pectin::suspend {

inline constexpr uint64_t kModeCall = 0x7777000dULL;   /* PECTIN_HVC_SUSPEND_TO_RAM */
enum class Mode : uint64_t { off = 0, allow = 1, timed = 3, brief = 4 };

/* What has to work again after the board lost its power. As long as one of them has not said that it can
 * resume, the board sleeps with power. */
enum Part : uint32_t {
    sd_card = 1u << 0,
    nvme = 1u << 1,
    wifi = 1u << 2,
    bluetooth = 1u << 3,
    usb = 1u << 4,          /* the internal controller, with the keyboard */
    usb_ports = 1u << 5,    /* RP1's two controllers */
    audio = 1u << 6,
    gpu = 1u << 7,
    display = 1u << 8,
    decoder = 1u << 9,
    header = 1u << 10,      /* the 40-pin header and its interrupts */
    all_parts = (1u << 11) - 1u,
};

/* From the driver of a part, in any thread and at any time until it has turned its device off. True once it
 * can restart the device after a loss of power, or if the board doesn't have the device. False when that
 * ends or does not hold for the next sleep, for example because data could not be saved. */
void can_resume(Part part, bool can = true) noexcept;

/* 3 is a normal sleep of the uConsole: it loses power once every part can resume. The others are for test builds
 * with pectin_s2ram. With 4 every sleep also ends by itself after half a minute. */
constexpr Mode choose(int wanted, uint32_t parts) noexcept {
    return wanted == 2 ? Mode::timed
         : parts != all_parts ? (wanted == 4 ? Mode::timed : Mode::off)
         : wanted == 3 ? Mode::allow : wanted == 4 ? Mode::brief : Mode::off;
}

/* Whether the memory is still readable after a suspend with these bootloader settings. A uConsole with
 * SDRAM_BANKLOW=3 never came back, and with the default, 1, it did. Other values are not tested, so one in any
 * section counts. */
constexpr bool keeps_memory(const char *settings) noexcept {
    constexpr char name[] = "SDRAM_BANKLOW";
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    for (const char *at = settings; *at;) {
        while (blank(*at)) ++at;
        uint32_t same = 0;
        while (name[same] && at[same] == name[same]) ++same;
        if (!name[same]) {
            at += same;
            while (blank(*at)) ++at;
            if (*at == '=') {
                do ++at; while (blank(*at));
                if (*at++ != '1') return false;
                while (blank(*at)) ++at;
                if (*at && *at != '\n') return false;
            }
        }
        while (*at && *at != '\n') ++at;
        if (*at) ++at;
    }
    return true;
}

/* The bootloader's settings, once and before anything asks for suspend to RAM. Without them there is none. */
void use_settings(const char *settings) noexcept;

/* When macOS begins to fall asleep, after power::note_sleep(). The drivers may still change the choice. */
void prepare() noexcept;

inline bool valid(const SuspendTrace &t) noexcept {
    return t.magic == SUSPEND_TRACE_MAGIC && t.stage > SuspendNone && t.stage <= SuspendWoken &&
           t.check == suspend_trace_check(t.stage, t.detail, t.cycles);
}

inline const char *describe(uint32_t stage) noexcept {
    switch (stage) {
    case SuspendBegun: return "stopped as EL2 saved the board";
    case SuspendAsked: return "the firmware did not come back";
    case SuspendRefused: return "the firmware refused";
    case SuspendResumed: return "stopped as EL2 resumed";
    case SuspendLocal: return "stopped before the board's controllers";
    case SuspendBoard: return "stopped in a step of the board's controllers";
    case SuspendRestored: return "the board's controllers came back";
    case SuspendFailed: return "a step of the board's controllers failed";
    case SuspendKernel: return "macOS continued";
    case SuspendIdle: return "asleep with power";
    case SuspendWoken: return "woken from a sleep with power";
    }
    return "unknown";
}

/* Logs the record of the last start, if there is one, and removes it. */
void report() noexcept;

/* pectin_s2ram=2 or 4, for test builds only: a sleep ends by itself after 30 seconds, and EL2 keeps
 * how far the drivers came. */
bool timed() noexcept;

/* Puts the record of the last start, and whether the bootloader supports suspend to RAM, on the power button's
 * registry entry. The kernel's log has lost its first messages by the time anyone can read it. */
void publish(void *entry) noexcept;

/* What EL2 does with the next sleep. False if the firmware knows no suspend to RAM, or RP1 has no power key. */
bool set(Mode mode) noexcept;

}  // namespace pectin::suspend
