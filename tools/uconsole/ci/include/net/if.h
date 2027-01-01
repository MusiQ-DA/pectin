#pragma once
/* What the tests use of macOS's network interfaces, laid out as there, for Linux. See net/if.h in Apple's SDK. */
#include <sys/socket.h>

#define IFF_UP 0x1
#define IFF_RUNNING 0x40
#define IFF_PROMISC 0x100

struct ifdevmtu {
    int ifdm_current, ifdm_min, ifdm_max;
};
struct ifreq {
    char ifr_name[16];
    union {
        struct sockaddr ifr_addr;
        int ifr_mtu;
        int ifr_media;
        struct ifdevmtu ifr_devmtu;
    };
};
#pragma pack(push, 4)
struct ifmediareq {
    char ifm_name[16];
    int ifm_current, ifm_mask, ifm_status, ifm_active, ifm_count;
    int *ifm_ulist;
};
#pragma pack(pop)
