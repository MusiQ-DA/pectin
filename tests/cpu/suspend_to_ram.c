// A guest for the production EL2 shim in the place of XNU. It suspends to RAM
// again and again and checks what the shim has to bring back. The shim looks at
// the power key each time the clock wakes the board, and firmware.c presses it
// at every third look, but the first time only after the looks have become
// rarer. The last time is one that ends without a press.
#include "power.h"
#include "sleep.h"
#include "suspend_trace.h"
#include <stdint.h>

enum { Cores = 4, Line = 50, KeyLine = 60, KeyPin = 2, Cycles = 8, LongLooks = 52, Looks = 3, BriefLooks = 6 };
#define GIC   ((volatile uint32_t *)0x08000000)
#define CLOCK ((volatile uint32_t *)0x09010000)
#define POWER ((volatile uint32_t *)0x5f000000)
#define SUSPEND_TO_RAM 0x7777000dULL
#define WAKE_SOURCE    0x77770009ULL
#define WAKE_TAKE      0x7777000aULL
#define LOST_POWER     0x7777000fULL
#define CONTEXT        0x1122334455667788ULL
// run.py maps the board's registers to memory. The firmware clears them.
#define PINS    ((volatile uint32_t *)0x5e504100)
#define ROUTES  ((volatile uint32_t *)0x5e130060)
#define MAILBOX ((volatile uint32_t *)0x5e01389c)
#define TRACE   (*(volatile SuspendTrace *volatile *)SUSPEND_TRACE_LIVE)

__asm__(".section .entry,\"ax\"\n.global _start\n_start:\n"
        "mrs x1, mpidr_el1\nand x1, x1, #0xff\nadr x2, stacks\nadd x3, x1, #1\n"
        "add x2, x2, x3, lsl #12\nmov sp, x2\nb start\n"
        ".bss\n.balign 16\nstacks: .skip 4 * 4096\n.text\n");
extern void _start(void);
static volatile uint32_t arrivals[Cores], suspends;

static uint64_t hvc(uint64_t id, uint64_t a, uint64_t b, uint64_t c) {
    register uint64_t x0 __asm__("x0") = id;
    register uint64_t x1 __asm__("x1") = a;
    register uint64_t x2 __asm__("x2") = b;
    register uint64_t x3 __asm__("x3") = c;
    __asm__ volatile("hvc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory");
    return x0;
}

static _Noreturn void finish(const char *text, unsigned line) {
    volatile uint32_t *uart = (volatile uint32_t *)0x09000000;
    while (*text) *uart = (uint32_t)*text++;
    for (unsigned unit = 1000; line && unit; unit /= 10) *uart = '0' + line / unit % 10;
    *uart = '\n';
    for (;;) __asm__ volatile("wfe");
}
#define CHECK(x) do { if (!(x)) finish("FAIL suspend_to_ram.c:", __LINE__); } while (0)

void start(uint64_t context) {
    uint64_t core, control, masks;
    __asm__ volatile("mrs %0, mpidr_el1\nmrs %1, sctlr_el1\nmrs %2, daif" : "=r"(core), "=r"(control), "=r"(masks));
    core &= 0xff;
    CHECK(!(control & 1));
    if (core) {
        CHECK(context == CONTEXT + core);
        ++arrivals[core];
        hvc(CPU_OFF, 0, 0, 0);
        finish("FAIL a core did not turn off", 0);
    }
    volatile uint8_t *targets = (volatile uint8_t *)(GIC + Targets);
    if (!suspends) {
        targets[Line] = 5;
        GIC[Trigger + Line / 16] = 2u << (Line % 16 * 2);
        GIC[EnableSet + Line / 32] = 1u << (Line % 32);
        POWER[WatchdogControl] = 0x122;
        PINS[6] = 0x12345678;
        ROUTES[0] = 0xffff0000;
        MAILBOX[0] = 1;
        CHECK(hvc(WAKE_SOURCE, KeyLine, 1, 0) == 0);
        CHECK(hvc(SUSPEND_TO_RAM, 1, 28, 0) == UINT64_MAX);     // no such pin
        CHECK(hvc(SUSPEND_TO_RAM, 1, KeyPin, 0) == 0);
        CHECK(hvc(LOST_POWER, 0, 0, 0) == 0);
    } else {
        CHECK(context == CONTEXT && masks == 0x3c0);
        CHECK(targets[Line] == 5);
        CHECK(GIC[Trigger + Line / 16] == 2u << (Line % 16 * 2));
        CHECK(GIC[EnableSet + Line / 32] == 1u << (Line % 32));
        CHECK(PINS[6] == 0x12345678 && ROUTES[0] == 0xffff0000 && MAILBOX[0] == 1);
        CHECK(TRACE->magic == SUSPEND_TRACE_MAGIC && TRACE->stage == SuspendKernel && TRACE->cycles ==
              (suspends > Cycles ? LongLooks + (Cycles - 1) * Looks + BriefLooks : LongLooks + (suspends - 1) * Looks));
        CHECK(hvc(WAKE_TAKE, KeyLine, 0, 0) == (suspends <= Cycles) && hvc(WAKE_TAKE, KeyLine, 0, 0) == 0);
        CHECK(hvc(LOST_POWER, 0, 0, 0) == 1);
        CHECK(POWER[WatchdogControl] == 0x5a000122 && POWER[WatchdogCountdown] == 0x5a0f0000);
    }
    for (unsigned i = 1; i < Cores; ++i) {
        CHECK(hvc(CPU_ON64, i, (uintptr_t)_start, CONTEXT + i) == 0);
        while (arrivals[i] != suspends + 1) {}
    }
    if (suspends > Cycles) hvc(SYSTEM_RESET, 0, 0, 0);
    if (suspends == Cycles) CHECK(hvc(SUSPEND_TO_RAM, 2, KeyPin, 0) == UINT64_MAX && hvc(SUSPEND_TO_RAM, 4, KeyPin, 0) == 0);
    if (!suspends) {
        CLOCK[1] = CLOCK[0] + 1;
        CLOCK[4] = 1;
    }
    POWER[WatchdogCountdown] = 1;
    GIC[PendingSet + Line / 32] = 1u << (Line % 32);
    ++suspends;
    hvc(SYSTEM_SUSPEND64, (uintptr_t)_start, CONTEXT, 0);
    finish("FAIL suspend returned", 0);
}
