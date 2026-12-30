// Mobile data on the uConsole's SIM7600 module. Runs as root from launchd.
//
// macOS has the Ethernet driver for the module, but nothing that turns the module on, sets the APN or shows the signal.
// This service does that, and answers the menu bar app in third_party/macosonipad, whose interface it follows.
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOKit/usb/IOUSBLib.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <arpa/inet.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <grp.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <notify.h>
#include <os/lock.h>
#include <os/log.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "../../../drivers/gpio/RP1IO.h"
#include "status.h"

#define SETTINGS "/Library/Preferences/org.pectin.uconsole.cellular.plist"
#define SOCKET "/var/run/j418_basebandd.sock"
#define STATUS "/var/run/j418_cellular_state.json"
#define NOTIFY "com.macosonipad.cellular."
#define SERVICE_NAME "Cellular"
#define LOG(...) os_log(OS_LOG_DEFAULT, __VA_ARGS__)

enum { Vendor = 0x1e0e, ProductPorts = 0x9001, ProductEthernet = 0x9018, CommandPort = 2 };
enum { PinReset = 15, PinPower = 24 };
enum { StartLimit = 60, RoamingLook = 900, FastSteps = 1, SlowSteps = 10 }; // seconds

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT; // guards config and shown
static Config config = {.ip_family = 3};
static Status shown;

// Only the worker queue touches these.
static dispatch_queue_t worker;
static dispatch_source_t timer;
static Status now;
static bool asleep, prepared, reattach, blocked;
static time_t started, retry_at, look_again;
static unsigned failures;
static io_connect_t pins;
static IOUSBInterfaceInterface500 **port;
static UInt8 pipe_in, pipe_out;
static int state_token;

static time_t seconds(void) { return (time_t)(clock_gettime_nsec_np(CLOCK_MONOTONIC) / NSEC_PER_SEC); }

static Config settings(void) {
    os_unfair_lock_lock(&lock);
    Config c = config;
    os_unfair_lock_unlock(&lock);
    return c;
}

// --- Settings file. It holds the APN's password, so only root can read it.

static void load_settings(void) {
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, CFSTR(SETTINGS), kCFURLPOSIXPathStyle, false);
    CFReadStreamRef in = CFReadStreamCreateWithFile(NULL, url);
    CFDictionaryRef d = in && CFReadStreamOpen(in) ? CFPropertyListCreateWithStream(NULL, in, 0, 0, NULL, NULL) : NULL;
    if (d && CFGetTypeID(d) == CFDictionaryGetTypeID()) {
        CFStringRef text = CFDictionaryGetValue(d, CFSTR("APN"));
        char line[300];
        Config c = {.ip_family = 3};
        if (text && CFGetTypeID(text) == CFStringGetTypeID() && CFStringGetCString(text, line, sizeof line, kCFStringEncodingASCII)
            && read_apn(line, &c)) config = c;
        config.enabled = CFDictionaryGetValue(d, CFSTR("Enabled")) == kCFBooleanTrue;
        config.allow_roaming = CFDictionaryGetValue(d, CFSTR("AllowRoaming")) == kCFBooleanTrue;
    }
    if (d) CFRelease(d);
    if (in) CFRelease(in);
    CFRelease(url);
}

static void save_settings(const Config *c) {
    char line[300];
    snprintf(line, sizeof line, "%s %u %s %s %u", c->apn[0] ? c->apn : "-", c->ip_family, c->username[0] ? c->username : "-",
             c->password[0] ? c->password : "-", c->auth_type);
    CFStringRef text = CFStringCreateWithCString(NULL, line, kCFStringEncodingASCII);
    const void *keys[] = {CFSTR("APN"), CFSTR("Enabled"), CFSTR("AllowRoaming")};
    const void *values[] = {text, c->enabled ? kCFBooleanTrue : kCFBooleanFalse, c->allow_roaming ? kCFBooleanTrue : kCFBooleanFalse};
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDataRef data = CFPropertyListCreateData(NULL, d, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    unlink(SETTINGS ".new");
    const int f = open(SETTINGS ".new", O_WRONLY | O_CREAT | O_EXCL, 0600);
    const bool good = f >= 0 && write(f, CFDataGetBytePtr(data), (size_t)CFDataGetLength(data)) == CFDataGetLength(data);
    if (f >= 0) close(f);
    if (!good || rename(SETTINGS ".new", SETTINGS)) LOG("the settings were not saved: %{errno}d", errno);
    CFRelease(data); CFRelease(d); CFRelease(text);
}

// --- What the app sees

static void publish(void) {
    static char last[2048];
    static uint64_t last_bits;
    os_unfair_lock_lock(&lock);
    shown = now;
    const Config c = config;
    os_unfair_lock_unlock(&lock);
    char brief[2048], full[2048];
    format_status(&c, &now, true, brief, sizeof brief);
    const uint64_t bits = state_bits(&c, &now);
    if (!strcmp(brief, last) && bits == last_bits) return;
    strlcpy(last, brief, sizeof last);
    last_bits = bits;
    LOG("%{public}s, %d of 4 bars %{public}s", state_names[now.state], now.bars, now.error);
    format_status(&c, &now, false, full, sizeof full);
    unlink(STATUS ".new");
    const int f = open(STATUS ".new", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (f >= 0) {
        const bool good = write(f, full, strlen(full)) == (ssize_t)strlen(full);
        close(f);
        if (good) rename(STATUS ".new", STATUS);
    }
    notify_set_state(state_token, bits);
    notify_post(NOTIFY "state");
    notify_post(NOTIFY "changed");
}

// --- Power. The pins and times are those of ClockworkPi's uconsole-4g-cm5. macOS gives the pins back when the
// connection closes, so it stays open while the module is on.

static bool pin(uint32_t operation, uint32_t number, uint32_t level) {
    RP1Request q = {.version = RP1Version, .target = number, .direction = operation == RP1Claim ? RP1Output : 0, .level = level};
    RP1Reply r;
    size_t size = sizeof r;
    const kern_return_t k = IOConnectCallStructMethod(pins, operation, &q, sizeof q, &r, &size);
    if (k) LOG("GPIO %u: 0x%x", number, k);
    return !k;
}

static bool power_on(void) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(RP1_GPIO_SERVICE));
    const kern_return_t k = s ? IOServiceOpen(s, mach_task_self(), 0, &pins) : kIOReturnNoDevice;
    if (s) IOObjectRelease(s);
    if (k) { pins = 0; return false; }
    if (pin(RP1Claim, PinPower, 1) && pin(RP1Claim, PinReset, 1)) {
        sleep(5);
        if (pin(RP1Write, PinReset, 0)) return true;
    }
    IOServiceClose(pins);
    pins = 0;
    return false;
}

static void close_port(void) {
    if (!port) return;
    (*port)->USBInterfaceClose(port);
    (*port)->Release(port);
    port = NULL;
}

// The module needs up to 20 s more to shut down. Nothing waits for that here: power_on starts it anew from any state.
static void power_off(void) {
    close_port();
    prepared = blocked = false;
    if (!pins) return;
    pin(RP1Write, PinPower, 0); sleep(1);
    pin(RP1Write, PinPower, 1); sleep(5);
    pin(RP1Write, PinPower, 0);
    IOServiceClose(pins);
    pins = 0;
}

// --- The module on USB

static int number(io_registry_entry_t e, CFStringRef key) {
    CFTypeRef v = IORegistryEntryCreateCFProperty(e, key, NULL, 0);
    int n = -1;
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) CFNumberGetValue(v, kCFNumberIntType, &n);
    if (v) CFRelease(v);
    return n;
}

static io_service_t usb(const char *class, int interface) {
    io_iterator_t all;
    io_service_t s = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching(class), &all)) return 0;
    while ((s = IOIteratorNext(all))) {
        if (number(s, CFSTR("idVendor")) == Vendor && (interface < 0 || number(s, CFSTR("bInterfaceNumber")) == interface)) break;
        IOObjectRelease(s);
    }
    IOObjectRelease(all);
    return s;
}

static bool open_port(void) {
    if (port) return true;
    io_service_t s = usb("IOUSBHostInterface", CommandPort);
    if (!s) return false;
    IOCFPlugInInterface **plugin = NULL;
    SInt32 score;
    IOCreatePlugInInterfaceForService(s, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &plugin, &score);
    IOObjectRelease(s);
    if (!plugin) return false;
    (*plugin)->QueryInterface(plugin, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID500), (LPVOID *)&port);
    (*plugin)->Release(plugin);
    if (!port) return false;
    if ((*port)->USBInterfaceOpen(port)) { (*port)->Release(port); port = NULL; return false; }
    UInt8 count = 0;
    (*port)->GetNumEndpoints(port, &count);
    pipe_in = pipe_out = 0;
    for (UInt8 i = 1; i <= count; ++i) {
        UInt8 direction, endpoint, type, interval;
        UInt16 size;
        if ((*port)->GetPipeProperties(port, i, &direction, &endpoint, &type, &size, &interval) || type != kUSBBulk) continue;
        if (direction == kUSBIn) pipe_in = i; else pipe_out = i;
    }
    IOUSBDevRequest ready = {.bmRequestType = 0x21, .bRequest = 0x22, .wValue = 3, .wIndex = CommandPort}; // DTR and RTS
    (*port)->ControlRequest(port, 0, &ready);
    if (pipe_in && pipe_out) return true;
    close_port();
    return false;
}

// Adds the reply to replies. False when the module answers with an error or not at all.
static bool command(const char *text, char *replies, size_t size) {
    if (!open_port()) return false;
    char line[400];
    snprintf(line, sizeof line, "%s\r", text);
    if ((*port)->WritePipeTO(port, pipe_out, line, (UInt32)strlen(line), 2000, 4000)) { close_port(); return false; }
    char reply[2048] = "";
    size_t have = 0;
    const time_t limit = seconds() + 10;
    while (have < sizeof reply - 1 && seconds() < limit) {
        UInt32 n = (UInt32)(sizeof reply - 1 - have) & ~511u;
        if (!n) break;
        const IOReturn k = (*port)->ReadPipeTO(port, pipe_in, reply + have, &n, 1000, 2000);
        if (k == kIOUSBTransactionTimeout) { (*port)->ClearPipeStallBothEnds(port, pipe_in); continue; }
        if (k) { close_port(); return false; }
        have += n;
        reply[have] = 0;
        const bool good = strstr(reply, "\r\nOK\r\n");
        if (!good && !strstr(reply, "ERROR")) continue;
        if (replies) strlcat(replies, reply, size);
        return good;
    }
    close_port(); // A late answer must not be taken for the next one.
    return false;
}

// --- The network interface

static void find_interface(io_service_t device) {
    CFTypeRef name = IORegistryEntrySearchCFProperty(device, kIOServicePlane, CFSTR("BSD Name"), NULL, kIORegistryIterateRecursively);
    now.interface[0] = 0;
    if (name && CFGetTypeID(name) == CFStringGetTypeID())
        CFStringGetCString(name, now.interface, sizeof now.interface, kCFStringEncodingASCII);
    if (name) CFRelease(name);
}

static void read_addresses(void) {
    now.ip4[0] = now.ip6[0] = 0;
    now.mtu = 0;
    now.rx_bytes = now.tx_bytes = now.rx_packets = now.tx_packets = 0;
    const unsigned index = now.interface[0] ? if_nametoindex(now.interface) : 0;
    if (!index) return;
    struct ifaddrs *all = NULL;
    getifaddrs(&all);
    for (struct ifaddrs *a = all; a; a = a->ifa_next) {
        if (strcmp(a->ifa_name, now.interface) || !a->ifa_addr) continue;
        if (a->ifa_addr->sa_family == AF_INET) {
            const struct in_addr *v = &((struct sockaddr_in *)a->ifa_addr)->sin_addr;
            if ((ntohl(v->s_addr) >> 16) != 0xa9fe) inet_ntop(AF_INET, v, now.ip4, sizeof now.ip4); // not 169.254
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            const struct in6_addr *v = &((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr;
            if (!IN6_IS_ADDR_LINKLOCAL(v)) inet_ntop(AF_INET6, v, now.ip6, sizeof now.ip6);
        }
    }
    freeifaddrs(all);
    int name[] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, (int)index};
    _Alignas(8) char data[8192];
    size_t size = sizeof data;
    if (!sysctl(name, 6, data, &size, NULL, 0) && size >= sizeof(struct if_msghdr2)) {
        const struct if_msghdr2 *m = (const void *)data;
        if (m->ifm_type == RTM_IFINFO2) {
            now.mtu = m->ifm_data.ifi_mtu;
            now.rx_bytes = m->ifm_data.ifi_ibytes; now.tx_bytes = m->ifm_data.ifi_obytes;
            now.rx_packets = m->ifm_data.ifi_ipackets; now.tx_packets = m->ifm_data.ifi_opackets;
        }
    }
}

static void read_dns(CFStringRef service) {
    now.dns1[0] = now.dns2[0] = 0;
    CFStringRef key = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState, service, kSCEntNetDNS);
    CFDictionaryRef d = SCDynamicStoreCopyValue(NULL, key);
    CFArrayRef list = d ? CFDictionaryGetValue(d, kSCPropNetDNSServerAddresses) : NULL;
    if (list && CFArrayGetCount(list) > 0) CFStringGetCString(CFArrayGetValueAtIndex(list, 0), now.dns1, sizeof now.dns1, kCFStringEncodingASCII);
    if (list && CFArrayGetCount(list) > 1) CFStringGetCString(CFArrayGetValueAtIndex(list, 1), now.dns2, sizeof now.dns2, kCFStringEncodingASCII);
    if (d) CFRelease(d);
    CFRelease(key);
}

// Finds the interface's entry in System Settings > Network. Adds it below the others, so Wi-Fi stays the first choice.
static void check_service(bool turn_on) {
    now.service_active = true;
    if (!now.interface[0]) return;
    SCPreferencesRef p = SCPreferencesCreate(NULL, CFSTR("org.pectin.uconsole.cellular"), NULL);
    SCNetworkSetRef set = p ? SCNetworkSetCopyCurrent(p) : NULL;
    CFArrayRef services = set ? SCNetworkSetCopyServices(set) : NULL;
    CFStringRef wanted = CFStringCreateWithCString(NULL, now.interface, kCFStringEncodingASCII);
    SCNetworkServiceRef found = NULL;
    bool changed = false;
    for (CFIndex i = 0; services && !found && i < CFArrayGetCount(services); ++i) {
        SCNetworkServiceRef s = CFArrayGetValueAtIndex(services, i);
        SCNetworkInterfaceRef n = SCNetworkServiceGetInterface(s);
        CFStringRef bsd = n ? SCNetworkInterfaceGetBSDName(n) : NULL;
        if (bsd && CFEqual(bsd, wanted)) found = (SCNetworkServiceRef)CFRetain(s);
    }
    if (!found && services && SCPreferencesLock(p, true)) {
        CFArrayRef all = SCNetworkInterfaceCopyAll();
        for (CFIndex i = 0; all && !found && i < CFArrayGetCount(all); ++i) {
            SCNetworkInterfaceRef n = CFArrayGetValueAtIndex(all, i);
            CFStringRef bsd = SCNetworkInterfaceGetBSDName(n);
            if (!bsd || !CFEqual(bsd, wanted)) continue;
            CFArrayRef order = SCNetworkSetGetServiceOrder(set);
            CFMutableArrayRef next = order ? CFArrayCreateMutableCopy(NULL, 0, order) : CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
            found = SCNetworkServiceCreate(p, n);
            if (found && SCNetworkServiceEstablishDefaultConfiguration(found)) {
                SCNetworkServiceSetName(found, CFSTR(SERVICE_NAME));
                CFArrayAppendValue(next, SCNetworkServiceGetServiceID(found));
                changed = SCNetworkSetAddService(set, found) && SCNetworkSetSetServiceOrder(set, next);
            }
            CFRelease(next);
        }
        if (all) CFRelease(all);
        if (changed) changed = SCPreferencesCommitChanges(p) && SCPreferencesApplyChanges(p);
        LOG("network service %{public}s: %{public}s", now.interface, changed ? "added" : SCErrorString(SCError()));
        SCPreferencesUnlock(p);
    } else if (found && turn_on && !SCNetworkServiceGetEnabled(found) && SCPreferencesLock(p, true)) {
        if (SCNetworkServiceSetEnabled(found, true) && SCPreferencesCommitChanges(p)) SCPreferencesApplyChanges(p);
        SCPreferencesUnlock(p);
    }
    if (found) {
        now.service_active = SCNetworkServiceGetEnabled(found);
        read_dns(SCNetworkServiceGetServiceID(found));
        CFRelease(found);
    }
    CFRelease(wanted);
    if (services) CFRelease(services);
    if (set) CFRelease(set);
    if (p) CFRelease(p);
}

// --- One look at everything, and the next action

static void fail(const char *why) {
    Status next = {.state = Error, .service_active = now.service_active};
    strlcpy(next.error, why, sizeof next.error);
    now = next;
    power_off();
    retry_at = seconds() + (60 << (failures < 4 ? failures : 4));
    ++failures;
}

// Settings live in the module and survive its restart, so they are written only when they differ.
static bool prepare(const Config *c) {
    char replies[4096] = "", want[300], line[340];
    if (!command("ATE0", NULL, 0) || !command("AT+CMEE=2", NULL, 0)) return false;
    if (!command("AT+CGDCONT?", replies, sizeof replies) || !command("AT+CGAUTH?", replies, sizeof replies)) return false;
    context_line(c, want, sizeof want);
    snprintf(line, sizeof line, "+CGDCONT: %s,", want);
    if (!strstr(replies, line)) {
        snprintf(line, sizeof line, "AT+CGDCONT=%s", want);
        if (!command(line, NULL, 0)) { strlcpy(now.error, "The module did not accept the APN", sizeof now.error); return false; }
        reattach = true;
    }
    auth_line(c, false, want, sizeof want);
    snprintf(line, sizeof line, "+CGAUTH: %s\r\n", want);
    if (!strstr(replies, line)) {
        auth_line(c, true, want, sizeof want);
        snprintf(line, sizeof line, "AT+CGAUTH=%s", want);
        if (!command(line, NULL, 0)) { strlcpy(now.error, "The module did not accept the user name or password", sizeof now.error); return false; }
        reattach = true;
    }
    // Leaves and joins the network, which also turns the radio back on after a roaming block.
    if ((reattach || blocked) && !(command("AT+CFUN=4", NULL, 0) && command("AT+CFUN=1", NULL, 0))) return false;
    reattach = blocked = false;
    now.error[0] = 0;
    return true;
}

static int look(void) {
    const Config c = settings();
    if (asleep) return SlowSteps;
    if (!c.enabled) {
        if (pins) { now = (Status){.state = Disabled, .service_active = true}; publish(); power_off(); }
        now = (Status){.state = Disabled, .service_active = true};
        failures = 0; retry_at = 0;
        return SlowSteps * 6;
    }
    if (seconds() < retry_at) return SlowSteps;
    if (!pins) {
        now = (Status){.state = Booting, .service_active = true};
        publish();
        if (!power_on()) { fail("The module's GPIO pins are in use or missing"); return SlowSteps; }
        started = seconds();
        return FastSteps;
    }
    io_service_t device = usb("IOUSBHostDevice", -1);
    if (!device) {
        close_port();
        prepared = blocked = false;
        if (now.state != Booting) { now = (Status){.state = Booting, .service_active = true}; started = seconds(); }
        if (seconds() - started > StartLimit) fail("The module did not start");
        return FastSteps;
    }
    const int product = number(device, CFSTR("idProduct"));
    find_interface(device);
    IOObjectRelease(device);
    if (!prepared) {
        if (seconds() - started > StartLimit) { fail(now.error[0] ? now.error : "The module did not answer"); return SlowSteps; }
        if (product != ProductEthernet) {
            // Its own USB modes have no driver in macOS. In this one it is a standard Ethernet adapter.
            if (command("AT", NULL, 0) && command("AT+CUSBPIDSWITCH=9018,1,1", NULL, 0)) { close_port(); started = seconds(); sleep(5); }
            return FastSteps;
        }
        if (!now.interface[0] || !prepare(&c)) return FastSteps;
        prepared = true;
        check_service(false);
    }
    if (blocked) {
        if (!c.allow_roaming && seconds() < look_again) return SlowSteps;
        if (!command("AT+CFUN=1", NULL, 0)) return FastSteps;
        blocked = false;
    }
    char replies[4096] = "";
    command("AT+CPIN?", replies, sizeof replies);
    now.sim_ready = strstr(replies, "+CPIN: READY");
    if (!now.sim_ready) {
        now.registered = now.roaming = now.session = false;
        now.error[0] = 0;
        if (strstr(replies, "SIM not inserted")) now.state = NoSim;
        else if (strstr(replies, "+CPIN: ")) { now.state = Error; strlcpy(now.error, "The SIM is locked with a PIN", sizeof now.error); }
        else now.state = Searching;
        return port ? SlowSteps / 2 : FastSteps;
    }
    command("AT+CEREG?", replies, sizeof replies);
    command("AT+CGREG?", replies, sizeof replies);
    command("AT+CPSI?", replies, sizeof replies);
    command("AT+CSQ", replies, sizeof replies);
    command("AT+COPS?", replies, sizeof replies);
    command("AT+CSPN?", replies, sizeof replies);
    if (!command("AT+CGACT?", replies, sizeof replies)) return FastSteps; // The port failed. Keep the last state.
    now.error[0] = 0;
    read_registration(replies, &now);
    read_signal(replies, &now);
    read_names(replies, &now);
    now.session = strstr(replies, "+CGACT: 1,1");
    // The module connects by itself, also abroad, and has no setting against it. So the radio goes off, and comes back
    // now and then to see whether the home network is in reach. Taking the interface down instead stops the traffic too,
    // but the module then never reports its link again.
    if (now.registered && now.roaming && !c.allow_roaming) {
        if (!command("AT+CFUN=4", NULL, 0)) return FastSteps;
        blocked = true;
        look_again = seconds() + RoamingLook;
        now.session = false;
    }
    check_service(false);
    read_addresses();
    if (blocked) now.state = RoamingBlocked;
    else if (!now.registered) now.state = Searching;
    else now.state = now.session && (now.ip4[0] || now.ip6[0]) ? Connected : Connecting;
    if (now.state == Connected) failures = 0;
    return now.state == Connected || blocked ? SlowSteps : FastSteps * 2;
}

static void step(void) {
    const int next = look();
    publish();
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, next * (int64_t)NSEC_PER_SEC), DISPATCH_TIME_FOREVER, NSEC_PER_SEC / 4);
}

// --- Requests

// Changes one thing in the settings, and has the worker act on it. Returns whether anything changed.
static bool change(void (^edit)(Config *)) {
    os_unfair_lock_lock(&lock);
    Config next = config;
    edit(&next);
    const bool changed = memcmp(&next, &config, sizeof next);
    config = next;
    os_unfair_lock_unlock(&lock);
    if (changed) save_settings(&next);
    return changed;
}

static void turn(bool on) {
    change(^(Config *c) { c->enabled = on; });
    dispatch_async(worker, ^{
        retry_at = 0;
        if (on && prepared) check_service(true);
        step();
    });
}

static void answer(int client) {
    struct timeval limit = {.tv_sec = 2};
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    char line[512] = "", reply[2048] = "";
    const ssize_t n = read(client, line, sizeof line - 1);
    if (n <= 0) return;
    line[strcspn(line, "\r\n")] = 0;
    if (!strcmp(line, "status")) {
        os_unfair_lock_lock(&lock);
        format_status(&config, &shown, false, reply, sizeof reply);
        os_unfair_lock_unlock(&lock);
    } else if (!strcmp(line, "enable") || !strcmp(line, "disable")) {
        turn(line[0] == 'e');
        snprintf(reply, sizeof reply, "ok %sd\n", line);
    } else if (!strcmp(line, "set-roaming 0") || !strcmp(line, "set-roaming 1")) {
        const bool allow = line[12] == '1';
        change(^(Config *c) { c->allow_roaming = allow; });
        dispatch_async(worker, ^{ step(); });
        snprintf(reply, sizeof reply, "ok allow_roaming=%d\n", allow);
    } else if (!strncmp(line, "set-apn ", 8)) {
        const char *text = line + 8;
        __block bool good = false;
        const bool changed = change(^(Config *c) { good = read_apn(text, c); });
        if (good) {
            if (changed) dispatch_async(worker, ^{ prepared = false; started = seconds(); now.state = Connecting; step(); });
            snprintf(reply, sizeof reply, "ok changed=%d\n", changed);
        } else strlcpy(reply, "error: set-apn APN|- 1|2|3 USER|- PASSWORD|- 0|1|2\n", sizeof reply);
    } else strlcpy(reply, "error: status | enable | disable | set-roaming 0|1 | set-apn\n", sizeof reply);
    write(client, reply, strlen(reply));
}

static bool listen_for_app(dispatch_queue_t queue) {
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = SOCKET};
    const int server = socket(AF_UNIX, SOCK_STREAM, 0);
    unlink(SOCKET);
    // Administrators only: the settings hold a password, and mobile data can cost money.
    const mode_t before = umask(0117);
    const bool bound = server >= 0 && !bind(server, (struct sockaddr *)&address, sizeof address);
    umask(before);
    struct group *admin = getgrnam("admin");
    if (!bound || !admin || chown(SOCKET, 0, admin->gr_gid) || listen(server, 8)) return false;
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)server, 0, queue);
    dispatch_source_set_event_handler(source, ^{
        const int client = accept(server, NULL, NULL);
        if (client < 0) return;
        answer(client);
        close(client);
    });
    dispatch_resume(source);
    return true;
}

// The module has its own supply and would run through sleep, so it is off then. macOS waits up to 30 s for this.
static io_connect_t power_port;
static void power_event(void *context, io_service_t service, natural_t type, void *argument) {
    (void)context; (void)service;
    if (type == kIOMessageCanSystemSleep) IOAllowPowerChange(power_port, (long)argument);
    else if (type == kIOMessageSystemWillSleep) {
        dispatch_async(worker, ^{
            asleep = true;
            power_off();
            IOAllowPowerChange(power_port, (long)argument);
        });
    } else if (type == kIOMessageSystemHasPoweredOn) {
        dispatch_async(worker, ^{
            asleep = false; retry_at = 0; failures = 0;
            step();
        });
    }
}

int main(void) {
    if (geteuid()) return fputs("Run this as root, from launchd.\n", stderr), 1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    load_settings();
    now.service_active = true;
    now.state = config.enabled ? Booting : Disabled;
    worker = dispatch_queue_create("org.pectin.uconsole.cellular", DISPATCH_QUEUE_SERIAL);
    dispatch_queue_t requests = dispatch_queue_create("org.pectin.uconsole.cellular.requests", DISPATCH_QUEUE_SERIAL);
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, worker);
    dispatch_source_set_event_handler(timer, ^{ step(); });
    dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, DISPATCH_TIME_FOREVER, 0);
    dispatch_source_t end = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, worker);
    dispatch_source_set_event_handler(end, ^{ power_off(); unlink(SOCKET); exit(0); });
    dispatch_resume(end);
    notify_register_check(NOTIFY "state", &state_token);
    int on, off;
    notify_register_dispatch(NOTIFY "on", &on, requests, ^(int token) { (void)token; turn(true); });
    notify_register_dispatch(NOTIFY "off", &off, requests, ^(int token) { (void)token; turn(false); });
    IONotificationPortRef events;
    io_object_t notifier;
    power_port = IORegisterForSystemPower(NULL, &events, power_event, &notifier);
    if (power_port) IONotificationPortSetDispatchQueue(events, requests);
    if (!listen_for_app(requests)) { LOG("no socket: %{errno}d", errno); return 1; }
    publish();
    dispatch_resume(timer);
    dispatch_main();
}
