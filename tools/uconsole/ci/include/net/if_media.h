#pragma once
/* macOS's names for Ethernet media, for tests on Linux. See net/if_media.h in Apple's SDK. */
#define IFM_AUTO 0
#define IFM_NONE 2
#define IFM_10_T 3
#define IFM_100_TX 6
#define IFM_1000_T 16
#define IFM_10G_T 21
#define IFM_2500_T 22
#define IFM_ETHER 0x20
#define IFM_IEEE80211 0x80
#define IFM_FDX 0x100000
#define IFM_HDX 0x200000
#define IFM_FLOW 0x400000
#define IFM_LOOP 0x8000000
#define IFM_AVALID 1
#define IFM_ACTIVE 2
