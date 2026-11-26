/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the USB / input watchdog's decisions, free of I/O. */

#pragma once
#include <stdint.h>
#include <string.h>
#include <stddef.h>

// ---- tunables -------------------------------------------------------------------------------
#define USBWD_WIN_MS                 1000u   // accounting window
#define USBWD_CHATTER_HI             40u     // OSD-bound transitions in ONE window from ONE device...
#define USBWD_CHATTER_WINDOWS        2u      // ...for this many consecutive windows = not a human
#define USBWD_CHATTER_QUIET          3u      // transitions per window that count as "quiet"
#define USBWD_CHATTER_QUIET_WINDOWS  3u      // quiet windows before a quarantine is lifted
#define USBWD_HB_MAX_DRAIN_GAP_MS    30u
#define USBWD_HB_SILENT_WINDOWS      3u      // consecutive valid windows with 0 reports = silent
#define USBWD_HB_LEARN_WINDOWS       5u      // valid non-zero windows before a baseline exists
#define USBWD_HB_DEGRADED_PCT        50u     // rate below this % of the learned baseline...
#define USBWD_HB_DEGRADED_WINDOWS    10u     // ...for this many consecutive valid windows
#define USBWD_HB_RECOVERED_WINDOWS   5u      // healthy valid windows that close an incident
#define USBWD_SETTLE_MS              6000u   // after a recovery action: no judgement, no new rung
#define USBWD_GIVEUP_COOLDOWN_MS     (10u * 60u * 1000u)
#define USBWD_OSDKEY_UPSTROKE        0x400000u   // == input.h UPSTROKE (checked by the test)

// ---- actions --------------------------------------------------------------------------------
enum usbwd_action {
	USBWD_ACT_NONE = 0,
	USBWD_ACT_REOPEN,   // Main level: close + reopen every evdev (what any hotplug already does)
	USBWD_ACT_REBIND,   // kernel HID level: usbhid unbind + bind of the device's HID interfaces
	USBWD_ACT_RESET,    // USB level: USBDEVFS_RESET = a port reset by the parent hub
	USBWD_ACT_REAUTH,   // USB level: authorized 0 -> 1 = a logical unplug/replug
	USBWD_ACT_GIVEUP,   // stop, say so, and keep quiet for USBWD_GIVEUP_COOLDOWN_MS
	USBWD_ACT_KVM       // v3: USBDEVFS_RESET of the device's TT hub = what switching the USB KVM does
};

static inline const char *usbwd_action_name(int a)
{
	switch (a)
	{
	case USBWD_ACT_REOPEN: return "reopen";
	case USBWD_ACT_REBIND: return "rebind";
	case USBWD_ACT_RESET:  return "reset";
	case USBWD_ACT_REAUTH: return "reauth";
	case USBWD_ACT_GIVEUP: return "giveup";
	case USBWD_ACT_KVM:    return "kvm";
	default:               return "none";
	}
}

static inline uint32_t usbwd_windows_ended(uint32_t *win_start, uint32_t now)
{
	uint32_t el = now - *win_start;
	if (el < USBWD_WIN_MS) return 0;
	uint32_t n = el / USBWD_WIN_MS;
	*win_start += n * USBWD_WIN_MS;
	return n;
}

// ---- (1) chatter guard ----------------------------------------------------------------------
enum { USBWD_CH_QUARANTINE = 1, USBWD_CH_RELEASE = 2 };   // event bits returned by _roll

struct usbwd_chatter {
	uint8_t  inited;
	uint8_t  hot;          // consecutive hot windows
	uint8_t  quiet;        // consecutive quiet windows while quarantined
	uint8_t  quarantined;
	uint32_t win_start;
	uint32_t count;        // transitions in the open window
	uint32_t last_count;   // the last closed window
	uint32_t peak;         // highest closed window since reset
};

static inline void usbwd_chatter_reset(usbwd_chatter *c, uint32_t now)
{
	memset(c, 0, sizeof(*c));
	c->inited = 1;
	c->win_start = now;
}

static inline int usbwd_chatter_close_window(usbwd_chatter *c, uint32_t n)
{
	int ev = 0;
	c->last_count = n;
	if (n > c->peak) c->peak = n;
	if (!c->quarantined)
	{
		c->hot = (n >= USBWD_CHATTER_HI) ? (uint8_t)(c->hot + 1) : 0;
		if (c->hot >= USBWD_CHATTER_WINDOWS) { c->quarantined = 1; c->quiet = 0; ev |= USBWD_CH_QUARANTINE; }
	}
	else
	{
		c->quiet = (n <= USBWD_CHATTER_QUIET) ? (uint8_t)(c->quiet + 1) : 0;
		if (c->quiet >= USBWD_CHATTER_QUIET_WINDOWS) { c->quarantined = 0; c->hot = 0; ev |= USBWD_CH_RELEASE; }
	}
	return ev;
}

static inline int usbwd_chatter_roll(usbwd_chatter *c, uint32_t now)
{
	if (!c->inited) { usbwd_chatter_reset(c, now); return 0; }
	uint32_t n = usbwd_windows_ended(&c->win_start, now);
	if (!n) return 0;
	int ev = usbwd_chatter_close_window(c, c->count);
	c->count = 0;
	// the remaining ended windows were empty; 8 are enough to reach any steady state
	for (uint32_t k = 1; k < n && k < 8; k++) ev |= usbwd_chatter_close_window(c, 0);
	return ev;
}

static inline int usbwd_chatter_note(usbwd_chatter *c, uint32_t now)
{
	int ev = usbwd_chatter_roll(c, now);
	c->count++;
	return ev;
}

// ---- (2) heartbeat of a streaming device ----------------------------------------------------
enum { USBWD_HB_OK = 0, USBWD_HB_INVALID, USBWD_HB_ZERO, USBWD_HB_LOW, USBWD_HB_SILENT, USBWD_HB_DEGRADED };

struct usbwd_hb {
	uint8_t  inited;
	uint8_t  dropped;       // SYN_DROPPED seen in the open window -> window invalid
	uint8_t  learned;       // valid non-zero windows folded into the baseline (saturates)
	uint8_t  zero_run, low_run, ok_run;
	uint32_t win_start;
	uint32_t reports;       // SYN_REPORTs in the open window
	uint32_t last_drain;    // ms of the last drain
	uint32_t max_gap;       // longest drain gap in the open window
	uint32_t base_x16;      // learned reports/window * 16 (EWMA 1/8)
	uint32_t last_rate;     // reports in the last VALID window
	uint32_t valid_windows, invalid_windows;
};

static inline void usbwd_hb_reset(usbwd_hb *h, uint32_t now)
{
	memset(h, 0, sizeof(*h));
	h->inited = 1;
	h->win_start = now;
	h->last_drain = now;
}

// Account one drain of the evdev (call it on every drain, even one that read nothing).
static inline void usbwd_hb_drained(usbwd_hb *h, uint32_t now, uint32_t reports, int saw_dropped)
{
	uint32_t gap = now - h->last_drain;
	if (gap > h->max_gap) h->max_gap = gap;
	h->last_drain = now;
	h->reports += reports;
	if (saw_dropped) h->dropped = 1;
}

// Judge one closed window.  Returns a USBWD_HB_* verdict for it.
static inline int usbwd_hb_close_window(usbwd_hb *h, uint32_t reports, int valid)
{
	if (!valid) { h->invalid_windows++; return USBWD_HB_INVALID; }
	h->valid_windows++;
	h->last_rate = reports;
	if (reports == 0)
	{
		h->ok_run = 0; h->low_run = 0;
		if (h->zero_run < 255) h->zero_run++;
		return (h->zero_run >= USBWD_HB_SILENT_WINDOWS) ? USBWD_HB_SILENT : USBWD_HB_ZERO;
	}
	h->zero_run = 0;
	if (h->learned >= USBWD_HB_LEARN_WINDOWS &&
		reports * 16u * 100u < h->base_x16 * USBWD_HB_DEGRADED_PCT)
	{
		h->ok_run = 0;
		if (h->low_run < 255) h->low_run++;
		return (h->low_run >= USBWD_HB_DEGRADED_WINDOWS) ? USBWD_HB_DEGRADED : USBWD_HB_LOW;
	}
	h->low_run = 0;
	if (h->ok_run < 255) h->ok_run++;
	if (h->learned == 0) h->base_x16 = reports * 16u;
	else h->base_x16 = h->base_x16 - (h->base_x16 >> 3) + ((reports * 16u) >> 3);
	if (h->learned < 255) h->learned++;
	return USBWD_HB_OK;
}

// Close every window that ended.  Returns the WORST verdict among them (SILENT/DEGRADED win).
static inline int usbwd_hb_roll(usbwd_hb *h, uint32_t now)
{
	if (!h->inited) { usbwd_hb_reset(h, now); return USBWD_HB_INVALID; }
	uint32_t n = usbwd_windows_ended(&h->win_start, now);
	if (!n) return -1;   // no window closed
	int valid = !h->dropped && h->max_gap <= USBWD_HB_MAX_DRAIN_GAP_MS && n == 1;
	int worst = usbwd_hb_close_window(h, h->reports, valid);
	h->reports = 0; h->dropped = 0; h->max_gap = 0;
	for (uint32_t k = 1; k < n && k < 8; k++)
	{
		int v = usbwd_hb_close_window(h, 0, 0);
		if (v > worst) worst = v;
	}
	return worst;
}

// ---- recovery ladder (per physical USB port; survives the device re-enumerating) -------------
struct usbwd_ladder {
	uint8_t  active;        // an incident is open
	uint8_t  stage;         // index of the next rung
	uint8_t  last_action;   // the last rung taken (reported on recovery = the diagnosis)
	uint8_t  gave_up;
	uint32_t hold_until;    // ms: no new rung before this
	uint32_t incident_start;
	uint32_t incidents, recoveries;
};

static const uint8_t usbwd_hb_rungs[] = { USBWD_ACT_RESET, USBWD_ACT_KVM, USBWD_ACT_GIVEUP };

static inline int usbwd_time_before(uint32_t now, uint32_t t) { return (int32_t)(now - t) < 0; }

static inline int usbwd_ladder_fault(usbwd_ladder *l, uint32_t now)
{
	if (l->hold_until && usbwd_time_before(now, l->hold_until)) return USBWD_ACT_NONE;
	if (l->gave_up)
	{
		// the cooldown expired and it is still broken: start over as a fresh incident
		l->gave_up = 0; l->active = 0; l->stage = 0;
	}
	if (!l->active) { l->active = 1; l->stage = 0; l->incident_start = now; l->incidents++; }
	uint8_t a = usbwd_hb_rungs[l->stage < sizeof(usbwd_hb_rungs) ? l->stage : sizeof(usbwd_hb_rungs) - 1];
	if (l->stage < sizeof(usbwd_hb_rungs)) l->stage++;
	l->last_action = a;
	if (a == USBWD_ACT_GIVEUP) { l->gave_up = 1; l->hold_until = now + USBWD_GIVEUP_COOLDOWN_MS; }
	else l->hold_until = now + USBWD_SETTLE_MS;
	if (!l->hold_until) l->hold_until = 1;   // 0 means "no hold"
	return a;
}

static inline int usbwd_ladder_peek(const usbwd_ladder *l, uint32_t now)
{
	if (l->hold_until && usbwd_time_before(now, l->hold_until)) return USBWD_ACT_NONE;
	uint8_t stage = (l->gave_up || !l->active) ? 0 : l->stage;
	return usbwd_hb_rungs[stage < sizeof(usbwd_hb_rungs) ? stage : sizeof(usbwd_hb_rungs) - 1];
}

static inline int usbwd_ladder_healthy(usbwd_ladder *l)
{
	if (!l->active) return USBWD_ACT_NONE;
	int fixed_by = l->last_action;
	l->active = 0; l->stage = 0; l->hold_until = 0; l->gave_up = 0; l->recoveries++;
	return fixed_by ? fixed_by : USBWD_ACT_NONE;
}

struct usbwd_osdkey {
	uint32_t pending;        // press waiting in the slot (0 = none)
	uint32_t t_set;
	uint32_t sets, presses, delivered;
	uint32_t lost_overwritten;   // replaced by a DIFFERENT key/value before delivery
	uint32_t lost_released;      // replaced by its OWN release before delivery (tap < debounce, or
	                             // the UI did not run in time)
	uint32_t lat_max, lat_last, lat_sum, lat_n;
	uint32_t win_start, win_sets, win_sets_max;
	uint8_t  inited;
};

static inline void usbwd_osdkey_note_set(usbwd_osdkey *k, uint32_t c, uint32_t now)
{
	if (!k->inited) { memset(k, 0, sizeof(*k)); k->inited = 1; k->win_start = now; }
	if (usbwd_windows_ended(&k->win_start, now)) { if (k->win_sets > k->win_sets_max) k->win_sets_max = k->win_sets; k->win_sets = 0; }
	k->sets++; k->win_sets++;
	if (k->pending && c != k->pending)
	{
		if (c == (k->pending | USBWD_OSDKEY_UPSTROKE)) k->lost_released++;
		else k->lost_overwritten++;
		k->pending = 0;
	}
	if (c && !(c & USBWD_OSDKEY_UPSTROKE) && c != k->pending)
	{
		k->presses++;
		k->pending = c;
		k->t_set = now;
	}
}

static inline void usbwd_osdkey_note_got(usbwd_osdkey *k, uint32_t c, uint32_t now)
{
	if (!k->inited || !c || !k->pending || c != k->pending) return;
	uint32_t lat = now - k->t_set;
	k->delivered++;
	k->lat_last = lat;
	if (lat > k->lat_max) k->lat_max = lat;
	k->lat_sum += lat; k->lat_n++;
	k->pending = 0;
}

// ---- log rate limiter (the kernel's /dev/kmsg allows 10 lines per 5 s per open file) ---------
struct usbwd_ratelimit {
	uint8_t  inited;
	uint32_t win_start;
	uint32_t n;
	uint32_t suppressed;
};

static inline int usbwd_rl_allow(usbwd_ratelimit *r, uint32_t now, uint32_t burst, uint32_t per_ms, uint32_t *suppressed_out)
{
	if (!r->inited || (uint32_t)(now - r->win_start) >= per_ms) { r->inited = 1; r->win_start = now; r->n = 0; }
	*suppressed_out = 0;
	if (r->n >= burst) { r->suppressed++; return 0; }
	r->n++;
	*suppressed_out = r->suppressed;
	r->suppressed = 0;
	return 1;
}

static inline int usbwd_port_syntax_ok(const char *p)
{
	if (!p || !*p || strlen(p) > 31) return 0;
	const char *s = p;
	if (*s < '0' || *s > '9') return 0;
	while (*s >= '0' && *s <= '9') s++;
	if (*s != '-') return 0;
	s++;
	int need_digit = 1;
	for (; *s; s++)
	{
		if (*s >= '0' && *s <= '9') need_digit = 0;
		else if (*s == '.' && !need_digit) need_digit = 1;
		else return 0;
	}
	return !need_digit;
}

static inline int usbwd_auto_target_ok(const char *port, int bDeviceClass, uint16_t dev_vid, uint16_t dev_pid,
                                       uint16_t want_vid, uint16_t want_pid)
{
	if (!usbwd_port_syntax_ok(port)) return 0;
	if (bDeviceClass == 0x09) return 0;                 // a hub: never automatically
	if (!want_vid && !want_pid) return 0;
	return dev_vid == want_vid && dev_pid == want_pid;
}

enum { USBWD_CMD_BAD = 0, USBWD_CMD_STATUS, USBWD_CMD_REOPEN, USBWD_CMD_REBIND, USBWD_CMD_RESET, USBWD_CMD_REAUTH,
       USBWD_CMD_KVM, USBWD_CMD_FLIGHT };

static inline int usbwd_parse_cmd(const char *s, char *port, size_t portsz)
{
	if (portsz) port[0] = 0;
	if (!s) return USBWD_CMD_BAD;
	while (*s == ' ' || *s == '\t') s++;
	struct { const char *w; int id; int wants_port; } verbs[] = {
		{ "status", USBWD_CMD_STATUS, 0 }, { "reopen", USBWD_CMD_REOPEN, 0 },
		{ "rebind", USBWD_CMD_REBIND, 1 }, { "reset", USBWD_CMD_RESET, 1 }, { "reauth", USBWD_CMD_REAUTH, 1 },
		{ "kvm", USBWD_CMD_KVM, 2 }, { "flight", USBWD_CMD_FLIGHT, 0 },
	};
	for (size_t v = 0; v < sizeof(verbs) / sizeof(verbs[0]); v++)
	{
		size_t n = strlen(verbs[v].w);
		if (strncmp(s, verbs[v].w, n) || (s[n] && s[n] != ' ' && s[n] != '\t' && s[n] != '\n')) continue;
		const char *a = s + n;
		while (*a == ' ' || *a == '\t') a++;
		if (!verbs[v].wants_port) return verbs[v].id;
		size_t len = 0;
		while (a[len] && a[len] != ' ' && a[len] != '\t' && a[len] != '\n') len++;
		if (!len) return verbs[v].wants_port == 2 ? verbs[v].id : USBWD_CMD_BAD;
		if (len >= portsz) return USBWD_CMD_BAD;
		memcpy(port, a, len); port[len] = 0;
		return usbwd_port_syntax_ok(port) ? verbs[v].id : USBWD_CMD_BAD;
	}
	return USBWD_CMD_BAD;
}

#define USBWD_EV_SYN 0x00
#define USBWD_EV_KEY 0x01
#define USBWD_EV_REL 0x02
#define USBWD_EV_ABS 0x03
#define USBWD_EV_MSC 0x04

// ---- tunables (v3) ----------------------------------------------------------------------------
#define USBWD_STUCK_OSD_MS        20000u  // (5c) a key down + its device silent this long, OSD open
#define USBWD_ST_N                64u     // (5d) OSD key-slot writes kept in the trace
#define USBWD_ST_DEBOUNCE_MS      20u     //      menu.cpp menu_key_get(): a write must stay 20 ms
#define USBWD_ST_UI_MS            25u     //      stable this long and not consumed = the menu did not read
#define USBWD_ST_TIMEOUT_MS       1000u   //      a press pending this long is lost (the menu stopped reading)
#define USBWD_LD_WIN_MS           10000u  //      keyboard presses judged in this window...
#define USBWD_LD_MIN_LOST         3u      //      ...at least this many lost...
#define USBWD_LD_MIN_PCT          30u     //      ...and at least this share of them = "the OSD loses keys"
#define USBWD_LD_SETTLE_MS        1000u   //      after an action, presses this young are not judged
#define USBWD_LD_FIXED_N          5u      //      after an action: this many presses judged...
#define USBWD_LD_FIXED_PCT        20u     //      ...with at most this share lost = fixed by that action
#define USBWD_LD_VERDICT_MS       120000u //      no verdict this long after an action = expired
#define USBWD_LD_COOLDOWN_MS      (10u * 60u * 1000u)
#define USBWD_SILENT_KBD_MS       10000u  // (5e) the OSD keyboard silent this long...
#define USBWD_WIGGLE_SECS         3u      //      ...while the mouse moved in this many distinct seconds
#define USBWD_KVM_MIN_GAP_MS      60000u  // automatic KVM actions at least this far apart...
#define USBWD_KVM_WINDOW_MS       (30u * 60u * 1000u)
#define USBWD_KVM_MAX_IN_WINDOW   3u      // ...and at most this many per window (then: log only)
#define USBWD_KVM_DEFER_OSD_MS    10000u  // a held key on a live device defers an automatic KVM at
                                          // most this long with the OSD open (hidden: until released)
#define USBWD_KRESET_WINDOW_MS    120000u // (5b) kernel-initiated resets of ONE device...
#define USBWD_KRESET_COUNT        3u      //      ...this many inside the window
#define USBWD_KIRQ_WINDOW_MS      10000u  //      "input irq status" lines from ONE device...
#define USBWD_KIRQ_COUNT          5u      //      ...this many inside the window

// ---- small helpers -----------------------------------------------------------------------------
static inline int usbwd_starts(const char *s, const char *p) { return s && !strncmp(s, p, strlen(p)); }

static inline int usbwd_atoi(const char *s)
{
	int neg = 0, v = 0;
	if (!s) return 0;
	while (*s == ' ') s++;
	if (*s == '-') { neg = 1; s++; }
	while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
	return neg ? -v : v;
}

// ---- (A) real reports vs kernel autorepeat, and the keys a device holds down -------------------
#define USBWD_KT_MAX 8
struct usbwd_keytrack {
	uint16_t down[USBWD_KT_MAX];
	uint8_t  ndown;
	uint8_t  overflow;        // more keys down than tracked (the I/O layer asks EVIOCGKEY anyway)
	uint8_t  seen_real;
	uint32_t last_real;       // ms of the last event the DEVICE produced
	uint32_t last_press;
	uint32_t presses;
	uint32_t repeats;         // kernel autorepeat events seen (value 2)
};

static inline void usbwd_kt_reset(usbwd_keytrack *k, uint32_t now)
{
	memset(k, 0, sizeof(*k));
	k->last_real = now;
	k->last_press = now;
}

static inline int usbwd_kt_note(usbwd_keytrack *k, int type, int code, int value, uint32_t now)
{
	if (type == USBWD_EV_SYN) return 0;
	if (type == USBWD_EV_KEY && value == 2) { k->repeats++; return 0; }
	k->seen_real = 1;
	k->last_real = now;
	if (type != USBWD_EV_KEY) return 1;
	int i = 0;
	while (i < k->ndown && k->down[i] != (uint16_t)code) i++;
	if (value)
	{
		k->last_press = now;
		k->presses++;
		if (i == k->ndown)
		{
			if (k->ndown < USBWD_KT_MAX) k->down[k->ndown++] = (uint16_t)code;
			else k->overflow = 1;
		}
	}
	else
	{
		if (i < k->ndown) k->down[i] = k->down[--k->ndown];
		if (!k->ndown) k->overflow = 0;
	}
	return 1;
}

static inline int usbwd_kt_held(const usbwd_keytrack *k) { return k->ndown || k->overflow; }

static inline int usbwd_kt_stuck(const usbwd_keytrack *k, uint32_t now, int osd_visible)
{
	if (!osd_visible || !usbwd_kt_held(k)) return 0;
	return (uint32_t)(now - k->last_real) >= USBWD_STUCK_OSD_MS;
}

static inline int usbwd_port_parent(const char *port, char *out, size_t outsz)
{
	if (!usbwd_port_syntax_ok(port)) return 0;
	const char *dot = strrchr(port, '.');
	if (!dot) return 0;
	size_t n = (size_t)(dot - port);
	if (n + 1 > outsz) return 0;
	memcpy(out, port, n);
	out[n] = 0;
	return 1;
}

static inline int usbwd_port_under(const char *p, const char *hub)
{
	size_t n = hub ? strlen(hub) : 0;
	return n && p && !strncmp(p, hub, n) && p[n] == '.';
}

// A device's ancestors, nearest first, as the I/O layer read them from sysfs.
struct usbwd_anc { char port[32]; int cls; int speed_mbps; };

static inline int usbwd_pick_tt_hub(const usbwd_anc *a, int n)
{
	for (int i = 0; i < n; i++)
		if (a[i].cls == 0x09 && a[i].speed_mbps >= 480 && usbwd_port_syntax_ok(a[i].port)) return i;
	return -1;
}

struct usbwd_iface { char name[40]; char driver[32]; };

enum { USBWD_KVM_OK = 0, USBWD_KVM_NOT_A_PORT, USBWD_KVM_NOT_A_HUB, USBWD_KVM_FOREIGN, USBWD_KVM_NO_HID, USBWD_KVM_TOO_BIG };

static inline const char *usbwd_kvm_guard_name(int g)
{
	switch (g)
	{
	case USBWD_KVM_OK:         return "ok";
	case USBWD_KVM_NOT_A_PORT: return "not a port below a root hub";
	case USBWD_KVM_NOT_A_HUB:  return "not a hub";
	case USBWD_KVM_FOREIGN:    return "a non-input driver is bound below it";
	case USBWD_KVM_NO_HID:     return "no input device below it";
	case USBWD_KVM_TOO_BIG:    return "too many interfaces below it";
	default:                   return "?";
	}
}

static inline int usbwd_kvm_driver_ok(const char *d)
{
	if (!d || !*d) return 1;
	return !strcmp(d, "usbhid") || !strcmp(d, "hub") || !strcmp(d, "snd-usb-audio") ||
	       !strcmp(d, "xpad") || !strncmp(d, "xone", 4);
}

static inline int usbwd_kvm_driver_is_input(const char *d)
{
	return d && (!strcmp(d, "usbhid") || !strcmp(d, "xpad") || !strncmp(d, "xone", 4));
}

static inline int usbwd_kvm_guard(const char *hub, int hub_class, const usbwd_iface *ifs, int n, int *bad)
{
	if (bad) *bad = -1;
	if (!usbwd_port_syntax_ok(hub)) return USBWD_KVM_NOT_A_PORT;   // "usbN" (a root hub) fails here
	if (hub_class != 0x09) return USBWD_KVM_NOT_A_HUB;
	if (n > 64) return USBWD_KVM_TOO_BIG;
	int input = 0;
	for (int i = 0; i < n; i++)
	{
		if (!usbwd_port_under(ifs[i].name, hub)) continue;
		if (!usbwd_kvm_driver_ok(ifs[i].driver)) { if (bad) *bad = i; return USBWD_KVM_FOREIGN; }
		if (usbwd_kvm_driver_is_input(ifs[i].driver)) input++;
	}
	return input ? USBWD_KVM_OK : USBWD_KVM_NO_HID;
}

// ---- (D) rate limit for AUTOMATIC KVM actions (manual commands bypass it) ------------------------
struct usbwd_kvm_rl { uint32_t t[USBWD_KVM_MAX_IN_WINDOW]; uint8_t n; };

static inline int usbwd_kvm_rl_ok(const usbwd_kvm_rl *r, uint32_t now)
{
	uint32_t in_window = 0;
	for (int i = 0; i < r->n; i++)
	{
		uint32_t age = now - r->t[i];
		if (age < USBWD_KVM_MIN_GAP_MS) return 0;
		if (age < USBWD_KVM_WINDOW_MS) in_window++;
	}
	return in_window < USBWD_KVM_MAX_IN_WINDOW;
}

static inline void usbwd_kvm_rl_take(usbwd_kvm_rl *r, uint32_t now)
{
	if (r->n < USBWD_KVM_MAX_IN_WINDOW) { r->t[r->n++] = now; return; }
	int o = 0;
	for (int i = 1; i < r->n; i++) if ((uint32_t)(now - r->t[i]) > (uint32_t)(now - r->t[o])) o = i;
	r->t[o] = now;
}

// ---- (E) the kernel log (/dev/kmsg) ------------------------------------------------------------
enum { USBWD_K_NONE = 0, USBWD_K_OURS, USBWD_K_RESET, USBWD_K_NEW, USBWD_K_DISCONNECT, USBWD_K_IRQSTATUS,
       USBWD_K_RESUBMIT, USBWD_K_ENUMERR, USBWD_K_HUBERR, USBWD_K_DWC2, USBWD_K_HIDERR };

static inline const char *usbwd_kmsg_kind_name(int k)
{
	static const char *n[] = { "none", "ours", "reset", "new", "disconnect", "irq-status", "resubmit-failed",
	                           "enum-error", "hub-error", "dwc2", "hid-error" };
	return (k >= 0 && k <= USBWD_K_HIDERR) ? n[k] : "?";
}

struct usbwd_kparse { int kind; char port[32]; char devpath[32]; int status; };

static inline const char *usbwd_kmsg_text(const char *rec, uint32_t *ts_ms)
{
	const char *semi = rec ? strchr(rec, ';') : 0;
	if (!semi) return 0;
	if (ts_ms)
	{
		const char *c1 = strchr(rec, ',');
		const char *c2 = c1 ? strchr(c1 + 1, ',') : 0;
		uint64_t us = 0;
		if (c2) for (const char *p = c2 + 1; *p >= '0' && *p <= '9'; p++) us = us * 10 + (uint64_t)(*p - '0');
		*ts_ms = (uint32_t)(us / 1000u);
	}
	return semi + 1;
}

static inline int usbwd_kmsg_classify(const char *msg, usbwd_kparse *o)
{
	memset(o, 0, sizeof(*o));
	if (!msg) return o->kind = USBWD_K_NONE;
	size_t len = 0;
	while (msg[len] && msg[len] != '\n') len++;
	if (usbwd_starts(msg, "[usbwd]")) return o->kind = USBWD_K_OURS;

	const char *r = strstr(msg, "can't resubmit intr, ");
	if (r && (size_t)(r - msg) < len)
	{
		const char *a = r + strlen("can't resubmit intr, ");
		const char *slash = strstr(a, "/input");
		if (slash && (size_t)(slash - msg) < len)
		{
			const char *d = slash;
			while (d > a && d[-1] != '-') d--;
			size_t n = (size_t)(slash - d);
			if (n < sizeof(o->devpath)) { memcpy(o->devpath, d, n); o->devpath[n] = 0; }
		}
		const char *st = strstr(a, "status ");
		if (st && (size_t)(st - msg) < len) o->status = usbwd_atoi(st + 7);
		return o->kind = USBWD_K_RESUBMIT;
	}

	if (usbwd_starts(msg, "usb "))
	{
		const char *p = msg + 4;
		const char *colon = strstr(p, ": ");
		if (!colon || (size_t)(colon - msg) >= len) return o->kind = USBWD_K_NONE;
		size_t n = (size_t)(colon - p);
		if (n < sizeof(o->port)) { memcpy(o->port, p, n); o->port[n] = 0; }
		if (!usbwd_port_syntax_ok(o->port)) o->port[0] = 0;       // "usb1" (root hub), "1-1-port4"
		const char *t = colon + 2;
		const char *num = strstr(t, " USB device number ");
		int has_num = num && (size_t)(num - msg) < len;
		if (usbwd_starts(t, "reset ") && has_num) return o->kind = USBWD_K_RESET;
		if (usbwd_starts(t, "new ") && has_num) return o->kind = USBWD_K_NEW;
		if (usbwd_starts(t, "USB disconnect, device number ")) return o->kind = USBWD_K_DISCONNECT;
		if (usbwd_starts(t, "input irq status ")) { o->status = usbwd_atoi(t + 17); return o->kind = USBWD_K_IRQSTATUS; }
		static const char *enumerr[] = { "device descriptor read", "device not accepting address", "unable to enumerate",
		                                 "can't set config", "Cannot enable", "can't read configurations", "string descriptor 0 read error" };
		for (unsigned k = 0; k < sizeof(enumerr) / sizeof(enumerr[0]); k++)
		{
			const char *e = strstr(t, enumerr[k]);
			if (e && (size_t)(e - msg) < len) return o->kind = USBWD_K_ENUMERR;
		}
		return o->kind = USBWD_K_NONE;
	}
	if (usbwd_starts(msg, "dwc2 ")) return o->kind = USBWD_K_DWC2;
	if (usbwd_starts(msg, "hub "))
	{
		static const char *bad[] = { "error", "fail", "cannot", "Cannot", "unable", "over-current" };
		for (unsigned k = 0; k < sizeof(bad) / sizeof(bad[0]); k++)
		{
			const char *e = strstr(msg, bad[k]);
			if (e && (size_t)(e - msg) < len) return o->kind = USBWD_K_HUBERR;
		}
		return o->kind = USBWD_K_NONE;
	}
	// a HID driver about a USB HID device ("hid-generic 0003:04D9:A01B.0002: ...", "sony 0003:...")
	const char *hid = strstr(msg, " 0003:");
	if (hid && (size_t)(hid - msg) < len)
	{
		static const char *bad[] = { "error", "failed", "can't", "timeout" };
		for (unsigned k = 0; k < sizeof(bad) / sizeof(bad[0]); k++)
		{
			const char *e = strstr(msg, bad[k]);
			if (e && (size_t)(e - msg) < len) return o->kind = USBWD_K_HIDERR;
		}
	}
	return o->kind = USBWD_K_NONE;
}

// ---- (F) (5b) escalation on what the kernel reports ------------------------------------------
#define USBWD_KERR_SLOTS 8
struct usbwd_kerr_slot {
	char     port[32];
	uint32_t rst[USBWD_KRESET_COUNT]; uint8_t nrst;
	uint32_t irq[USBWD_KIRQ_COUNT];   uint8_t nirq;
	uint32_t last;
};
struct usbwd_kerr { usbwd_kerr_slot s[USBWD_KERR_SLOTS]; };

static inline usbwd_kerr_slot *usbwd_kerr_slot_for(usbwd_kerr *k, const char *port, uint32_t now)
{
	int freei = -1, lru = 0;
	for (int i = 0; i < USBWD_KERR_SLOTS; i++)
	{
		if (k->s[i].port[0] && !strcmp(k->s[i].port, port)) { k->s[i].last = now; return &k->s[i]; }
		if (!k->s[i].port[0] && freei < 0) freei = i;
		if ((uint32_t)(now - k->s[i].last) > (uint32_t)(now - k->s[lru].last)) lru = i;
	}
	int i = freei >= 0 ? freei : lru;
	memset(&k->s[i], 0, sizeof(k->s[i]));
	size_t n = strlen(port);
	if (n >= sizeof(k->s[i].port)) n = sizeof(k->s[i].port) - 1;
	memcpy(k->s[i].port, port, n);
	k->s[i].last = now;
	return &k->s[i];
}

static inline int usbwd_ring_burst(uint32_t *t, uint8_t *n, unsigned cap, uint32_t now, uint32_t win)
{
	if (*n < cap) t[(*n)++] = now;
	else { memmove(t, t + 1, (cap - 1) * sizeof(uint32_t)); t[cap - 1] = now; }
	if (*n == cap && (uint32_t)(now - t[0]) <= win) { *n = 0; return 1; }
	return 0;
}

static inline int usbwd_kerr_reset(usbwd_kerr *k, const char *port, uint32_t now)
{
	if (!port || !*port) return 0;
	usbwd_kerr_slot *s = usbwd_kerr_slot_for(k, port, now);
	return usbwd_ring_burst(s->rst, &s->nrst, USBWD_KRESET_COUNT, now, USBWD_KRESET_WINDOW_MS);
}

// "input irq status N received": usbhid got an unexpected URB status and resubmitted.
static inline int usbwd_kerr_irqstatus(usbwd_kerr *k, const char *port, uint32_t now)
{
	if (!port || !*port) return 0;
	usbwd_kerr_slot *s = usbwd_kerr_slot_for(k, port, now);
	return usbwd_ring_burst(s->irq, &s->nirq, USBWD_KIRQ_COUNT, now, USBWD_KIRQ_WINDOW_MS);
}

static inline int usbwd_kerr_resubmit_is_fatal(int status) { return status == -28; }

enum { USBWD_ST_PENDING = 0, USBWD_ST_DELIVERED, USBWD_ST_LOST_RELEASED, USBWD_ST_LOST_OVERWRITTEN,
       USBWD_ST_LOST_TIMEOUT, USBWD_ST_RELEASE, USBWD_ST_SAME };

static inline const char *usbwd_st_outcome_name(int o)
{
	static const char *n[] = { "pending", "delivered", "lost-released", "lost-overwritten", "lost-timeout", "release", "same" };
	return (o >= 0 && o <= USBWD_ST_SAME) ? n[o] : "?";
}

struct usbwd_strec {
	uint32_t seq;        // 1, 2, ... (0 = empty)
	uint32_t t;          // Main ms (CLOCK_MONOTONIC) of the write
	uint32_t kt;
	uint32_t code;       // the value written (USBWD_OSDKEY_UPSTROKE set = a release)
	char     src[12];    // input node of the source ("event3"), "-" = none
	char     port[20];   // its USB port ("1-1.4.2"), "" = none
	uint8_t  kbd;        // the source is a keyboard
	uint8_t  outcome;
	uint16_t gap_max;    // longest input-loop gap (ms) while it was pending
	uint32_t t_out;      // Main ms of the outcome
	uint32_t by;         // seq of the write that replaced it (0 = none)
};

struct usbwd_strace {
	usbwd_strec r[USBWD_ST_N];
	uint32_t seq;        // writes so far
	uint32_t pending;    // seq of the press waiting in the slot, 0 = none
};

struct usbwd_stjudge { int judged; int outcome; int kbd; uint32_t seq; };

static inline usbwd_strec *usbwd_st_rec(usbwd_strace *s, uint32_t seq)
{
	if (!seq || seq > s->seq || s->seq - seq >= USBWD_ST_N) return 0;
	usbwd_strec *r = &s->r[seq % USBWD_ST_N];
	return r->seq == seq ? r : 0;
}

static inline void usbwd_st_copy(char *dst, size_t n, const char *src)
{
	size_t k = 0;
	if (src) for (; src[k] && k + 1 < n; k++) dst[k] = src[k];
	dst[k] = 0;
}

static inline usbwd_stjudge usbwd_st_set(usbwd_strace *s, uint32_t code, const char *src, const char *port, int kbd,
                                         uint32_t kt, uint32_t now)
{
	usbwd_stjudge j = { 0, 0, 0, 0 };
	usbwd_strec *p = s->pending ? usbwd_st_rec(s, s->pending) : 0;
	if (s->pending && !p) s->pending = 0;               // fell out of the ring: forget it
	int same = p && code == p->code;                    // the slot does not change: the debounce goes on
	uint32_t seq = ++s->seq;
	usbwd_strec *r = &s->r[seq % USBWD_ST_N];
	memset(r, 0, sizeof(*r));
	r->seq = seq; r->t = now; r->kt = kt; r->code = code; r->kbd = (uint8_t)(kbd ? 1 : 0);
	usbwd_st_copy(r->src, sizeof(r->src), src && *src ? src : "-");
	usbwd_st_copy(r->port, sizeof(r->port), port);
	if (p && !same)
	{
		p->outcome = (uint8_t)((code == (p->code | USBWD_OSDKEY_UPSTROKE)) ? USBWD_ST_LOST_RELEASED : USBWD_ST_LOST_OVERWRITTEN);
		p->t_out = now;
		p->by = seq;
		j.judged = 1; j.outcome = p->outcome; j.kbd = p->kbd; j.seq = p->seq;
		s->pending = 0;
	}
	if (same) r->outcome = USBWD_ST_SAME;
	else if (code && !(code & USBWD_OSDKEY_UPSTROKE)) { r->outcome = USBWD_ST_PENDING; s->pending = seq; }
	else r->outcome = USBWD_ST_RELEASE;
	return j;
}

static inline usbwd_stjudge usbwd_st_got(usbwd_strace *s, uint32_t code, uint32_t now)
{
	usbwd_stjudge j = { 0, 0, 0, 0 };
	usbwd_strec *p = s->pending ? usbwd_st_rec(s, s->pending) : 0;
	if (!p || code != p->code) return j;
	p->outcome = USBWD_ST_DELIVERED;
	p->t_out = now;
	j.judged = 1; j.outcome = USBWD_ST_DELIVERED; j.kbd = p->kbd; j.seq = p->seq;
	s->pending = 0;
	return j;
}

// Every input round: the loop gap while a press waits, and the 1-s timeout.
static inline usbwd_stjudge usbwd_st_tick(usbwd_strace *s, uint32_t now, uint32_t gap)
{
	usbwd_stjudge j = { 0, 0, 0, 0 };
	usbwd_strec *p = s->pending ? usbwd_st_rec(s, s->pending) : 0;
	if (!p) { s->pending = 0; return j; }
	uint32_t g = gap > 65535u ? 65535u : gap;
	if (g > p->gap_max) p->gap_max = (uint16_t)g;
	if ((uint32_t)(now - p->t) >= USBWD_ST_TIMEOUT_MS)
	{
		p->outcome = USBWD_ST_LOST_TIMEOUT;
		p->t_out = now;
		j.judged = 1; j.outcome = USBWD_ST_LOST_TIMEOUT; j.kbd = p->kbd; j.seq = p->seq;
		s->pending = 0;
	}
	return j;
}

static inline int usbwd_st_is_lost(int outcome)
{
	return outcome == USBWD_ST_LOST_RELEASED || outcome == USBWD_ST_LOST_OVERWRITTEN || outcome == USBWD_ST_LOST_TIMEOUT;
}

enum { USBWD_LC_NONE = 0, USBWD_LC_BELOW, USBWD_LC_LATE, USBWD_LC_UI, USBWD_LC_OTHER, USBWD_LC_UNKNOWN };

static inline const char *usbwd_lc_name(int c)
{
	static const char *n[] = { "-", "BELOW (bunched before the Main: keyboard/KVM/USB)", "LATE (the Main read late)",
	                           "UI (the menu did not read)", "OTHER (another source wrote the slot)", "unknown" };
	return (c >= 0 && c <= USBWD_LC_UNKNOWN) ? n[c] : "?";
}

// Why was press `p` lost?  `by` = the write that replaced it (NULL when it is gone from the trace).
static inline int usbwd_st_class(const usbwd_strec *p, const usbwd_strec *by)
{
	if (p->outcome == USBWD_ST_LOST_TIMEOUT) return USBWD_LC_UI;
	if (p->outcome != USBWD_ST_LOST_RELEASED && p->outcome != USBWD_ST_LOST_OVERWRITTEN) return USBWD_LC_NONE;
	if (!by) return USBWD_LC_UNKNOWN;
	if ((int32_t)(by->t - p->t) >= (int32_t)USBWD_ST_UI_MS) return USBWD_LC_UI;   // it stood long enough
	if (strcmp(p->src, by->src)) return USBWD_LC_OTHER;
	if (!p->kt || !by->kt) return USBWD_LC_UNKNOWN;
	return ((int32_t)(by->kt - p->kt) < (int32_t)USBWD_ST_DEBOUNCE_MS) ? USBWD_LC_BELOW : USBWD_LC_LATE;
}

// ---- the loss detector: keyboard presses judged by the trace -> reopen -> kvm, and the verdict ----
enum { USBWD_LD_NONE = 0, USBWD_LD_REOPEN, USBWD_LD_KVM, USBWD_LD_FIXED_REOPEN, USBWD_LD_FIXED_KVM, USBWD_LD_GIVEUP,
       USBWD_LD_EXPIRED };

static inline const char *usbwd_ld_name(int a)
{
	static const char *n[] = { "none", "reopen", "kvm", "fixed-by-reopen", "fixed-by-kvm", "giveup", "expired" };
	return (a >= 0 && a <= USBWD_LD_EXPIRED) ? n[a] : "?";
}

struct usbwd_lossdet {
	uint32_t t[16];
	uint8_t  lost[16];
	uint8_t  n, head;
	uint8_t  stage;          // 0 watching, 1 after the reopen, 2 after the kvm, 3 cooling down
	uint8_t  waiting;
	uint32_t stage_t;        // when the current stage's action STARTED
	uint16_t post_n, post_lost;
	uint32_t judged, lost_total, incidents, fixed_reopen, fixed_kvm, gaveup, expired;
};

static inline void usbwd_ld_clear_window(usbwd_lossdet *d) { d->n = 0; d->head = 0; }

// One keyboard press judged by the trace (lost = 0 delivered, 1 lost).  Returns the action to take.
static inline int usbwd_ld_note(usbwd_lossdet *d, int lost, uint32_t now)
{
	d->judged++;
	if (lost) d->lost_total++;
	if (d->stage == 3) return USBWD_LD_NONE;
	if (d->stage == 1 || d->stage == 2)
	{
		if (d->waiting || (uint32_t)(now - d->stage_t) < USBWD_LD_SETTLE_MS) return USBWD_LD_NONE;
		d->post_n++;
		if (lost) d->post_lost++;
		if (d->post_n >= USBWD_LD_FIXED_N && d->post_lost * 100u <= USBWD_LD_FIXED_PCT * d->post_n)
		{
			int r = d->stage == 1 ? USBWD_LD_FIXED_REOPEN : USBWD_LD_FIXED_KVM;
			if (r == USBWD_LD_FIXED_REOPEN) d->fixed_reopen++; else d->fixed_kvm++;
			d->stage = 0;
			usbwd_ld_clear_window(d);
			return r;
		}
		if (d->post_lost >= USBWD_LD_MIN_LOST && d->post_lost * 100u >= USBWD_LD_MIN_PCT * d->post_n)
		{
			if (d->stage == 1)
			{
				d->stage = 2; d->waiting = 1; d->stage_t = now; d->post_n = 0; d->post_lost = 0;
				return USBWD_LD_KVM;
			}
			d->stage = 3; d->stage_t = now; d->gaveup++;
			return USBWD_LD_GIVEUP;
		}
		return USBWD_LD_NONE;
	}
	d->t[d->head] = now;
	d->lost[d->head] = (uint8_t)(lost ? 1 : 0);
	d->head = (uint8_t)((d->head + 1) % 16);
	if (d->n < 16) d->n++;
	uint32_t n = 0, l = 0;
	for (int i = 0; i < d->n; i++)
		if ((uint32_t)(now - d->t[i]) <= USBWD_LD_WIN_MS) { n++; l += d->lost[i]; }
	if (l >= USBWD_LD_MIN_LOST && l * 100u >= USBWD_LD_MIN_PCT * n)
	{
		d->stage = 1; d->waiting = 0; d->stage_t = now; d->post_n = 0; d->post_lost = 0; d->incidents++;
		usbwd_ld_clear_window(d);
		return USBWD_LD_REOPEN;
	}
	return USBWD_LD_NONE;
}

static inline void usbwd_ld_started(usbwd_lossdet *d, uint32_t now)
{
	if (d->stage == 2 && d->waiting) { d->waiting = 0; d->stage_t = now; d->post_n = 0; d->post_lost = 0; }
}

// Every tick: an action with no verdict for too long expires; the cool-down ends.
static inline int usbwd_ld_tick(usbwd_lossdet *d, uint32_t now)
{
	if ((d->stage == 1 || d->stage == 2) && (uint32_t)(now - d->stage_t) >= USBWD_LD_VERDICT_MS)
	{
		d->stage = 0; d->waiting = 0; d->expired++;
		usbwd_ld_clear_window(d);
		return USBWD_LD_EXPIRED;
	}
	if (d->stage == 3 && (uint32_t)(now - d->stage_t) >= USBWD_LD_COOLDOWN_MS) { d->stage = 0; usbwd_ld_clear_window(d); }
	return USBWD_LD_NONE;
}

struct usbwd_osdpath {
	uint8_t  delivered_any;
	uint32_t last_delivery;   // ms: menu_key_get() last returned a key, from any source
};

static inline void usbwd_osdpath_delivered(usbwd_osdpath *p, uint32_t now) { p->last_delivery = now; p->delivered_any = 1; }

struct usbwd_presence { uint32_t t[8]; uint8_t n, head; uint32_t last; uint8_t any; };

// One mouse report.  Stores at most one time per distinct second.
static inline void usbwd_presence_note(usbwd_presence *p, uint32_t now)
{
	if (p->any && now / 1000u == p->last / 1000u) return;
	p->any = 1;
	p->last = now;
	p->t[p->head] = now;
	p->head = (uint8_t)((p->head + 1) % 8);
	if (p->n < 8) p->n++;
}

// Distinct seconds with mouse activity strictly after `t0`.
static inline uint32_t usbwd_presence_since(const usbwd_presence *p, uint32_t t0)
{
	uint32_t c = 0;
	for (int i = 0; i < p->n; i++) if ((int32_t)(p->t[i] - t0) > 0) c++;
	return c;
}

static inline int usbwd_wiggle_verdict(int osd_visible, int kbd_used_in_session, uint32_t kbd_last_real,
                                       const usbwd_osdpath *op, const usbwd_presence *mouse, uint32_t now)
{
	if (!osd_visible || !kbd_used_in_session) return 0;
	if ((uint32_t)(now - kbd_last_real) < USBWD_SILENT_KBD_MS) return 0;
	if (op->delivered_any && (uint32_t)(now - op->last_delivery) < USBWD_SILENT_KBD_MS) return 0;
	return usbwd_presence_since(mouse, kbd_last_real) >= USBWD_WIGGLE_SECS;
}

static inline uint16_t usbwd_keylog_code(uint16_t code, int osd_visible)
{
	if (osd_visible) return code;
	if ((code >= 2 && code <= 13) || (code >= 16 && code <= 27) || (code >= 30 && code <= 41) ||
	    (code >= 43 && code <= 53) || code == 55 || code == 57 || (code >= 71 && code <= 83) || code == 86)
		return 0;
	return code;
}
