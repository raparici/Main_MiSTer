/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the ZZ9000 network function, bridged to the wire through the AF_PACKET backend. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#include "bigmig_config.h"
#include "bigmig_zznet.h"
#include "bigmig_zznet_mode.h"
#include "../../hardware.h"   // GetTimer / CheckTimer: the guest-MAC settle window
#ifdef BIGMIG_DE25
#include <errno.h>
#include "bigmig_config.h"
#include "../../de25/include/bigmig_de25.h"
static volatile uint8_t *s_de25_rings;
#endif

extern int  ethernet_open(const char *iface, int promiscuous);
extern void ethernet_send(const uint8_t *frame, int len);
extern int  ethernet_recv_nb(uint8_t *buf, int maxlen);
extern void ethernet_close(void);
extern void ethernet_offload_off(const char *iface);
extern int  ethernet_set_mac_filter(const uint8_t *mac);
extern int  ethernet_set_iface_mac(const char *iface, const uint8_t *mac);
extern int  ethernet_macvlan_create(const char *parent, const char *name, const uint8_t *mac);
extern void ethernet_macvlan_delete(const char *name);
extern void ethernet_dhcpcd_deny(const char *iface);

#define ZZNET_MACVLAN_NAME "ve-amiga"
#define ZZNET_MAC_SETTLE_MS 250

// ---- ring geometry (must match amiga_memmap.h ZZNET_*) ---------------------
#define ZZNET_RINGS_PHYS 0x28610000u
#define ZZNET_SLOT       2048u
#define ZZNET_SLOTS      16u
#define ZZNET_MAP_LEN    (2u * ZZNET_SLOT * ZZNET_SLOTS + 0x1000u)   // rings + ctrl page
#define TX_OFF   0u
#define RX_OFF   (ZZNET_SLOT * ZZNET_SLOTS)
#define CTRL_OFF (2u * ZZNET_SLOT * ZZNET_SLOTS)
// control-word byte offsets within the ctrl region
#define C_MAGIC  0x00u
#define C_TXPROD 0x04u
#define C_TXCONS 0x08u
#define C_RXPROD 0x0Cu
#define C_RXCONS 0x10u
#define C_MAINUP 0x14u
#define C_MAC    0x18u
#define ZZNET_MAGIC 0x424D4E45u   // 'BMNE'
#ifdef BIGMIG_DE25
#undef ZZNET_RINGS_PHYS
#define ZZNET_RINGS_PHYS ((uint32_t)BM25_ZZNET_PA)
static_assert(ZZNET_MAP_LEN == BM25_ZZNET_SIZE, "the contract's ring window is the DE10's ring pair + ctrl page");
#endif

static volatile uint8_t *g_map;   // mmap base (ZZNET_RINGS_PHYS)
static int   g_eth_up;
static uint32_t g_hb;
static int   g_promisc;
static int   g_mode;
static int   g_made_macvlan;
static uint8_t g_link_mac[6];     // the guest MAC the link was last set up for; zero = none yet
static uint8_t g_cand_mac[6];     // a changed MAC waiting out ZZNET_MAC_SETTLE_MS
static unsigned long g_cand_timer;

// big-endian control-word accessors (firmware side is BE8-native)
static inline uint32_t be32r(uint32_t off)
{
	const volatile uint8_t *p = g_map + CTRL_OFF + off;
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline void be32w(uint32_t off, uint32_t v)
{
	volatile uint8_t *p = g_map + CTRL_OFF + off;
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static inline uint32_t slot_size(uint32_t base, uint32_t idx)
{
	const volatile uint8_t *p = g_map + base + (idx % ZZNET_SLOTS) * ZZNET_SLOT;
	uint32_t s = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
	return (s > ZZNET_SLOT - 4u) ? (ZZNET_SLOT - 4u) : s;
}

static inline int mac_nonzero(const uint8_t *m) { return (m[0] | m[1] | m[2] | m[3] | m[4] | m[5]) != 0; }

static inline void read_guest_mac(uint8_t *m)
{
	const volatile uint8_t *p = g_map + CTRL_OFF + C_MAC;
	for (int i = 0; i < 6; i++) m[i] = p[i];
}

// eth1 and macvlan put the guest MAC on a NIC, so they cannot come up before it is known.
static inline int mode_needs_mac(int mode) { return mode == BIGMIG_ZZNET_ETH1 || mode == BIGMIG_ZZNET_MACVLAN; }

static const char *mode_iface(int mode)
{
	switch (mode)
	{
	case BIGMIG_ZZNET_ETH1:    return "eth1";
	case BIGMIG_ZZNET_MACVLAN: return ZZNET_MACVLAN_NAME;
	case BIGMIG_ZZNET_TAP:     return "tap0";
	default:                   return "eth0";
	}
}

static void zz_link_open(const uint8_t *mac)
{
	const char *iface = mode_iface(g_mode);
	memcpy(g_link_mac, mac, 6);
	switch (g_mode)
	{
	case BIGMIG_ZZNET_ETH0:
		g_eth_up = (ethernet_open("eth0", 1) != 0);
		if (g_eth_up) ethernet_offload_off("eth0");
#ifndef BIGMIG_DE25
		if (g_eth_up) {
			int s = socket(AF_INET, SOCK_DGRAM, 0);
			if (s >= 0) {
				struct ifreq ifr; memset(&ifr, 0, sizeof ifr);
				strncpy(ifr.ifr_name, "eth0", IFNAMSIZ - 1);
				if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
					g_promisc = (ifr.ifr_flags & IFF_PROMISC) ? 0 : 1;
					ifr.ifr_flags |= IFF_PROMISC;
					if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) { printf("[zznet] promisc set failed\n"); g_promisc = 0; }
				}
				close(s);
			}
		}
#else
#endif
		if (g_eth_up && mac_nonzero(mac)) ethernet_set_mac_filter(mac);
		break;

	case BIGMIG_ZZNET_ETH1:
		ethernet_offload_off("eth1");
		ethernet_set_iface_mac("eth1", mac);
		g_eth_up = (ethernet_open("eth1", 0) != 0);
		break;

	case BIGMIG_ZZNET_MACVLAN:
		ethernet_offload_off("eth0");
		ethernet_dhcpcd_deny(ZZNET_MACVLAN_NAME);
		g_made_macvlan = ethernet_macvlan_create("eth0", ZZNET_MACVLAN_NAME, mac);
		if (g_made_macvlan) g_eth_up = (ethernet_open(ZZNET_MACVLAN_NAME, 0) != 0);
		else printf("[zznet] macvlan create failed for %s\n", ZZNET_MACVLAN_NAME);
		break;

	case BIGMIG_ZZNET_TAP:
		g_eth_up = (ethernet_open("tap0", 0) != 0);
		break;
	}
	if (g_eth_up && be32r(C_MAGIC) == ZZNET_MAGIC) be32w(C_TXCONS, be32r(C_TXPROD));
	printf("[zznet] link %s (%s): %s, MAC %02X:%02X:%02X:%02X:%02X:%02X\n", iface, bigmig_zznet_mode_msg(g_mode),
	       g_eth_up ? "up" : "DOWN", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void zz_link_close(void)
{
	if (g_promisc) {
		int s = socket(AF_INET, SOCK_DGRAM, 0);
		if (s >= 0) {
			struct ifreq ifr; memset(&ifr, 0, sizeof ifr);
			strncpy(ifr.ifr_name, "eth0", IFNAMSIZ - 1);
			if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
				ifr.ifr_flags &= ~IFF_PROMISC;
				if (ioctl(s, SIOCSIFFLAGS, &ifr) < 0) printf("[zznet] promisc clear failed\n");
			}
			close(s);
		}
		g_promisc = 0;
	}

	if (g_eth_up) { ethernet_close(); g_eth_up = 0; }

	if (g_made_macvlan) { ethernet_macvlan_delete(ZZNET_MACVLAN_NAME); g_made_macvlan = 0; }
}

static void zz_mac_follow(const uint8_t *mac)
{
	if (!g_cand_timer || memcmp(mac, g_cand_mac, 6))
	{
		memcpy(g_cand_mac, mac, 6);
		g_cand_timer = GetTimer(ZZNET_MAC_SETTLE_MS);
		return;
	}
	if (!CheckTimer(g_cand_timer)) return;
	g_cand_timer = 0;
	printf("[zznet] guest MAC %02X:%02X:%02X:%02X:%02X:%02X\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	if (g_mode == BIGMIG_ZZNET_ETH0)
	{
		memcpy(g_link_mac, mac, 6);
		if (g_eth_up) ethernet_set_mac_filter(mac);
	}
	else
	{
		zz_link_close();
		zz_link_open(mac);
	}
}

void bigmig_zznet_start(void)
{
	if (g_map) return;
	int mode = bigmig_zznet_mode_usable(bigmig_config.zznet_on);
	if (mode == BIGMIG_ZZNET_OFF)
	{
		if (bigmig_config.zznet_on)
		{
			printf("[zznet] start: mode %u is not available here -> OFF\n", (unsigned)bigmig_config.zznet_on);
			bigmig_config.zznet_on = BIGMIG_ZZNET_OFF;
		}
		return;
	}
#ifdef BIGMIG_DE25
	if (!s_de25_rings) { printf("[zznet] start: the rings are mapped at the launch -- the bridge starts then\n"); return; }
	g_map = s_de25_rings;
#else
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { printf("[zznet] /dev/mem open failed\n"); return; }
	void *m = mmap(0, ZZNET_MAP_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, ZZNET_RINGS_PHYS);
	close(fd);
	if (m == MAP_FAILED) { printf("[zznet] mmap failed\n"); return; }
	g_map = (volatile uint8_t *)m;
#endif
	g_mode = mode;
	g_cand_timer = 0;
	memset(g_link_mac, 0, 6);
	uint8_t mac[6] = { 0, 0, 0, 0, 0, 0 };
	if (be32r(C_MAGIC) == ZZNET_MAGIC) read_guest_mac(mac);   // a live switch: the guest's MAC is already there
	if (mode_needs_mac(mode) && !mac_nonzero(mac))
		printf("[zznet] start: %s waits for the guest MAC (the poll brings it up)\n", mode_iface(mode));
	else
		zz_link_open(mac);
	printf("[zznet] start: rings@%08x mode=%s eth=%s\n", ZZNET_RINGS_PHYS, bigmig_zznet_mode_msg(mode), g_eth_up ? "up" : "DOWN");
}

// Bounded per-poll work so the network can never starve the rest of the loop (gate 2.1).
#define ZZNET_TX_BUDGET 8
#define ZZNET_RX_BUDGET 8

void bigmig_zznet_poll(void)
{
	if (!g_map) return;
	if (be32r(C_MAGIC) != ZZNET_MAGIC) return;   // card not armed by the firmware yet

	uint8_t gmac[6];
	read_guest_mac(gmac);
	int have_gmac = mac_nonzero(gmac);
	// a changed guest MAC: one 6-byte compare per round; the settle timer is read only while it differs
	if (g_mode != BIGMIG_ZZNET_TAP && have_gmac && memcmp(gmac, g_link_mac, 6)) zz_mac_follow(gmac);
	else g_cand_timer = 0;
	if (!g_eth_up) return;

	// ---- TX ring (firmware -> Main) -> wire
	uint32_t prod = be32r(C_TXPROD), cons = be32r(C_TXCONS);
	for (int n = 0; n < ZZNET_TX_BUDGET && cons != prod; n++, cons++) {
		uint32_t sz = slot_size(TX_OFF, cons);
		const uint8_t *slot = (const uint8_t *)(g_map + TX_OFF + (cons % ZZNET_SLOTS) * ZZNET_SLOT);
		if (sz) ethernet_send(slot + 4, (int)sz);
	}
	be32w(C_TXCONS, cons);

	static uint8_t buf[ZZNET_SLOT];
	for (int n = 0; n < ZZNET_RX_BUDGET; n++) {
		int len = ethernet_recv_nb(buf, (int)ZZNET_SLOT - 4);
		if (len <= 0) break;
		if (len < 14) continue;
		const uint8_t *dst = buf, *src = buf + 6;
		int is_arp   = (buf[12] == 0x08 && buf[13] == 0x06);
		int bcast    = (dst[0] & 1);
		int to_guest = have_gmac && !memcmp(dst, gmac, 6);
		int from_us  = have_gmac && !memcmp(src, gmac, 6);
		if (from_us || !(to_guest || is_arp || bcast)) continue;
		uint32_t rp = be32r(C_RXPROD), rc = be32r(C_RXCONS);
		if (rp - rc >= ZZNET_SLOTS) break;              // ring full - drop, wait for the guest
		volatile uint8_t *slot = g_map + RX_OFF + (rp % ZZNET_SLOTS) * ZZNET_SLOT;
		slot[0] = (uint8_t)(len >> 24); slot[1] = (uint8_t)(len >> 16);
		slot[2] = (uint8_t)(len >> 8);  slot[3] = (uint8_t)len;
		memcpy((void *)(slot + 4), buf, (size_t)len);
		be32w(C_RXPROD, rp + 1);
	}

	be32w(C_MAINUP, ++g_hb);
}

void bigmig_zznet_stop(void)
{
	if (!g_map && !g_eth_up) return;

	if (g_map) be32w(C_MAINUP, 0);        // stop claiming that a host is listening

	zz_link_close();

#ifdef BIGMIG_DE25
	g_map = NULL;                         // the launch's mapping stays (mapped once per launch, from the loader's descriptor)
#else
	if (g_map) { munmap((void *)g_map, ZZNET_MAP_LEN); g_map = NULL; }
#endif

	g_hb = 0;
	g_mode = BIGMIG_ZZNET_OFF;
	g_cand_timer = 0;
	printf("[zznet] stop: socket closed, our promiscuous flag and macvlan child released, rings unmapped\n");
}

/* The OSD row's live switch, upstream's a2065_set_iface(): clamp, stop, store, start. */
void bigmig_zznet_set_mode(int mode)
{
	mode = bigmig_zznet_mode_usable((unsigned)mode);
	bigmig_zznet_stop();
	bigmig_config.zznet_on = (unsigned char)mode;
	if (mode != BIGMIG_ZZNET_OFF) bigmig_zznet_start();
}
#ifdef BIGMIG_DE25

/* DE25: map the rings with the loader's descriptor, then start the DE10's
 * bridge when the OSD row says so -- at core identify, bigmig_user_io.inc's start found nothing mapped yet.
 * Idempotent: a relaunch finds the rings mapped and the bridge up. */
void bigmig_zznet_start_de25(int amp_fd)
{
	if (!s_de25_rings)
	{
		void *m = mmap(NULL, BM25_ZZNET_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)BM25_ZZNET_PA);
		if (m == MAP_FAILED)
		{
			printf("[zznet] DE25: cannot map the rings at %08X (%s) -- no Ethernet\n", (uint32_t)BM25_ZZNET_PA, strerror(errno));
			return;
		}
		s_de25_rings = (volatile uint8_t *)m;
	}
	if (bigmig_config.zznet_on) bigmig_zznet_start();
}
#endif
