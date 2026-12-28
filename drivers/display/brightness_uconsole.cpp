/* uConsole panel brightness as a USB Monitor Control HID device.
 *
 * `PectinDisplayBrightness` is an IOHIDDevice whose only element is the monitor
 * brightness feature. See docs/uconsole.md for the path from the brightness
 * slider to this device and for the alternatives that were rejected.
 */

#include "brightness_uconsole.hpp"

#include "dsi_rp1.hpp"
#include "io_sync.hpp"
#include "uconsole.hpp"
#include "vma2_kpi.hpp"

namespace pectin::brightness {
namespace {

constexpr const char *kFamily = "com.apple.iokit.IOHIDFamily";
constexpr const char *kClassName = "PectinDisplayBrightness";
/* The primary framebuffer's DisplayContainerID in display_bcm2712.cpp. */
constexpr const char *kPanelContainerId = "52415659-4E50-4935-4449-53504C415930";
constexpr uint32_t kMaxBaseClassSize = 0x400u;

struct IOWorkLoop;

extern "C" {
/* bindings.py */
uint32_t kpi_OSMetaClass_getClassSize(const OSMetaClass *);
extern const uint64_t kpi_vtable_IOHIDDevice[];
extern const OSMetaClass kpi_gMetaClass_IOHIDDevice;
void kpi_IOHIDDevice_ctor(void *, const OSMetaClass *);
bool kpi_IOHIDDevice_init(void *, OSDictionary *);
bool kpi_IOHIDDevice_start(void *, IOService *);
/* gen_pwrbtn_kpi.py */
IOWorkLoop *kpi_pwrbtn_IOWorkLoop_workLoop();
}

struct State {
    CustomMetaClass meta;
    IOLock *lock; /* serialises the one-wire frames and guards `level` */
    IOWorkLoop *work_loop;
    Level level;
    bool started;
    bool read_logged;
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

OSObject *no_factory(const OSMetaClass *) noexcept { return nullptr; }
void dtor_noop(void *) noexcept {}
const OSMetaClass *get_meta_class(const void *) noexcept { return g.meta.as_meta(); }
IOWorkLoop *get_work_loop(const void *) noexcept { return g.work_loop; }

IOReturn new_report_descriptor(const void *, IOMemoryDescriptor **out) noexcept {
    if (!out) return kIOReturnBadArgument;
    auto *buffer = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionOut, sizeof kReportDescriptor, 1u);
    if (!buffer) return kIOReturnNoMemory;
    mem_copy(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buffer), kReportDescriptor, sizeof kReportDescriptor);
    *out = reinterpret_cast<IOMemoryDescriptor *>(buffer);
    return kIOReturnSuccess;
}

/* The low byte of `options` is the report ID; this device has none. */
IOReturn get_report(void *, IOMemoryDescriptor *report, uint32_t type, uint32_t options) noexcept {
    if (type != kFeatureReport || (options & 0xffu) != 0u) return kIOReturnUnsupported;
    if (!report) return kIOReturnBadArgument;
    uint32_t units = 0u;
    bool first = false;
    {
        platform::ScopedIoLock held(g.lock);
        adopt_level();
        units = units_for_level(g.level.user);
        first = !g.read_logged;
        g.read_logged = true;
    }
    if (first) uconsole::debug_event("bright get", units, 0u);
    uint8_t bytes[kReportBytes];
    encode_report(units, bytes);
    return kpi_IOMemoryDescriptor_writeBytes(report, 0u, bytes, sizeof bytes) == sizeof bytes
               ? kIOReturnSuccess : kIOReturnBadArgument;
}

IOReturn set_report(void *, IOMemoryDescriptor *report, uint32_t type, uint32_t options) noexcept {
    if (type != kFeatureReport || (options & 0xffu) != 0u) return kIOReturnUnsupported;
    uint8_t bytes[kReportBytes] = {};
    if (!report || kpi_IOMemoryDescriptor_readBytes(report, 0u, bytes, sizeof bytes) != sizeof bytes) {
        return kIOReturnBadArgument;
    }
    const uint32_t units = decode_report(bytes);
    const uint32_t level = level_for_units(units);
    bool first = false;
    {
        platform::ScopedIoLock held(g.lock);
        g.level.user = static_cast<uint8_t>(level);
        apply();
        first = !g.write_logged;
        g.write_logged = true;
    }
    if (first) uconsole::debug_event("bright set", units, level);
    return kIOReturnSuccess;
}

bool publish() noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier(kFamily);
    const uint32_t size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOHIDDevice);
    IOService *resources = kpi_IOService_getResourceService();
    if (rc != 0 || size == 0u || size > kMaxBaseClassSize || !resources) return false;
    void *mod = kpi_OSMetaClass_preModLoad(kFamily);
    if (!mod) return false;
    const bool meta_ok = g.meta.init(kClassName, &kpi_gMetaClass_IOHIDDevice, size, no_factory);
    if (kpi_OSMetaClass_postModLoad(mod) != 0 || !meta_ok) return false;

    uint64_t *methods = clone_vtable(kpi_vtable_IOHIDDevice, kpi::kVtableSlotsIOHIDDevice);
    void *object = kpi_IOMallocData(size);
    g.work_loop = kpi_pwrbtn_IOWorkLoop_workLoop();
    if (!methods || !object || !g.work_loop) return false;
    set_vslot(methods, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(methods, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(methods, kpi::kSlotGetMetaClass, get_meta_class);
    set_vslot(methods, kpi::kSlotHidDeviceGetWorkLoop, get_work_loop);
    set_vslot(methods, kpi::kSlotHidDeviceNewReportDescriptor, new_report_descriptor);
    set_vslot(methods, kpi::kSlotHidDeviceGetReport, get_report);
    set_vslot(methods, kpi::kSlotHidDeviceSetReport, set_report);

    mem_zero(object, size);
    kpi_IOHIDDevice_ctor(object, g.meta.as_meta());
    install_vptr(object, methods);
    kpi_OSMetaClass_instanceConstructed(g.meta.as_meta());
    auto *service = static_cast<IOService *>(object);
    if (!kpi_IOHIDDevice_init(service, nullptr)) return false;
    kpi_IORegistryEntry_setName(service, kClassName, nullptr);
    kpi_IORegistryEntry_setPropStr(service, "IOClass", kClassName);
    /* This is how BrightnessControl pairs a control with a display. */
    kpi_IORegistryEntry_setPropStr(service, "kUSBContainerID", kPanelContainerId);
    /* IOHIDDevice::start() parses the descriptor and registers the service. */
    return kpi_IOService_attach(service, resources) && kpi_IOHIDDevice_start(service, resources);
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
