/* macOS runs USB keyboards in AppleUserHIDDrivers, a process. It ends when the last HID device goes, and
 * starting it again from a microSD card was measured at more than 20 seconds. The uConsole's keyboard
 * restarts when a device is plugged into the USB-A port, which left the board without input for as long.
 *
 * The same drivers also exist in the kernel. Apple's entries for them wait for the process with
 * IOMatchDefer and score lower than it. This adds entries for just this keyboard that do neither, as
 * Apple itself has for some devices (IOUSBHostHIDDeviceSafeBoot, IOHIDEventDriverSafeBoot). If a kernel
 * driver does not start, IOKit goes on to the process. */

#include "keyboard_uconsole.hpp"

#include "uart_log.hpp"
#include "vma2_kpi.hpp"

namespace pectin::uconsole {

struct IOCatalogue;
struct OSOrderedSet;

extern "C" {
extern IOCatalogue *kpi_gIOCatalogue;
OSOrderedSet *kpi_IOCatalogue_findDrivers(IOCatalogue *, OSDictionary *matching, int *generation);
bool kpi_IOCatalogue_addDrivers(IOCatalogue *, OSArray *, bool match_now);
OSObject *kpi_OSOrderedSet_getObject(const OSOrderedSet *, uint32_t);
OSDictionary *kpi_OSDictionary_withDictionary(const OSDictionary *, uint32_t capacity);
void kpi_OSDictionary_removeObject(OSDictionary *, const char *);
}

namespace {

/* The default IDs of the QMK firmware, which the uConsole's keyboard keeps. */
constexpr uint32_t kVendor = 0xfeedu, kProduct = 0u;
constexpr uint32_t kInterfaces = 3u;

void drop(const void *object) noexcept {
    if (object) kpi_OSObject_release(static_cast<const OSObject *>(object));
}
void put(OSDictionary *d, const char *key, const char *value) noexcept {
    OSObject *string = kpi_OSString_withCString(value);
    if (string) (void)kpi_OSDictionary_setObject(d, key, string);
    drop(string);
}
void put(OSDictionary *d, const char *key, uint32_t value) noexcept {
    OSObject *number = kpi_OSNumber_withNumber(value, 32u);
    if (number) (void)kpi_OSDictionary_setObject(d, key, number);
    drop(number);
}
bool append(OSArray *list, OSDictionary *entry) noexcept {
    const bool added = entry && kpi_OSArray_setObject(list, reinterpret_cast<const OSObject *>(entry));
    drop(entry);
    return added;
}

/* These four numbers together are the most specific match for a USB interface. */
bool add_device(OSArray *list, uint32_t interface) noexcept {
    OSDictionary *d = kpi_OSDictionary_withCapacity(8u);
    if (!d) return false;
    put(d, "CFBundleIdentifier", "com.apple.driver.usb.IOUSBHostHIDDevice");
    put(d, "IOClass", "IOUSBHostHIDDevice");
    put(d, "IOProviderClass", "IOUSBHostInterface");
    put(d, "HIDDefaultBehavior", "");
    put(d, "idVendor", kVendor);
    put(d, "idProduct", kProduct);
    put(d, "bConfigurationValue", 1u);
    put(d, "bInterfaceNumber", interface);
    return append(list, d);
}

/* Copies of Apple's entries for keyboards and for pointing devices, which hold the pointer's
 * acceleration curves. Those of sensors and game controllers have none. */
uint32_t add_events(OSArray *list) noexcept {
    OSDictionary *wanted = kpi_OSDictionary_withCapacity(3u);
    if (!wanted) return 0u;
    put(wanted, "IOClass", "IOHIDEventDriver");
    put(wanted, "IOProviderClass", "IOHIDInterface");
    (void)kpi_OSDictionary_setObject(wanted, "IOMatchDefer", kpi_OSBoolean_withBoolean(true));
    int generation = 0;
    OSOrderedSet *found = kpi_IOCatalogue_findDrivers(kpi_gIOCatalogue, wanted, &generation);
    drop(wanted);
    if (!found) return 0u;
    uint32_t added = 0u;
    for (uint32_t i = 0u; OSObject *object = kpi_OSOrderedSet_getObject(found, i); ++i) {
        const auto *entry = reinterpret_cast<const OSDictionary *>(object);
        if (!kpi_OSDictionary_getObject(entry, "HIDAccelCurves")) continue;
        OSDictionary *copy = kpi_OSDictionary_withDictionary(entry, 0u);
        if (!copy) continue;
        kpi_OSDictionary_removeObject(copy, "IOMatchDefer");
        put(copy, "VendorID", kVendor);
        put(copy, "ProductID", kProduct);
        added += append(list, copy);
    }
    drop(found);
    return added;
}

}  // namespace

void use_kernel_input() noexcept {
    OSArray *list = kpi_OSArray_withCapacity(kInterfaces + 2u);
    if (!list || !kpi_gIOCatalogue) return drop(list);
    uint32_t devices = 0u;
    for (uint32_t i = 0u; i < kInterfaces; ++i) devices += add_device(list, i);
    const uint32_t events = add_events(list);
    /* Nothing to match yet: the keyboard appears later. */
    const bool added = kpi_IOCatalogue_addDrivers(kpi_gIOCatalogue, list, false);
    drop(list);
    klog("[pectin:usb] kernel input drivers: %u interfaces, %u event drivers%s\n", devices, events,
         added ? "" : ", refused");
}

}  // namespace pectin::uconsole
