#include <assert.h>
#include "../../tools/uconsole/cellular/status.h"

int main(void) {
    Status s = {.state = Connected, .service_active = true, .session = true, .interface = "en2", .ip4 = "192.0.2.2", .mtu = 1500};
    read_registration("+CEREG: 0,1\r\n\r\nOK\r\n+CGREG: 0,0\r\n", &s);
    assert(s.registered && !s.roaming);
    read_registration("+CEREG: 0,5\r\n+CGREG: 0,1\r\n", &s);
    assert(s.registered && s.roaming);
    read_registration("+CEREG: 0,3\r\n", &s);
    assert(!s.registered && !s.roaming);
    read_registration("+CEREG: 0,1\r\n", &s);

    read_signal("+CPSI: NO SERVICE,Online\r\n+CSQ: 99,99\r\n", &s);
    assert(!s.dbm && !s.bars && !s.mcc && !s.rat[0]);
    read_signal("+CPSI: WCDMA,Online,001-01,0x1,2,x\r\n+CSQ: 20,99\r\n", &s);
    assert(!strcmp(s.rat, "3G") && s.dbm == -73 && s.bars == 4 && s.mnc == 1);
    read_signal("+CPSI: LTE,Online,001-01,0x1,2\r\n+CSQ: 20,99\r\n", &s); // cut short
    assert(!strcmp(s.rat, "LTE") && !s.dbm && !s.bars);
    read_signal("+CPSI: LTE,Online,001-01,0x1,2,3,EUTRAN-BAND1,300,4,4,-120,-1165,-800,6\r\n+CSQ: 16,99\r\n", &s);
    assert(!strcmp(s.rat, "LTE") && s.mcc == 1 && s.mnc == 1 && s.dbm == -116 && s.bars == 1);

    read_names("+COPS: 0,0,\"Net Net\",7\r\n+CSPN: \"Net\",1\r\n", &s);
    assert(!strcmp(s.network, "Net") && !strcmp(s.carrier, "Net"));
    read_names("+COPS: 0\r\n\r\nOK\r\n\"x\"", &s);
    assert(!s.network[0] && !s.carrier[0]);
    read_names("+COPS: 0,0,\"Say \\ \x01no\",7\r\n", &s);

    Config c = {.enabled = true, .ip_family = 3};
    char line[300], json[2048];
    assert(read_apn("example.net 3 user secret 2", &c) && !strcmp(c.password, "secret"));
    context_line(&c, line, sizeof line);
    assert(!strcmp(line, "1,\"IPV4V6\",\"example.net\""));
    auth_line(&c, false, line, sizeof line);
    assert(!strcmp(line, "1,2,\"user\",\"secret\""));
    auth_line(&c, true, line, sizeof line); // The command takes the password first.
    assert(!strcmp(line, "1,2,\"secret\",\"user\""));
    const Config before = c;
    assert(!read_apn("a\";+CPOF 3 - - 0", &c) && !read_apn("a 4 - - 0", &c) && !read_apn("a 3 - - 3", &c)
           && !read_apn("a 3 - -", &c) && !read_apn("a 3 - - 0 more", &c) && !memcmp(&before, &c, sizeof c));
    assert(read_apn("other.net 3 user - 1", &c) && !strcmp(c.password, "secret"));
    assert(read_apn("other.net 3 user - 0", &c) && !c.password[0]);
    assert(read_apn("example.net 3 user secret 2", &c) && read_apn("example.net 3 someone - 2", &c) && !c.password[0]);
    Config none = {0};
    assert(read_apn("- 1 - - 0", &none) && !none.apn[0] && !none.username[0]);
    auth_line(&none, true, line, sizeof line);
    assert(!strcmp(line, "1,0"));

    assert(state_bits(&c, &s) == 7);
    s.state = NoSim; assert(state_bits(&c, &s) == (1 | 2 | 16));
    s.state = RoamingBlocked; assert(state_bits(&c, &s) == (1 | 2 | 32));
    s.state = Connected;
    format_status(&c, &s, false, json, sizeof json);
    assert(!strstr(json, "secret"));
    fputs(json, stdout);
    for (int i = Disabled; i <= Error; ++i) puts(state_names[i]);
    return 0;
}
