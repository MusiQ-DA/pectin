#include "suspend_bcm2712.hpp"

#include "boot_device.hpp"
#include "nvme_bcm2712.hpp"
#include "platform.hpp"
#include "power_plane.hpp"
#include "uconsole.hpp"

namespace pectin::suspend {
namespace {

SuspendTrace g_last;
volatile uint32_t g_parts;
bool g_keeps_memory;

bool supported() noexcept { return g_keeps_memory && bootdev::suspends_to_ram(); }

/* Only the uConsole has a key that EL2 can read without waking macOS. The argument is for test builds. */
int wanted() noexcept {
    int value = 0;
    return kpi_PE_parse_boot_argn("pectin_s2ram", &value, sizeof value) ? value : uconsole::present() ? 3 : 0;
}

/* The parts can change on another core meanwhile. The last choice must be for the latest of them. */
void apply(int want) noexcept {
    uint32_t parts;
    do {
        parts = __atomic_load_n(&g_parts, __ATOMIC_SEQ_CST);
        const Mode mode = choose(want, parts);
        set(supported() || mode == Mode::timed ? mode : want == 4 ? Mode::timed : Mode::off);
    } while (parts != __atomic_load_n(&g_parts, __ATOMIC_SEQ_CST));
}

}  // namespace

void use_settings(const char *settings) noexcept { g_keeps_memory = keeps_memory(settings); }

void can_resume(Part part, bool can) noexcept {
    if (can) __atomic_fetch_or(&g_parts, part, __ATOMIC_SEQ_CST);
    else __atomic_fetch_and(&g_parts, ~part, __ATOMIC_SEQ_CST);
    if (const int want = wanted(); want >= 3) apply(want);
}

void prepare() noexcept {
    /* Its driver says so again once the drive is off. Without one, it has nothing to say. */
    can_resume(nvme, pectin::nvme::may_lose_power());
    const int want = wanted();
    if (want < 2) return;
    apply(want);
    if (want < 3) return;
    const uint32_t missing = all_parts & ~__atomic_load_n(&g_parts, __ATOMIC_ACQUIRE);
    klog("[pectin:suspend] sleep: parts that can't resume so far 0x%x\n", missing);
}

void report() noexcept {
    MmioRegion memory;
    if (!memory.map(SUSPEND_TRACE_PA, sizeof(SuspendTrace))) return;
    SuspendTrace trace{};
    auto *words = reinterpret_cast<uint32_t *>(&trace);
    for (uint32_t i = 0; i < sizeof trace / 4; ++i) words[i] = memory.rd32(4 * i);
    if (!valid(trace)) return;
    memory.wr32(0, 0);
    g_last = trace;
    klog("[pectin:suspend] last suspend to RAM (%u): %s, stage %u, detail 0x%x\n", trace.cycles,
         describe(trace.stage), trace.stage, trace.detail);
}

bool timed() noexcept {
    static const bool on = wanted() == 2 || wanted() == 4;
    return on;
}

void publish(void *entry) noexcept {
    if (wanted() < 2) return;
    kpi_IORegistryEntry_setPropBool(entry, "SuspendToRAM", supported());
    if (!valid(g_last)) return;
    kpi_IORegistryEntry_setPropStr(entry, "LastSuspend", describe(g_last.stage));
    kpi_IORegistryEntry_setPropU64(entry, "LastSuspendStage", g_last.stage, 32u);
    kpi_IORegistryEntry_setPropU64(entry, "LastSuspendDetail", g_last.detail, 32u);
    kpi_IORegistryEntry_setPropU64(entry, "LastSuspendCycles", g_last.cycles, 32u);
}

bool set(Mode mode) noexcept {
    register uint64_t x0 __asm__("x0") = kModeCall;
    register uint64_t x1 __asm__("x1") = static_cast<uint64_t>(mode);
    register uint64_t x2 __asm__("x2") = uconsole::present() ? uconsole::kIrqPin : ~0ULL;
    if (mode == Mode::allow || mode == Mode::brief) __atomic_store_n(&power::power_loss, 1u, __ATOMIC_RELEASE);
    __asm__ volatile("hvc #0" : "+r"(x0) : "r"(x1), "r"(x2) : "memory");
    if (mode == Mode::timed || mode == Mode::brief) __atomic_store_n(&power::noting, 1u, __ATOMIC_RELEASE);
    return x0 == 0;
}

}  // namespace pectin::suspend
