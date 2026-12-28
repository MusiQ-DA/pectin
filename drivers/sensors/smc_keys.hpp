#pragma once
#include "fan_rp1.hpp"

namespace pectin::smc {
inline constexpr uint8_t kSmcAttrReadable      = 0x80u;

constexpr uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

inline constexpr uint32_t kTypeFlt  = fourcc('f', 'l', 't', ' ');
inline constexpr uint32_t kTypeSp78 = fourcc('s', 'p', '7', '8');
inline constexpr uint32_t kTypeUi32 = fourcc('u', 'i', '3', '2');
inline constexpr uint32_t kTypeUi16 = fourcc('u', 'i', '1', '6');
inline constexpr uint32_t kTypeUi8  = fourcc('u', 'i', '8', ' ');

/* Battery telemetry cached by the uConsole AXP228 driver (pure POD so this
 * header stays host-testable without kernel dependencies). */
struct BatteryTelemetry {
    bool present = false;
    bool ac_present = false;
    bool charging = false;
    bool fg_valid = false;
    uint8_t percent = 0u;
    uint32_t voltage_uv = 0u;
    uint32_t current_ua = 0u;
};

enum class KeyKind : uint8_t {
    KeyCount,
    SocTempFlt,
    SocTempSp78,
    NvmeTempFlt,
    VddCoreVolt,
    VddCoreCurr,
    FanNum,
    FanActualRpm,
    FanTargetRpm,
    FanMode,
    BatteryAc,
    BatteryVoltage,
    BatteryCurrent,
    BatteryFullCapacity,
    BatteryRemainingCapacity,
    BatteryStatus,
};

struct KeyDef {
    uint32_t key;
    uint32_t data_type;
    uint32_t data_size;
    KeyKind kind;
    bool require_nvme;
    bool require_fan;
    bool require_battery = false;
};

inline constexpr KeyDef kAllKeys[] = {
    {fourcc('#', 'K', 'E', 'Y'), kTypeUi32, 4u,  KeyKind::KeyCount,     false, false},
    {fourcc('T', 'p', '0', '1'), kTypeFlt,  4u,  KeyKind::SocTempFlt,   false, false},
    {fourcc('T', 'p', '0', '5'), kTypeFlt,  4u,  KeyKind::SocTempFlt,   false, false},
    {fourcc('T', 'C', '0', 'P'), kTypeSp78, 2u,  KeyKind::SocTempSp78,  false, false},
    {fourcc('T', 'C', '0', 'D'), kTypeSp78, 2u,  KeyKind::SocTempSp78,  false, false},
    {fourcc('T', 'g', '0', 'f'), kTypeFlt,  4u,  KeyKind::SocTempFlt,   false, false},
    {fourcc('T', 'H', '0', 'A'), kTypeFlt,  4u,  KeyKind::NvmeTempFlt,  true,  false},
    {fourcc('V', 'D', '0', 'R'), kTypeFlt,  4u,  KeyKind::VddCoreVolt,  false, false},
    {fourcc('I', 'D', '0', 'R'), kTypeFlt,  4u,  KeyKind::VddCoreCurr,  false, false},
    {fourcc('F', 'N', 'u', 'm'), kTypeUi8,  1u,  KeyKind::FanNum,       false, false},
    {fourcc('F', '0', 'A', 'c'), kTypeFlt,  4u,  KeyKind::FanActualRpm, false, true},
    {fourcc('F', '0', 'T', 'g'), kTypeFlt,  4u,  KeyKind::FanTargetRpm, false, true},
    {fourcc('F', '0', 'm', 'd'), kTypeUi8,  1u,  KeyKind::FanMode,      false, true},
    // Standard AppleSmartBattery SMC keys, exposed only when AXP228 battery telemetry exists.
    {fourcc('B', '0', 'A', 'C'), kTypeUi8,  1u,  KeyKind::BatteryAc,                false, false, true},
    {fourcc('B', '0', 'A', 'V'), kTypeUi16, 2u,  KeyKind::BatteryVoltage,           false, false, true},
    {fourcc('B', '0', 'C', 'C'), kTypeUi16, 2u,  KeyKind::BatteryCurrent,           false, false, true},
    {fourcc('B', '0', 'F', 'C'), kTypeUi16, 2u,  KeyKind::BatteryFullCapacity,      false, false, true},
    {fourcc('B', '0', 'R', 'M'), kTypeUi16, 2u,  KeyKind::BatteryRemainingCapacity, false, false, true},
    {fourcc('B', '0', 'S', 't'), kTypeUi16, 2u,  KeyKind::BatteryStatus,            false, false, true},
};

inline bool key_active(const KeyDef &k, bool has_nvme, const fan::Telemetry &ft,
                       const BatteryTelemetry &bat) noexcept {
    if (k.require_nvme && !has_nvme) return false;
    if (k.require_fan && !ft.active) return false;
    if (k.require_battery && !bat.present) return false;
    if (k.kind == KeyKind::FanActualRpm) return ft.measured;
    if (k.kind == KeyKind::FanTargetRpm) return ft.controllable || ft.manual;
    if (k.kind == KeyKind::FanMode) return ft.automatic;
    return true;
}

inline bool key_active(const KeyDef &k, bool has_nvme, const fan::Telemetry &ft) noexcept {
    return key_active(k, has_nvme, ft, BatteryTelemetry{});
}

inline uint32_t active_key_count(bool has_nvme, const fan::Telemetry &ft,
                                 const BatteryTelemetry &bat) noexcept {
    uint32_t n = 0u;
    for (const auto &k : kAllKeys) {
        if (key_active(k, has_nvme, ft, bat)) ++n;
    }
    return n;
}

inline uint32_t active_key_count(bool has_nvme, const fan::Telemetry &ft) noexcept {
    return active_key_count(has_nvme, ft, BatteryTelemetry{});
}

inline const KeyDef *find_key_by_index(uint32_t index, bool has_nvme, const fan::Telemetry &ft,
                                       const BatteryTelemetry &bat) noexcept {
    uint32_t cur = 0u;
    for (const auto &k : kAllKeys) {
        if (!key_active(k, has_nvme, ft, bat)) continue;
        if (cur == index) return &k;
        ++cur;
    }
    return nullptr;
}

inline const KeyDef *find_key_by_index(uint32_t index, bool has_nvme, const fan::Telemetry &ft) noexcept {
    return find_key_by_index(index, has_nvme, ft, BatteryTelemetry{});
}

inline const KeyDef *find_key_by_code(uint32_t code, bool has_nvme, const fan::Telemetry &ft,
                                      const BatteryTelemetry &bat) noexcept {
    for (const auto &k : kAllKeys) {
        if (!key_active(k, has_nvme, ft, bat)) continue;
        if (k.key == code) return &k;
    }
    return nullptr;
}

inline const KeyDef *find_key_by_code(uint32_t code, bool has_nvme, const fan::Telemetry &ft) noexcept {
    return find_key_by_code(code, has_nvme, ft, BatteryTelemetry{});
}

// Observed on Mac17,7. Only advertise writable attributes for real controls.
inline uint8_t attributes(KeyKind kind, const fan::Telemetry &ft) noexcept {
    if (kind == KeyKind::FanActualRpm) return 0x84;
    if (kind == KeyKind::FanMode && (ft.controllable || ft.manual)) return 0xd0;
    if (kind == KeyKind::FanTargetRpm) return ft.controllable ? 0xd4 : 0x84;
    return kSmcAttrReadable;
}

// Apple Silicon flt is little-endian binary32. Accept only positive finite
// RPM, rounding to whole revolutions without using FP in the kernel.
inline uint32_t target_rpm(const uint8_t *bytes) noexcept {
    uint32_t bits = 0;
    for (unsigned i=0; i<4; ++i) bits |= uint32_t(bytes[i]) << (8*i);
    const auto exponent = bits >> 23;
    if (exponent < 127 || exponent > 150) return 0;
    const auto shift = 150 - exponent;
    return ((bits & 0x7fffff) + 0x800000 + ((1u << shift) >> 1)) >> shift;
}

} // namespace pectin::smc
