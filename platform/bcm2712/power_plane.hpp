#pragma once
#include "vma2_kpi.hpp"

namespace pectin {
struct OSSymbol;
}

namespace pectin::power {

// IOPMPowerState of 26B131 (96 bytes, see AppleUSBHostController::_sDefaultPowerStates).
struct State {
    uint64_t version, capabilities, output, input, static_power, order;
    uint64_t power_to_attain, time_to_attain, settle_up, time_to_lower, settle_down, budget;
};
static_assert(sizeof(State) == 0x60u);

// systemWillShutdown specifiers: kIOMessageSystemWillPowerOff and kIOMessageSystemWillRestart.
inline constexpr uint32_t will_power_off = 0xe0000250u, will_restart = 0xe0000310u;
// kIOMessageSystemWillSleep, WillNotSleep and WillPowerOn, the first message after a sleep.
inline constexpr uint32_t will_sleep = 0xe0000280u, will_not_sleep = 0xe0000290u, will_wake = 0xe0000320u;

/* macOS sends the three above only for a sleep from, or a wake to, a lit screen. It also wakes and sleeps again
 * with the screen off. This notice (kIOMessageSystemCapabilityChange) comes every time, with IOPM.h's
 * IOPMSystemCapabilityChangeParameters. The board sleeps when macOS gives up the CPU. */
inline constexpr uint32_t capability_change = 0xe0000340u;
struct CapabilityChange {
    uint32_t reference, max_wait, flags, reserved, from, to;
};
enum class Event {
    other,
    falls_asleep, // before the first device goes off. The sleep may still be called off: then awake follows.
    wakes,        // before the first device comes on
    awake,        // all devices are on
};

inline Event event(uint32_t type, const void *argument) noexcept {
    constexpr uint32_t cpu = 1u, will_change = 1u, did_change = 2u;
    if (type == will_not_sleep) return Event::awake;
    if (type != capability_change || !argument) return Event::other;
    const auto &change = *static_cast<const CapabilityChange *>(argument);
    const bool before = change.from & cpu, after = change.to & cpu;
    if (change.flags & will_change && before != after) return after ? Event::wakes : Event::falls_asleep;
    return change.flags & did_change && after ? Event::awake : Event::other;
}

constexpr bool stopping(uint32_t specifier) noexcept {
    return specifier == will_power_off || specifier == will_restart;
}

/* Whether macOS is falling asleep or sleeps. The clock's driver keeps it up to date, before macOS turns the
 * first device off. IOKit can also ask for the lowest state while a service joins the power plane at the
 * start, so a driver whose device has to work by then only turns it off when this is set. */
inline volatile uint32_t system_sleeps = 0u;

/* What the drivers are at, for the watchdog. A driver that never finishes would leave the board dark
 * with a running kernel, which macOS here does not end by itself. */
enum Step : uint32_t { sd_card = 1, panel = 2, gpu = 4, usb = 8, axp228 = 16, audio = 32, nvme = 64, wifi = 128,
                       bluetooth = 256 };
inline volatile uint32_t steps = 0u, changing = 0u;

/* 0 no, 1 EL2 knows, 2 yes. Only suspend::set() writes 1, and only host tests write 2. */
inline volatile uint32_t power_loss = 0u;

/* Whether the last sleep took the power from the board, so that no controller or device kept its state. For
 * a driver that is told of Event::wakes or turned on after that, until the next sleep begins. Always false
 * after a sleep with power. */
inline bool lost_power() noexcept {
    const uint32_t loss = __atomic_load_n(&power_loss, __ATOMIC_ACQUIRE);
    if (loss != 1u) return loss;
    register uint64_t x0 __asm__("x0") = 0x7777000fULL;   /* PECTIN_HVC_LOST_POWER */
    __asm__ volatile("hvc #0" : "+r"(x0) :: "x1", "x2", "x3", "memory");
    return x0 == 1u;
}

/* For test builds (pectin_s2ram=2): EL2 keeps the latest note where it outlasts a restart by the watchdog.
 * From bit 0: the note, the drivers at work, the number of notes, the watchdog's interrupts since the last
 * change. 8 bits each. */
inline volatile uint32_t noting = 0u, note_state = 0u, note_busy = 0u;

inline void write_note() noexcept {
    uint32_t written;
    do {
        if (__atomic_exchange_n(&note_busy, 1u, __ATOMIC_ACQ_REL)) return; /* whoever writes looks again */
        written = __atomic_load_n(&note_state, __ATOMIC_ACQUIRE);
        register uint64_t x0 __asm__("x0") = 0x7777000eULL;
        register uint64_t x1 __asm__("x1") = (written & 0xffff00ffu) | (__atomic_load_n(&steps, __ATOMIC_ACQUIRE) & 0xffu) << 8;
        __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1) : "memory");
        __atomic_store_n(&note_busy, 0u, __ATOMIC_SEQ_CST);
    } while (written != __atomic_load_n(&note_state, __ATOMIC_SEQ_CST));
}

inline void note(uint32_t what, bool interrupt = false) noexcept {
    if (!__atomic_load_n(&noting, __ATOMIC_ACQUIRE)) return;
    uint32_t old = __atomic_load_n(&note_state, __ATOMIC_ACQUIRE), next;
    do {
        const uint32_t ticks = interrupt ? (old >> 24) + 1u : what < 0x10u ? 0u : old >> 24;
        next = ticks << 24 | (((old >> 16) + !interrupt) & 0xffu) << 16 | (interrupt ? old & 0xffu : what);
    } while (!__atomic_compare_exchange_n(&note_state, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    write_note();
}

class Doing final {
    uint32_t step_;
public:
    explicit Doing(Step step) noexcept : step_(step) {
        __atomic_fetch_or(&steps, step_, __ATOMIC_ACQ_REL);
        note(0x80u | step_);
    }
    ~Doing() {
        __atomic_fetch_and(&steps, ~step_, __ATOMIC_ACQ_REL);
        note(0x40u | step_);
    }
    Doing(const Doing &) = delete;
    Doing &operator=(const Doing &) = delete;
};

/* From an interrupt that comes every few seconds, but not while the board sleeps. True when macOS has
 * been falling asleep or waking up for that many of them. */
inline bool stuck(uint32_t ticks) noexcept {
    note(0u, true);
    return __atomic_load_n(&changing, __ATOMIC_ACQUIRE) && __atomic_fetch_add(&changing, 1u, __ATOMIC_ACQ_REL) >= ticks;
}

inline void note_sleep(Event change) noexcept {
    if (change == Event::other) return;
    if (change == Event::falls_asleep) __atomic_store_n(&power_loss, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&changing, change == Event::awake ? 0u : 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&system_sleeps, change == Event::falls_asleep ? 1u : 0u, __ATOMIC_RELEASE);
    note(static_cast<uint32_t>(change));
}
inline bool sleeping() noexcept { return __atomic_load_n(&system_sleeps, __ATOMIC_ACQUIRE); }

/* Storage drivers mark completion so the AXP228 power-off handler can wait for
 * the NVMe shutdown notification before cutting carrier power. */
inline volatile uint32_t storage_shutdown_complete = 0u;
inline volatile uint32_t storage_shutdown_expected = 0u;

// From a storage driver that will call mark_storage_shutdown(). Whether the drive is still online
// says nothing: its handler takes it offline first and then waits for it.
inline void expect_storage_shutdown() noexcept {
    __atomic_store_n(&storage_shutdown_expected, 1u, __ATOMIC_RELEASE);
}

inline void mark_storage_shutdown() noexcept {
    __atomic_store_n(&storage_shutdown_complete, 1u, __ATOMIC_RELEASE);
}

inline void wait_storage_shutdown(uint32_t timeout_ms) noexcept {
    if (!__atomic_load_n(&storage_shutdown_expected, __ATOMIC_ACQUIRE)) return;
    for (uint32_t i = 0u; i < timeout_ms; ++i) {
        if (__atomic_load_n(&storage_shutdown_complete, __ATOMIC_ACQUIRE)) return;
        kpi_IOSleep(1u);
    }
}

} // namespace pectin::power

extern "C" {
void kpi_IOService_PMinit(pectin::IOService *);
void kpi_IOService_joinPMtree(pectin::IOService *parent, pectin::IOService *child);
pectin::IOService *kpi_IOService_getPMRootDomain();
pectin::IOReturn kpi_IOService_registerPowerDriver(pectin::IOService *self, pectin::IOService *driver,
                                                   pectin::power::State *states, unsigned long count);
void kpi_IOService_makeUsable(pectin::IOService *);
pectin::IOReturn kpi_IOService_addPowerChild(pectin::IOService *parent, pectin::IOService *child);
void kpi_IOService_systemWillShutdown(pectin::IOService *, pectin::IOOptionBits specifier);
const pectin::OSSymbol *kpi_OSSymbol_withCString(const char *);
// Hands the power settings named in a null-terminated list to a driver, as pmset and powerd change them.
pectin::IOReturn kpi_IOPMrootDomain_registerPMSettingController(
    pectin::IOService *root, const pectin::OSSymbol *settings[],
    pectin::IOReturn (*changed)(pectin::OSObject *target, const pectin::OSSymbol *, pectin::OSObject *value, uintptr_t),
    pectin::OSObject *target, uintptr_t context, pectin::OSObject **handle);
void *kpi_registerPrioritySleepWakeInterest(
    pectin::IOReturn (*handler)(void *target, void *context, uint32_t type, pectin::IOService *, void *argument,
                                unsigned long size),
    void *target, void *context);
}

namespace pectin::power {

// IOPMrootDomain calls systemWillShutdown on every service of the power plane
// before it powers off or restarts, as on a Mac. A service that overrides it
// must call kpi_IOService_systemWillShutdown when done, which acknowledges it.
// One that needs no power from its parent stays on while the system sleeps.
inline bool join(IOService *service, bool on_in_sleep = false) noexcept {
    const State states[2] = {
        {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, 0x8002u, 2, on_in_sleep ? 0u : 2u, 0, 0, 0, 0, 0, 0, 0, 0},   // kIOPMPowerOn | kIOPMDeviceUsable
    };
    IOService *root = kpi_IOService_getPMRootDomain();
    if (!service || !root) return false;
    kpi_IOService_PMinit(service);
    kpi_IOService_joinPMtree(root, service);
    if (kpi_IOService_registerPowerDriver(service, service, const_cast<State *>(states), 2u) != kIOReturnSuccess)
        return false;
    kpi_IOService_makeUsable(service);
    return true;
}

} // namespace pectin::power
