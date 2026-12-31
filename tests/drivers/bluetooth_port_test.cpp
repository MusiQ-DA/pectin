// SPDX-License-Identifier: MIT
// Runs the port and worker of the real driver against a model of UARTA and the
// chip behind it.
#include "../../drivers/bluetooth/bluetooth_cyw43455.cpp"
#include <algorithm>
#include <cstdio>
#include <deque>
#include <vector>

using namespace pectin;
using namespace pectin::bt;
using Bytes = std::vector<uint8_t>;

namespace pectin::eth { bool get_mac_address(uint8_t *) noexcept { return false; } }
namespace pectin::vmm_identity { void enable_bluetooth() noexcept {} }

static const Bytes reset{1, 3, 12, 0}, reset_reply{4, 14, 4, 1, 3, 12, 0};
static const Bytes query{1, 0x79, 0xfc, 0};
static const Bytes query_reply{4, 14, 10, 1, 0x79, 0xfc, 0, 0x6b, 9, 8, 7, 6, 5};
static const Bytes mapped_reply{4, 14, 10, 1, 0x79, 0xfc, 0, 0x5c, 9, 8, 7, 6, 5};

// RTS stops the chip once the FIFO is full. The chip keeps the rest and
// continues in the middle of the packet as soon as there is room. Without its
// firmware it only listens at 115200 baud, and knows no chip query.
static struct Chip {
    static constexpr size_t kFifo = 32;
    std::deque<uint8_t> waiting, fifo;
    Bytes command, address;
    unsigned resets, queries, confused, records, starts;
    uint32_t baud, next_baud;
    bool cts = true, on = true, ready = true, broken = false;

    void send(const Bytes &b) { waiting.insert(waiting.end(), b.begin(), b.end()); }
    void refill();
    void power(bool up) {
        if (up && !on) { ++starts; ready = false; records = 0; baud = kBaudInit; next_baud = 0; }
        on = up;
        if (!up) { waiting.clear(); command.clear(); }
    }
    void receive(uint8_t b);
} chip;

static struct Uart {
    uint32_t dll, dlh, ier, lcr, mcr;
    uint32_t baud() const { return kUartClkHz / 16u / std::max(dll | dlh << 8, 1u); }
} uart;

static bool listens() { return chip.on && !chip.broken && uart.baud() / 10000 == chip.baud / 10000; }

void Chip::refill() {
    if (next_baud && waiting.empty() && fifo.empty()) { baud = next_baud; next_baud = 0; }
    while (listens() && fifo.size() < kFifo && !waiting.empty()) {
        fifo.push_back(waiting.front());
        waiting.pop_front();
    }
}
void Chip::receive(uint8_t b) {
    if (!listens()) return;
    command.push_back(b);
    if (command[0] != 1) { ++confused; command.clear(); return; }
    if (command.size() < 4 || command.size() < 4u + command[3]) return;
    const unsigned op = command[1] | command[2] << 8;
    if (command == reset) { ++resets; send(reset_reply); }
    else if (command == query && ready) { ++queries; send(query_reply); }
    else if (op == 0xfc18 || op == 0xfc2e || op == 0xfc4c || op == 0xfc01 || op == 0x1001) {
        send({4, 14, 4, 1, command[1], command[2], 0});
        if (op == 0xfc18) next_baud = command[6] | command[7] << 8 | command[8] << 16;
        if (op == 0xfc01) address.assign(command.begin() + 4, command.end());
        if (op == 0xfc4c && ++records == 248) { ready = true; next_baud = kBaudInit; }
    }
    command.clear();
}

void pectin::time_passes() { chip.refill(); clock_ns += 100000; }

static const MmioRegion *firmware, *gpio;

// 247 full records and a last one of 77 bytes.
static uint8_t firmware_byte(uint32_t at) {
    const uint32_t record = at / 258, in = at % 258;
    return in == 0 ? 0x4c : in == 1 ? 0xfc : in == 2 ? (record == 247 ? 77 : 255) : 0;
}

uint32_t MmioRegion::rd32(uint32_t offset) const noexcept {
    if (this == firmware) {
        uint32_t word = 0;
        for (unsigned i = 0; i < 4; ++i) word |= uint32_t(firmware_byte(offset + i)) << (8 * i);
        return word;
    }
    if (this == gpio) return offset == kGioData && chip.on ? kBtOnBit : 0;
    if (offset == kUartLcr) return uart.lcr;
    if (offset == kUartMcr) return uart.mcr;
    if (offset == kUartLsr) return (chip.fifo.empty() ? 0 : kLsrDr) | (chip.cts ? kLsrThre | kLsrTemt : 0);
    if (offset != kUartRbrThrDll || chip.fifo.empty()) return 0;
    const auto b = chip.fifo.front();
    chip.fifo.pop_front();
    return b;
}
void MmioRegion::wr32(uint32_t offset, uint32_t value) const noexcept {
    if (this == gpio) {
        if (offset == kGioData) chip.power(value & kBtOnBit);
        return;
    }
    if (offset == kUartLcr) uart.lcr = value;
    if (offset == kUartMcr) uart.mcr = value;
    if (offset == kUartIirFcr) chip.fifo.clear();
    if (offset == kUartIerDlh) (uart.lcr & kLcrDlab ? uart.dlh : uart.ier) = value;
    if (offset != kUartRbrThrDll) return;
    if (uart.lcr & kLcrDlab) uart.dll = value;
    else chip.receive(uint8_t(value));
}

extern "C" void *kpi_registerPrioritySleepWakeInterest(
    IOReturn (*)(void *, void *, uint32_t, IOService *, void *, unsigned long), void *, void *) { std::abort(); }

struct Port {
    IOLock lock{};
    IOSimpleLock irq_lock{};
    std::vector<uint8_t> rx = Bytes(kRxRingSize), tx = Bytes(kTxRingSize);
    BtUartService s{};

    explicit Port(bool irq = true) {
        chip = {};
        chip.baud = kBaudHigh;
        uart = {2, 0, 0, kLcr8n1, kMcrRtsAfe};
        firmware = &s.hcd;
        gpio = &s.gio;
        s.hw_ready = true;
        s.line = kLcr8n1;
        s.modem = kMcrRtsAfe;
        s.is_d0 = true;
        const uint8_t address[] = {1, 2, 3, 4, 5, 6};
        std::memcpy(s.address, address, sizeof address);
        s.lock = &lock;
        s.irq_lock = &irq_lock;
        s.irq_enabled = irq;
        s.rx_buf = rx.data();
        s.tx_buf = tx.data();
        s.port_state = kPdSTxqEmpty | kPdSTxqLowWater | kPdSRxqEmpty;
    }
    // Run the worker until it has nothing left to do.
    void work() {
        for (int i = 0; i < 4; ++i) {
            try { bt_io_worker(&s); } catch (Blocked) {}
            irq_lock.held = false;
            time_passes();
        }
    }
    void open(const char *who = "bluetoothd") {
        process = who;
        assert(bt_acquire_port(&s, false) == kIOReturnSuccess);
        assert(bt_execute_event(&s, kPdEActive, 1) == kIOReturnSuccess);
    }
    // macOS gives up the CPU and gets it back. Losing the power resets UART and chip.
    void sleep(bool keep_power) {
        power::CapabilityChange off{0, 0, 1, 0, 1, 0}, on{0, 0, 1, 0, 0, 1};
        assert(system_power(&s, nullptr, power::capability_change, nullptr, &off, 0) == kIOReturnSuccess);
        if (!keep_power) {
            uart = {};
            chip.fifo.clear();
            chip.power(false);
            chip.power(true); // EL2 puts BT_ON back
        }
        assert(system_power(&s, nullptr, power::capability_change, nullptr, &on, 0) == kIOReturnSuccess);
    }
    bool opens() {
        try { return bt_acquire_port(&s, false) == kIOReturnSuccess; }
        catch (Blocked) { return false; }
    }
    void close() {
        assert(bt_execute_event(&s, kPdEActive, 0) == kIOReturnSuccess);
        assert(bt_release_port(&s) == kIOReturnSuccess);
    }
    void write(Bytes b) {
        uint32_t n = 0;
        assert(bt_enqueue_data(&s, b.data(), b.size(), &n, false) == kIOReturnSuccess && n == b.size());
    }
    Bytes read(uint32_t most = kRxRingSize) {
        Bytes b(most);
        uint32_t n = 0;
        assert(bt_dequeue_data(&s, b.data(), most, &n, 0) == kIOReturnSuccess);
        b.resize(n);
        return b;
    }
};

static Bytes acl(uint16_t length) {
    Bytes b{2, 0x0b, 0x20, uint8_t(length), uint8_t(length >> 8)};
    for (unsigned i = 0; i < length; ++i) b.push_back(uint8_t(i * 7));
    return b;
}

// Bluetooth goes off while the chip is sending, then on again. What it still
// had to say must neither reach the next session nor hide its chip query. macOS
// turns Bluetooth off again if it reads the chip's own ID.
static unsigned reopen(bool irq) {
    unsigned failed = 0, unknown = 0;
    const Bytes packet = acl(600);
    for (unsigned heard = 1; heard < packet.size(); ++heard) {
        Port p(irq);
        p.open();
        p.work();
        chip.send({packet.begin(), packet.begin() + heard});
        p.work();
        p.close();
        chip.send({packet.begin() + heard, packet.end()});
        p.work();
        clock_ns += 1000000000;
        p.open();
        p.write(reset);
        p.work();
        Bytes seen = p.read();
        p.write(query);
        p.work();
        const Bytes id = p.read();
        seen.insert(seen.end(), id.begin(), id.end());
        Bytes expected = reset_reply;
        expected.insert(expected.end(), mapped_reply.begin(), mapped_reply.end());
        if (seen != expected) ++failed;
        if (std::search(seen.begin(), seen.end(), query_reply.begin(), query_reply.end()) != seen.end()) ++unknown;
    }
    if (failed) std::printf("%u of %zu cuts fail, %u show macOS the chip's own ID\n", failed, packet.size() - 1, unknown);
    return failed;
}

// The chip waits for the rest of a command it has seen the start of. It would
// take the next reset for it.
static bool half_sent() {
    Port p;
    p.open();
    p.write({1, 9, 0x10, 0, 1, 2, 0xfc, 6, 1, 2, 3, 4, 5, 6});
    for (int i = 0; i < 7; ++i) {
        const auto b = p.s.tx_buf[p.s.tx_head++];
        --p.s.tx_count;
        p.s.sent.command(b);
        chip.receive(b);
    }
    p.close();
    p.open();
    p.write(reset);
    p.work();
    return chip.resets == 1 && !chip.confused && p.read() == reset_reply;
}

// With the ring full, reading has to start the worker again.
static bool wakes_after_full_ring() {
    Port p;
    p.open();
    for (int i = 0; i < 40; ++i) chip.send(acl(500));
    p.work();
    assert(!chip.waiting.empty() && !p.s.irq_pending);
    p.read(1000);
    return p.s.irq_pending;
}

// A truncated packet must not cost more than one session.
static bool recovers() {
    Port p;
    p.open();
    chip.send({2, 0x0b, 0x20, 0xff, 0x03, 1, 2, 3});
    p.work();
    p.close();
    p.work();
    clock_ns += 1000000000;
    p.open();
    p.write(query);
    p.work();
    return p.read() == mapped_reply;
}

// BlueTool gets the driver's own answers. bluetoothd must not see the chip's.
static bool bluetool() {
    Port p;
    p.open("BlueTool");
    p.write(reset);
    p.write({1, 1, 0x10, 0});
    p.work();
    const Bytes own = p.read();
    chip.send(reset_reply);
    p.work();
    p.close();
    p.open();
    p.write(query);
    p.work();
    return own.size() == 22 && !chip.resets && p.read() == mapped_reply;
}

static const Bytes hardware_error{4, 16, 1, 1};

static bool shallow_sleep() {
    Port p;
    p.open();
    chip.send(query_reply);
    p.sleep(true);
    p.write(query);
    p.work();
    Bytes expected = mapped_reply;
    expected.insert(expected.end(), mapped_reply.begin(), mapped_reply.end());
    return !chip.starts && p.read() == expected;
}

// bluetoothd hears of it at once, its last words reach nobody, and it can only
// come back once the chip has its firmware again.
static bool power_lost(bool irq) {
    Port p(irq);
    p.open();
    p.write({1, 9, 0x10, 0});
    p.sleep(false);
    const bool told = p.read() == hardware_error;
    p.write({1, 9});
    p.close();
    const bool waits = !p.opens();
    p.work();
    const bool started = chip.ready && chip.records == 248 && chip.starts == 2 && !chip.confused &&
                         chip.address == Bytes{6, 5, 4, 3, 2, 1} && uart.baud() == kBaudHigh;
    p.open();
    p.write(query);
    p.work();
    return told && waits && started && p.read() == mapped_reply;
}

// The old session stays cut off when the chip is faster than bluetoothd.
static bool late_exit() {
    Port p;
    p.open();
    p.sleep(false);
    p.work();
    const unsigned resets = chip.resets;
    p.write(reset);
    p.work();
    const bool silent = chip.resets == resets && p.read() == hardware_error;
    p.close();
    p.open();
    p.write(reset);
    p.work();
    return silent && p.read() == reset_reply;
}

// Closed port: nobody to tell. A second loss in the middle of the start begins it again.
static bool lost_twice() {
    Port p;
    p.sleep(false);
    p.s.restart_due = false;
    p.s.restarting = true;
    p.sleep(false);
    p.s.restarting = false;
    p.work();
    p.open();
    p.write(query);
    p.work();
    return chip.ready && p.read() == mapped_reply;
}

// A chip that does not answer leaves the port shut until a later wake.
static bool dead_chip() {
    Port p;
    chip.broken = true;
    p.sleep(false);
    p.work();
    const bool shut = bt_acquire_port(&p.s, false) == kIOReturnNotReady;
    chip.broken = false;
    p.sleep(true);
    p.work();
    return shut && p.opens();
}

int main() {
    unsigned failed = 0;
    const auto check = [&](const char *name, bool ok) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
        failed += !ok;
    };
    const unsigned irq = reopen(true), polled = reopen(false);
    check("reopen in the middle of a packet", !irq && !polled);
    check("close with a command half sent", half_sent());
    check("wakeup after a full ring", wakes_after_full_ring());
    check("recovery from a truncated packet", recovers());
    check("BlueTool session", bluetool());
    check("sleep with power", shallow_sleep());
    check("sleep without power", power_lost(true) && power_lost(false));
    check("bluetoothd slower than the chip", late_exit());
    check("power lost while the chip starts", lost_twice());
    check("chip that does not start", dead_chip());
    return failed != 0;
}
