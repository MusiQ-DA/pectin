#pragma once
// What the module's replies mean, and what the app is told. No hardware here, so tests/test_cellular.py can check it.
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { Disabled, Booting, NoSim, Searching, RoamingBlocked, Connecting, Connected, Error } State;
static const char *const state_names[] = {
    "disabled", "booting", "no_sim", "searching", "roaming_blocked", "connecting", "connected", "error"};

typedef struct {
    bool enabled, allow_roaming;
    unsigned ip_family; // 1 IPv4, 2 IPv6, 3 both
    unsigned auth_type; // 0 none, 1 PAP, 2 CHAP
    char apn[100], username[64], password[64]; // An empty APN leaves the choice to the network.
} Config;

typedef struct {
    State state;
    bool service_active, sim_ready, registered, roaming, session;
    char carrier[64], network[64], rat[8], interface[16];
    unsigned mcc, mnc, mtu;
    int dbm, bars; // dbm is 0 when it is unknown.
    char ip4[46], ip6[46], dns1[46], dns2[46], error[96];
    uint64_t rx_bytes, tx_bytes, rx_packets, tx_packets;
} Status;

static inline const char *after(const char *reply, const char *prefix) {
    const char *p = strstr(reply, prefix);
    return p ? p + strlen(prefix) : NULL;
}

// Copies the text between the next two quotes on this line. False without both of them.
static inline bool quoted(const char *p, char *out, size_t size) {
    const char *a = p ? strchr(p, '"') : NULL, *b = a ? strchr(a + 1, '"') : NULL;
    if (!b || memchr(p, '\n', (size_t)(b - p))) return false;
    snprintf(out, size, "%.*s", (int)(b - a - 1), a + 1);
    return true;
}

static inline int bars(int dbm, bool lte) {
    static const int steps[2][4] = {{-109, -101, -93, -85}, {-120, -112, -104, -96}};
    int n = 0;
    while (dbm && n < 4 && dbm >= steps[lte][n]) ++n;
    return n;
}

// +CEREG: 0,5   +CGREG: 0,1   5 is registered while roaming.
static inline void read_registration(const char *reply, Status *s) {
    const char *const kinds[] = {"+CEREG: ", "+CGREG: "};
    s->registered = s->roaming = false;
    for (int i = 0; i < 2; ++i) {
        const char *p = after(reply, kinds[i]), *comma = p ? strchr(p, ',') : NULL;
        const int value = comma ? atoi(comma + 1) : 0;
        if (value == 1 || value == 5) s->registered = true;
        if (value == 5) s->roaming = true;
    }
}

// +CPSI: LTE,Online,001-01,<area>,<cell>,<cell>,<band>,<channel>,<width>,<width>,<RSRQ>,<RSRP>,<RSSI>,<SNR>
// The last four are in tenths. The other systems have their own fields, so those use +CSQ.
static inline void read_signal(const char *reply, Status *s) {
    s->mcc = s->mnc = 0; s->dbm = s->bars = 0; s->rat[0] = 0;
    const char *p = after(reply, "+CPSI: ");
    if (!p || !strncmp(p, "NO SERVICE", 10)) return;
    const bool lte = !strncmp(p, "LTE", 3);
    snprintf(s->rat, sizeof s->rat, "%s", lte ? "LTE" : !strncmp(p, "GSM", 3) ? "2G" : "3G");
    const char *field = p;
    for (int i = 1; i < 12 && field; ++i) {
        field = strpbrk(field, ",\r\n");
        if (!field || *field != ',') { field = NULL; break; }
        ++field;
        if (i == 2) sscanf(field, "%u-%u", &s->mcc, &s->mnc);
    }
    if (lte && field) s->dbm = atoi(field) / 10;
    int level = 99;
    if (!lte && (p = after(reply, "+CSQ: "))) level = atoi(p);
    if (level < 32) s->dbm = 2 * level - 113;
    s->bars = bars(s->dbm, lte);
}

// +CSPN: "Net",1 is the name on the SIM. +COPS: 0,0,"Net Net",7 is the network in use, on some SIMs written twice.
static inline void read_names(const char *reply, Status *s) {
    s->carrier[0] = s->network[0] = 0;
    quoted(after(reply, "+CSPN: "), s->carrier, sizeof s->carrier);
    if (!quoted(after(reply, "+COPS: "), s->network, sizeof s->network)) return;
    const size_t n = strlen(s->network), half = n / 2;
    if (n % 2 && s->network[half] == ' ' && !memcmp(s->network, s->network + half + 1, half)) s->network[half] = 0;
}

// The port takes one command per line and quotes the values, so these characters could end a value early.
static inline bool plain(const char *p) {
    for (; *p; ++p) if (*p <= ' ' || *p > '~' || *p == '"' || *p == '\\' || *p == ';') return false;
    return true;
}

// set-apn APN|- FAMILY USER|- PASSWORD|- AUTH
// The app can't show the saved password and sends none when it was not typed again. For the same user the old one stays.
static inline bool read_apn(const char *text, Config *c) {
    char apn[100], user[64], password[64], rest;
    unsigned family, auth;
    if (sscanf(text, "%99s %u %63s %63s %u %c", apn, &family, user, password, &auth, &rest) != 5) return false;
    if (family < 1 || family > 3 || auth > 2 || !plain(apn) || !plain(user) || !plain(password)) return false;
    const bool keep = auth && !strcmp(password, "-") && !strcmp(user, c->username);
    c->ip_family = family; c->auth_type = auth;
    snprintf(c->apn, sizeof c->apn, "%s", strcmp(apn, "-") ? apn : "");
    snprintf(c->username, sizeof c->username, "%s", strcmp(user, "-") ? user : "");
    if (!keep) snprintf(c->password, sizeof c->password, "%s", strcmp(password, "-") ? password : "");
    return true;
}

// The two settings as +CGDCONT? and +CGAUTH? show them, which is also how the commands take the first one.
static inline void context_line(const Config *c, char *out, size_t size) {
    static const char *const types[] = {"", "IP", "IPV6", "IPV4V6"};
    snprintf(out, size, "1,\"%s\",\"%s\"", types[c->ip_family], c->apn);
}
static inline void auth_line(const Config *c, bool command, char *out, size_t size) {
    if (!c->auth_type) snprintf(out, size, "1,0");
    else snprintf(out, size, "1,%u,\"%s\",\"%s\"", c->auth_type, command ? c->password : c->username, command ? c->username : c->password);
}

static inline uint64_t state_bits(const Config *c, const Status *s) {
    uint64_t bits = 1 << 1; // valid
    if (c->enabled && s->service_active) bits |= 1 << 0;
    if (s->state == Connected) bits |= 1 << 2;
    if (s->state == Connecting || s->state == Searching) bits |= 1 << 3;
    if (s->state == NoSim) bits |= 1 << 4;
    if (s->state == RoamingBlocked) bits |= 1 << 5;
    return bits;
}

static inline const char *escape(const char *in, char *out, size_t size) {
    size_t n = 0;
    for (; *in && n + 2 < size; ++in) {
        if (*in < ' ' || *in > '~') continue;
        if (*in == '"' || *in == '\\') out[n++] = '\\';
        out[n++] = *in;
    }
    out[n] = 0;
    return out;
}

// The password is never part of it. brief leaves out what changes all the time.
static inline void format_status(const Config *c, const Status *s, bool brief, char *out, size_t size) {
    char carrier[128], apn[200], user[128], error[192];
    const bool live = !brief;
    snprintf(out, size,
        "{\"state\":\"%s\",\"enabled\":%s,\"service_active\":%s,\"sim_ready\":%s,\"registered\":%s,\"roaming\":%s,"
        "\"allow_roaming\":%s,\"carrier\":\"%s\",\"mcc\":%u,\"mnc\":%u,\"rat\":\"%s\",\"signal_bars\":%d,\"signal_dbm\":%d,"
        "\"apn\":\"%s\",\"configured_apn\":\"%s\",\"username\":\"%s\",\"auth_type\":%u,\"ip_family\":%u,"
        "\"interface\":\"%s\",\"cid\":%d,\"ip4\":\"%s\",\"ip6\":\"%s\",\"dns1\":\"%s\",\"dns2\":\"%s\",\"mtu\":%u,"
        "\"rx_bytes\":%llu,\"tx_bytes\":%llu,\"rx_pkts\":%llu,\"tx_pkts\":%llu,\"last_error\":\"%s\"}\n",
        state_names[s->state], c->enabled ? "true" : "false", s->service_active ? "true" : "false",
        s->sim_ready ? "true" : "false", s->registered ? "true" : "false", s->roaming ? "true" : "false",
        c->allow_roaming ? "true" : "false",
        escape(s->carrier[0] && !s->roaming ? s->carrier : s->network, carrier, sizeof carrier), s->mcc, s->mnc, s->rat,
        s->bars, live ? s->dbm : 0, escape(c->apn, apn, sizeof apn), apn, escape(c->username, user, sizeof user),
        c->auth_type, c->ip_family, s->interface, s->session ? 1 : -1, s->ip4, s->ip6, s->dns1, s->dns2, s->mtu,
        live ? s->rx_bytes : 0ull, live ? s->tx_bytes : 0ull, live ? s->rx_packets : 0ull, live ? s->tx_packets : 0ull,
        escape(s->error, error, sizeof error));
}
