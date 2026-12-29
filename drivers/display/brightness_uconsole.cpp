/* uConsole panel brightness as macOS's built-in backlight control.
 *
 * `PectinBacklight` is a plain IOService. See docs/uconsole.md for the path from
 * the brightness slider to this service and for the alternatives.
 */

#include "brightness_uconsole.hpp"

#include "dsi_rp1.hpp"
#include "io_sync.hpp"
#include "uconsole.hpp"
#include "vma2_kpi.hpp"

namespace pectin::brightness {
namespace {

/* Class registration needs the identifier of a loaded kext. */
constexpr const char *kFamily = "com.apple.iokit.IOHIDFamily";
constexpr const char *kClassName = "PectinBacklight";
constexpr uint32_t kInstanceSize = 0x400u;

struct State {
    CustomMetaClass meta;
    IOLock *lock; /* serialises the one-wire frames and guards `level` */
    IOService *service;
    Level level;
    bool started;
    bool write_logged;
};
State g;

/* Call with the lock held. The panel comes up lit before macOS asks for a level,
 * so the first user level is whatever it was brought up with. */
void adopt_level() noexcept {
    if (g.level.user != 0u) return;
    const uint32_t lit = uconsole_display::backlight_level();
    g.level.user = static_cast<uint8_t>(lit ? lit : uconsole::kBacklightDefaultLevel);
}

/* Call with the lock held. A frame takes about a millisecond of bit-banging, and
 * macOS fades in far finer steps than the OCP8178 has. */
void apply() noexcept {
    const uint32_t output = g.level.output();
    if (output != uconsole_display::backlight_level()) uconsole_display::set_backlight(output);
}

void put_number(OSDictionary *d, const char *key, uint32_t value) noexcept {
    OSObject *number = kpi_OSNumber_withNumber(value, 32u);
    if (!number) return;
    (void)kpi_OSDictionary_setObject(d, key, number);
    kpi_OSObject_release(number);
}

void put_range(OSDictionary *d, const char *key, uint32_t min, uint32_t max, uint32_t value) noexcept {
    OSDictionary *range = kpi_OSDictionary_withCapacity(3u);
    if (!range) return;
    put_number(range, "min", min);
    put_number(range, "max", max);
    put_number(range, "value", value);
    (void)kpi_OSDictionary_setObject(d, key, reinterpret_cast<const OSObject *>(range));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(range));
}

/* BrightnessControl reads its options only from data properties. */
void put_data(const char *key, const void *bytes, uint32_t size) noexcept {
    OSData *data = kpi_OSData_withBytes(bytes, size);
    if (!data) return;
    kpi_IORegistryEntry_setPropObj(g.service, key, reinterpret_cast<OSObject *>(data));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(data));
}

/* Call with the lock held. Reports the level the panel has, not the one asked for. */
void publish_level() noexcept {
    OSDictionary *d = kpi_OSDictionary_withCapacity(2u);
    if (!d) return;
    const uint32_t units = units_for_level(g.level.user);
    put_range(d, "brightness", kMinUnits, kMaxUnits, units);
    put_range(d, "BrightnessMilliNits", kMinUnits, kMaxUnits, units);
    kpi_IORegistryEntry_setPropObj(g.service, "IODisplayParameters", reinterpret_cast<OSObject *>(d));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(d));
}

OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
void noop(void *) noexcept {}
const OSMetaClass *get_meta_class(const void *) noexcept { return g.meta.as_meta(); }

IOReturn set_properties(void *, OSObject *properties) noexcept {
    if (!properties || !kpi_OSMetaClassBase_metaCast(properties, "OSDictionary")) return kIOReturnBadArgument;
    const OSObject *number =
        kpi_OSDictionary_getObject(reinterpret_cast<const OSDictionary *>(properties), "brightness-nits");
    if (!number) return kIOReturnUnsupported;
    if (!kpi_OSMetaClassBase_metaCast(number, "OSNumber")) return kIOReturnBadArgument;
    const uint32_t units = units_from_fixed(kpi_OSNumber_unsigned64BitValue(number));
    const uint32_t level = level_for_units(units);
    bool first = false;
    {
        platform::ScopedIoLock held(g.lock);
        const bool changed = level != g.level.user;
        g.level.user = static_cast<uint8_t>(level);
        apply();
        if (changed) publish_level();
        first = !g.write_logged;
        g.write_logged = true;
    }
    if (first) klog("[pectin:uconsole] first brightness request %u -> level %u\n", units, level);
    return kIOReturnSuccess;
}

bool publish() noexcept {
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || kpi_OSKextLoadKextWithIdentifier(kFamily) != 0) return false;
    void *mod = kpi_OSMetaClass_preModLoad(kFamily);
    if (!mod) return false;
    const bool meta_ok = g.meta.init(kClassName, &kpi_gMetaClass_IOService, kInstanceSize, no_factory);
    if (kpi_OSMetaClass_postModLoad(mod) != 0 || !meta_ok) return false;

    uint64_t *methods = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    void *object = kpi_IOMallocData(kInstanceSize);
    if (!methods || !object) return false;
    set_vslot(methods, kpi::kSlotDtorD1, noop);
    set_vslot(methods, kpi::kSlotDtorD0, noop);
    set_vslot(methods, kpi::kSlotFree, noop);
    set_vslot(methods, kpi::kSlotGetMetaClass, get_meta_class);
    set_vslot(methods, kpi::kSlotSetProperties, set_properties);

    mem_zero(object, kInstanceSize);
    auto *service = static_cast<IOService *>(object);
    kpi_IOService_ctor(service, g.meta.as_meta());
    install_vptr(service, methods);
    kpi_OSMetaClass_instanceConstructed(g.meta.as_meta());
    if (!kpi_IOService_init(service, nullptr)) return false;
    g.service = service;
    kpi_IORegistryEntry_setName(service, kClassName, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kClassName);
    /* BrightnessControl matches this property. */
    kpi_IORegistryEntry_setPropBool(service, "backlight-control", true);
    /* Without it, BrightnessControl leaves the level to a display coprocessor and never writes `brightness-nits`. */
    put_data("force-brightness-control", &kForceControl, sizeof(kForceControl));
    /* If absent, macOS assumes 2 and ramps the brightness for HDR content. */
    put_data("EDRPotentialHeadroom", &kEdrHeadroom, sizeof(kEdrHeadroom));
    {
        platform::ScopedIoLock held(g.lock);
        adopt_level();
        publish_level();
    }
    if (!kpi_IOService_attach(service, resources) || !kpi_IOService_start(service, resources)) return false;
    kpi_IOService_registerService(service, 0u);
    return true;
}

}  // namespace

void start() noexcept {
    if (g.started || !uconsole::present()) return;
    g.started = true;
    g.lock = kpi_IOLockAlloc();
    if (g.lock && publish()) {
        klog("[pectin:uconsole] %s published (%u levels)\n", kClassName, backlight::kMaxLevel);
    } else {
        klog("[pectin:uconsole] brightness control not published\n");
    }
}

void set_blanked(bool blanked) noexcept {
    if (!g.lock) return;
    platform::ScopedIoLock held(g.lock);
    adopt_level();
    g.level.blanked = blanked;
    apply();
}

}  // namespace pectin::brightness
