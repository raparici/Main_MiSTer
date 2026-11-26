/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the idle cadence of the polling service threads. */

#ifndef BIGMIG_IDLE_H
#define BIGMIG_IDLE_H

#include <stdint.h>
#include <time.h>

#define BIGMIG_IDLE_HOT_NS         50000u
#define BIGMIG_IDLE_HOT_WINDOW_NS  250000000ull
#define BIGMIG_IDLE_MAX_NS         2000000u

static inline uint32_t bigmig_idle_sleep_ns(uint64_t idle_ns)
{
	if (idle_ns < BIGMIG_IDLE_HOT_WINDOW_NS) return BIGMIG_IDLE_HOT_NS;
	uint64_t over = idle_ns - BIGMIG_IDLE_HOT_WINDOW_NS, ns = BIGMIG_IDLE_HOT_NS;
	while (ns < BIGMIG_IDLE_MAX_NS && over >= ns) { over -= ns; ns <<= 1; }
	return ns > BIGMIG_IDLE_MAX_NS ? BIGMIG_IDLE_MAX_NS : (uint32_t)ns;
}

/* CLOCK_MONOTONIC in ns: what the callers stamp "last served" with (never wall time, which NTP moves). */
static inline uint64_t bigmig_mono_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

#endif
