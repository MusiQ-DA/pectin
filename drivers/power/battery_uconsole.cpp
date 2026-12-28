/* uConsole AXP228 battery -> native macOS power source.
 *
 * Publishes `PectinBatteryProvider`, a subclass of AppleCallbackPowerSourceProvider.
 * Apple's AppleCallbackPowerSource matches that class, opens it with a callback and
 * publishes the IOPMPowerSource that powerd reads. The AppleSMC route is closed on
 * 26B131: AppleSmartBatteryManager has no executable there (see docs/uconsole.md).
 *
 * One low-priority thread owns all battery I2C traffic. Apple's callback copies the
 * dictionary and hands it to its own thread, so no macOS client ever waits for I2C.
 */

#include "battery_uconsole.hpp"

#include "vma2_kpi.hpp"

namespace pectin::battery {
namespace {

extern "C" {
/* bindings.py */
uint32_t kpi_OSMetaClass_getClassSize(const OSMetaClass *);
const OSObject *kpi_OSSymbol_withCString(const char *);
extern const uint64_t kpi_vtable_AppleCallbackPowerSourceProvider[];
extern const OSMetaClass kpi_gMetaClass_AppleCallbackPowerSourceProvider;
void kpi_AppleCallbackPowerSourceProvider_ctor(void *, const OSMetaClass *);
}

constexpr const char *kFamily = "com.apple.driver.AppleCallbackPowerSource";
constexpr const char *kClassName = "PectinBatteryProvider";
constexpr uint32_t kMaxBaseClassSize = 0x400u;

using Callback = void (*)(void *client, const OSObject *name, OSDictionary *properties);

struct State {
    CustomMetaClass meta;
    IOService *service;
    const OSObject *name; /* OSSymbol */
    void *client;
    Callback callback;    /* published last, with release ordering */
    bool started;
};
State g;

OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
void dtor_noop(void *) noexcept {}
const OSMetaClass *get_meta_class(const void *) noexcept { return g.meta.as_meta(); }

/* AppleCallbackPowerSourceProvider's one pure virtual method, called once from
 * AppleCallbackPowerSource::start(). */
bool provider_open(void *, void *client, Callback callback, uint32_t) noexcept {
    if (!client || !callback || __atomic_load_n(&g.callback, __ATOMIC_ACQUIRE)) return false;
    g.client = client;
    __atomic_store_n(&g.callback, callback, __ATOMIC_RELEASE);
    uconsole::debug_event("batt open", 1u, 0u);
    return true;
}

bool publish_provider() noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier(kFamily);
    const uint32_t size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_AppleCallbackPowerSourceProvider);
    IOService *resources = kpi_IOService_getResourceService();
    if (rc != 0 || size == 0u || size > kMaxBaseClassSize || !resources) {
        klog("[pectin:battery] AppleCallbackPowerSource unavailable (rc=0x%x size=0x%x)\n", rc, size);
        return false;
    }
    void *mod = kpi_OSMetaClass_preModLoad(kFamily);
    if (!mod) return false;
    const bool meta_ok = g.meta.init(kClassName, &kpi_gMetaClass_AppleCallbackPowerSourceProvider, size, no_factory);
    if (kpi_OSMetaClass_postModLoad(mod) != 0 || !meta_ok) return false;

    uint64_t *methods = clone_vtable(kpi_vtable_AppleCallbackPowerSourceProvider,
                                     kpi::kVtableSlotsAppleCallbackPowerSourceProvider);
    void *object = kpi_IOMallocData(size);
    g.name = kpi_OSSymbol_withCString(kClassName);
    if (!methods || !object || !g.name) return false;
    set_vslot(methods, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(methods, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(methods, kpi::kSlotGetMetaClass, get_meta_class);
    set_vslot(methods, kpi::kSlotPowerProviderOpen, provider_open);

    mem_zero(object, size);
    kpi_AppleCallbackPowerSourceProvider_ctor(object, g.meta.as_meta());
    install_vptr(object, methods);
    kpi_OSMetaClass_instanceConstructed(g.meta.as_meta());
    g.service = static_cast<IOService *>(object);
    if (!kpi_IOService_init(g.service, nullptr)) return false;
    kpi_IORegistryEntry_setName(g.service, kClassName, nullptr);
    kpi_IORegistryEntry_setPropStr(g.service, "IOClass", kClassName);
    if (!kpi_IOService_attach(g.service, resources) || !kpi_IOService_start(g.service, resources)) return false;
    kpi_IOService_registerService(g.service, 0u);
    klog("[pectin:battery] %s published\n", kClassName);
    return true;
}

void set_bool(OSDictionary *d, const char *key, bool value) noexcept {
    (void)kpi_OSDictionary_setObject(d, key, kpi_OSBoolean_withBoolean(value));
}

void set_number(OSDictionary *d, const char *key, int64_t value) noexcept {
    OSObject *number = kpi_OSNumber_withNumber(static_cast<uint64_t>(value), 64u);
    if (!number) return;
    (void)kpi_OSDictionary_setObject(d, key, number);
    kpi_OSObject_release(number);
}

bool send(const Report &r) noexcept {
    const Callback callback = __atomic_load_n(&g.callback, __ATOMIC_ACQUIRE);
    if (!callback) return false;
    OSDictionary *d = kpi_OSDictionary_withCapacity(9u);
    if (!d) return false;
    set_bool(d, "BatteryInstalled", r.installed);
    set_bool(d, "ExternalConnected", r.external);
    set_bool(d, "ExternalChargeCapable", r.external);
    set_bool(d, "IsCharging", r.charging);
    set_bool(d, "FullyCharged", r.full);
    if (r.installed) {
        /* The fuel gauge reports a percentage, not mAh. */
        set_number(d, "MaxCapacity", 100);
        set_number(d, "CurrentCapacity", r.percent);
    }
    if (r.has_electrical) {
        set_number(d, "Voltage", r.voltage_mv);
        set_number(d, "Amperage", r.amperage_ma);
    }
    callback(g.client, g.name, d);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(d));
    return true;
}

void worker(void *) noexcept {
    Report sent{};
    bool have_sent = false;
    uint32_t since_ms = 0u;
    for (;; kpi_IOSleep(kPollMs)) {
        since_ms += kPollMs;
        uconsole::BatterySnapshot snapshot{};
        Report report{};
        if (!uconsole::read_battery(snapshot) || !make_report(snapshot, report)) continue;
        if (!g.service) {
            /* A uConsole without cells is a desktop: leave it without a power source. */
            if (!report.installed) continue;
            uconsole::debug_event("batt", (static_cast<uint32_t>(report.percent) << 8) |
                                              (report.external ? 2u : 0u) | (report.charging ? 1u : 0u),
                                  report.voltage_mv);
            if (!publish_provider()) {
                klog("[pectin:battery] power source not published\n");
                return;
            }
        }
        if (have_sent && !state_changed(sent, report) && since_ms < kElectricalMs) continue;
        if (!send(report)) continue; /* macOS has not opened the provider yet */
        sent = report;
        have_sent = true;
        since_ms = 0u;
    }
}

}  // namespace

void start() noexcept {
    if (g.started || !uconsole::present()) return;
    g.started = true;
    if (!kpi_IOCreateThread(worker, nullptr)) klog("[pectin:battery] worker thread failed\n");
}

}  // namespace pectin::battery
