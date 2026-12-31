// USB devices after a loss of power: a model of hubs and devices that forget everything, and macOS's requests before.
#include "restore.hpp"

#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using namespace pectin;
using namespace pectin::usb_restore;
using Bytes = std::vector<uint8_t>;

struct Thing {
    Speed speed = Speed::Full;
    Bytes device, configuration, name;
    unsigned ports = 0;
    unsigned slow_ms = 0;                 // until it shows up after the power returns
    bool deaf = false;
    // forgotten without power
    uint8_t address = 0, configured = 0;
    bool wakes = false;
    std::map<std::string, Bytes> settings;
    std::map<unsigned, uint32_t> port;    // status and change bits
    std::map<unsigned, uint64_t> since;
    std::map<unsigned, Thing *> child;

    void power_cut() { address = configured = 0; wakes = false; settings.clear(); port.clear(); since.clear();
        for (auto &[n, c] : child) c->power_cut(); }
};
static Bytes device_descriptor(uint8_t kind, uint16_t product, uint8_t serial) {
    return {18, 1, 0, 2, kind, 0, 0, 64, 1, 2, uint8_t(product), uint8_t(product >> 8), 0, 1, 1, 2, serial, 1};
}
static Bytes configuration(std::vector<uint8_t> classes) {
    Bytes b{9, 2, 0, 0, uint8_t(classes.size()), 1, 0, 0xa0, 50};
    uint8_t n = 0;
    for (auto c : classes) { for (uint8_t x : {uint8_t(9), uint8_t(4), n++, uint8_t(0), uint8_t(1), c, uint8_t(0), uint8_t(0), uint8_t(0)}) b.push_back(x);
        for (uint8_t x : {7, 5, 0x81, 3, 8, 0, 10}) b.push_back(x); }
    b[2] = uint8_t(b.size());
    return b;
}
static Bytes text(const char *s) { Bytes b{0, 3}; while (*s) { b.push_back(uint8_t(*s++)); b.push_back(0); } b[0] = uint8_t(b.size()); return b; }

struct Bus {
    Thing *root;
    uint64_t ms = 1000;
    uint8_t buffer[kPaper]{};
    unsigned flaky = 0, count = 0;        // every n-th request fails
    uint8_t *paper() { return buffer; }
    void sleep_ms(uint32_t n) { ms += n; }
    uint64_t now_ms() const { return ms; }

    void reach(Thing *t, uint8_t address, std::vector<Thing *> &out) {
        if (t->address == address && !t->deaf) out.push_back(t);
        for (auto &[n, c] : t->child) if ((t->port[n] & 6) == 2) reach(c, address, out);   // enabled, not suspended
    }
    void look(Thing &hub) {
        for (auto &[n, c] : hub.child) {
            auto &s = hub.port[n];
            if (s & 0x100 && !(s & 1) && ms >= hub.since[n] + c->slow_ms) s |= 1 | 1 << 16 | (c->speed == Speed::Low ? 0x200 : 0);
        }
    }
    bool control(uint8_t address, const Device &d, const Setup &s, uint8_t *data, uint32_t &actual) {
        if (flaky && ++count % flaky == 0) return false;
        std::vector<Thing *> all;
        reach(root, address, all);
        assert(all.size() < 2);           // never two devices at one address
        if (all.empty()) return false;
        Thing &t = *all[0];
        assert(d.speed == t.speed && d.packet == 64);
        look(t);
        actual = 0;
        const auto reply = [&](const Bytes &b) { actual = uint32_t(std::min<size_t>(b.size(), s.length)); memcpy(data, b.data(), actual); return true; };
        if (s.type == 0x80 && s.request == 6) switch (s.value >> 8) {
            case 1: return reply(t.device);
            case 2: return reply(t.configuration);
            case 3: return !t.name.empty() && reply(t.name);
        }
        if (s.type == 0) switch (s.request) {
            case 5: t.address = uint8_t(s.value); return true;
            case 9: t.configured = uint8_t(s.value); return true;
            case 3: t.wakes = true; return true;
            case 1: t.wakes = false; return true;
        }
        assert(t.configured);
        if (s.type == 0xa3) { const auto v = t.port[s.index]; return reply({uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)}); }
        if (s.type == 0x23) {
            auto &v = t.port[s.index];
            assert(s.index && s.index <= t.ports);
            if (s.request == 3) switch (s.value) {
                case 8: if (!(v & 0x100)) { v |= 0x100; t.since[s.index] = ms; } return true;
                case 4: assert(v & 1); v = (v & ~4u) | 2 | 1 << 20; if (t.child[s.index]->speed == Speed::High) v |= 0x400;
                        t.child[s.index]->power_cut(); return true;
                case 2: assert(v & 2); v |= 4; return true;
            } else switch (s.value) {
                case 1: v &= ~2u; return true;
                case 2: v &= ~4u; return true;
                case 16: case 17: case 20: v &= ~(1u << s.value); return true;
            }
            return false;
        }
        char key[40];
        snprintf(key, sizeof key, "%02x %02x %04x %04x", s.type, s.request, s.value, s.index);
        t.settings[key] = Bytes(data, data + s.length);
        actual = s.length;
        return true;
    }
};

// macOS's side: it uses the bus, and the driver watches.
struct Mac {
    Memory memory;
    Bus &bus;
    bool ask(uint8_t address, const Thing &t, Setup s, Bytes data = {}) {
        Device d{};
        d.packet = 64; d.speed = t.speed;
        uint8_t b[kPaper]{};
        if (!data.empty()) memcpy(b, data.data(), data.size());
        uint32_t actual = 0;
        const auto flaky = std::exchange(bus.flaky, 0);
        const bool ok = bus.control(address, d, s, b, actual);
        bus.flaky = flaky;
        if (ok) memory.saw(address, s, b, actual);
        return ok;
    }
    void enumerate(Thing &t, uint8_t address, uint8_t hub, uint8_t port) {
        assert(ask(0, t, {0, 5, address, 0, 0}));
        memory.attach(address, hub, port, t.speed);
        memory.find(address)->packet = 64;
        assert(ask(address, t, {0x80, 6, 0x100, 0, 8}) && ask(address, t, {0x80, 6, 0x100, 0, 18}));
        assert(ask(address, t, {0x80, 6, 0x200, 0, 9}));
        assert(ask(address, t, {0x80, 6, 0x200, 0, uint16_t(t.configuration.size())}));
        if (t.device[16]) assert(ask(address, t, {0x80, 6, uint16_t(0x300 | t.device[16]), 0x409, 255}));
        assert(ask(address, t, {0, 9, 1, 0, 0}));
        for (unsigned p = 1; p <= t.ports; ++p) assert(ask(address, t, {0x23, 3, 8, uint16_t(p), 0}));
    }
    void plug(Thing &hub, uint8_t hub_address, unsigned port, Thing &t, uint8_t address) {
        hub.child[port] = &t;
        bus.ms += 3000;
        bus.look(hub);
        assert(ask(hub_address, hub, {0x23, 3, 4, uint16_t(port), 0}));
        for (uint16_t c : {16, 17, 20}) assert(ask(hub_address, hub, {0x23, 1, c, uint16_t(port), 0}));
        enumerate(t, address, hub_address, uint8_t(port));
    }
};

struct World {
    Thing hub{.speed = Speed::High, .device = device_descriptor(9, 1, 0), .configuration = configuration({9}), .ports = 4};
    Thing keys{.device = device_descriptor(0, 2, 0), .configuration = configuration({3, 3})};
    Thing disk{.speed = Speed::High, .device = device_descriptor(0, 3, 3), .configuration = configuration({8}), .name = text("A1")};
    Bus bus{&hub};
    Mac mac{{}, bus};
    World() {
        mac.enumerate(hub, 1, 0, 1);
        mac.plug(hub, 1, 1, keys, 2);
        mac.plug(hub, 1, 2, disk, 3);
        assert(mac.ask(2, keys, {0x21, 10, 0, 0, 0}) && mac.ask(2, keys, {0x21, 11, 1, 1, 0}) && mac.ask(2, keys, {0x21, 11, 0, 1, 0}));
        assert(mac.ask(2, keys, {0x21, 9, 0x200, 0, 1}, {0}) && mac.ask(2, keys, {0x21, 9, 0x200, 0, 1}, {2}));   // caps lock
        assert(mac.ask(2, keys, {0, 3, 1, 0, 0}));
    }
    void sleep() { for (uint16_t p : {1, 2}) assert(mac.ask(1, hub, {0x23, 3, 2, p, 0})); }
};

static void comes_back() {
    for (unsigned flaky : {0u, 5u, 7u}) {
        World w;
        w.sleep();
        for (uint8_t a : {1, 2, 3}) assert(w.mac.memory.sure(a));
        const auto keys = w.keys.settings;
        const auto ports = w.hub.port;
        for (unsigned night = 0; night < 3; ++night) {
            w.hub.power_cut();
            w.disk.slow_ms = night * 700;
            w.bus.flaky = flaky;
            Restorer r(w.mac.memory, w.bus);
            assert(r.run() && r.back(1) && r.back(2) && r.back(3) && !r.back(4) && !r.back(0));
            assert(w.hub.address == 1 && w.keys.address == 2 && w.disk.address == 3 && w.keys.configured && w.disk.configured);
            assert(w.keys.settings.size() == 3 && w.keys.settings["21 0b 0000 0001"].empty());
            assert(w.keys.wakes && w.keys.settings["21 09 0200 0000"] == Bytes{2});
            assert(w.hub.port[1] == ports.at(1) && w.hub.port[2] == ports.at(2));   // as macOS left them, nothing changed
        }
    }
}

// Another drive, a slower or a missing one is not the one from before. The keyboard is not affected.
static void not_the_same() {
    for (unsigned what = 0; what < 6; ++what) {
        World w;
        w.sleep();
        w.hub.power_cut();
        if (what == 0) w.disk.name = text("B2");
        if (what == 1) w.disk.device[12] = 9;
        if (what == 2) w.disk.configuration = configuration({8, 3});
        if (what == 3) w.disk.speed = Speed::Full;
        if (what == 4) w.disk.slow_ms = 100000;
        if (what == 5) w.disk.deaf = true;
        Restorer r(w.mac.memory, w.bus);
        assert(r.run() && r.back(2) && !r.back(3) && w.keys.configured);
        const uint32_t s = w.hub.port[2];
        assert(!(s & 2) && (what == 4 ? !(s & 1) : bool(s & 1 << 16)));   // macOS sees the change
    }
}

static void knows_its_limits() {
    World w;
    Thing twin{.speed = Speed::High, .device = device_descriptor(0, 4, 0), .configuration = configuration({8})};
    w.mac.plug(w.hub, 1, 3, twin, 4);
    assert(!w.mac.memory.sure(4) && w.mac.memory.find(4)->known());       // no serial number
    Thing net{.speed = Speed::High, .device = device_descriptor(0, 5, 0), .configuration = configuration({2, 10})};
    w.mac.plug(w.hub, 1, 4, net, 5);
    assert(!w.mac.memory.sure(5));
    // A setting that is too long, and a request that only its maker knows.
    assert(w.mac.ask(2, w.keys, {0x21, 9, 0x300, 0, 20}, Bytes(20)) && !w.mac.memory.sure(2));
    World v;
    assert(v.mac.ask(2, v.keys, {0x40, 1, 0, 0, 0}) && !v.mac.memory.sure(2) && v.mac.memory.sure(3));
    assert(!v.mac.memory.sure(9));
    v.mac.memory.detach(3);
    v.hub.power_cut();
    Restorer r(v.mac.memory, v.bus);
    const auto begin = v.bus.ms;
    assert(r.run() && !r.back(2) && !r.back(3) && v.bus.ms - begin < 1000);  // no wait for what was gone before
    for (unsigned i = 0; i < 40; ++i) v.mac.memory.attach(uint8_t(20 + i), 1, 1, Speed::Full);   // more than fit
    assert(!v.mac.memory.find(59));
}

// A second hub on the USB-A port, with a drive.
static void hub_below() {
    World w;
    Thing hub{.speed = Speed::High, .device = device_descriptor(9, 7, 0), .configuration = configuration({9}), .ports = 3};
    Thing disk{.speed = Speed::High, .device = device_descriptor(0, 3, 3), .configuration = configuration({8}), .name = text("C3")};
    w.mac.plug(w.hub, 1, 3, hub, 6);
    w.mac.plug(hub, 6, 2, disk, 7);
    assert(w.mac.memory.sure(7) && w.mac.ask(6, hub, {0x23, 3, 2, 2, 0}) && w.mac.ask(1, w.hub, {0x23, 3, 2, 3, 0}));
    w.hub.power_cut();
    Restorer r(w.mac.memory, w.bus);
    assert(r.run() && r.back(6) && r.back(7) && disk.configured && hub.port[2] & 4 && w.hub.port[3] & 4);
}

int main() {
    comes_back();
    not_the_same();
    knows_its_limits();
    hub_below();
    puts("PASS USB devices after a loss of power: same address and settings, exchanged, missing and unknown ones");
}
