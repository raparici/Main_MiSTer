/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the ZZ9000 network's interface modes (upstream Minimig's A2065 modes, through upstream's own selection and probe). */

#ifndef BIGMIG_ZZNET_MODE_H
#define BIGMIG_ZZNET_MODE_H
#include <stdint.h>
#include "../minimig/minimig_a2065.h"   /* upstream: A2065_* numbers, a2065_mode_available(), a2065_iface_msg() */

#define BIGMIG_ZZNET_OFF     0
#define BIGMIG_ZZNET_ETH0    1
#define BIGMIG_ZZNET_ETH1    2
#define BIGMIG_ZZNET_MACVLAN 3
#define BIGMIG_ZZNET_TAP     4
#define BIGMIG_ZZNET_MODES   5

static_assert(BIGMIG_ZZNET_OFF == A2065_OFF && BIGMIG_ZZNET_ETH0 == A2065_ETH0 && BIGMIG_ZZNET_ETH1 == A2065_ETH1 &&
              BIGMIG_ZZNET_MACVLAN == A2065_MACVLAN && BIGMIG_ZZNET_TAP == A2065_TAP && BIGMIG_ZZNET_MODES == A2065_MODES,
              "upstream renumbered the A2065 modes: the saved zznet_on byte must keep its meaning -- map it, do not follow");

static inline unsigned char bigmig_zznet_mode_canon(unsigned v)
{
	return (v < BIGMIG_ZZNET_MODES) ? (unsigned char)v : (unsigned char)BIGMIG_ZZNET_OFF;
}

static inline int bigmig_zznet_mode_usable(unsigned v)
{
	int m = bigmig_zznet_mode_canon(v);
	return a2065_mode_available(m) ? m : BIGMIG_ZZNET_OFF;
}

static inline const char *bigmig_zznet_mode_msg(int m)
{
	return (m == BIGMIG_ZZNET_OFF) ? "OFF" : a2065_iface_msg(m);
}

static inline int bigmig_zznet_mode_next(int cur, int minus)
{
	int m = bigmig_zznet_mode_canon((unsigned)cur);
	for (int i = 0; i < BIGMIG_ZZNET_MODES; i++)
	{
		m = minus ? (m + BIGMIG_ZZNET_MODES - 1) % BIGMIG_ZZNET_MODES : (m + 1) % BIGMIG_ZZNET_MODES;
		if (a2065_mode_available(m)) break;
	}
	return m;
}
#endif
