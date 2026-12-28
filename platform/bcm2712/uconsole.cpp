/* ClockworkPi uConsole (CM5) runtime probe and AXP228 bring-up.
 *
 * Runs during board discovery, before header::start() and wifi::probe(). Probes
 * the AXP228 on the RP1 GPIO0/1 bit-banged bus, enables the panel/audio/Wi-Fi
 * rails, reserves the internal carrier GPIOs and caches battery telemetry.
 * On probe failure the GPIOs are restored and the board continues as a normal
 * CM5.
 */

#include "uconsole.hpp"

#include "axp228_regs.hpp"
#include "boot_device.hpp"
#include "io_sync.hpp"
#include "platform.hpp"
#include "rp1.hpp"
#include "vc_mailbox.hpp"
#include "vma2_kpi.hpp"
#include "sdhci_bcm2712.hpp"
#include "dsi_rp1.hpp"

namespace pectin::uconsole {
namespace {

struct SavedPins {
    bool valid = false;
    uint32_t ctrl[2]{};
    uint32_t pad[2]{};
    uint32_t out_bits = 0u;
    uint32_t oe_bits = 0u;
};

struct State {
    bool initialized = false;
    bool present = false;
    bool rails_enabled = false;
    uint32_t chip_id = 0u;
    MmioRegion control;
    MmioRegion rio;
    MmioRegion pads;
    IOLock *lock = nullptr;
    SavedPins saved;
    BatterySnapshot battery{};
};
State g{};
char g_log[4096]{};
uint32_t g_log_len = 0u;

void bus_delay(uint32_t us) noexcept { udelay(us); }

void log_append(const char *text) noexcept {
    if (!text) return;
    uint32_t len = 0u;
    while (text[len]) ++len;
    if (g_log_len + len + 2u >= sizeof(g_log)) {
        mem_zero(g_log, sizeof(g_log));
        g_log_len = 0u;
    }
    mem_copy(g_log + g_log_len, text, len);
    g_log_len += len;
    g_log[g_log_len++] = '\n';
    g_log[g_log_len] = 0;
}
uint64_t bus_now() noexcept { return now_usec(); }

struct Rp1Bus {
    State *s = nullptr;

    void setLine(uint32_t pin, bool low) noexcept {
        const uint32_t bit = kRioBit(pin);
        if (low) {
            s->rio.wr32(kRioClrAlias + kRioOut, bit);
            s->rio.wr32(kRioSetAlias + kRioOe, bit);
        } else {
            s->rio.wr32(kRioClrAlias + kRioOe, bit);
        }
        platform::dsb_sy();
    }
    void sdaLow() noexcept { setLine(kSdaPin, true); }
    void sdaRelease() noexcept { setLine(kSdaPin, false); }
    void sclLow() noexcept { setLine(kSclPin, true); }
    void sclRelease() noexcept { setLine(kSclPin, false); }
    bool sdaHigh() const noexcept {
        return ((s->rio.rd32(kRioIn) >> kSdaPin) & 1u) != 0u;
    }
    bool sclHigh() const noexcept {
        return ((s->rio.rd32(kRioIn) >> kSclPin) & 1u) != 0u;
    }
};

using I2c = axp228::BitBangI2c<Rp1Bus, void (*)(uint32_t) noexcept, uint64_t (*)() noexcept>;

bool readReg(uint8_t reg, uint8_t &value) noexcept {
    if (!g.lock) return false;
    platform::ScopedIoLock held(g.lock);
    Rp1Bus bus{&g};
    I2c i2c(bus, bus_delay, bus_now);
    return i2c.readReg(kAxpI2cAddress, reg, value) == axp228::Result::ok;
}

bool writeReg(uint8_t reg, uint8_t value) noexcept {
    if (!g.lock) return false;
    platform::ScopedIoLock held(g.lock);
    Rp1Bus bus{&g};
    I2c i2c(bus, bus_delay, bus_now);
    return i2c.writeReg(kAxpI2cAddress, reg, value) == axp228::Result::ok;
}

bool updateReg(uint8_t reg, uint8_t mask, uint8_t value) noexcept {
    uint8_t current = 0u;
    if (!readReg(reg, current)) return false;
    const uint8_t next = static_cast<uint8_t>((current & ~mask) | (value & mask));
    return next == current || writeReg(reg, next);
}

void configurePin(uint32_t pin) noexcept {
    const uint32_t bit = kRioBit(pin);
    g.rio.wr32(kRioClrAlias + kRioOut, bit);
    g.rio.wr32(kRioClrAlias + kRioOe, bit);
    const uint32_t pad = g.pads.rd32(kPadOff(pin));
    g.pads.wr32(kPadOff(pin),
                (pad & ~(kPadOutDisable | kPadPullDownEnable | kPadDriveMask)) |
                    kPadInputEnable | kPadPullUpEnable | kPadSchmittEnable | kPadDrive4mA);
    const uint32_t ctrl = g.control.rd32(kGpioCtrlOff(pin));
    g.control.wr32(kGpioCtrlOff(pin), (ctrl & 0xfe0u) | kCtrlFuncselGpio | kCtrlIrqReset);
}

void restorePins() noexcept {
    if (!g.saved.valid) return;
    for (uint32_t i = 0; i < 2u; ++i) {
        g.control.wr32(kGpioCtrlOff(i), g.saved.ctrl[i]);
        g.pads.wr32(kPadOff(i), g.saved.pad[i]);
    }
    for (uint32_t i = 0; i < 2u; ++i) {
        const uint32_t bit = kRioBit(i);
        g.rio.wr32((g.saved.out_bits & bit) ? kRioSetAlias + kRioOut : kRioClrAlias + kRioOut, bit);
        g.rio.wr32((g.saved.oe_bits & bit) ? kRioSetAlias + kRioOe : kRioClrAlias + kRioOe, bit);
    }
    platform::dsb_sy();
}

bool configureBus() noexcept {
    const uint64_t base = rp1::base();
    if (!base) return false;
    if (!g.control.map(base + kGpioBank0Offset, 0x4000u) ||
        !g.rio.map(base + kRioBank0Offset, 0x4000u) ||
        !g.pads.map(base + kPadsBank0Offset, 0x80u)) return false;
    if (g.control.rd32(kGpioCtrlOff(0u)) == 0xffffffffu) return false;

    g.saved.valid = true;
    for (uint32_t i = 0; i < 2u; ++i) {
        g.saved.ctrl[i] = g.control.rd32(kGpioCtrlOff(i));
        g.saved.pad[i] = g.pads.rd32(kPadOff(i));
    }
    const uint32_t both = kRioBit(kSdaPin) | kRioBit(kSclPin);
    g.saved.out_bits = g.rio.rd32(kRioOut) & both;
    g.saved.oe_bits = g.rio.rd32(kRioOe) & both;

    configurePin(kSdaPin);
    configurePin(kSclPin);
    platform::dsb_sy();
    return true;
}

bool isCm5(uint32_t revision) noexcept {
    const uint32_t type = (revision >> 4) & 0xffu;
    return type == 0x18u || type == 0x1au;
}

bool enableRails() noexcept {
    // Voltage selectors: DCDC1 = 3.3 V, DCDC3 = 1.8 V, ALDO1/2/3 = 3.3 V.
    if (!updateReg(axp228::kRegDcdc1V, 0x1fu, 0x11u)) return false;
    if (!updateReg(axp228::kRegDcdc3V, axp228::kDcdc3Mask, axp228::kDcdc3Sel1800mV)) return false;
    if (!updateReg(axp228::kRegAldo1V, axp228::kAldoMask, axp228::kAldoSel3300mV)) return false;
    if (!updateReg(axp228::kRegAldo2V, axp228::kAldoMask, axp228::kAldoSel3300mV)) return false;
    if (!updateReg(axp228::kRegAldo3V, axp228::kAldoMask, 0x0bu)) return false;
    // The always-on carrier ext-3v3 rails (DLDO2/3/4) power the microSD slot and
    // backlight; AXP defaults them to 0.7 V, so program 3.3 V before enabling.
    if (!updateReg(axp228::kRegDldo2V, axp228::kAldoMask, axp228::kAldoSel3300mV)) return false;
    if (!updateReg(axp228::kRegDldo3V, axp228::kAldoMask, axp228::kAldoSel3300mV)) return false;
    if (!updateReg(axp228::kRegDldo4V, axp228::kAldoMask, axp228::kAldoSel3300mV)) return false;
    // Enable panel/audio, Wi-Fi and always-on carrier rails, preserving other bits.
    if (!updateReg(axp228::kRegPwrOutCtrl1, axp228::kOut1Uconsole, axp228::kOut1Uconsole)) return false;
    if (!updateReg(axp228::kRegPwrOutCtrl2, axp228::kOut2Uconsole, axp228::kOut2Uconsole)) return false;
    if (!updateReg(axp228::kRegPwrOutCtrl3, axp228::out3::kAldo3, 0u)) return false;
    return true;
}

void batteryWorker(void *) noexcept {
    for (;;) {
        kpi_IOSleep(500u);
        (void)refresh_battery();
    }
}

void enablePek() noexcept {
    // Enable PEK short/long (IRQ3 bits 0/1) and falling/rising edges (IRQ5 bits 5/6).
    (void)updateReg(axp228::kRegIrq3En, 0x03u, 0x03u);
    (void)updateReg(axp228::kRegIrq5En, 0x60u, 0x60u);
    uint8_t discard = 0u;
    (void)readReg(axp228::kRegIrq3State, discard);
    (void)readReg(axp228::kRegIrq5State, discard);
}

}  // namespace

void debug_log(const char *text) noexcept {
    log_append(text);
    klog("[pectin:uconsole] %s\n", text ? text : "");
    (void)sdhci::debug_write(g_log, sizeof(g_log));
}

void debug_log_hex(const char *label, uint32_t value) noexcept {
    char line[48];
    size_t pos = 0u;
    if (label) while (label[pos] && pos + 1u < sizeof(line)) { line[pos] = label[pos]; ++pos; }
    if (pos + 11u >= sizeof(line)) { line[sizeof(line) - 1u] = 0; debug_log(line); return; }
    line[pos++] = '=';
    line[pos++] = '0';
    line[pos++] = 'x';
    static constexpr char kHex[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4)
        line[pos++] = kHex[(value >> shift) & 0xfu];
    line[pos] = 0;
    debug_log(line);
}

void debug_event(const char *label, uint32_t a, uint32_t b) noexcept {
    static uint32_t events = 0u;
    if (!g.lock || !label) return;
    platform::ScopedIoLock held(g.lock);
    if (events >= 90u) return;
    ++events;
    char line[64];
    size_t pos = 0u;
    const auto hex = [&](uint32_t value) noexcept {
        static constexpr char kHex[] = "0123456789abcdef";
        int shift = 28;
        while (shift > 0 && !((value >> shift) & 0xfu)) shift -= 4;
        for (; shift >= 0; shift -= 4) line[pos++] = kHex[(value >> shift) & 0xfu];
        line[pos++] = ' ';
    };
    hex(static_cast<uint32_t>(now_usec() / 1000u));
    for (size_t i = 0u; label[i] && pos < 40u; ++i) line[pos++] = label[i];
    line[pos++] = ' ';
    hex(a);
    hex(b);
    line[pos] = 0;
    debug_log(line);
}

void debug_flush() noexcept {
    (void)sdhci::debug_write(g_log, sizeof(g_log));
}

void signal_stage(uint32_t blinks) noexcept {
    if (!g.present || !g.lock || !blinks) return;
    /* Use the AXP228 CHGLED pin (the uConsole charge LED) as a visible stage
     * indicator: bit3=0 selects manual control, bits5:4 11=sink on / 00=Hi-Z. */
    uint8_t saved = 0u;
    if (!readReg(axp228::kRegOffCtrl, saved)) return;
    const uint8_t on = static_cast<uint8_t>((saved & ~0x38u) | 0x30u);
    const uint8_t off = static_cast<uint8_t>(saved & ~0x38u);
    for (uint32_t cycle = 0; cycle < 3u; ++cycle) {
        for (uint32_t i = 0; i < blinks; ++i) {
            (void)writeReg(axp228::kRegOffCtrl, on);
            kpi_IOSleep(220u);
            (void)writeReg(axp228::kRegOffCtrl, off);
            kpi_IOSleep(220u);
        }
        if (cycle + 1u < 3u) {
            (void)writeReg(axp228::kRegOffCtrl, off);
            kpi_IOSleep(1500u);
        }
    }
    (void)writeReg(axp228::kRegOffCtrl, saved);
}

bool present() noexcept { return g.present; }

bool init() noexcept {
    if (g.initialized) return g.present;
    g.initialized = true;

    int enabled = 1;
    if (kpi_PE_parse_boot_argn(kDisableBootArg, &enabled, sizeof enabled) && enabled == 0) {
        klog("[pectin:uconsole] disabled by %s=0\n", kDisableBootArg);
        return false;
    }

    debug_log("uconsole: init start");
    mbox::Telemetry tel{};
    mbox::query_telemetry(tel);
    if (!isCm5(tel.board_rev)) { debug_log("uconsole: not CM5"); return false; }

    g.lock = kpi_IOLockAlloc();
    if (!g.lock || !configureBus()) {
        klog("[pectin:uconsole] RP1 GPIO bank 0 unavailable\n");
        debug_log("uconsole: GPIO map failed");
        restorePins();
        return false;
    }

    Rp1Bus bus{&g};
    I2c i2c(bus, bus_delay, bus_now);
    uint8_t chip = 0u;
    bool ok = false;
    {
        platform::ScopedIoLock held(g.lock);
        ok = i2c.probe(kAxpI2cAddress) == axp228::Result::ok &&
             i2c.readReg(kAxpI2cAddress, axp228::kRegChipId, chip) == axp228::Result::ok;
    }
    if (!ok) {
        klog("[pectin:uconsole] AXP228 not found at 0x%02x; leaving GPIO0/1 untouched\n",
             kAxpI2cAddress);
        debug_log("uconsole: AXP probe failed");
        restorePins();
        return false;
    }

    g.present = true;
    g.chip_id = chip;
    klog("[pectin:uconsole] AXP228 detected (chip id 0x%02x); reserving GPIOs 0-3,8-11\n", chip);
    debug_log("uconsole: AXP probe ok");
    // AXP IRQ on GPIO2: plain GPIO input with pull-up, no output driver.
    configurePin(kIrqPin);
    platform::dsb_sy();
    bootdev::reserve_header_pins(kReservedMask);
    enablePek();
    g.rails_enabled = enableRails();
    if (!g.rails_enabled) {
        klog("[pectin:uconsole] warning: AXP228 rail setup did not complete\n");
        debug_log("uconsole: rails failed");
    } else {
        klog("[pectin:uconsole] rails enabled (DCDC3 1.8V, ALDO1/2/3 3.3V, Wi-Fi/always-on)\n");
        debug_log("uconsole: rails ok");
        uint8_t r10=0, r12=0, r13=0, r23=0, r28=0, r29=0, r2a=0;
        (void)readReg(axp228::kRegPwrOutCtrl1, r10);
        (void)readReg(axp228::kRegPwrOutCtrl2, r12);
        (void)readReg(axp228::kRegPwrOutCtrl3, r13);
        (void)readReg(axp228::kRegDcdc3V, r23);
        (void)readReg(axp228::kRegAldo1V, r28);
        (void)readReg(axp228::kRegAldo2V, r29);
        (void)readReg(axp228::kRegAldo3V, r2a);
        char line[80];
        static constexpr char kH[] = "0123456789abcdef";
        const uint8_t vals[7] = {r10,r12,r13,r23,r28,r29,r2a};
        const char *labels[7] = {"10","12","13","23","28","29","2a"};
        size_t pos = 0;
        for (unsigned i = 0; i < 7u && pos + 12u < sizeof(line); ++i) {
            if (i) line[pos++] = ' ';
            line[pos++] = labels[i][0]; line[pos++] = labels[i][1];
            line[pos++] = '='; line[pos++] = kH[vals[i] >> 4]; line[pos++] = kH[vals[i] & 15u];
        }
        line[pos] = 0;
        debug_log(line);
    }
    (void)refresh_battery();
    (void)kpi_IOCreateThread(batteryWorker, nullptr);
    return true;
}

bool refresh_battery() noexcept {
    if (!g.present) return false;
    uint8_t input = 0u, op = 0u, fg = 0u;
    uint8_t vh = 0u, vl = 0u, ch = 0u, cl = 0u, dh = 0u, dl = 0u;
    if (!readReg(axp228::kRegPwrInputStatus, input) ||
        !readReg(axp228::kRegPwrOpMode, op) ||
        !readReg(axp228::kRegFgRes, fg) ||
        !readReg(axp228::kRegBattVH, vh) || !readReg(axp228::kRegBattVL, vl) ||
        !readReg(axp228::kRegBattChrgIH, ch) || !readReg(axp228::kRegBattChrgIL, cl) ||
        !readReg(axp228::kRegBattDischrgIH, dh) || !readReg(axp228::kRegBattDischrgIL, dl)) {
        return false;
    }
    const auto status = axp228::decodeStatus(input, op, fg);
    BatterySnapshot s{};
    s.valid = true;
    s.ac_present = status.ac_present;
    s.ac_available = status.ac_available;
    s.charging = status.charging;
    s.battery_present = status.battery_present;
    s.fg_valid = status.fg_valid;
    s.percent = status.percent;
    s.voltage_uv = axp228::batteryVoltageUv(vh, vl);
    s.current_ua = status.charging ? axp228::currentUa(ch, cl) : axp228::currentUa(dh, dl);
    g.battery = s;
    return true;
}

bool battery(BatterySnapshot &out) noexcept {
    if (!g.battery.valid) return false;
    out = g.battery;
    return true;
}

bool read_pek(bool &press, bool &release) noexcept {
    press = false;
    release = false;
    if (!g.present) return false;
    uint8_t irq3 = 0u, irq5 = 0u;
    if (!readReg(axp228::kRegIrq3State, irq3) || !readReg(axp228::kRegIrq5State, irq5)) return false;
    const auto edges = axp228::decodePek(irq3, irq5);
    press = edges.press;
    release = edges.release;
    return true;
}

void enable_speaker() noexcept {
    if (!g.present) return;
    const uint32_t bit = kRioBit(kPaEnablePin);
    g.rio.wr32(kRioSetAlias + kRioOut, bit);
    g.rio.wr32(kRioSetAlias + kRioOe, bit);
    const uint32_t pad = g.pads.rd32(kPadOff(kPaEnablePin));
    g.pads.wr32(kPadOff(kPaEnablePin), pad & ~kPadOutDisable);
    const uint32_t ctrl = g.control.rd32(kGpioCtrlOff(kPaEnablePin));
    g.control.wr32(kGpioCtrlOff(kPaEnablePin), (ctrl & 0xfe0u) | kCtrlFuncselGpio);
    platform::dsb_sy();
}

bool power_off() noexcept {
    if (!g.present) return false;
    return updateReg(axp228::kRegOffCtrl, axp228::kOffCtrlPowerOff, axp228::kOffCtrlPowerOff);
}

}  // namespace pectin::uconsole
