// Stands in for TF-A at EL3 on QEMU's virt machine. It turns cores off and on
// and suspends to RAM, which resets the core and the interrupt controller. A
// fifth core answers as the firmware's mailbox and the PCIe controller do.
// run.py maps their registers to memory at 0x5e000000.
#include "gic_state.h"
#include "power.h"
#include "sleep.h"
#include "suspend_trace.h"
#include <stdint.h>

#define SHIM  0x40200000ULL
#define TREE   0x5d000000UL
#define RECORD FIRMWARE_TREE_RECORD_PA
#define CLOCK ((volatile uint32_t *)0x09010000)
#define GIC   ((volatile uint32_t *)0x08000000)
#define CPUIF ((volatile uint32_t *)0x08010000)
#define LIVE  ((volatile SuspendTrace *)0x4ffff000ULL)
#define BOARD(at) (*(volatile uint32_t *)(0x5e000000ULL + (at)))
enum { Cores = 4, EarlyLooks = 50, LongLooks = EarlyLooks + 2, Presses = 8, Cuts = LongLooks + (Presses - 1) * 3, BriefLooks = 6, KernelAlarm = 1234, Rc = 0x120000, Mailbox = 0x13880, Rp1 = 0xa00000 };
enum { MailFull = 1u << 31, MailEmpty = 1 << 30 };

__asm__(".section .entry,\"ax\"\n.global _start\n_start:\n"
        "mrs x0, mpidr_el1\nand x0, x0, #0xff\nldr x1, =0x0e010000\nadd x2, x0, #1\n"
        "add x1, x1, x2, lsl #12\nmov sp, x1\nadr x1, vectors\nmsr vbar_el3, x1\nisb\nb start\n"
        ".balign 2048\nvectors: .skip 0x400\n"
        "sub sp, sp, #256\nstp x0, x1, [sp]\nstp x2, x3, [sp, #16]\nstp x4, x5, [sp, #32]\n"
        "stp x6, x7, [sp, #48]\nstp x8, x9, [sp, #64]\nstp x10, x11, [sp, #80]\nstp x12, x13, [sp, #96]\n"
        "stp x14, x15, [sp, #112]\nstp x16, x17, [sp, #128]\nstp x18, x30, [sp, #144]\nb called\n"
        ".balign 2048\ncalled: bl call\nstr x0, [sp]\n"
        "ldp x18, x30, [sp, #144]\nldp x16, x17, [sp, #128]\nldp x14, x15, [sp, #112]\nldp x12, x13, [sp, #96]\n"
        "ldp x10, x11, [sp, #80]\nldp x8, x9, [sp, #64]\nldp x6, x7, [sp, #48]\nldp x4, x5, [sp, #32]\n"
        "ldp x2, x3, [sp, #16]\nldp x0, x1, [sp]\nadd sp, sp, #256\neret\n"
        // Leaves the stack behind, as a powered-down core does.
        ".global leave\nleave: msr elr_el3, x0\nmov x3, #0x3c9\nmsr spsr_el3, x3\n"
        "ldr x3, =0x0e010000\nadd x2, x2, #1\nadd x3, x3, x2, lsl #12\nmov sp, x3\nmov x0, x1\neret\n.text\n");
_Noreturn void leave(uint64_t entry, uint64_t context, uint64_t core);

static struct { volatile uint64_t off[Cores], entry[Cores], context[Cores], parked[Cores], looks, presses;
                volatile uint32_t clock[8]; } *const state = (void *)0x0e000000;

static uint64_t self(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(v));
    return v & 0xff;
}

static void reset_core(void) {
    GIC[0x80/4] = UINT32_MAX;
    CPUIF[1] = 0xff;
    CPUIF[0] = 3;
    __asm__ volatile("msr scr_el3, %0\nmsr cptr_el3, xzr\nmsr cntfrq_el0, %1\nmsr hcr_el2, xzr\nmsr vbar_el2, xzr\n"
                     "msr sctlr_el2, %2\nmsr sctlr_el1, %2\nmsr cnthctl_el2, xzr\nisb"
                     :: "r"(0x531ULL), "r"(62500000ULL), "r"(0x30c50830ULL));
}

static void reset_distributor(void) {
    for (unsigned i = 1; i < 9; ++i) {
        GIC[EnableClear + i] = UINT32_MAX;
        GIC[PendingSet + 0x20 + i] = UINT32_MAX;
        GIC[0x80/4 + i] = UINT32_MAX;
    }
    for (unsigned i = 8; i < 72; ++i) GIC[0x400/4 + i] = GIC[GicTargets + i] = 0;
    for (unsigned i = 2; i < 18; ++i) GIC[GicConfig + i] = 0;
    GIC[0] = 3;
}

static _Noreturn void hold(uint64_t core) {
    state->entry[core] = 0;
    __asm__ volatile("dsb sy");
    state->off[core] = 1;
    while (!state->entry[core]) {}
    const uint64_t entry = state->entry[core], context = state->context[core];
    state->off[core] = 0;
    __asm__ volatile("dsb sy");
    state->entry[core] = 0; // the answer to CPU_ON, which could miss that off was 0 for a moment
    reset_core();
    leave(entry, context, core);
}

static _Noreturn void finish(const char *s) {
    while (*s) *(volatile uint32_t *)0x09000000 = (uint32_t)*s++;
    for (;;) __asm__ volatile("wfe");
}

// A late reply to the kernel comes before the one to EL2, which stays until the next message begins.
static _Noreturn void videocore(void) {
    for (;;) {
        const uint32_t serdes = BOARD(Rc + 0x1104), message = BOARD(Mailbox + 0x20);
        if (serdes >> 31) BOARD(Rc + 0x1104) = serdes & INT32_MAX;
        if (!message) continue;
        BOARD(Mailbox + 0x20) = 0;
        volatile uint32_t *words = &BOARD(message & 0xfffff0);
        if (message != 0x06000fc8 || words[0] != 32 || words[3] != 8 || words[5] > 3) finish("FAIL message\n");
        if (words[2] == 0x00030087) words[6] = state->clock[words[5]];
        else if (words[2] != 0x00038087) finish("FAIL tag\n");
        else if (words[5] != 2) state->clock[words[5]] = words[6];
        words[4] = 0x80000008;
        words[1] = 0x80000000;
        __asm__ volatile("dsb sy");
        BOARD(Mailbox) = 0x06000008;
        BOARD(Mailbox + 0x18) = MailFull;
        for (volatile unsigned i = 0; i < 1000; ++i) {}
        BOARD(Mailbox) = message;
        while (words[1]) {
            const uint32_t again = BOARD(Rc + 0x1104);
            if (again >> 31) BOARD(Rc + 0x1104) = again & INT32_MAX;
        }
        BOARD(Mailbox + 0x18) = MailEmpty;
    }
}

// The guest restarts the board in the end. EL2 only does that after a failure, which the record shows.
static _Noreturn void restart(void) {
    const volatile SuspendTrace *t = LIVE;
    const int good = t->magic == SUSPEND_TRACE_MAGIC && t->stage == SuspendKernel && !t->detail &&
                     t->cycles == Cuts + BriefLooks && t->check == suspend_trace_check(t->stage, t->detail, t->cycles) &&
                     state->clock[1] == KernelAlarm && !state->clock[3];
    finish(good ? "PASS suspend to RAM and resume\n" : "FAIL restart\n");
}

uint64_t call(uint64_t id, uint64_t a, uint64_t b, uint64_t c) {
    switch (id) {
    case PSCI_FEATURES: return a == SYSTEM_SUSPEND64 ? 0 : UINT64_MAX;
    case AFFINITY_INFO64: return state->off[a];
    case CPU_OFF:
        state->parked[self()] = 1;
        hold(self());
    case SYSTEM_RESET: restart();
    case CPU_ON64:
        if (!state->off[a]) return PSCI_ALREADY_ON;
        state->context[a] = c;
        state->entry[a] = b;
        while (state->entry[a]) {}
        return 0;
    case SYSTEM_SUSPEND64:
        for (unsigned i = 1; i < Cores; ++i)
            if (!state->off[i]) return PSCI_DENIED;
        // The suspend restarts all cores. They have to be on and off again before the next.
        for (unsigned i = 1; i < Cores; ++i) {
            if (!state->parked[i]) finish("FAIL a core was not on since the last suspend\n");
            state->parked[i] = 0;
        }
        // The hardware does not power down a core that an interrupt can wake.
        for (unsigned i = 0; i < SleepWords; ++i)
            if (GIC[EnableSet + i] & GIC[PendingSet + i]) finish("FAIL suspend with an interrupt pending\n");
        const uint32_t seconds = state->looks++ < EarlyLooks ? 5 : 15;
        if (state->clock[1] != state->clock[0] + seconds || !(state->clock[3] & 1)) finish("FAIL no alarm\n");
        if (BOARD(Rc + 0x4064) & 4) finish("FAIL RP1 still on\n");
        state->clock[0] += seconds;
        const int press = state->presses < Presses && state->looks == (state->presses ? 3 : LongLooks);
        BOARD(Rp1 + 0xe0008) = press ? 0 : 1 << 2;
        if (press) ++state->presses, state->looks = 0;
        BOARD(Rp1 + 0xd0014) = BOARD(Rp1 + 0xf000c) = 0;
        reset_distributor();
        while (!CLOCK[5]) {}
        reset_core();
        leave(a, b, 0);
    }
    return UINT64_MAX;
}

void start(uint64_t core) {
    if (core == Cores) videocore();
    if (core) hold(core);
    // CPU_ON for a core that is not here yet would say that it is on already, and EL2 would take it for parked.
    for (unsigned i = 1; i < Cores; ++i)
        while (!state->off[i]) {}
    state->clock[0] = 1800000000;
    state->clock[1] = KernelAlarm;
    BOARD(Mailbox + 0x18) = MailEmpty;
    BOARD(0x119508) = 1;             // calibrated
    BOARD(Rc + 0x4068) = 0xb0;       // the link is up
    BOARD(Rc + 0x18) = 0x10100;
    BOARD(Rc + 0x8000) = 0x00011de4;
    BOARD(Rc + 0x8004) = 6;
    BOARD(Rc + 0x8014) = Rp1;
    *(volatile uint64_t *)SUSPEND_TRACE_LIVE = (uintptr_t)LIVE;  // as stage 1 does
    // /chosen/bootloader { suspend-to-ram = <1>; }, up to the closing tokens.
    static const uint32_t tree[] = {
        0xd00dfeed, 111, 40, 96, 0, 17, 16, 0, 0, 0,
        1, 0, 1, 0x63686f73, 0x656e0000, 1, 0x626f6f74, 0x6c6f6164, 0x65720000, 3, 4, 0, 1, 9,
        0x73757370, 0x656e642d, 0x746f2d72, 0x616d0000,
    };
    for (unsigned i = 0; i < sizeof tree / 4; ++i) ((volatile uint32_t *)TREE)[i] = __builtin_bswap32(tree[i]);
    ((volatile uint32_t *)RECORD)[0] = TREE;
    ((volatile uint32_t *)RECORD)[1] = 0;
    ((volatile uint32_t *)RECORD)[2] = 111;
    reset_distributor();
    reset_core();
    leave(SHIM, 0, 0);
}
