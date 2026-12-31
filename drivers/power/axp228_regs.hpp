#pragma once
/* X-Powers AXP228 (AXP221/223-compatible) register map and pure helpers for the
 * ClockworkPi uConsole.
 *
 * The AXP228 sits behind a bit-banged I2C bus on RP1 GPIO0/1 at address 0x34,
 * with its interrupt on RP1 GPIO2. This header has no kernel dependencies so
 * the bit-bang protocol and register decoding can be exercised under
 * ASan/UBSan on the host.
 *
 * Register names, bit positions and scaling verified against
 * raspberrypi/linux include/linux/mfd/axp20x.h,
 * drivers/regulator/axp20x-regulator.c, drivers/power/supply/axp20x_battery.c,
 * drivers/iio/adc/axp20x_adc.c and drivers/input/misc/axp20x-pek.c, and the
 * ClockworkPi uConsole overlay.
 */

#include <stddef.h>
#include <stdint.h>

namespace pectin::axp228 {

inline constexpr uint8_t kI2cAddress = 0x34u;

/* ---- Registers ---------------------------------------------------------- */
inline constexpr uint8_t kRegChipId = 0x03u;
inline constexpr uint8_t kRegPwrInputStatus = 0x00u;
inline constexpr uint8_t kRegPwrOpMode = 0x01u;
inline constexpr uint8_t kRegPwrOutCtrl1 = 0x10u;
inline constexpr uint8_t kRegPwrOutCtrl2 = 0x12u;
inline constexpr uint8_t kRegPwrOutCtrl3 = 0x13u;

inline constexpr uint8_t kRegDldo1V = 0x15u;
inline constexpr uint8_t kRegDldo2V = 0x16u;
inline constexpr uint8_t kRegDldo3V = 0x17u;
inline constexpr uint8_t kRegDldo4V = 0x18u;
inline constexpr uint8_t kRegEldo1V = 0x19u;
inline constexpr uint8_t kRegEldo2V = 0x1au;
inline constexpr uint8_t kRegEldo3V = 0x1bu;
inline constexpr uint8_t kRegDc5LdoV = 0x1cu;

inline constexpr uint8_t kRegDcdc1V = 0x21u;
inline constexpr uint8_t kRegDcdc2V = 0x22u;
inline constexpr uint8_t kRegDcdc3V = 0x23u;
inline constexpr uint8_t kRegDcdc4V = 0x24u;
inline constexpr uint8_t kRegDcdc5V = 0x25u;

inline constexpr uint8_t kRegAldo1V = 0x28u;
inline constexpr uint8_t kRegAldo2V = 0x29u;
inline constexpr uint8_t kRegAldo3V = 0x2au;

inline constexpr uint8_t kRegVOff = 0x31u;
inline constexpr uint8_t kRegOffCtrl = 0x32u;
inline constexpr uint8_t kOffCtrlChargeLedAuto = 1u << 3;  /* the charger drives the CHGLED pin */
inline constexpr uint8_t kRegChrgCtrl1 = 0x33u;
inline constexpr uint8_t kRegChrgCtrl2 = 0x34u;
inline constexpr uint8_t kRegPekKey = 0x36u;

inline constexpr uint8_t kRegIrq1En = 0x40u;
inline constexpr uint8_t kRegIrq2En = 0x41u;
inline constexpr uint8_t kRegIrq3En = 0x42u;
inline constexpr uint8_t kRegIrq4En = 0x43u;
inline constexpr uint8_t kRegIrq5En = 0x44u;
inline constexpr uint8_t kRegIrq6En = 0x45u;
inline constexpr uint8_t kRegIrq1State = 0x48u;
inline constexpr uint8_t kRegIrq2State = 0x49u;
inline constexpr uint8_t kRegIrq3State = 0x4au;
inline constexpr uint8_t kRegIrq4State = 0x4bu;
inline constexpr uint8_t kRegIrq5State = 0x4cu;
inline constexpr uint8_t kRegIrq6State = 0x4du;

inline constexpr uint8_t kRegBattVH = 0x78u;
inline constexpr uint8_t kRegBattVL = 0x79u;
inline constexpr uint8_t kRegBattChrgIH = 0x7au;
inline constexpr uint8_t kRegBattChrgIL = 0x7bu;
inline constexpr uint8_t kRegBattDischrgIH = 0x7cu;
inline constexpr uint8_t kRegBattDischrgIL = 0x7du;

inline constexpr uint8_t kRegAdcEn1 = 0x82u;
inline constexpr uint8_t kRegAdcEn2 = 0x83u;
inline constexpr uint8_t kRegFgRes = 0xb9u;

/* ---- Status bits -------------------------------------------------------- */
inline constexpr uint8_t kPwrInputAcInPresent = 1u << 7;
inline constexpr uint8_t kPwrInputAcInAvailable = 1u << 6;
inline constexpr uint8_t kPwrInputBattCharging = 1u << 2;

inline constexpr uint8_t kPwrOpBattPresent = 1u << 5;
inline constexpr uint8_t kPwrOpBattActivated = 1u << 3;

inline constexpr uint8_t kOffCtrlPowerOff = 1u << 7;

inline constexpr uint8_t kChrgCtrl1Enable = 1u << 7;
inline constexpr uint8_t kChrgCtrl1TargetMask = 3u << 5;
inline constexpr uint8_t kChrgCtrl1CurrentMask = 0x0fu;

/* ADC_EN1: battery voltage (7) and battery current (6). */
inline constexpr uint8_t kAdcEn1Battery = 3u << 6;

inline constexpr uint8_t kFgValid = 1u << 7;
inline constexpr uint8_t kFgPercentMask = 0x7fu;

/* PEK edge bits live in IRQ5 state (0x4c): falling = press, rising = release. */
inline constexpr uint8_t kIrqPekFalling = 1u << 5;
inline constexpr uint8_t kIrqPekRising = 1u << 6;
inline constexpr uint8_t kIrqPekShort = 1u << 1; /* IRQ3 state (0x4a) */
inline constexpr uint8_t kIrqPekLong = 1u << 0;  /* IRQ3 state (0x4a) */
inline constexpr uint8_t kIrq3Pek = kIrqPekShort | kIrqPekLong;
inline constexpr uint8_t kIrq5Pek = kIrqPekFalling | kIrqPekRising;

/* IRQ1 to IRQ6 enable (0x40-0x45). Only the power key may pull the interrupt line low: nothing would
 * clear the others, and the line would stay low for good. */
inline constexpr uint8_t kIrqEnable[6] = {0u, 0u, kIrq3Pek, 0u, kIrq5Pek, 0u};

/* ---- Regulator output enable bits --------------------------------------- */
namespace out1 {
inline constexpr uint8_t kDc5Ldo = 1u << 0;
inline constexpr uint8_t kDcdc1 = 1u << 1;
inline constexpr uint8_t kDcdc2 = 1u << 2;
inline constexpr uint8_t kDcdc3 = 1u << 3;
inline constexpr uint8_t kDcdc4 = 1u << 4;
inline constexpr uint8_t kDcdc5 = 1u << 5;
inline constexpr uint8_t kAldo1 = 1u << 6;
inline constexpr uint8_t kAldo2 = 1u << 7;
}  // namespace out1

namespace out2 {
inline constexpr uint8_t kEldo1 = 1u << 0;
inline constexpr uint8_t kEldo2 = 1u << 1;
inline constexpr uint8_t kEldo3 = 1u << 2;
inline constexpr uint8_t kDldo1 = 1u << 3;
inline constexpr uint8_t kDldo2 = 1u << 4;
inline constexpr uint8_t kDldo3 = 1u << 5;
inline constexpr uint8_t kDldo4 = 1u << 6;
}  // namespace out2

namespace out3 {
inline constexpr uint8_t kAldo3 = 1u << 7;
}  // namespace out3

inline constexpr uint8_t kOut1Uconsole =
    out1::kDc5Ldo | out1::kDcdc1 | out1::kDcdc3 | out1::kAldo1 | out1::kAldo2;
/* Match Linux's boot state: only the always-on ext-3v3 rails are enabled. */
inline constexpr uint8_t kOut2Uconsole =
    out2::kDldo2 | out2::kDldo3 | out2::kDldo4;

/* Voltage selector codes: AXP22X DCDC3 = 600 mV + 20 mV * sel (6 bits),
 * ALDO = 700 mV + 100 mV * sel (5 bits). */
inline constexpr uint8_t kDcdc3Sel1800mV = 60u; /* 0x3c */
inline constexpr uint8_t kAldoSel3300mV = 26u;  /* 0x1a */
inline constexpr uint8_t kDcdc3Mask = 0x3fu;
inline constexpr uint8_t kAldoMask = 0x1fu;

/* Battery design values from the uConsole overlay. */
inline constexpr uint32_t kBatteryDesignUah = 6700000u;
inline constexpr uint32_t kBatteryDesignUwh = 24790000u;
inline constexpr uint32_t kBatteryMaxUv = 4200000u;
inline constexpr uint32_t kBatteryMinUv = 2900000u;
inline constexpr uint32_t kChargeCurrentMaxUa = 2100000u;

/* ---- Bit-banged I2C ----------------------------------------------------- */
/* Bus provides open-drain primitives:
 *   void sdaLow(); void sdaRelease();
 *   void sclLow(); void sclRelease();
 *   bool sdaHigh() const; bool sclHigh() const;
 * Lines are released (pulled high) when not driven low. DelayUs(uint32_t)
 * delays microseconds; NowUs() returns a monotonically increasing microsecond
 * timestamp for clock-stretch timeouts.
 */
enum class Result : uint8_t { ok = 0, noDevice, timeout, invalid };

template <class Bus, class DelayUs, class NowUs>
class BitBangI2c {
public:
    BitBangI2c(Bus &bus, DelayUs delay, NowUs now,
                uint32_t half_period_us = 5u, uint64_t timeout_us = 10000u) noexcept
        : bus_(bus), delay_(delay), now_(now), half_us_(half_period_us), timeout_us_(timeout_us) {}

    Result probe(uint8_t address) noexcept {
        if (address > 0x7fu) return Result::invalid;
        if (!begin()) return Result::timeout;
        const bool ack = writeByte(static_cast<uint8_t>(address << 1));
        stop();
        return ack ? Result::ok : Result::noDevice;
    }

    Result write(uint8_t address, const uint8_t *data, size_t count) noexcept {
        if (address > 0x7fu || (!data && count)) return Result::invalid;
        if (!begin()) return Result::timeout;
        if (!writeByte(static_cast<uint8_t>(address << 1))) {
            stop();
            return Result::noDevice;
        }
        for (size_t i = 0; i < count; ++i) {
            if (!writeByte(data[i])) {
                stop();
                return Result::noDevice;
            }
        }
        stop();
        return Result::ok;
    }

    Result read(uint8_t address, uint8_t *data, size_t count) noexcept {
        if (address > 0x7fu || (!data && count)) return Result::invalid;
        if (!count) return Result::ok;
        if (!begin()) return Result::timeout;
        if (!writeByte(static_cast<uint8_t>((address << 1) | 1u))) {
            stop();
            return Result::noDevice;
        }
        for (size_t i = 0; i < count; ++i) data[i] = readByte(i + 1u < count);
        stop();
        return Result::ok;
    }

    Result writeReg(uint8_t address, uint8_t reg, uint8_t value) noexcept {
        const uint8_t payload[2] = {reg, value};
        return write(address, payload, 2u);
    }

    Result writeRegs(uint8_t address, uint8_t reg, const uint8_t *values, size_t count) noexcept {
        if (!values && count) return Result::invalid;
        if (!begin()) return Result::timeout;
        if (!writeByte(static_cast<uint8_t>(address << 1)) ||
            !writeByte(reg)) {
            stop();
            return Result::noDevice;
        }
        for (size_t i = 0; i < count; ++i) {
            if (!writeByte(values[i])) {
                stop();
                return Result::noDevice;
            }
        }
        stop();
        return Result::ok;
    }

    Result readReg(uint8_t address, uint8_t reg, uint8_t &value) noexcept {
        if (address > 0x7fu) return Result::invalid;
        if (!begin()) return Result::timeout;
        if (!writeByte(static_cast<uint8_t>(address << 1)) || !writeByte(reg)) {
            stop();
            return Result::noDevice;
        }
        // Repeated START for the read phase.
        bus_.sdaRelease();
        delay_(half_us_);
        bus_.sclRelease();
        if (!waitSclHigh()) { stop(); return Result::timeout; }
        delay_(half_us_);
        bus_.sdaLow();
        delay_(half_us_);
        bus_.sclLow();
        delay_(half_us_);
        if (!writeByte(static_cast<uint8_t>((address << 1) | 1u))) {
            stop();
            return Result::noDevice;
        }
        value = readByte(false);
        stop();
        return Result::ok;
    }

private:
    bool begin() noexcept {
        bus_.sdaRelease();
        bus_.sclRelease();
        if (!waitSclHigh()) return false;
        if (!bus_.sdaHigh()) return false;
        delay_(half_us_);
        bus_.sdaLow();
        delay_(half_us_);
        bus_.sclLow();
        delay_(half_us_);
        return true;
    }

    void stop() noexcept {
        bus_.sdaLow();
        delay_(half_us_);
        bus_.sclRelease();
        (void)waitSclHigh();
        delay_(half_us_);
        bus_.sdaRelease();
        delay_(half_us_);
    }

    bool waitSclHigh() noexcept {
        const uint64_t start = now_();
        while (!bus_.sclHigh()) {
            if (now_() - start >= timeout_us_) return false;
            delay_(1u);
        }
        return true;
    }

    bool writeByte(uint8_t value) noexcept {
        for (uint8_t bit = 0u; bit < 8u; ++bit) {
            if (value & 0x80u) bus_.sdaRelease();
            else bus_.sdaLow();
            value <<= 1;
            delay_(half_us_);
            bus_.sclRelease();
            if (!waitSclHigh()) return false;
            delay_(half_us_);
            bus_.sclLow();
        }
        // ACK slot: release SDA and sample it low on the ninth clock.
        bus_.sdaRelease();
        delay_(half_us_);
        bus_.sclRelease();
        if (!waitSclHigh()) return false;
        delay_(half_us_);
        const bool ack = !bus_.sdaHigh();
        bus_.sclLow();
        delay_(half_us_);
        return ack;
    }

    uint8_t readByte(bool send_ack) noexcept {
        uint8_t value = 0u;
        bus_.sdaRelease();
        for (uint8_t bit = 0u; bit < 8u; ++bit) {
            delay_(half_us_);
            bus_.sclRelease();
            (void)waitSclHigh();
            delay_(half_us_);
            value = static_cast<uint8_t>((value << 1) | (bus_.sdaHigh() ? 1u : 0u));
            bus_.sclLow();
        }
        if (send_ack) bus_.sdaLow();
        else bus_.sdaRelease();
        delay_(half_us_);
        bus_.sclRelease();
        (void)waitSclHigh();
        delay_(half_us_);
        bus_.sclLow();
        bus_.sdaRelease();
        delay_(half_us_);
        return value;
    }

    Bus &bus_;
    DelayUs delay_;
    NowUs now_;
    uint32_t half_us_;
    uint64_t timeout_us_;
};

/* ---- Pure register decoding --------------------------------------------- */
struct BatteryStatus {
    bool ac_present = false;
    bool ac_available = false;
    bool charging = false;
    bool battery_present = false;
    bool battery_activated = false;
    bool fg_valid = false;
    uint8_t percent = 0u;
};

inline constexpr BatteryStatus decodeStatus(uint8_t pwr_input, uint8_t pwr_op, uint8_t fg) noexcept {
    BatteryStatus s{};
    s.ac_present = (pwr_input & kPwrInputAcInPresent) != 0u;
    s.ac_available = (pwr_input & kPwrInputAcInAvailable) != 0u;
    s.charging = (pwr_input & kPwrInputBattCharging) != 0u;
    s.battery_present = (pwr_op & kPwrOpBattPresent) != 0u;
    s.battery_activated = (pwr_op & kPwrOpBattActivated) != 0u;
    s.fg_valid = (fg & kFgValid) != 0u;
    s.percent = static_cast<uint8_t>(fg & kFgPercentMask);
    if (s.percent > 100u) s.percent = 100u;
    return s;
}

inline constexpr uint16_t adc12(uint8_t high, uint8_t low) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(high) << 4) | (low & 0x0fu));
}

inline constexpr uint32_t batteryVoltageUv(uint8_t high, uint8_t low) noexcept {
    return static_cast<uint32_t>(adc12(high, low)) * 1100u; /* 1.1 mV/LSB */
}

inline constexpr uint32_t currentUa(uint8_t high, uint8_t low) noexcept {
    return static_cast<uint32_t>(adc12(high, low)) * 1000u; /* 1 mA/LSB: axp22x_adc_scale() in Linux; the AXP20x is 0.5 */
}

struct PekEdges {
    bool press = false;
    bool release = false;
    bool short_press = false;
    bool long_press = false;
};

inline constexpr PekEdges decodePek(uint8_t irq3_state, uint8_t irq5_state) noexcept {
    PekEdges e{};
    e.press = (irq5_state & kIrqPekFalling) != 0u;
    e.release = (irq5_state & kIrqPekRising) != 0u;
    e.short_press = (irq3_state & kIrqPekShort) != 0u;
    e.long_press = (irq3_state & kIrqPekLong) != 0u;
    return e;
}

/* Read-modify-write helpers that preserve unrelated bits. */
inline constexpr uint8_t powerOffValue(uint8_t off_ctrl) noexcept {
    return static_cast<uint8_t>(off_ctrl | kOffCtrlPowerOff);
}
inline constexpr uint8_t enableBits(uint8_t current, uint8_t bits) noexcept {
    return static_cast<uint8_t>(current | bits);
}

}  // namespace pectin::axp228
