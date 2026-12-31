/* ClockworkPi uConsole (CM5) runtime probe and AXP228 bring-up.
 *
 * Runs during board discovery, before header::start() and wifi::probe(). Probes
 * the AXP228 on the RP1 GPIO0/1 bit-banged bus, enables the panel/audio/Wi-Fi
 * rails, reserves the internal carrier GPIOs and reads battery telemetry.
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
    bool known;
    bool initialized = false;
    bool present = false;
    bool rails_enabled = false;
    uint32_t chip_id = 0u;
    MmioRegion control;
    MmioRegion rio;
    MmioRegion pads;
    IOLock *lock = nullptr;
    SavedPins saved;
};
State g{};

void bus_delay(uint32_t us) noexcept { udelay(us); }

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

// The status bits stay set until a one is written to them. Clear only what was seen, so that an
// edge that comes in between is kept for the next time.
bool takeLatched(uint8_t reg, uint8_t mask, uint8_t &seen) noexcept {
    if (!readReg(reg, seen)) return false;
    seen &= mask;
    return !seen || writeReg(reg, seen);
}

void enablePek() noexcept {
    for (uint8_t i = 0u; i < sizeof axp228::kIrqEnable; ++i) {
        (void)writeReg(static_cast<uint8_t>(axp228::kRegIrq1En + i), axp228::kIrqEnable[i]);
        // Forget old events, such as the press that switched the board on.
        (void)writeReg(static_cast<uint8_t>(axp228::kRegIrq1State + i), 0xffu);
    }
}

}  // namespace

bool present() noexcept { return g.present; }

static bool identify() noexcept {
    int enabled = 1;
    if (kpi_PE_parse_boot_argn(kDisableBootArg, &enabled, sizeof enabled) && enabled == 0) {
        klog("[pectin:uconsole] disabled by %s=0\n", kDisableBootArg);
        return false;
    }

    mbox::Telemetry tel{};
    mbox::query_telemetry(tel);
    if (!isCm5(tel.board_rev)) return false;

    g.lock = kpi_IOLockAlloc();
    if (!g.lock || !configureBus()) {
        klog("[pectin:uconsole] RP1 GPIO bank 0 unavailable\n");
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
        restorePins();
        return false;
    }

    g.present = true;
    g.chip_id = chip;
    klog("[pectin:uconsole] AXP228 detected (chip id 0x%02x); reserving GPIOs 0-3,8-13\n", chip);
    // AXP IRQ on GPIO2: plain GPIO input with pull-up, no output driver.
    configurePin(kIrqPin);
    platform::dsb_sy();
    bootdev::reserve_header_pins(kReservedMask);
    enablePek();
    g.rails_enabled = enableRails();
    if (!g.rails_enabled) {
        klog("[pectin:uconsole] warning: AXP228 rail setup did not complete\n");
    } else {
        klog("[pectin:uconsole] rails enabled (DCDC3 1.8V, ALDO1/2/3 3.3V, Wi-Fi/always-on)\n");
    }
    // Let the charger drive the charge LED, as ClockworkPi's battery driver does.
    if (!updateReg(axp228::kRegOffCtrl, axp228::kOffCtrlChargeLedAuto, axp228::kOffCtrlChargeLedAuto))
        klog("[pectin:uconsole] charge LED left as it was\n");
    // Battery voltage and current conversion. The charger registers stay as they are.
    (void)updateReg(axp228::kRegAdcEn1, axp228::kAdcEn1Battery, axp228::kAdcEn1Battery);
    return true;
}

bool init() noexcept {
    if (g.initialized) return g.present;
    g.initialized = true;
    (void)identify();
    __atomic_store_n(&g.known, true, __ATOMIC_RELEASE);
    return g.present;
}

bool known() noexcept { return __atomic_load_n(&g.known, __ATOMIC_ACQUIRE); }

// A sleep may take the power from RP1 and with it the setup of the pins. The AXP228 keeps its own.
void wake() noexcept {
    if (!g.present) return;
    platform::ScopedIoLock held(g.lock);
    configurePin(kSdaPin);
    configurePin(kSclPin);
    configurePin(kIrqPin);
    platform::dsb_sy();
}

bool read_battery(BatterySnapshot &out) noexcept {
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
    out = s;
    return true;
}

bool read_pek(bool &press, bool &release) noexcept {
    press = false;
    release = false;
    if (!g.present) return false;
    // The AXP228 holds its interrupt line low while an event is pending. Reading the bus takes most
    // of a millisecond, so do that every time only then. The slow look serves polling, see pwrbtn.
    static uint32_t quiet = 0u;
    if (((g.rio.rd32(kRioIn) >> kIrqPin) & 1u) && ++quiet < 10u) return true;
    quiet = 0u;
    uint8_t irq3 = 0u, irq5 = 0u;
    if (!takeLatched(axp228::kRegIrq3State, axp228::kIrq3Pek, irq3) ||
        !takeLatched(axp228::kRegIrq5State, axp228::kIrq5Pek, irq5)) return false;
    const auto edges = axp228::decodePek(irq3, irq5);
    press = edges.press;
    release = edges.release;
    return true;
}

bool irq_line_low() noexcept { return g.present && !((g.rio.rd32(kRioIn) >> kIrqPin) & 1u); }

bool power_off() noexcept {
    if (!g.present) return false;
    for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
        if (updateReg(axp228::kRegOffCtrl, axp228::kOffCtrlPowerOff, axp228::kOffCtrlPowerOff)) return true;
        kpi_IOSleep(10u);
    }
    klog("[pectin:uconsole] AXP228 did not take the power-off request\n");
    return false;
}

}  // namespace pectin::uconsole
