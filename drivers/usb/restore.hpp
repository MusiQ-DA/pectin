#pragma once
/* Brings USB devices back after a sleep that took their power, so that macOS never sees them leave.
 *
 * Without power a device forgets its address and its settings. Memory watches the control requests of macOS
 * and remembers what a device needs to get there again. Restorer repeats those requests, hub by hub, and
 * checks first that it is the same device: descriptors and serial number have to match.
 *
 * Only for hubs, HID, storage and audio devices. Others may hold settings that nothing here understands. They
 * count as unplugged, and so does a device that is missing or different. macOS then finds them again.
 *
 * Requests follow USB 2.0, chapters 9 and 11. No kernel dependencies, tested on the host. */

#include "dwc2_uconsole.hpp"

namespace pectin::usb_restore {

using dwc2::Speed;

struct Setup {
    uint8_t type, request;
    uint16_t value, index, length;
};
static_assert(sizeof(Setup) == 8u);

inline constexpr unsigned kDevices = 16u, kPrints = 4u, kSettings = 16u, kPorts = 15u;
inline constexpr uint32_t kSmall = 8u;      /* the longest setting that is kept */
inline constexpr uint32_t kPaper = 1024u;   /* the longest descriptor that is checked */

constexpr uint64_t digest(const uint8_t *bytes, uint32_t length) noexcept {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (uint32_t i = 0u; i < length; ++i) h = (h ^ bytes[i]) * 0x100000001b3ULL;
    return h;
}

struct Print {
    Setup setup;
    uint32_t length;
    uint64_t digest;
};
struct Setting {
    Setup setup;
    uint8_t data[kSmall];
};

struct Device {
    uint8_t address;          /* 0: free */
    uint8_t parent, port;     /* the hub's address, or 0 for the root port */
    uint8_t packet;           /* of endpoint 0 */
    Speed speed;
    uint8_t configuration, serial;
    bool described, listed, named; /* the descriptors that were seen in full: device, configuration, serial number */
    bool storage, foreign;    /* foreign: holds something that can't be repeated */
    bool wakes;               /* remote wakeup is on */
    uint8_t prints, settings;
    uint16_t powered, suspended; /* a hub's ports, by number */
    Print print[kPrints];
    Setting setting[kSettings];

    constexpr bool known() const noexcept { return described && listed && configuration && !foreign && (!serial || named); }
    /* Two drives of one model without a serial number look the same. */
    constexpr bool sure() const noexcept { return known() && (!storage || serial); }
};

class Memory {
public:
    /* macOS has given a device this address. */
    void attach(uint8_t address, uint8_t parent, uint8_t port, Speed speed) noexcept {
        Device *d = find(address);
        if (!d) d = find(0u);
        if (!d) return;
        *d = {};
        d->address = address;
        d->parent = parent;
        d->port = port;
        d->speed = speed;
    }
    void detach(uint8_t address) noexcept {
        if (Device *d = address ? find(address) : nullptr) *d = {};
    }
    Device *find(uint8_t address) noexcept {
        for (auto &d : devices_)
            if (d.address == address) return &d;
        return nullptr;
    }
    Device *begin() noexcept { return devices_; }
    Device *end() noexcept { return devices_ + kDevices; }

    /* The device and every hub above it can be brought back. */
    bool sure(uint8_t address) noexcept {
        for (unsigned depth = 0u; depth < 7u; ++depth) {
            const Device *d = address ? find(address) : nullptr;
            if (!d || !d->sure()) return false;
            if (!d->parent) return true;
            address = d->parent;
        }
        return false;
    }

    /* A control request on endpoint 0 succeeded. `data` holds up to kPaper of its `length` bytes. */
    void saw(uint8_t address, const Setup &s, const uint8_t *data, uint32_t length) noexcept {
        Device *d = address ? find(address) : nullptr;
        if (!d) return;
        if (s.type & 0x80u) {
            if (s.type == 0x80u && s.request == 6u) descriptor(*d, s, data, length);
            return;
        }
        switch (s.type >> 5) {
        case 0u: return standard(*d, s);
        case 1u: return of_class(*d, s, data, length);
        default: d->foreign = true;
        }
    }

private:
    static void descriptor(Device &d, const Setup &s, const uint8_t *data, uint32_t length) noexcept {
        const uint8_t kind = s.value >> 8;
        if (length < 2u || length > kPaper) return;
        if (kind == 1u && length == 18u) {
            d.described = true;
            d.serial = data[16];
        } else if (kind == 2u && length > 9u && length == (data[2] | static_cast<uint32_t>(data[3]) << 8)) {
            if (data[5] != d.configuration && d.configuration) return;
            d.listed = true;
            for (uint32_t at = 0u; at + 1u < length && data[at] >= 2u; at += data[at]) {
                if (data[at + 1u] != 4u || at + 9u > length) continue;
                const uint8_t what = data[at + 5u];
                if (what == 8u) d.storage = true;
                if (what != 1u && what != 3u && what != 8u && what != 9u) d.foreign = true;
            }
        } else if (kind == 3u && d.serial && (s.value & 0xffu) == d.serial && length == data[0]) {
            d.named = true;
        } else {
            return;
        }
        Print *place = nullptr;
        for (unsigned i = 0u; i < d.prints; ++i)
            if (d.print[i].setup.value == s.value && d.print[i].setup.index == s.index) place = &d.print[i];
        if (!place) {
            if (d.prints == kPrints) return void(d.foreign = true);
            place = &d.print[d.prints++];
        }
        *place = {s, length, digest(data, length)};
    }

    static void standard(Device &d, const Setup &s) noexcept {
        if (s.type == 0u && s.request == 9u) {
            d.configuration = static_cast<uint8_t>(s.value);
            d.settings = 0u;
            d.powered = d.suspended = 0u;
        } else if (s.type == 0u && s.value == 1u && (s.request == 1u || s.request == 3u)) {
            d.wakes = s.request == 3u;
        } else if (s.type == 1u && s.request == 11u) {
            keep(d, s, nullptr, 0u);
        }
    }

    static void of_class(Device &d, const Setup &s, const uint8_t *data, uint32_t length) noexcept {
        if (s.type == 0x23u) { /* a hub's port */
            const unsigned port = s.index & 0xffu;
            if (port > kPorts) return void(d.foreign = true);
            const auto bit = static_cast<uint16_t>(1u << port);
            uint16_t *set = s.value == 8u ? &d.powered : s.value == 2u ? &d.suspended : nullptr;
            if (set && s.request == 3u) *set |= bit;
            else if (set && s.request == 1u) *set &= static_cast<uint16_t>(~bit);
            else if (s.value == 4u && s.request == 3u) d.suspended &= static_cast<uint16_t>(~bit); /* a reset */
            return;
        }
        if (s.type == 0x20u || (s.type == 0x21u && s.request == 0xffu)) return; /* hub, or storage reset */
        if (length > kSmall) return void(d.foreign = true);
        keep(d, s, data, length);
    }

    static bool same(const Setup &a, const Setup &b) noexcept {
        if (a.type != b.type || a.request != b.request || a.index != b.index) return false;
        if (a.request == 11u) return true;                            /* SET_INTERFACE, HID SET_PROTOCOL */
        if (a.request == 10u) return !((a.value ^ b.value) & 0xffu);  /* HID SET_IDLE */
        return a.value == b.value;
    }
    static void keep(Device &d, const Setup &s, const uint8_t *data, uint32_t length) noexcept {
        Setting *place = nullptr;
        for (unsigned i = 0u; i < d.settings; ++i)
            if (same(d.setting[i].setup, s)) place = &d.setting[i];
        if (!place) {
            if (d.settings == kSettings) return void(d.foreign = true);
            place = &d.setting[d.settings++];
        }
        place->setup = s;
        for (uint32_t i = 0u; i < length; ++i) place->data[i] = data[i];
    }

    Device devices_[kDevices]{};
};

/* Wire: bool control(uint8_t address, const Device &, const Setup &, uint8_t *data, uint32_t &actual), sleep_ms(),
 * now_ms(), paper(): kPaper bytes. The root port is enabled and its device waits at address 0. */
template <class Wire>
class Restorer {
public:
    Restorer(Memory &memory, Wire &wire) noexcept : memory_(memory), wire_(wire) {}

    /* Each device that is there again. False: not even the first hub is. */
    bool run() noexcept {
        for (auto &d : memory_)
            if (d.address && !d.parent && wake(d)) return true;
        return false;
    }
    bool back(uint8_t address) const noexcept { return address < 128u && back_[address]; }

private:
    static constexpr uint32_t kConnected = 1u, kEnabled = 2u, kResetting = 16u, kLow = 0x200u, kHigh = 0x400u;
    static constexpr uint32_t kResetDone = 1u << 20;
    /* Drives take a while to start. Linux waits this long too for one that was there before (persist.rst). */
    static constexpr uint32_t kConnectMs = 2000u;
    static constexpr uint32_t kDebounceMs = 100u, kPowerGoodMs = 100u;

    bool ask(uint8_t address, const Device &d, const Setup &s, uint8_t *data = nullptr) noexcept {
        uint32_t actual = 0u;
        for (unsigned attempt = 0u; attempt < 3u; ++attempt) {
            if (attempt) wire_.sleep_ms(10u);
            if (wire_.control(address, d, s, data, actual)) return actual_ = actual, true;
        }
        return false;
    }
    bool feature(const Device &hub, unsigned port, uint16_t value, bool on) noexcept {
        return ask(hub.address, hub, {0x23u, static_cast<uint8_t>(on ? 3u : 1u), value, static_cast<uint16_t>(port), 0u});
    }
    bool status(const Device &hub, unsigned port, uint32_t &out) noexcept {
        uint8_t *p = wire_.paper();
        if (!ask(hub.address, hub, {0xa3u, 0u, 0u, static_cast<uint16_t>(port), 4u}, p) || actual_ != 4u) return false;
        out = p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
        return true;
    }

    /* The device answers at address 0. */
    bool wake(Device &d) noexcept {
        if (!d.sure() || !ask(0u, d, {0u, 5u, d.address, 0u, 0u})) return false;
        wire_.sleep_ms(10u);
        for (unsigned i = 0u; i < d.prints; ++i) {
            const Print &print = d.print[i];
            uint8_t *p = wire_.paper();
            if (!ask(d.address, d, print.setup, p) || actual_ != print.length || digest(p, actual_) != print.digest)
                return false;
        }
        if (!ask(d.address, d, {0u, 9u, d.configuration, 0u, 0u})) return false;
        if (d.wakes && !ask(d.address, d, {0u, 3u, 1u, 0u, 0u})) return false;
        for (unsigned i = 0u; i < d.settings; ++i) {
            /* As for macOS, one that the device refuses is not the end of it. */
            uint8_t *p = wire_.paper();
            for (unsigned k = 0u; k < kSmall; ++k) p[k] = d.setting[i].data[k];
            if (!ask(d.address, d, d.setting[i].setup, p) && d.setting[i].setup.type == 1u) return false;
        }
        back_[d.address] = true;
        if (d.powered) ports(d);
        return true;
    }

    void ports(Device &hub) noexcept {
        for (unsigned port = 1u; port <= kPorts; ++port)
            if (hub.powered & (1u << port)) (void)feature(hub, port, 8u, true);
        const uint64_t begin = wire_.now_ms();
        wire_.sleep_ms(kPowerGoodMs + kDebounceMs);
        for (auto &d : memory_) {
            if (!d.address || d.parent != hub.address || !d.port || d.port > kPorts) continue;
            if (!connect(hub, d, begin)) continue;
            if (!wake(d)) {
                /* Nothing else may answer at address 0. The connection's change bit stays for macOS. */
                (void)feature(hub, d.port, 1u, false);
                continue;
            }
            (void)feature(hub, d.port, 16u, false);
            (void)feature(hub, d.port, 17u, false);
        }
        /* macOS put them to sleep before the board and now wakes them itself. */
        for (auto &d : memory_)
            if (d.address && d.parent == hub.address && back(d.address) && hub.suspended & (1u << d.port))
                (void)feature(hub, d.port, 2u, true);
    }

    bool connect(const Device &hub, const Device &d, uint64_t begin) noexcept {
        uint32_t s = 0u;
        if (!status(hub, d.port, s)) return false;
        if (!(s & kConnected)) {
            while (!(s & kConnected)) {
                if (wire_.now_ms() - begin >= kConnectMs) return false;
                wire_.sleep_ms(20u);
                if (!status(hub, d.port, s)) return false;
            }
            wire_.sleep_ms(kDebounceMs);
        }
        if (!feature(hub, d.port, 4u, true)) return false;
        for (unsigned i = 0u; i < 50u; ++i) {
            wire_.sleep_ms(10u);
            if (!status(hub, d.port, s)) return false;
            if (s & kResetDone && !(s & kResetting)) break;
        }
        (void)feature(hub, d.port, 20u, false);
        const Speed speed = s & kLow ? Speed::Low : s & kHigh ? Speed::High : Speed::Full;
        if (!(s & kEnabled) || !(s & kConnected) || speed != d.speed) {
            (void)feature(hub, d.port, 1u, false);
            return false;
        }
        wire_.sleep_ms(10u);
        return true;
    }

    Memory &memory_;
    Wire &wire_;
    uint32_t actual_ = 0u;
    bool back_[128]{};
};

} // namespace pectin::usb_restore
