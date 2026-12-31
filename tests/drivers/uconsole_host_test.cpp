// Host ASan/UBSan tests for the pure uConsole helpers:
//   - AXP228 bit-banged I2C and register decoding
//   - DSI timing/clock/D-PHY/DMA calculations
//   - cwu50 panel variant/init tables
//   - OCP8178 backlight framing
//   - battery reports for the macOS power source
//   - brightness fixed point, nits and levels
//   - uConsole pin reservations

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "uconsole.hpp"
#include "axp228_regs.hpp"
#include "backlight_ocp8178.hpp"
#include "battery_uconsole.hpp"
#include "brightness_uconsole.hpp"
#include "panel_size.hpp"
#include "dsi_rp1_regs.hpp"
#include "panel_cwu50.hpp"

using namespace pectin;

namespace {

// ---------------------------------------------------------------------------
// A small I2C slave + open-drain bus mock.
// ---------------------------------------------------------------------------
struct I2cSlave {
    bool ack_enabled = true;
    uint8_t read_byte = 0;
    std::vector<uint8_t> written;

    enum class Phase { address, write_data, read_data };
    Phase phase = Phase::address;
    bool active = false;
    bool sda_low = false;
    bool ack_clock = false;
    bool read_ack_clock = false;
    int bit_count = 0;
    uint8_t byte = 0;
    int read_bit = -1;
    bool last_read_acked = false;
    bool saw_rise = false;

    void start() {
        saw_rise = false;
        active = true;
        phase = Phase::address;
        sda_low = false;
        ack_clock = false;
        read_ack_clock = false;
        bit_count = 0;
        byte = 0;
        read_bit = -1;
    }
    void stop() {
        saw_rise = false;
        active = false;
        sda_low = false;
        ack_clock = false;
        read_ack_clock = false;
        read_bit = -1;
    }
    void scl_rise(bool sda_high) {
        if (!active) return;
        saw_rise = true;
        if (phase == Phase::read_data) {
            if (read_ack_clock) last_read_acked = !sda_high;
            return;
        }
        if (!ack_clock) byte = static_cast<uint8_t>((byte << 1) | (sda_high ? 1u : 0u));
    }
    void scl_fall() {
        if (!active || !saw_rise) return;
        if (phase == Phase::read_data) {
            if (read_ack_clock) {
                read_ack_clock = false;
                sda_low = false;
                read_bit = -1;
                return;
            }
            if (read_bit < 0) return;
            ++read_bit;
            if (read_bit >= 8) {
                sda_low = false; // release for the host ACK/NACK clock
                read_ack_clock = true;
            } else {
                sda_low = ((read_byte >> (7 - read_bit)) & 1u) == 0u;
            }
            return;
        }
        if (ack_clock) {
            ack_clock = false;
            sda_low = false;
            const uint8_t completed = byte;
            byte = 0;
            bit_count = 0;
            if (phase == Phase::address) {
                written.push_back(completed);
                if (completed & 1u) {
                    phase = Phase::read_data;
                    read_bit = 0;
                    sda_low = ((read_byte >> 7) & 1u) == 0u;
                } else {
                    phase = Phase::write_data;
                }
            } else if (phase == Phase::write_data) {
                written.push_back(completed);
            }
            return;
        }
        ++bit_count;
        if (bit_count == 8) {
            ack_clock = true;
            sda_low = ack_enabled;
        }
    }
};

struct MockBus {
    I2cSlave *slave = nullptr;
    bool host_sda_low = false;
    bool host_scl_low = false;
    bool prev_scl = true;
    bool prev_sda = true;
    int stretch_delays = 0;
    uint64_t now_us = 0;

    bool sclHigh() const { return !host_scl_low && stretch_delays == 0; }
    bool sdaHigh() const { return !host_sda_low && !(slave && slave->sda_low); }

    void update() {
        const bool scl = sclHigh();
        const bool sda = sdaHigh();
        if (scl && prev_scl) {
            if (prev_sda && !sda && slave) slave->start();
            else if (!prev_sda && sda && slave) slave->stop();
        } else if (!prev_scl && scl && slave) {
            slave->scl_rise(sda);
        } else if (prev_scl && !scl && slave) {
            slave->scl_fall();
        }
        prev_scl = scl;
        prev_sda = sda;
    }
    void sdaLow() { host_sda_low = true; update(); }
    void sdaRelease() { host_sda_low = false; update(); }
    void sclLow() { host_scl_low = true; update(); }
    void sclRelease() {
        host_scl_low = false;
        if (stretch_delays > 0) {
            // SCL is held low by the slave until the stretch counter expires.
            prev_scl = false;
        } else {
            update();
        }
    }
    void delay(uint32_t us) {
        now_us += us;
        if (stretch_delays > 0) {
            --stretch_delays;
            if (stretch_delays == 0) update();
        }
    }
    uint64_t now() const { return now_us; }
};

// ---------------------------------------------------------------------------
// Backlight bus mock
// ---------------------------------------------------------------------------
struct BacklightBus {
    std::vector<bool> levels;
    void set(bool high) { levels.push_back(high); }
};
struct BacklightDelay {
    std::vector<uint32_t> delays;
    void operator()(uint32_t us) { delays.push_back(us); }
};

void test_axp_i2c() {
    I2cSlave slave;
    MockBus bus;
    bus.slave = &slave;
    axp228::BitBangI2c bb(bus, [&](uint32_t us) { bus.delay(us); }, [&]() { return bus.now(); });

    assert(bb.probe(0x34) == axp228::Result::ok);
    assert(slave.written.size() == 1 && slave.written[0] == 0x68);
    slave.written.clear();

    slave.ack_enabled = false;
    assert(bb.probe(0x34) == axp228::Result::noDevice);
    slave.ack_enabled = true;
    slave.written.clear();

    assert(bb.writeReg(0x34, 0x10, 0xcc) == axp228::Result::ok);
    assert(slave.written.size() == 3);
    assert(slave.written[0] == 0x68 && slave.written[1] == 0x10 && slave.written[2] == 0xcc);
    slave.written.clear();

    // Clock stretching on SCL release must still complete.
    bus.stretch_delays = 4;
    slave.read_byte = 0x06;
    uint8_t value = 0;
    assert(bb.readReg(0x34, 0x03, value) == axp228::Result::ok);
    assert(value == 0x06);
    assert(slave.written.size() == 3);
    assert(slave.written[0] == 0x68 && slave.written[1] == 0x03 && slave.written[2] == 0x69);
    assert(slave.last_read_acked == false);

    slave.written.clear();
    const uint8_t vals[2] = {0x01, 0x02};
    assert(bb.writeRegs(0x34, 0x82, vals, 2) == axp228::Result::ok);
    assert(slave.written.size() == 4);
    assert(slave.written[0] == 0x68 && slave.written[1] == 0x82 &&
           slave.written[2] == 0x01 && slave.written[3] == 0x02);

    // Invalid arguments.
    assert(bb.writeReg(0x80, 0, 0) == axp228::Result::invalid);
    uint8_t out = 0;
    assert(bb.read(0x34, nullptr, 1) == axp228::Result::invalid);
    (void)out;
}

void test_axp_decode() {
    const auto s = axp228::decodeStatus(axp228::kPwrInputAcInPresent | axp228::kPwrInputAcInAvailable |
                                        axp228::kPwrInputBattCharging,
                                        axp228::kPwrOpBattPresent,
                                        axp228::kFgValid | 87u);
    assert(s.ac_present && s.ac_available && s.charging);
    assert(s.battery_present && !s.battery_activated);
    assert(s.fg_valid && s.percent == 87u);
    assert(axp228::decodeStatus(0, 0, axp228::kFgValid | 127u).percent == 100u);

    assert(axp228::adc12(0xea, 0x01) == 0xea1);
    assert(axp228::batteryVoltageUv(0xea, 0x01) == 0xea1u * 1100u);
    assert(axp228::currentUa(0x86, 0x0a) == 0x86au * 1000u);

    static_assert(axp228::kRegIrq6En - axp228::kRegIrq1En == 5 && axp228::kRegIrq6State - axp228::kRegIrq1State == 5);
    static_assert(axp228::kIrqEnable[axp228::kRegIrq3En - axp228::kRegIrq1En] == 0x03u &&
                  axp228::kIrqEnable[axp228::kRegIrq5En - axp228::kRegIrq1En] == 0x60u);
    const auto pek = axp228::decodePek(axp228::kIrqPekShort, axp228::kIrqPekFalling | axp228::kIrqPekRising);
    assert(pek.press && pek.release && pek.short_press && !pek.long_press);
    assert(axp228::kIrq3Pek == 0x03 && axp228::kIrq5Pek == 0x60);
    assert(axp228::powerOffValue(0x05) == 0x85);
    assert(axp228::enableBits(0x01, axp228::kOut1Uconsole) == 0xcb);
    assert(axp228::kOut1Uconsole == 0xcb);
    assert(axp228::kOut2Uconsole == 0x70);
    assert(axp228::kDcdc3Sel1800mV == 60u && axp228::kAldoSel3300mV == 26u);
}

void test_dsi_math() {
    const auto &t = dsi::kCwu50Timing;
    assert(t.width == 720u && t.height == 1280u);
    assert(t.htotal == 780u && t.vtotal == 1306u);
    const uint32_t refresh = dsi::refreshMilliHz(t);
    assert(refresh > 59900u && refresh < 60100u);

    assert(dsi::byteClockHz(61111240u) == 45833430u);
    assert(dsi::byteClockHz(1u) == 10000000u);
    assert(dsi::byteClockHz(1000000000u) == 187500000u);

    const auto dpi = dsi::clockDivider(200000000u, 61111240u);
    assert(dpi.div_int == 3u);
    assert(dpi.div_frac_reg != 0u && (dpi.div_frac_reg & 0xffffu) == 0u);
    assert(dpi.actual_hz > 61100000u && dpi.actual_hz < 61200000u);

    const auto pll = dsi::dphyPll(50000000u, 8ull * dsi::kByteClockHz);
    assert(pll.valid);
    assert(pll.m >= 2u && pll.m <= 300u && (pll.m % 2u) == 0u);
    assert(pll.n >= 1u && pll.n <= 100u);
    assert(pll.error_hz * 100u < pll.vco_hz);
    const uint32_t vco_mhz = static_cast<uint32_t>(pll.vco_hz / 1000000u);
    const auto &hs = dsi::hsfreqRange(vco_mhz);
    assert(vco_mhz > 359u && vco_mhz <= 399u);
    assert(hs.mhz_max == 399u && hs.hsfreqrange == 0b100101u);
    assert(hs.clk_lp2hs == 61u && hs.clk_hs2lp == 30u &&
           hs.data_lp2hs == 50u && hs.data_hs2lp == 20u);
    assert(dsi::hsfreqRange(89u).mhz_max == 89u);
    assert(dsi::hsfreqRange(2000u).mhz_max == 1500u);

    const auto v = dsi::videoTiming(t);
    assert(v.vid_pkt_size == 720u);
    assert(v.hsa_time == 11u && v.hbp_time == 11u && v.hline_time == 585u);
    assert(v.vsa_lines == 2u && v.vbp_lines == 16u && v.vfp_lines == 8u);
    assert(v.vactive_lines == 1280u);
    assert(v.bta_to_cnt == 0xd00u);
    assert((v.clkmgr_cfg & 0xffu) == 3u);
    assert((v.to_cnt_cfg & 0xffffu) == 0x40u);

    const auto d = dsi::dmaConfig(t);
    assert((d.visible_area & 0xfffu) == 1279u);
    assert(((d.visible_area >> 16) & 0xfffu) == 719u);
    assert((d.sync_width & 0xfffu) == 1u);
    assert(((d.sync_width >> 16) & 0xfffu) == 14u);
    assert((d.back_porch & 0xfffu) == 17u);
    assert(((d.back_porch >> 16) & 0xfffu) == 29u);
    assert((d.front_porch & 0xfffu) == 7u);
    assert(((d.front_porch >> 16) & 0xfffu) == 29u);
    assert(d.imask == ((0x3fcu << 0) | (0x3fcu << 10) | (0x3fcu << 20)));
    assert(d.omask == ((0x3fcu << 0) | (0x3fcu << 10) | (0x3fcu << 20)));
    assert(d.shift == ((23u << 0) | (15u << 5) | (7u << 10) |
                       (23u << 15) | (15u << 20) | (7u << 25)));
    assert(d.rgbsz == (3u << 16));
    assert(d.qos == ((0xbu << 4) | (0x2u << 8) | (0x8u << 12) | (0x7u << 16)));
    assert((d.control & dsi::kDmaControlArm) != 0u);
    assert((d.control & dsi::kDmaControlAutoRepeat) != 0u);
    assert((d.control & dsi::kDmaControlVsyncEn) != 0u);
    assert((d.irq_en & dsi::kDmaIrqDmaReady) != 0u);
    assert((d.irq_en & dsi::kDmaIrqUnderflow) != 0u);
    assert(dsi::kDsiColorCodeRgb888 == 0x005u);
    assert(dsi::kCfgModeDsi == 0u && dsi::kCfgInteDsiDma == 2u);
}

void test_panel() {
    assert(panel_cwu50::kWidth == 720u && panel_cwu50::kHeight == 1280u);
    assert(panel_cwu50::kRotation == 90u);
    assert(panel_cwu50::variantFromId(0x39u) == panel_cwu50::Variant::new_panel);
    assert(panel_cwu50::variantFromId(0x00u) == panel_cwu50::Variant::old_panel);
    assert(panel_cwu50::resetPinCycled(panel_cwu50::Variant::old_panel));
    assert(!panel_cwu50::resetPinCycled(panel_cwu50::Variant::new_panel));

    size_t old_count = 0, new_count = 0;
    const auto *old_seq = panel_cwu50::initSequence(panel_cwu50::Variant::old_panel, old_count);
    const auto *new_seq = panel_cwu50::initSequence(panel_cwu50::Variant::new_panel, new_count);
    assert(old_seq && new_seq);
    assert(old_count == 211u && new_count == 193u);
    assert(panel_cwu50::validSequence(old_seq, old_count));
    assert(panel_cwu50::validSequence(new_seq, new_count));
    // First and last entries of the old sequence are the vendor E1/E3 and
    // SLPOUT/DSIPON commands.
    assert(old_seq[0].cmd == 0xe1u && old_seq[0].data == 0x93u);
    assert(old_seq[old_count - 1u].cmd == 0xe7u && old_seq[old_count - 1u].data == 0x02u);
    // The new sequence ends with SLPOUT, display on and TE on.
    // SLPOUT and DISPON are each followed by the reference delay, then TE on.
    assert(new_seq[new_count - 5u].cmd == 0x11u && new_seq[new_count - 5u].len == 1u);
    assert(new_seq[new_count - 4u].len == 0u && new_seq[new_count - 4u].data == 200u);
    assert(new_seq[new_count - 3u].cmd == 0x29u && new_seq[new_count - 3u].len == 1u);
    assert(new_seq[new_count - 2u].len == 0u && new_seq[new_count - 2u].data == 100u);
    assert(new_seq[new_count - 1u].cmd == 0x35u && new_seq[new_count - 1u].len == 2u);
}

void test_backlight() {
    assert(backlight::kMaxLevel == 9u);
    assert(backlight::kLevelTable[0] == 0u && backlight::kLevelTable[9] == 31u);

    BacklightBus bus;
    BacklightDelay delay;
    bool ready = false;
    uint8_t current = 0;
    backlight::applyLevel(bus, 5u, ready, current, delay);
    assert(ready && current == 5u);
    // Two frames on cold start: each writeByte has 18 set() calls, a frame has
    // two bytes plus the trailing high level; two enterOneWire pulses add 8.
    assert(bus.levels.size() == 2u * (4u + 2u * 18u + 1u));
    bool saw_shutdown = false;
    for (uint32_t d : delay.delays) if (d == backlight::kShutdownUs) saw_shutdown = true;
    assert(saw_shutdown);

    bus.levels.clear();
    delay.delays.clear();
    backlight::applyLevel(bus, 7u, ready, current, delay);
    assert(current == 7u);
    assert(bus.levels.size() == 2u * 18u + 1u);

    bus.levels.clear();
    delay.delays.clear();
    // Dropping to level 0 then back to 3 requires the re-detect sequence.
    backlight::applyLevel(bus, 0u, ready, current, delay);
    assert(current == 0u);
    bus.levels.clear();
    backlight::applyLevel(bus, 3u, ready, current, delay);
    assert(current == 3u);
    assert(bus.levels.size() == 2u * (4u + 2u * 18u + 1u));
}

void test_pins() {
    assert(uconsole::kReservedMask == 0x3f0fu);
    assert(uconsole::pinBit(uconsole::kSdaPin) == 0x1u);
    assert(uconsole::pinBit(uconsole::kSclPin) == 0x2u);
    assert(uconsole::pinBit(uconsole::kIrqPin) == 0x4u);
    assert(uconsole::pinBit(uconsole::kPanelResetPin) == 0x100u);
    assert(uconsole::pinBit(uconsole::kBacklightPin) == 0x200u);
    assert(uconsole::pinBit(uconsole::kHpDetPin) == 0x400u);
    assert(uconsole::pinBit(uconsole::kPaEnablePin) == 0x800u);
    assert(uconsole::kGpioBank0Offset == 0x0d0000ULL);
    assert(uconsole::kGpioCtrlOff(8u) == 68u);
    assert(uconsole::kPadOff(8u) == 36u);
    assert(uconsole::kAxpI2cAddress == 0x34u);
    assert(uconsole::kBacklightMaxLevel == 9u && uconsole::kBacklightDefaultLevel == 5u);
}

uconsole::BatterySnapshot snapshot(bool ac, bool charging, uint8_t percent, uint32_t ua) {
    uconsole::BatterySnapshot s{};
    s.valid = s.battery_present = s.fg_valid = true;
    s.ac_present = s.ac_available = ac;
    s.charging = charging;
    s.percent = percent;
    s.voltage_uv = 4119500u;
    s.current_ua = ua;
    return s;
}

void test_battery_report() {
    battery::Report r{};
    // Charging: current flows into the battery.
    assert(battery::make_report(snapshot(true, true, 87u, 1077000u), r));
    assert(r.installed && r.external && r.charging && !r.full && r.percent == 87u);
    assert(r.has_electrical && r.voltage_mv == 4119u && r.amperage_ma == 1077);
    // Still charging at 100 % is not "charged".
    assert(battery::make_report(snapshot(true, true, 100u, 1077000u), r));
    assert(r.charging && !r.full);
    // Discharging: negative current.
    assert(battery::make_report(snapshot(false, false, 42u, 900000u), r));
    assert(r.installed && !r.external && !r.charging && !r.full && r.amperage_ma == -900);
    // Full on external power, and on battery at 100 %.
    assert(battery::make_report(snapshot(true, false, 100u, 0u), r));
    assert(r.full && r.external && r.amperage_ma == 0);
    assert(battery::make_report(snapshot(false, false, 100u, 500000u), r));
    assert(!r.full);
    // On external power but held below 100 %.
    assert(battery::make_report(snapshot(true, false, 95u, 0u), r));
    assert(r.external && !r.charging && !r.full);
    // Charging implies an input even if the AC bit is clear.
    assert(battery::make_report(snapshot(false, true, 50u, 1000u), r) && r.external);
    // Percent bounds.
    assert(battery::make_report(snapshot(false, false, 0u, 0u), r) && r.percent == 0u);
    assert(battery::make_report(snapshot(false, false, 127u, 0u), r) && r.percent == 100u);

    // Absent battery: nothing but the external state.
    auto s = snapshot(true, false, 55u, 1000u);
    s.battery_present = false;
    assert(battery::make_report(s, r));
    assert(!r.installed && r.external && !r.charging && !r.full && !r.has_electrical && r.percent == 0u);
    // No valid fuel gauge or failed read: no report, never 0 %.
    s = snapshot(false, false, 0u, 1000u);
    s.fg_valid = false;
    assert(!battery::make_report(s, r) && !r.installed);
    s = snapshot(false, false, 50u, 0u);
    s.valid = false;
    assert(!battery::make_report(s, r));
    // An ADC that has not converted yields no electrical values.
    s = snapshot(false, false, 50u, 0u);
    s.voltage_uv = 0u;
    assert(battery::make_report(s, r) && r.installed && !r.has_electrical);

    // Jitter is not a state change; percent and charge state are.
    battery::Report a{}, b{};
    assert(battery::make_report(snapshot(false, false, 50u, 900000u), a));
    assert(battery::make_report(snapshot(false, false, 50u, 950000u), b));
    assert(!battery::state_changed(a, b));
    assert(battery::make_report(snapshot(false, false, 49u, 900000u), b) && battery::state_changed(a, b));
    assert(battery::make_report(snapshot(true, false, 50u, 0u), b) && battery::state_changed(a, b));
}

void test_brightness_fixed_point() {
    const auto inches = [](uint32_t bits) { float v; memcpy(&v, &bits, 4); return v; };
    const float w = inches(panel_size::kUconsole.width_inches()), h = inches(panel_size::kUconsole.height_inches());
    assert(w > 4.3700f && w < 4.3702f && h > 2.4409f && h < 2.4410f);
    // The diagonal is 5 inches, and the density is far from what makes MonitorPanel loop.
    assert(w * w + h * h > 24.9f && w * w + h * h < 25.2f && 720.0f / h > 290.0f && 720.0f / h < 300.0f);
    assert(inches(panel_size::float_bits(1u, 1u)) == 1.0f && inches(panel_size::float_bits(3u, 4u)) == 0.75f);
    assert(inches(panel_size::float_bits(254u, 254u)) == 1.0f && inches(panel_size::float_bits(655350u, 10u)) == 65535.0f);
    assert(panel_size::float_bits(0u, 254u) == 0u && panel_size::float_bits(1u, 0u) == 0u);
    const auto from = [](double nits) { uint64_t bits; memcpy(&bits, &nits, 8); return brightness::units_from_double(bits); };
    assert(from(16.0) == brightness::kMinUnits && from(500.0) == brightness::kMaxUnits);
    assert(from(100.5) == 100500u && from(51.93925) == 51939u && from(0.5) == 500u);
    assert(from(511.9) == brightness::kMaxUnits && from(512.0) == brightness::kMaxUnits && from(1e300) == brightness::kMaxUnits);
    assert(from(0.0) == 0u && from(-0.0) == 0u && from(-51.0) == 0u && from(1e-300) == 0u);
    assert(from(__builtin_inf()) == brightness::kMaxUnits && from(-__builtin_inf()) == 0u && from(__builtin_nan("")) == 0u);
    uint8_t swap[brightness::kSwapSize] = {};
    uint32_t units = 7u;
    const double nits = 51.93925;
    memcpy(swap + brightness::kSwapBrightness, &nits, 8);
    assert(!brightness::read_swap(swap, sizeof swap, units) && units == 7u);
    swap[brightness::kSwapHasBrightness] = 1u;
    assert(!brightness::read_swap(swap, sizeof swap - 1u, units) && !brightness::read_swap(nullptr, sizeof swap, units));
    assert(brightness::read_swap(swap, sizeof swap, units) && units == 51939u);
    memset(swap + brightness::kSwapBrightness, 0, 8);
    assert(!brightness::read_swap(swap, sizeof swap, units) && units == 51939u);
}

void test_brightness_levels() {
    uint32_t previous = 0u;
    for (uint32_t level = 1u; level <= backlight::kMaxLevel; ++level) {
        const uint32_t units = brightness::units_for_level(level);
        assert(units > previous && units >= brightness::kMinUnits && units <= brightness::kMaxUnits);
        previous = units;
        assert(brightness::level_for_units(units) == level);
    }
    assert(brightness::units_for_level(9u) == brightness::kMaxUnits);
    assert(brightness::units_for_level(0u) == brightness::units_for_level(1u));
    assert(brightness::units_for_level(99u) == brightness::kMaxUnits);
    // The slider never switches the backlight off.
    assert(brightness::level_for_units(0u) == 1u);
    assert(brightness::level_for_units(brightness::kMinUnits) == 1u);
    assert(brightness::level_for_units(~0u) == 9u);
    uint32_t last = 1u;
    for (uint32_t units = 0u; units <= brightness::kMaxUnits + 1000u; ++units) {
        const uint32_t level = brightness::level_for_units(units);
        assert(level >= last && level <= last + 1u);
        last = level;
    }
    // Blanking keeps the user's level.
    brightness::Level l{};
    l.user = 7u;
    l.blanked = true;
    assert(l.output() == 0u);
    l.user = 3u;
    assert(l.output() == 0u);
    l.blanked = false;
    assert(l.output() == 3u);
}

}  // namespace

int main() {
    test_axp_i2c();
    test_axp_decode();
    test_dsi_math();
    test_panel();
    test_backlight();
    test_battery_report();
    test_brightness_fixed_point();
    test_brightness_levels();
    test_pins();
    std::printf("uconsole host tests: OK\n");
    return 0;
}
