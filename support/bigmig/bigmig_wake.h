/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the wake protocol between core #1 and the disk / share service threads. */

#ifndef BIGMIG_WAKE_H
#define BIGMIG_WAKE_H

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <poll.h>
#include <unistd.h>

#include "bigmig_idle.h"

#define BIGMIG_WAKE_MAX_WORDS 3

#define BW_LD(x)     __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define BW_ST(x, v)  __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
#define BW_FENCE()   __atomic_thread_fence(__ATOMIC_SEQ_CST)

struct bigmig_wake_cfg {
	int rearm_rw;      /* 0 = every request re-arms the hot window (today), 1 = only transfers do (S1a)        */
	int kick;          /* 0 = poll with the bigmig_idle.h backoff (today), 1 = park on the eventfd (S1b)        */
	int park_ms;       /* idle time (since the last re-arming request) before a thread parks                  */
	int safety_ms;     /* the longest a parked thread sleeps without a kick                                   */
	int stats;         /* 1 = the HD thread publishes its wake statistics once a second (diagnostic builds)   */
#ifdef BIGMIG_DE25
	int hotwait;
#endif
};

#define BIGMIG_WAKE_PARK_MS_DEFAULT    20
#define BIGMIG_WAKE_SAFETY_MS_DEFAULT  20

static inline void bigmig_wake_cfg_defaults(struct bigmig_wake_cfg *c)
{
	c->rearm_rw  = 1;
	c->kick      = 1;
	c->park_ms   = BIGMIG_WAKE_PARK_MS_DEFAULT;
	c->safety_ms = BIGMIG_WAKE_SAFETY_MS_DEFAULT;
	c->stats     = 0;
#ifdef BIGMIG_DE25
	c->hotwait   = 1;
#endif
}

#ifdef BIGMIG_DE25
/* Parse "key=value" lines into *c (keys it does not name keep their value; unknown keys and bad values are
 * ignored, so a typo can never turn a setting on).  Keys: rearm=all|rw  wake=poll|kick  park_ms=1..10000
 * safety_ms=1..1000  stats=0|1  hot=sleep|wait (hdbounce).  '#' starts a comment.  Returns the number of keys applied. */
#else
#endif
static inline int bigmig_wake_cfg_parse(const char *text, struct bigmig_wake_cfg *c)
{
	int applied = 0;
	const char *p = text;
	while (p && *p)
	{
		const char *eol = strchr(p, '\n');
		size_t n = eol ? (size_t)(eol - p) : strlen(p);
		char line[128];
		if (n >= sizeof(line)) n = sizeof(line) - 1;
		memcpy(line, p, n); line[n] = 0;
		p = eol ? eol + 1 : 0;

		char *h = strchr(line, '#'); if (h) *h = 0;
		char *k = line; while (*k == ' ' || *k == '\t') k++;
		char *eq = strchr(k, '='); if (!eq) continue;
		char *v = eq + 1; *eq = 0;
		for (char *e = eq - 1; e >= k && (*e == ' ' || *e == '\t'); e--) *e = 0;
		while (*v == ' ' || *v == '\t') v++;
		for (char *e = v + strlen(v) - 1; e >= v && (*e == ' ' || *e == '\t' || *e == '\r'); e--) *e = 0;

		if (!strcmp(k, "rearm"))
		{
			if (!strcmp(v, "all")) { c->rearm_rw = 0; applied++; }
			else if (!strcmp(v, "rw")) { c->rearm_rw = 1; applied++; }
		}
		else if (!strcmp(k, "wake"))
		{
			if (!strcmp(v, "poll")) { c->kick = 0; applied++; }
			else if (!strcmp(v, "kick")) { c->kick = 1; applied++; }
		}
#ifdef BIGMIG_DE25
		else if (!strcmp(k, "hot"))     /* hdbounce: hot=sleep|wait */
		{
			if (!strcmp(v, "sleep")) { c->hotwait = 0; applied++; }
			else if (!strcmp(v, "wait")) { c->hotwait = 1; applied++; }
		}
#endif
		else if (!strcmp(k, "park_ms") || !strcmp(k, "safety_ms") || !strcmp(k, "stats"))
		{
			char *end; long x = strtol(v, &end, 10);
			if (end == v || *end) continue;
			if (!strcmp(k, "park_ms")   && x >= 1 && x <= 10000) { c->park_ms = (int)x; applied++; }
			if (!strcmp(k, "safety_ms") && x >= 1 && x <= 1000)  { c->safety_ms = (int)x; applied++; }
			if (!strcmp(k, "stats")     && (x == 0 || x == 1))   { c->stats = (int)x; applied++; }
		}
	}
	return applied;
}

static inline int bigmig_wake_cmd_rearms(uint32_t command)
{
	return !(command == 0u || command == 5u);
}

struct bigmig_waiter {
	int rfd, wfd;                                   /* the eventfd (both the same fd); -1 = kick unavailable    */
	volatile int parked;                            /* 1 while the thread is in, or entering, poll()            */
	int nwords;
	volatile const uint32_t *word[BIGMIG_WAKE_MAX_WORDS];   /* the request words (uncached mailbox / flags)     */
	uint32_t mask[BIGMIG_WAKE_MAX_WORDS];           /* the bits that mean "a new request"                       */
	volatile uint32_t seen[BIGMIG_WAKE_MAX_WORDS];  /* their value when the thread last served (raw)            */
	/* counters, read by the stats dump and the test (plain increments: one writer each) */
	volatile uint32_t sleeps;
	volatile uint32_t parks;
	volatile uint32_t park_aborts;      /* a request found by the re-check after parked = 1       (thread)  */
	volatile uint32_t kick_wakes;
	volatile uint32_t timeout_wakes;
	volatile uint32_t timeout_pickups;  /* ... and a request WAS pending (the main loop missed it) (thread) */
	volatile uint32_t kicks;            /* eventfd writes                                         (kicker)  */
	volatile uint32_t parked_rounds;    /* main-loop rounds that looked at a parked thread        (kicker)  */
	volatile uint64_t kick_ns;          /* CLOCK_MONOTONIC of the last kick                       (kicker)  */
	volatile uint32_t kick_lat_max_us;  /* kick -> thread running, max                            (thread)  */
	volatile uint64_t kick_lat_sum_us;
#ifdef BIGMIG_DE25
	/* hdbounce: the hot wait (hot=wait) */
	volatile uint32_t hot_aborts;       /* a request found by the re-check, no wait               (thread)  */
	volatile uint32_t hot_fd_wakes;     /* the wait ended by the eventfd (a doorbell)             (thread)  */
	volatile uint32_t hot_timeouts;     /* the wait ended by its timeout (the poll cadence)       (thread)  */
#endif
};

static inline void bigmig_waiter_init(struct bigmig_waiter *w, int rfd, int wfd)
{
	memset((void *)w, 0, sizeof(*w));   /* before the threads exist */
	w->rfd = rfd; w->wfd = wfd;
}

static inline void bigmig_waiter_watch(struct bigmig_waiter *w, int i, volatile const uint32_t *word, uint32_t mask)
{
	if (i < 0 || i >= BIGMIG_WAKE_MAX_WORDS) return;
	w->word[i] = word; w->mask[i] = mask;
	if (w->nwords < i + 1) w->nwords = i + 1;
}

/* The thread records what it has served (raw, as read from the word) before it parks. */
static inline void bigmig_waiter_seen(struct bigmig_waiter *w, int i, uint32_t raw)
{
	if (i >= 0 && i < BIGMIG_WAKE_MAX_WORDS) BW_ST(w->seen[i], raw);
}

static inline int bigmig_waiter_pending(const struct bigmig_waiter *w)
{
	for (int i = 0; i < w->nwords; i++)
		if (w->word[i] && ((BW_LD(*w->word[i]) ^ BW_LD(w->seen[i])) & w->mask[i])) return 1;
	return 0;
}

static inline void bigmig_waiter_drain(struct bigmig_waiter *w)
{
	uint64_t junk;
	while (read(w->rfd, &junk, sizeof(junk)) > 0) {}
}

static inline int bigmig_waiter_park(struct bigmig_waiter *w, int timeout_ms)
{
	BW_ST(w->parked, 1);
	BW_FENCE();
	bigmig_waiter_drain(w);
	if (bigmig_waiter_pending(w)) { BW_ST(w->parked, 0); w->park_aborts++; return 0; }   /* the re-check */
	w->parks++;
	struct pollfd p;
	p.fd = w->rfd; p.events = POLLIN; p.revents = 0;
	int r = poll(&p, 1, timeout_ms);
	BW_ST(w->parked, 0);
	BW_FENCE();
	if (r > 0)
	{
		w->kick_wakes++;
		uint64_t now = bigmig_mono_ns(), k = BW_LD(w->kick_ns);
		if (k && now > k)
		{
			uint32_t us = (uint32_t)((now - k) / 1000u);
			if (us > w->kick_lat_max_us) w->kick_lat_max_us = us;
			w->kick_lat_sum_us += us;
		}
		return 1;
	}
	w->timeout_wakes++;
	if (bigmig_waiter_pending(w)) w->timeout_pickups++;
	return 2;
}

#ifdef BIGMIG_DE25
static inline int bigmig_waiter_hotwait(struct bigmig_waiter *w, uint32_t timeout_ns)
{
	bigmig_waiter_drain(w);
	BW_FENCE();
	if (bigmig_waiter_pending(w)) { w->hot_aborts++; return 0; }
	struct pollfd p;
	p.fd = w->rfd; p.events = POLLIN; p.revents = 0;
#ifdef __linux__
	struct timespec ts = { 0, (long)timeout_ns };
	int r = ppoll(&p, 1, &ts, NULL);
#else
	int r = poll(&p, 1, (int)((timeout_ns + 999999u) / 1000000u));    /* a host without ppoll: 1 ms granularity */
#endif
	if (r > 0) { w->hot_fd_wakes++; return 1; }
	w->hot_timeouts++;
	return 2;
}
#endif
/* Write the eventfd if, and only if, the thread is parked (one kick per park: the CAS). */
static inline void bigmig_waiter_kick(struct bigmig_waiter *w)
{
	if (w->wfd < 0) return;
	int one_parked = 1;
	if (!__atomic_compare_exchange_n(&w->parked, &one_parked, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) return;
	BW_ST(w->kick_ns, bigmig_mono_ns());
	uint64_t one = 1;
	ssize_t r = write(w->wfd, &one, sizeof(one));
	(void)r;
	w->kicks++;
}

static inline void bigmig_waiter_kick_if_pending(struct bigmig_waiter *w)
{
	if (!BW_LD(w->parked)) return;
	w->parked_rounds++;
	BW_FENCE();
	if (bigmig_waiter_pending(w)) bigmig_waiter_kick(w);
}

#endif
