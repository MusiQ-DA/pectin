// The record that EL2 leaves of a suspend to RAM, as the next start reads it. The kernel side is a stand-in.
#include "suspend_bcm2712.cpp"

#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
alignas(16384) unsigned char page[16384];
auto &memory = *reinterpret_cast<SuspendTrace *>(page);
char logged[256];
char shown[256];
bool argument, supported;

void show(const char *key, const char *value) {
    const auto used = strlen(shown);
    snprintf(shown + used, sizeof shown - used, "%s=%s;", key, value);
}
}

extern "C" {
uintptr_t kpi_ml_io_map(uint64_t address, uint64_t) { return assert(address == SUSPEND_TRACE_PA), reinterpret_cast<uintptr_t>(page); }
int kpi_PE_parse_boot_argn(const char *name, void *out, int size) {
    assert(!strcmp(name, "pectin_s2ram") && size == 4);
    const int normal = 3;
    if (argument) memcpy(out, &normal, 4);
    return argument;
}
bool kpi_IORegistryEntry_setPropStr(void *, const char *key, const char *value) { return show(key, value), true; }
bool kpi_IORegistryEntry_setPropBool(void *, const char *key, bool value) { return show(key, value ? "yes" : "no"), true; }
bool kpi_IORegistryEntry_setPropU64(void *, const char *key, uint64_t value, unsigned bits) {
    char text[24];
    assert(bits == 32);
    snprintf(text, sizeof text, "%llu", static_cast<unsigned long long>(value));
    return show(key, text), true;
}
void pectin_darwin_iolog_tramp(const char *format, const uint64_t *args, size_t count) {
    const auto text = [&](size_t i) { return reinterpret_cast<const char *>(args[i]); };
    if (count == 4)
        snprintf(logged, sizeof logged, "suspend %u: %s, %u, %#x", unsigned(args[0]), text(1), unsigned(args[2]), unsigned(args[3]));
    else snprintf(logged, sizeof logged, "%s", format);
}
}
bool pectin::bootdev::suspends_to_ram() noexcept { return supported; }
bool drive_saved = true;
bool pectin::nvme::may_lose_power() noexcept { return drive_saved; }
static bool uconsole_found;
bool pectin::uconsole::present() noexcept { return uconsole_found; }

using namespace pectin;

static void leave(uint32_t stage, uint32_t detail) {
    memory = {SUSPEND_TRACE_MAGIC, stage, detail, 3, suspend_trace_check(stage, detail, 3)};
    logged[0] = 0;
    suspend::report();
}

static_assert(suspend::keeps_memory(""));
static_assert(suspend::keeps_memory("[all]\nBOOT_UART=1\n# SDRAM_BANKLOW=3\nMY_SDRAM_BANKLOW=3\nSDRAM_BANKLOWER=3"));
static_assert(suspend::keeps_memory("[all]\nSDRAM_BANKLOW=1\r\nBOOT_UART=1") && suspend::keeps_memory(" SDRAM_BANKLOW = 1 "));
static_assert(!suspend::keeps_memory("[all]\nBOOT_UART=1\n\nSDRAM_BANKLOW=3\n") && !suspend::keeps_memory("SDRAM_BANKLOW=3"));
static_assert(!suspend::keeps_memory("SDRAM_BANKLOW=10") && !suspend::keeps_memory("SDRAM_BANKLOW=") && !suspend::keeps_memory("SDRAM_BANKLOW=0"));
static_assert(!suspend::keeps_memory("SDRAM_BANKLOW=3\nSDRAM_BANKLOW=1") && !suspend::keeps_memory("SDRAM_BANKLOW=1\nSDRAM_BANKLOW=3"));

// Power goes only when every part agreed.
static void chooses() {
    using namespace suspend;
    for (uint32_t bit = 1; bit < all_parts; bit <<= 1) assert(choose(3, all_parts & ~bit) == Mode::off);
    assert(choose(3, 0) == Mode::off && choose(3, all_parts) == Mode::allow);
    assert(choose(0, all_parts) == Mode::off && choose(1, all_parts) == Mode::off && choose(2, all_parts) == Mode::timed);
    assert(choose(4, all_parts) == Mode::brief && choose(4, all_parts & ~usb) == Mode::timed);
    for (uint32_t bit = 1; bit < all_parts; bit <<= 1) can_resume(Part(bit));
    assert(g_parts == all_parts);
    can_resume(usb, false);
    can_resume(usb, false);
    assert(g_parts == (all_parts & ~usb));
    can_resume(sd_card);
    assert(g_parts == (all_parts & ~usb));

    assert(!power::lost_power());
    power::power_loss = 2;
    power::note_sleep(power::Event::wakes);
    assert(power::lost_power());
    power::note_sleep(power::Event::awake);
    assert(power::lost_power());
    power::note_sleep(power::Event::falls_asleep);
    assert(!power::lost_power());
}

int main(int argc, char **) {
    chooses();
    leave(SuspendRestored, 0xb0);
    assert(!strcmp(logged, "suspend 3: the board's controllers came back, 7, 0xb0"));
    assert(!memory.magic);
    logged[0] = 0;
    suspend::report();
    assert(!logged[0]);  // only once
    leave(SuspendFailed, 4);
    assert(strstr(logged, "suspend 3") && strstr(logged, "failed, 8, 0x4"));
    for (uint32_t i = 0; i < sizeof memory / 4; ++i) {  // anything after a cold start
        memory = {SUSPEND_TRACE_MAGIC, SuspendAsked, 0, 1, suspend_trace_check(SuspendAsked, 0, 1)};
        assert(suspend::valid(memory));
        reinterpret_cast<uint32_t *>(&memory)[i] ^= 0x10000;
        assert(!suspend::valid(memory));
    }
    leave(SuspendWoken + 1, 0);
    assert(!logged[0]);

    assert(suspend::wanted() == 0);  // no key to wake with
    uconsole_found = true;
    assert(suspend::wanted() == 3);
    uconsole_found = false;

    argument = argc > 1;
    supported = argc > 2;
    if (argc != 4) suspend::use_settings(argc == 5 ? "SDRAM_BANKLOW=3" : "[all]");
    const bool able = argc == 3;
    assert(suspend::supported() == able);
    suspend::publish(page);  // the last valid record is the failed one from above
    const char *expected = argc == 1 ? "" : !able
        ? "SuspendToRAM=no;LastSuspend=a step of the board's controllers failed;LastSuspendStage=8;LastSuspendDetail=4;LastSuspendCycles=3;"
        : "SuspendToRAM=yes;LastSuspend=a step of the board's controllers failed;LastSuspendStage=8;LastSuspendDetail=4;LastSuspendCycles=3;";
    assert(!strcmp(shown, expected));
    if (!able) {  // an SSD that is still on keeps the power until its driver has turned it off
        argument = false;  // so nothing asks EL2, which is not here
        for (int saved = 2; saved--;) {
            drive_saved = saved;
            suspend::prepare();
            assert(!!(suspend::g_parts & suspend::nvme) == !!saved);
        }
    }
    puts("PASS suspend record and conditions");
}
