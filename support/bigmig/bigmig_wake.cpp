/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: wakes the disk and share service threads only when the guest has work for them. */

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/eventfd.h>

#include "bigmig_wake.h"
#include "bigmig_wake_rt.h"

#define WAKE_MAX_WAITERS 2

struct bigmig_wake_cfg bigmig_wake;

static int    s_loaded = 0;

static struct bigmig_waiter *s_waiters[WAKE_MAX_WAITERS];
static const char           *s_names[WAKE_MAX_WAITERS];

void bigmig_wake_load(void)
{
	if (s_loaded) return;
	s_loaded = 1;
	bigmig_wake_cfg_defaults(&bigmig_wake);
}

int bigmig_wake_eventfd(void)
{
	int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (fd < 0) printf("[hdwake] eventfd failed (%s) -- wake=kick falls back to poll\n", strerror(errno));
	return fd;
}

void bigmig_wake_register(struct bigmig_waiter *w, const char *name)
{
	for (int i = 0; i < WAKE_MAX_WAITERS; i++)
	{
		if (BW_LD(s_waiters[i]) == w) return;
		if (!BW_LD(s_waiters[i]))
		{
			s_names[i] = name;
			__atomic_store_n(&s_waiters[i], w, __ATOMIC_RELEASE);   /* the waiter is complete before it is seen */
			return;
		}
	}
}

void bigmig_wake_main_round(void)
{
	for (int i = 0; i < WAKE_MAX_WAITERS; i++)
	{
		struct bigmig_waiter *w = __atomic_load_n(&s_waiters[i], __ATOMIC_ACQUIRE);
		if (w) bigmig_waiter_kick_if_pending(w);
	}
}

void bigmig_wake_kick_now(struct bigmig_waiter *w)
{
	if (w) bigmig_waiter_kick(w);
}

void bigmig_wake_refresh(uint64_t now) { (void)now; }
