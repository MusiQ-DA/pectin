// Runs kernel/shim/board.h on this Mac against a model of the board that loses its registers, and
// that hangs, as the bus would, on an access to RP1 before the link is up.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"

typedef struct { uint64_t at; uint32_t value; } Cell;
enum { Bar0 = 0x410000, Table = 0x410000, Sources = 0x108000, Entries = 61, KeyPin = 2, Express = 0x70, Msix = 0xb0 };
static const uint64_t window = 0x1f00000000ULL;
static struct {
    Cell cells[4096];
    unsigned count;
    uint32_t config[1024], waited, perst_at, link_after, lose_step;
    int calibrated, reset, linked, never_links, no_calibration, stuck_serdes, wrong_device, stuck_cache;
    unsigned enabled_early;
} m;

static uint32_t *cell(uint64_t at) {
    for (unsigned i = 0; i < m.count; ++i) if (m.cells[i].at == at) return &m.cells[i].value;
    assert(m.count < 4096);
    m.cells[m.count] = (Cell){at, 0};
    return &m.cells[m.count++].value;
}
static int in(uint64_t at, uint64_t base, uint64_t bytes) { return at >= base && at < base + bytes; }
// The D0 chip has seven pin registers. An access behind them raises an SError, although the device tree lists 0x20 bytes.
static int no_such_pin_register(uint64_t at) { return in(at, PINCTRL + 0x1c, 0x14); }
static int link_up(void) {
    if (m.linked) return 1;
    const int ready = !m.never_links && m.calibrated && !m.reset && (*cell(RC + PcieControl) & PerstReleased) &&
                      !(*cell(RC + HardDebug) & SerdesOff) && m.waited - m.perst_at >= m.link_after;
    return m.linked = ready;
}

static void board_wait(uint32_t us) { m.waited += us; }

static uint32_t board_read(uint64_t at) {
    assert(!(at & 3) && !no_such_pin_register(at));
    if (in(at, RC, 0x9310)) assert(!m.reset);
    if (at == RESCAL + 8) return m.calibrated && !m.no_calibration;
    if (at == RC + PcieStatus) return RootMode | (link_up() ? LinkUp : 0);
    if (in(at, RC + ConfigData, 0x1000)) {
        assert(link_up() && *cell(RC + ConfigIndex) == 1u << 20 && *cell(RC + Buses));
        assert(m.waited - m.perst_at >= 100000);
        return m.config[(at - RC - ConfigData) / 4];
    }
    if (at == RC + MdioWrite) return *cell(at) & (m.stuck_serdes ? UINT32_MAX : INT32_MAX);
    if (at == UNIT_CACHE) return (*cell(at) & 3) | (m.stuck_cache && (*cell(at) & 2) ? 4 : 0);
    if (in(at, window, 0x800000)) assert(link_up() && m.config[1] & 2 && m.config[5] == 0 && m.config[4] == Bar0);
    return *cell(at);
}

static void board_write(uint64_t at, uint32_t v) {
    assert(!(at & 3) && !no_such_pin_register(at));
    if (in(at, RC, 0x9310)) assert(!m.reset);
    if (at == RESCAL && (v & 1)) m.calibrated = 1;
    if (at == SW_INIT + 0x18 && v == BridgeResetBit) m.reset = 1, m.linked = 0;
    if (at == SW_INIT + 0x1c && v == BridgeResetBit) m.reset = 0;
    if (at == RC + PcieControl && (v & PerstReleased) && !(*cell(at) & PerstReleased)) m.perst_at = m.waited;
    if (in(at, RC + ConfigData, 0x1000)) {
        assert(link_up() && *cell(RC + ConfigIndex) == 1u << 20 && *cell(RC + Buses));
        const unsigned i = (at - RC - ConfigData) / 4;
        if (i == 0) return;
        m.config[i] = i == Msix / 4 ? (v & 0xc0000000) | (Entries - 1) << 16 | Express << 8 | MsixId : v;
        return;
    }
    if (in(at, window, 0x800000)) {
        assert(link_up() && (m.config[1] & 2));
        if (in(at, window + Sources + 0x808, 4 * Entries)) {  // the set alias
            const unsigned line = (at - window - Sources - 0x808) / 4;
            if (!(m.config[Msix / 4] >> 31) || !*cell(window + Table + 16 * line)) ++m.enabled_early;
            *cell(at - 0x800) |= v;
            return;
        }
    }
    *cell(at) = v;
}

static void power_on(void) {
    memset(m.cells, 0, sizeof m.cells);
    memset(m.config, 0, sizeof m.config);
    m.count = 0;
    m.calibrated = m.reset = m.linked = 0;
    m.config[0] = m.wrong_device ? 0x1234 : Rp1;
    m.config[0x34 / 4] = Msix;
    m.config[Msix / 4] = (Entries - 1) << 16 | Express << 8 | MsixId;
    m.config[Express / 4] = ExpressId;
    *cell(RC + HardDebug) = SerdesOff;
}

static void set_up(uint32_t buses) {
    memset(&m, 0, sizeof m);
    power_on();
    m.calibrated = 1;
    m.waited = 1000000;
    *cell(RC + HardDebug) = 0;
    *cell(RC + PcieControl) = PerstReleased;
    m.linked = 1;
    for (unsigned i = 0; i < COUNT(pcie_offsets); ++i) *cell(RC + pcie_offsets[i]) = 0xa0000000 + i;
    // Outbound window 0: 4 MiB and the message table behind it, at bus address 0.
    *cell(RC + 0x400c) = 0;
    *cell(RC + 0x4070) = 0xfff00000;
    *cell(RC + 0x4080) = 0x1f;
    for (unsigned i = 0; i < COUNT(bridge_offsets); ++i) *cell(RC + bridge_offsets[i]) = 0xb0000000 + i;
    *cell(RC + Buses) = buses;
    for (unsigned i = 0; i < COUNT(port_offsets); ++i) *cell(RC + port_offsets[i]) = 0x4310000 + i;
    m.config[1] = 0x00100146;
    m.config[4] = Bar0;
    for (unsigned i = 0; i < COUNT(express_offsets); ++i) m.config[(Express + express_offsets[i]) / 4] = 0x50 + i;
    m.config[Msix / 4] |= 1u << 31;
    for (unsigned i = 0; i < Entries; ++i) {
        for (unsigned k = 0; k < 3; ++k) *cell(window + Table + 16 * i + 4 * k) = 0xc0000000 + 4 * i + k;
        *cell(window + Table + 16 * i + 12) = i % 3 == 0;
        *cell(window + Sources + 8 + 4 * i) = i % 2 ? 9 : 0;
    }
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned k = 0; k < COUNT(mip_offsets); ++k) *cell(MIP(i) + mip_offsets[k]) = 0xd0 + 16 * i + k;
        for (unsigned k = 0; k < COUNT(gpio_offsets); ++k) *cell(GPIO_BANKS + 0x20 * i + gpio_offsets[k]) = 0xe0 + 16 * i + k;
        for (unsigned k = 0; k < COUNT(unit_offsets); ++k) *cell(UNIT(i) + unit_offsets[k]) = 0xf0 + 16 * i + k;
        *cell(UNIT(i)) = i ? 0 : 0x04090803 | 1u << 27;
    }
    *cell(UNIT_CACHE) = 1;
    for (unsigned i = 0; i < PinWords; ++i) *cell(PINCTRL + 4 * i) = 0x100 + i;
    *cell(MAILBOX + MailboxConfig) = 1;
}

// What the drivers and the firmware set, listed apart from board.h: registers of the root port and of GPIO bank 1.
static const uint16_t needed[] = {0x188, 0x43c, 0x4dc, 0xa0c, 0xa20, 0x184c, 0x4008, 0x4034, 0x40b4, 0x40d4, 0x410c, 0x4110,
                                  0x40e4, 0x411c, 0x40ec, 0x4124, 0x405c, 0x40a0, 0x40a4, 0x40a8, 0x4164, 0x4168, 0x416c, 0x4170};
static const uint8_t needed_gpio[] = {0x00, 0x04, 0x08, 0x0c, 0x10, 0x14, 0x18};

static BoardStep last;
static void begin(BoardStep step) { last = step; }

static void survives(uint32_t buses) {
    static Cell before[4096];
    static uint32_t config[1024];
    static Board board;
    set_up(buses);
    for (unsigned i = 0; i < COUNT(needed); ++i) *cell(RC + needed[i]) = 0x5a5a0000 + i;
    for (unsigned i = 0; i < COUNT(needed_gpio); ++i) *cell(GPIO_BANKS + 0x20 + needed_gpio[i]) = 0x5a5b0000 + i;
    memset(&board, 0x5a, sizeof board);
    save_board(&board);
    assert(board.linked && board.entries == Entries && *cell(RC + Buses) == buses);
    const unsigned count = m.count;
    memcpy(before, m.cells, sizeof before);
    memcpy(config, m.config, sizeof config);
    stop_board(&board);  // RP1 stops its transfers before its link goes down
    assert(!(m.config[1] & BusMaster) && !(*cell(RC + PcieControl) & PerstReleased) && (*cell(RC + HardDebug) & SerdesOff));
    power_on();
    m.link_after = 60000;
    // The key first, with nothing but the link. RP1 must not reach the memory yet.
    int pressed = 1;
    assert(connect_board(&board, begin) == BoardDone && last == BoardLink);
    m.config[1] |= 2, m.config[4] = Bar0;
    *cell(window + PinLevels) = 1u << KeyPin;
    assert(read_key(&board, KeyPin, &pressed) == BoardDone && !pressed && !(m.config[1] & BusMaster));
    assert(*cell(window + 0xd0014) == 5 && *cell(window + 0xf000c) == 0xca);
    *cell(window + PinLevels) = 0;
    assert(read_key(&board, KeyPin, &pressed) == BoardDone && pressed);
    *cell(window + SystemPll + 0x10) = 0x51000;
    assert(changed_clock(&board) == 8);
    *cell(window + SystemPll + 0x10) = 0;
    assert(!changed_clock(&board));
    assert(restore_board(&board, begin) == BoardDone && last == BoardTranslation && !m.enabled_early);
    config[1] &= 0xffff;  // the upper half is status
    assert(!memcmp(config, m.config, sizeof config));
    for (unsigned i = 0; i < count; ++i) {
        uint32_t want = before[i].value;
        const uint64_t at = before[i].at;
        for (unsigned k = 0; k < COUNT(port_offsets); ++k) if (at == RC + port_offsets[k]) want &= 0xffff;
        if (at == UNIT(0)) want = (want & ~(1u << 27)) | UnitClear;
        if (at == UNIT_CACHE) want |= CacheFlush;
        if (at == UNIT(1) || (at > UNIT(1) && at < UNIT(1) + 0x80)) continue;  // off before, so left alone
        if (*cell(at) != want) {
            printf("FAIL %#llx: %#x, not %#x\n", (unsigned long long)at, *cell(at), want);
            exit(1);
        }
    }
}

static BoardStep fails(void (*breakage)(void)) {
    static Board board;
    set_up(0x10100);
    save_board(&board);
    breakage();
    power_on();
    const BoardStep step = connect_board(&board, begin);
    return step ? step : restore_board(&board, begin);
}
static void no_calibration(void) { m.no_calibration = 1; }
static void stuck_serdes(void) { m.stuck_serdes = 1; }
static void never_links(void) { m.never_links = 1; }
static void wrong_device(void) { m.wrong_device = 1; }
static void stuck_cache(void) { m.stuck_cache = 1; }

int main(void) {
    survives(0x10100);
    survives(0);  // the firmware left the buses without numbers
    assert(fails(no_calibration) == BoardCalibration && last == BoardLink);
    assert(fails(stuck_serdes) == BoardSerdes);
    assert(fails(never_links) == BoardLink);
    assert(fails(wrong_device) == BoardEndpoint && last == BoardEndpoint);
    assert(fails(stuck_cache) == BoardTranslation);

    // Without a link neither RP1 nor its controller is touched, before or after.
    static Board board;
    set_up(0x10100);
    m.linked = 0;
    m.never_links = 1;
    save_board(&board);
    assert(!board.linked && !board.entries);
    stop_board(&board);
    assert(*cell(RC + PcieControl) & PerstReleased);
    power_on();
    assert(connect_board(&board, begin) == BoardDone && restore_board(&board, begin) == BoardDone && !m.calibrated && *cell(PINCTRL) == 0x100);
    puts("PASS board state across a suspend to RAM");
}
