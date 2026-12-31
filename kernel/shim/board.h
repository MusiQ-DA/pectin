// What a suspend to RAM takes from the board besides the interrupt controller: the PCIe link to RP1,
// RP1's bus address and interrupt messages, the pin functions, the firmware mailbox's interrupt and
// the address translation of the display and the decoder. EL2 reads the registers before the suspend
// and writes the same values back, so the kernel finds the board as the firmware and the drivers set
// it up. RP1's own peripherals, and controllers with a state of their own, belong to their drivers.
//
// It also has what EL2 needs to look at the power key while macOS sleeps: the board's clock, which
// wakes it every few seconds, and one pin of RP1.
//
// The includer provides board_read(), board_write() and board_wait(microseconds).
#pragma once
#include <stdint.h>

static uint32_t board_read(uint64_t address);
static void board_write(uint64_t address, uint32_t value);
static void board_wait(uint32_t microseconds);

// Addresses from bcm2712-rpi-cm5l-cm5io.dtb. Offsets as in platform/bcm2712/pcie.hpp and nvme_bcm2712.cpp.
#define RC         0x1000120000ULL
#define RESCAL     0x1000119500ULL
#define SW_INIT    0x1001504318ULL
#define MIP(i)     (0x1000130000ULL + 0x1000ULL * (i))
#define PINCTRL    0x107d504100ULL /* PinWords registers on the D0 chip. C0 has more, which this does not keep. */
#define GPIO_BANKS 0x107d508500ULL
#define MAILBOX    0x107c013880ULL
#define UNIT(i)    ((i) ? 0x1000005200ULL : 0x1000005100ULL)
#define UNIT_CACHE 0x1000005b00ULL
#define MESSAGE    0x06000fc0ULL /* for the firmware. vc_mailbox.cpp leaves it to EL2. */

// PCIe settings in the order they go back. Status and link state are not among them.
static const uint16_t pcie_offsets[] = {
    0x4008,                                                                 // access, burst size and memory size
    0x402c, 0x4030, 0x4034, 0x4038, 0x403c, 0x4040,                         // inbound windows 1 to 3
    0x40b0, 0x40ac, 0x40b8, 0x40b4, 0x40c0, 0x40bc,                         // their targets, enable bit last
    0x40d4, 0x40d8, 0x40dc, 0x40e0, 0x40e4, 0x40e8, 0x40ec, 0x40f0,         // inbound windows 4 to 7
    0x4110, 0x410c, 0x4118, 0x4114, 0x4120, 0x411c, 0x4128, 0x4124,
    0x400c, 0x4010, 0x4070, 0x4080, 0x4084,                                 // outbound windows 0 to 3
    0x4014, 0x4018, 0x4074, 0x4088, 0x408c,
    0x401c, 0x4020, 0x4078, 0x4090, 0x4094,
    0x4024, 0x4028, 0x407c, 0x4098, 0x409c,
    0x04dc, 0x04f8, 0x043c, 0x0188, 0x00dc,                                 // link and root capability, class, byte order, speed
    0x40a4, 0x4170, 0x40a8, 0x405c, 0x184c,                                 // errors and time limits, clock period
    0x416c, 0x40a0, 0x4168, 0x4164, 0x0a0c, 0x0a20,                         // memory priority
};
static const uint8_t bridge_offsets[] = {0x18, 0x20, 0x24, 0x28, 0x2c, 0x3c};  // bus numbers first
static const uint8_t port_offsets[] = {0xb4, 0xc8, 0xbc, 0x04};             // low halves: the high ones are status
static const uint8_t express_offsets[] = {0x08, 0x28, 0x10};                // likewise, the link control last
static const uint8_t mip_offsets[] = {0x60, 0x70, 0x20, 0x30, 0x40, 0x50};
static const uint8_t gpio_offsets[] = {0x00, 0x04, 0x08, 0x0c, 0x10, 0x18, 0x14};  // value before direction, mask last
static const uint8_t pll_offsets[] = {0x00, 0x08, 0x0c, 0x10, 0x14};        // lock, multiplier, fraction, dividers
static const uint8_t unit_offsets[] = {0x24, 0x14, 0x1c, 0x20, 0x04, 0x30};
#define COUNT(a) (sizeof(a) / sizeof(a)[0])

// The device tree gives the pin registers 0x20 bytes, but there is nothing at 0x1c: an access raises an SError. EL2 can't
// take one, and the firmware refuses every request while it is pending.
enum { EndpointBars = 6, MessageCount = 64, PinWords = 7 };
typedef enum {
    BoardDone, BoardCalibration, BoardSerdes, BoardMode, BoardLink, BoardEndpoint, BoardMessages, BoardTranslation
} BoardStep;

typedef struct {
    uint32_t linked;                                   // RP1 answered before the suspend
    uint32_t pcie[COUNT(pcie_offsets)], bridge[COUNT(bridge_offsets)], port[COUNT(port_offsets)];
    uint32_t command, bars[EndpointBars];
    uint32_t express, express_control[COUNT(express_offsets)];
    uint32_t msix, msix_control, entries;              // 0 entries: no messages
    uint64_t table, sources, peripherals;              // RP1 as the cores see it
    uint32_t clock[5];                                 // of its system PLL
    uint32_t message[MessageCount][4], source[MessageCount];
    uint32_t mip[2][COUNT(mip_offsets)], pins[PinWords], gpio[2][COUNT(gpio_offsets)], mailbox;
    uint32_t cache, unit[2][COUNT(unit_offsets)], unit_control[2];
} Board;

enum {
    PcieControl = 0x4064, PcieStatus = 0x4068, HardDebug = 0x4304, MdioAddress = 0x1100, MdioWrite = 0x1104,
    ConfigData = 0x8000, ConfigIndex = 0x9000, Buses = 0x18, DefaultBuses = 0x10100,
    LinkUp = 0x30, RootMode = 1 << 7, PerstReleased = 4, BusMaster = 4, SerdesOff = 1 << 27, ClockOverrides = 0x310002,
    BridgeResetBank = 0x18, BridgeResetBit = 1 << 12,  // reset 0x2c
    Rp1 = 0x00011de4, ExpressId = 0x10, MsixId = 0x11, SourceTable = 0x108008,
    SourceSet = 0x800, SourceBits = 1 | 1 << 3, MailboxConfig = 0x1c, CacheOn = 1, CacheFlush = 2, CacheBusy = 4,
    // RP1's peripherals. The pins are those of the 40-pin header.
    SystemPll = 0x20000, PinControl = 0xd0004, PinLevels = 0xe0008, PadControl = 0xf0004,
    PinIsGpio = 5, PadInputPulledUp = 1 << 6 | 1 << 3 | 1 << 1, PadOutputOff = 1 << 7, HeaderPins = 28,
    UnitFaults = 1 << 27 | 1 << 20 | 1 << 12, UnitClear = 1 << 2, UnitBusy = 1 << 7
};

static inline int board_poll(uint64_t address, uint32_t mask, uint32_t value, uint32_t microseconds) {
    for (uint32_t waited = 0;; waited += 100) {
        if ((board_read(address) & mask) == value) return 1;
        if (waited >= microseconds) return 0;
        board_wait(100);
    }
}

// RP1 is the only device on its bus. The caller has selected it.
static inline uint32_t rp1_config(uint32_t offset) { return board_read(RC + ConfigData + offset); }
static inline void set_rp1_config(uint32_t offset, uint32_t value) { board_write(RC + ConfigData + offset, value); }

static inline void save_rp1(Board *b) {
    // The firmware may leave the buses without numbers.
    const uint32_t buses = board_read(RC + Buses), index = board_read(RC + ConfigIndex);
    if (!buses) board_write(RC + Buses, DefaultBuses);
    board_write(RC + ConfigIndex, 1u << 20);
    b->linked = rp1_config(0) == Rp1;
    b->entries = b->express = b->msix = 0;
    if (b->linked) {
        b->command = rp1_config(4) & 0xffff;
        for (unsigned i = 0; i < EndpointBars; ++i) b->bars[i] = rp1_config(0x10 + 4 * i);
        for (unsigned at = rp1_config(0x34) & 0xfc, n = 0; at >= 0x40 && n < 48; ++n) {
            const uint32_t head = rp1_config(at);
            if ((head & 0xff) == ExpressId) b->express = at;
            if ((head & 0xff) == MsixId) b->msix = at;
            at = head >> 8 & 0xfc;
        }
        for (unsigned i = 0; b->express && i < COUNT(express_offsets); ++i)
            b->express_control[i] = rp1_config(b->express + express_offsets[i]) & 0xffff;
        b->msix_control = b->msix ? rp1_config(b->msix) : 0;
    }
    board_write(RC + ConfigIndex, index);
    if (!buses) board_write(RC + Buses, 0);
}

static inline void save_board(Board *b) {
    b->linked = 0;
    if ((board_read(RC + PcieStatus) & LinkUp) == LinkUp) {
        for (unsigned i = 0; i < COUNT(pcie_offsets); ++i) b->pcie[i] = board_read(RC + pcie_offsets[i]);
        for (unsigned i = 0; i < COUNT(bridge_offsets); ++i) b->bridge[i] = board_read(RC + bridge_offsets[i]);
        for (unsigned i = 0; i < COUNT(port_offsets); ++i) b->port[i] = board_read(RC + port_offsets[i]) & 0xffff;
        save_rp1(b);
    }
    // Outbound window 0 leads to BAR1, the peripherals, and to BAR0, the messages. rp1_msi.cpp checks both.
    if (b->linked) {
        const uint32_t limits = board_read(RC + 0x4070);
        const uint64_t window = (uint64_t)(board_read(RC + 0x4080) & 0xff) << 32 | (uint64_t)(limits >> 4 & 0xfff) << 20;
        const uint64_t bus = board_read(RC + 0x400c);
        b->table = window + (b->bars[0] & ~15u) - bus;
        b->peripherals = window + (b->bars[1] & ~15u) - bus;
        b->sources = b->peripherals + SourceTable;
        for (unsigned i = 0; i < COUNT(pll_offsets); ++i) b->clock[i] = board_read(b->peripherals + SystemPll + pll_offsets[i]);
    }
    if (b->linked && b->msix_control >> 31) {
        const uint32_t entries = (b->msix_control >> 16 & 0x7ff) + 1;
        b->entries = entries < MessageCount ? entries : MessageCount;
        for (unsigned i = 0; i < b->entries; ++i) {
            for (unsigned k = 0; k < 4; ++k) b->message[i][k] = board_read(b->table + 16 * i + 4 * k);
            b->source[i] = board_read(b->sources + 4 * i) & SourceBits;
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned k = 0; k < COUNT(mip_offsets); ++k) b->mip[i][k] = board_read(MIP(i) + mip_offsets[k]);
        for (unsigned k = 0; k < COUNT(gpio_offsets); ++k) b->gpio[i][k] = board_read(GPIO_BANKS + 0x20 * i + gpio_offsets[k]);
        for (unsigned k = 0; k < COUNT(unit_offsets); ++k) b->unit[i][k] = board_read(UNIT(i) + unit_offsets[k]);
        b->unit_control[i] = board_read(UNIT(i));
    }
    b->cache = board_read(UNIT_CACHE);
    for (unsigned i = 0; i < PinWords; ++i) b->pins[i] = board_read(PINCTRL + 4 * i);
    b->mailbox = board_read(MAILBOX + MailboxConfig);
}

// RP1's USB, display and audio read and write the memory by themselves. They must not while the
// firmware takes the memory's clock away. Only restore_board() brings RP1 back, without their state.
static inline void stop_board(const Board *b) {
    if (!b->linked) return;
    if (!b->bridge[0]) board_write(RC + Buses, DefaultBuses);
    board_write(RC + ConfigIndex, 1u << 20);
    set_rp1_config(4, b->command & ~(uint32_t)BusMaster);
    (void)rp1_config(4);
    board_wait(1000);  // for the transfers under way
    board_write(RC + PcieControl, board_read(RC + PcieControl) & ~(uint32_t)PerstReleased);
    board_write(RC + HardDebug, board_read(RC + HardDebug) | SerdesOff);
    board_wait(1000);
}

static inline int set_serdes(uint32_t address, uint32_t value) {
    board_write(RC + MdioAddress, address);
    (void)board_read(RC + MdioAddress);
    board_write(RC + MdioWrite, 1u << 31 | value);
    return board_poll(RC + MdioWrite, 1u << 31, 0, 1000);
}

// The calibration serves PCIe1 too, whose driver starts its own link afterwards.
static inline BoardStep restore_link(const Board *b) {
    board_write(RESCAL, board_read(RESCAL) | 1);
    if (!board_poll(RESCAL + 8, 1, 1, 1000)) return BoardCalibration;
    board_write(RESCAL, board_read(RESCAL) & ~1u);

    board_write(SW_INIT + BridgeResetBank, BridgeResetBit);
    board_wait(200);
    board_write(SW_INIT + BridgeResetBank + 4, BridgeResetBit);
    board_wait(200);
    board_write(RC + PcieControl, board_read(RC + PcieControl) & ~(uint32_t)(PerstReleased | 1));
    board_write(RC + HardDebug, board_read(RC + HardDebug) & ~(uint32_t)(SerdesOff | ClockOverrides));
    board_wait(200);
    if (!(board_read(RC + PcieStatus) & RootMode)) return BoardMode;
    for (unsigned i = 0; i < COUNT(pcie_offsets); ++i) board_write(RC + pcie_offsets[i], b->pcie[i]);

    // A 54 MHz reference clock, as for PCIe1 in nvme_bcm2712.cpp. The first write selects the block.
    static const uint16_t serdes[][2] = {{0x1f, 0x1600}, {0x16, 0x50b9}, {0x17, 0xbda1}, {0x18, 0x0094},
                                         {0x19, 0x97b4}, {0x1b, 0x5030}, {0x1c, 0x5030}, {0x1e, 0x0007}};
    for (unsigned i = 0; i < COUNT(serdes); ++i)
        if (!set_serdes(serdes[i][0], serdes[i][1])) return BoardSerdes;
    board_wait(200);

    // PCI Express asks for 100 ms between the end of the reset and the first configuration cycle.
    board_write(RC + PcieControl, board_read(RC + PcieControl) | PerstReleased);
    board_wait(100000);
    return board_poll(RC + PcieStatus, LinkUp, LinkUp, 250000) ? BoardDone : BoardLink;
}

// Makes RP1 answer to the cores, but not access the memory. The caller puts the old index back.
static inline BoardStep open_rp1(const Board *b) {
    if (!b->bridge[0]) board_write(RC + Buses, DefaultBuses);
    for (unsigned i = b->bridge[0] ? 0 : 1; i < COUNT(bridge_offsets); ++i) board_write(RC + bridge_offsets[i], b->bridge[i]);
    for (unsigned i = 0; i < COUNT(port_offsets); ++i) board_write(RC + port_offsets[i], b->port[i]);
    board_write(RC + ConfigIndex, 1u << 20);
    // RP1 may ask for more time while it starts.
    if (!board_poll(RC + ConfigData, UINT32_MAX, Rp1, 1000000)) return BoardEndpoint;
    for (unsigned i = 0; i < EndpointBars; ++i) set_rp1_config(0x10 + 4 * i, b->bars[i]);
    for (unsigned i = 0; i < 2; ++i)
        if (rp1_config(0x10 + 4 * i) != b->bars[i]) return BoardEndpoint;
    set_rp1_config(4, b->command & ~(uint32_t)BusMaster);
    return BoardDone;
}

static inline void close_rp1(const Board *b, uint32_t index) {
    board_write(RC + ConfigIndex, index);
    if (!b->bridge[0]) board_write(RC + Buses, 0);
}

static inline BoardStep restore_rp1(const Board *b) {
    const uint32_t index = board_read(RC + ConfigIndex);
    BoardStep step = open_rp1(b);
    if (step != BoardDone) return step;
    for (unsigned i = 0; b->express && i < COUNT(express_offsets); ++i)
        set_rp1_config(b->express + express_offsets[i], b->express_control[i]);
    set_rp1_config(4, b->command);
    if (b->entries) {
        for (unsigned i = 0; i < b->entries; ++i) board_write(b->table + 16 * i + 12, 1);
        set_rp1_config(b->msix, b->msix_control);
        for (unsigned i = 0; i < b->entries; ++i)
            for (unsigned k = 0; k < 4; ++k) board_write(b->table + 16 * i + 4 * k, b->message[i][k]);
        if (rp1_config(b->msix) >> 31 == 0 || board_read(b->table + 12) != b->message[0][3]) step = BoardMessages;
        // The sources come last, once every message has its route.
        for (unsigned i = 0; step == BoardDone && i < b->entries; ++i)
            if (b->source[i]) board_write(b->sources + SourceSet + 4 * i, b->source[i]);
    }
    close_rp1(b, index);
    return step;
}

// The AXP228 pulls a pin of RP1 low from a press of the power key until its event is cleared. RP1 has
// lost the pin's settings. The driver sets it up in the same way.
static inline BoardStep read_key(const Board *b, unsigned pin, int *pressed) {
    const uint32_t index = board_read(RC + ConfigIndex);
    const BoardStep step = open_rp1(b);
    if (step != BoardDone) return step;
    board_write(b->peripherals + PadControl + 4 * pin, PadOutputOff | PadInputPulledUp);
    board_write(b->peripherals + PinControl + 8 * pin, PinIsGpio);
    board_wait(1000);
    *pressed = !(board_read(b->peripherals + PinLevels) >> pin & 1);
    close_rp1(b, index);
    return BoardDone;
}

// One bit for each register of RP1's system PLL that differs from before. The drivers don't set it up.
static inline uint32_t changed_clock(const Board *b) {
    uint32_t changed = 0;
    for (unsigned i = 0; b->linked && i < COUNT(pll_offsets); ++i)
        if (board_read(b->peripherals + SystemPll + pll_offsets[i]) != b->clock[i]) changed |= 1u << i;
    return changed;
}

static inline BoardStep restore_translation(const Board *b) {
    if ((b->cache & CacheOn) && (b->unit_control[0] | b->unit_control[1])) {
        board_write(UNIT_CACHE, CacheOn | CacheFlush);
        if (!board_poll(UNIT_CACHE, CacheBusy, 0, 1000)) return BoardTranslation;
    }
    for (unsigned i = 0; i < 2; ++i) {
        if (!b->unit_control[i]) continue;
        for (unsigned k = 0; k < COUNT(unit_offsets); ++k) board_write(UNIT(i) + unit_offsets[k], b->unit[i][k]);
        board_write(UNIT(i), (b->unit_control[i] & ~(uint32_t)(UnitFaults | UnitBusy)) | UnitClear);
        if (!board_poll(UNIT(i), UnitBusy, 0, 1000)) return BoardTranslation;
    }
    return BoardDone;
}

// Both report each step before it starts, and stop at the first that fails. After connect_board() RP1's
// link is up, which is enough for read_key(). stop_board() ends that again.
static inline BoardStep connect_board(const Board *b, void (*begin)(BoardStep)) {
    for (unsigned i = 0; i < PinWords; ++i) board_write(PINCTRL + 4 * i, b->pins[i]);
    for (unsigned i = 0; i < 2; ++i) {
        for (unsigned k = 0; k < COUNT(gpio_offsets); ++k) board_write(GPIO_BANKS + 0x20 * i + gpio_offsets[k], b->gpio[i][k]);
        for (unsigned k = 0; k < COUNT(mip_offsets); ++k) board_write(MIP(i) + mip_offsets[k], b->mip[i][k]);
    }
    board_write(MAILBOX + MailboxConfig, b->mailbox);
    if (!b->linked) return BoardDone;
    begin(BoardLink);
    return restore_link(b);
}

static inline BoardStep restore_board(const Board *b, void (*begin)(BoardStep)) {
    if (b->linked) {
        begin(BoardEndpoint);
        const BoardStep step = restore_rp1(b);
        if (step != BoardDone) return step;
    }
    begin(BoardTranslation);
    return restore_translation(b);
}

// The clock is part of the power chip, which only the firmware talks to. Registers and tags as in
// drivers/rtc/rtc_bcm2712.hpp. The kernel must not run meanwhile: a reply to it would get lost.
enum { ClockTime, ClockAlarm, ClockAlarmPending, ClockAlarmOn };
enum {
    MailboxRead = 0x00, MailboxStatus = 0x18, MailboxWrite = 0x20, MailboxFull = 1u << 31, MailboxEmpty = 1 << 30,
    PropertyChannel = 8, ReadClock = 0x00030087, WriteClock = 0x00038087, MessageDone = 1u << 31
};

static inline int clock_call(uint32_t tag, uint32_t which, uint32_t *value) {
    // One word after the other: an array on the stack could be filled with unaligned writes, which EL2 can't do.
    const uint32_t address = (uint32_t)MESSAGE | PropertyChannel;
    board_write(MESSAGE, 32);
    board_write(MESSAGE + 4, 0);
    board_write(MESSAGE + 8, tag);
    board_write(MESSAGE + 12, 8);
    board_write(MESSAGE + 16, 0);
    board_write(MESSAGE + 20, which);
    board_write(MESSAGE + 24, *value);
    board_write(MESSAGE + 28, 0);
    if (!board_poll(MAILBOX + MailboxStatus, MailboxFull, 0, 200000)) return 0;
    board_write(MAILBOX + MailboxWrite, address);
    do {
        if (!board_poll(MAILBOX + MailboxStatus, MailboxEmpty, 0, 200000)) return 0;
    } while (board_read(MAILBOX + MailboxRead) != address);
    if (board_read(MESSAGE + 4) != MessageDone || !(board_read(MESSAGE + 16) & MessageDone)) return 0;
    *value = board_read(MESSAGE + 24);
    return 1;
}
static inline int read_clock(uint32_t which, uint32_t *value) { return *value = 0, clock_call(ReadClock, which, value); }
static inline int write_clock(uint32_t which, uint32_t value) { return clock_call(WriteClock, which, &value); }

// The kernel keeps something else in the alarm's register, see pmic_clock.hpp. So EL2 gives it back.
typedef struct { uint32_t alarm, on; } Alarm;
static inline int save_alarm(Alarm *a) { return read_clock(ClockAlarm, &a->alarm) && read_clock(ClockAlarmOn, &a->on); }

static inline int set_alarm(uint32_t seconds) {
    uint32_t now, alarm, on;
    return read_clock(ClockTime, &now) && write_clock(ClockAlarmPending, 1) && write_clock(ClockAlarm, now + seconds) &&
           write_clock(ClockAlarmOn, 1) && read_clock(ClockAlarm, &alarm) && alarm == now + seconds &&
           read_clock(ClockAlarmOn, &on) && (on & 1);
}

static inline int restore_alarm(const Alarm *a) {
    const int off = write_clock(ClockAlarmOn, 0), clear = write_clock(ClockAlarmPending, 1);
    return write_clock(ClockAlarm, a->alarm) && (!(a->on & 1) || write_clock(ClockAlarmOn, 1)) && off && clear;
}
