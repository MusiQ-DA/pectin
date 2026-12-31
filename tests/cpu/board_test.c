// Runs kernel/shim/board.h on this Mac against a model of the board that loses its registers, and
// that hangs, as the bus would, on an access to RP1 before the link is up.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"

typedef struct { uint64_t at; uint32_t value; } Cell;
enum { Bar0 = 0x410000, KeyPin = 2 };
static const uint64_t window = 0x1f00000000ULL;
static struct {
    Cell cells[4096];
    unsigned count;
    uint32_t config[1024], waited, perst_at, link_after, lose_step;
    int calibrated, reset, linked, never_links, no_calibration, stuck_serdes, wrong_device;
} m;

static uint32_t *cell(uint64_t at) {
    for (unsigned i = 0; i < m.count; ++i) if (m.cells[i].at == at) return &m.cells[i].value;
    assert(m.count < 4096);
    m.cells[m.count] = (Cell){at, 0};
    return &m.cells[m.count++].value;
}
static int in(uint64_t at, uint64_t base, uint64_t bytes) { return at >= base && at < base + bytes; }
static int link_up(void) {
    if (m.linked) return 1;
    const int ready = !m.never_links && m.calibrated && !m.reset && (*cell(RC + PcieControl) & PerstReleased) &&
                      !(*cell(RC + HardDebug) & SerdesOff) && m.waited - m.perst_at >= m.link_after;
    return m.linked = ready;
}

static void board_wait(uint32_t us) { m.waited += us; }

static uint32_t board_read(uint64_t at) {
    assert(!(at & 3));
    if (in(at, RC, 0x9310)) assert(!m.reset);
    if (at == RESCAL + 8) return m.calibrated && !m.no_calibration;
    if (at == RC + PcieStatus) return RootMode | (link_up() ? LinkUp : 0);
    if (in(at, RC + ConfigData, 0x1000)) {
        assert(link_up() && *cell(RC + ConfigIndex) == 1u << 20 && *cell(RC + Buses));
        assert(m.waited - m.perst_at >= 100000);
        return m.config[(at - RC - ConfigData) / 4];
    }
    if (at == RC + MdioWrite) return *cell(at) & (m.stuck_serdes ? UINT32_MAX : INT32_MAX);
    if (in(at, window, 0x800000)) assert(link_up() && m.config[1] & 2 && m.config[5] == 0 && m.config[4] == Bar0);
    return *cell(at);
}

static void board_write(uint64_t at, uint32_t v) {
    assert(!(at & 3));
    if (in(at, RC, 0x9310)) assert(!m.reset);
    if (at == RESCAL && (v & 1)) m.calibrated = 1;
    if (at == SW_INIT + 0x18 && v == BridgeResetBit) m.reset = 1, m.linked = 0;
    if (at == SW_INIT + 0x1c && v == BridgeResetBit) m.reset = 0;
    if (at == RC + PcieControl && (v & PerstReleased) && !(*cell(at) & PerstReleased)) m.perst_at = m.waited;
    if (in(at, RC + ConfigData, 0x1000)) {
        assert(link_up() && *cell(RC + ConfigIndex) == 1u << 20 && *cell(RC + Buses));
        const unsigned i = (at - RC - ConfigData) / 4;
        if (i) m.config[i] = v;
        return;
    }
    if (in(at, window, 0x800000)) assert(link_up() && (m.config[1] & 2));
    *cell(at) = v;
}

static void power_on(void) {
    memset(m.cells, 0, sizeof m.cells);
    memset(m.config, 0, sizeof m.config);
    m.count = 0;
    m.calibrated = m.reset = m.linked = 0;
    m.config[0] = m.wrong_device ? 0x1234 : Rp1;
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
    // Outbound window 0 at bus address 0.
    *cell(RC + 0x400c) = 0;
    *cell(RC + 0x4070) = 0xfff00000;
    *cell(RC + 0x4080) = 0x1f;
    for (unsigned i = 0; i < COUNT(bridge_offsets); ++i) *cell(RC + bridge_offsets[i]) = 0xb0000000 + i;
    *cell(RC + Buses) = buses;
    for (unsigned i = 0; i < COUNT(port_offsets); ++i) *cell(RC + port_offsets[i]) = 0x4310000 + i;
    m.config[1] = 0x00100146;
    m.config[4] = Bar0;
}

// What the drivers and the firmware set, listed apart from board.h: registers of the root port.
static const uint16_t needed[] = {0x188, 0x43c, 0x4dc, 0xa0c, 0xa20, 0x184c, 0x4008, 0x4034, 0x40b4, 0x40d4, 0x410c, 0x4110,
                                  0x40e4, 0x411c, 0x40ec, 0x4124, 0x405c, 0x40a0, 0x40a4, 0x40a8, 0x4164, 0x4168, 0x416c, 0x4170};

static void kernel_turns_off(void) {
    *cell(RC + PcieControl) &= ~(uint32_t)PerstReleased;
    *cell(RC + HardDebug) |= SerdesOff;
}

static BoardStep look(const Board *board, int *pressed) {
    const BoardStep step = restore_link(board);
    return step ? step : read_key(board, KeyPin, pressed);
}

static void finds_key(uint32_t buses) {
    static Board board;
    set_up(buses);
    for (unsigned i = 0; i < COUNT(needed); ++i) *cell(RC + needed[i]) = 0x5a5a0000 + i;
    memset(&board, 0x5a, sizeof board);
    save_board(&board);
    assert(board.linked && *cell(RC + Buses) == buses);
    kernel_turns_off();
    for (int press = 0; press < 2; ++press) {
        power_on();
        m.link_after = 60000;
        int pressed = !press;
        assert(restore_link(&board) == BoardDone);
        m.config[1] |= 2, m.config[4] = Bar0;
        *cell(window + PinLevels) = press ? 0 : 1u << KeyPin;
        assert(read_key(&board, KeyPin, &pressed) == BoardDone && pressed == press);
        assert(!(m.config[1] & BusMaster));  // RP1 must not reach the memory yet
        assert(*cell(window + 0xd0014) == 5 && *cell(window + 0xf000c) == 0xca);
        for (unsigned i = 0; i < COUNT(needed); ++i) assert(*cell(RC + needed[i]) == 0x5a5a0000 + i);
        disconnect();
        assert(!(*cell(RC + PcieControl) & PerstReleased) && (*cell(RC + HardDebug) & SerdesOff));
    }
}

static BoardStep fails(void (*breakage)(void)) {
    static Board board;
    int pressed;
    set_up(0x10100);
    save_board(&board);
    kernel_turns_off();
    breakage();
    power_on();
    return look(&board, &pressed);
}
static void no_calibration(void) { m.no_calibration = 1; }
static void stuck_serdes(void) { m.stuck_serdes = 1; }
static void never_links(void) { m.never_links = 1; }
static void wrong_device(void) { m.wrong_device = 1; }

int main(void) {
    finds_key(0x10100);
    finds_key(0);  // the firmware left the buses without numbers
    assert(fails(no_calibration) == BoardCalibration);
    assert(fails(stuck_serdes) == BoardSerdes);
    assert(fails(never_links) == BoardLink);
    assert(fails(wrong_device) == BoardEndpoint);

    // Without a link RP1 is not touched.
    static Board board;
    set_up(0x10100);
    m.linked = 0;
    m.never_links = 1;
    save_board(&board);
    assert(!board.linked);
    puts("PASS a look at the power key during a suspend to RAM");
}
