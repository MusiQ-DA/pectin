#pragma once
#include <stdint.h>

// How far the last deep sleep of a uConsole came. It has no serial console. A board that hangs is
// restarted by the watchdog, which keeps the memory, but the firmware then uses the low part of it. So
// EL2 writes the record at the end of /pram, where a panic log outlasts a restart too. macOS clears
// /pram when it starts. Before that, stage 1 (keep_suspend_trace in kernel/image.py) moves the record
// right behind EL2's own memory, and leaves the address in /pram there for EL2. Without power the
// memory and the record are lost.
#define SUSPEND_TRACE_PA    0x40090000ULL
#define SUSPEND_TRACE_LIVE  (SUSPEND_TRACE_PA + 0x40) /* the address, 64 bits */
#define SUSPEND_TRACE_TAIL  0x1000                    /* from the end of /pram */
#define SUSPEND_TRACE_MAGIC 0x4d52324cu

enum SuspendStage {
    SuspendNone,
    SuspendAsked,     // the firmware was asked to cut the power; detail: ISR_EL1, what could stop it
    SuspendRefused,   // it returned instead, detail: its PSCI status. Or 0: RP1 or the clock was not ready
    SuspendResumed,   // EL2 runs again
    SuspendBoard,     // it brings RP1 back; detail: the step that is next, see BoardStep in board.h
    SuspendFailed,    // that step failed
    SuspendKernel,    // macOS continued
};

typedef struct {
    uint32_t magic, stage, detail;
    uint32_t cycles;      // suspends since the start
    uint32_t check;       // over the fields above
} SuspendTrace;

static inline uint32_t suspend_trace_check(uint32_t stage, uint32_t detail, uint32_t cycles) {
    uint32_t sum = SUSPEND_TRACE_MAGIC;
    sum = (sum ^ stage) * 16777619u;
    sum = (sum ^ detail) * 16777619u;
    return (sum ^ cycles) * 16777619u;
}
