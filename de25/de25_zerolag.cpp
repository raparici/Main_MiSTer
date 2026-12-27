/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: the state machine of the Audio & Video page's Zero Lag row (de25_zerolag.h). */

/* Pure logic: the clock, the cfg write and the mode re-send come in through de25_zl_bind(), so it runs on a host
 * with a fake clock.
 */
#include <stdio.h>
#include "de25_zerolag.h"

static de25_zl_hooks_t zl_hooks;
static int      zl_value     = DE25_ZL_OFF;   /* in effect (under probation: the one tried)          */
static int      zl_sel       = DE25_ZL_OFF;   /* what the row shows / Apply would apply             */
static int      zl_prev      = DE25_ZL_OFF;   /* what a Cancel goes back to: the previous value in effect */
static int      zl_prob      = DE25_ZL_P_NONE;
static int      zl_confirmed = DE25_ZL_OFF;
static int      zl_page      = DE25_ZL_PG_NONE;
static int      zl_cursor    = 0;
static uint32_t zl_t_page    = 0;             /* the page (or its step) opened                       */
static uint32_t zl_t_count   = 0;
static uint32_t zl_deadline  = 0;
static int      zl_why       = DE25_ZL_WHY_NONE;
static int      zl_genlock   = 0;     /* the core reports Line Fit (DE25_ZL_CAP_GENLOCK) */
static int      zl_ini       = DE25_ZL_INI_NONE;   /* what MiSTer.ini decides (de25_zl_set_ini) */

static uint32_t zl_now(void)      { return zl_hooks.now_ms ? zl_hooks.now_ms() : 0; }
static void zl_persist(int v)     { if (zl_hooks.persist) zl_hooks.persist(v); }
static void zl_reapply(void)      { if (zl_hooks.reapply) zl_hooks.reapply(); }
static int  zl_after(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }   /* a at or after b, wrap-safe */

void de25_zl_bind(const de25_zl_hooks_t *hooks)
{
	if (hooks) zl_hooks = *hooks;
}

const char *de25_zl_value_name(int value)
{
	switch (value)
	{
	case DE25_ZL_LINEFIT: return DE25_ZL_VAL_LINEFIT;
	default:              return DE25_ZL_VAL_OFF;   /* the retired 1 / 2 are never in effect (de25_zl_load) */
	}
}

void de25_zl_set_core_caps(unsigned int uio_set_video_answer)
{
	zl_genlock = (uio_set_video_answer & DE25_ZL_CAP_GENLOCK) ? 1 : 0;
	if (!(zl_sel == DE25_ZL_OFF || (zl_sel == DE25_ZL_LINEFIT && zl_genlock))) zl_sel = zl_value;   /* a picked Genlock the core lost */
}

int de25_zl_has_genlock(void) { return zl_genlock; }

/* The OSD never overrides MiSTer.ini.  The ini decides by
   itself with vsync_adjust=2 (Genlock) or vsync_adjust=0 + vrr_mode 2..4 (upstream's VRR); on a core that reports
   Genlock the row is then disabled.  Without the core's bit the row is "n/a" anyway (that comes first). */
int de25_zl_ini_mode(int ini_vsync_adjust, int ini_vrr_mode)
{
	if (ini_vsync_adjust == 2) return DE25_ZL_INI_GENLOCK;
	if (ini_vsync_adjust == 0 && ini_vrr_mode >= 2 && ini_vrr_mode <= 4) return DE25_ZL_INI_VRR;
	return DE25_ZL_INI_NONE;   /* vrr_mode=1 finds no EDID on the DE25; vrr_mode with vsync_adjust=1 sends no bit 14 */
}

static int zl_ini_decides(void) { return zl_genlock && zl_ini != DE25_ZL_INI_NONE; }
int de25_zl_ini(void) { return zl_ini; }
int de25_zl_value_count(void) { return zl_genlock ? 2 : 1; }

/* The row offers OFF / Genlock only; without the core's
   bit only OFF.  With two values forward and back are the same step. */
int de25_zl_next(int value, int minus)
{
	(void)minus;
	if (!zl_genlock) return DE25_ZL_OFF;
	return value == DE25_ZL_LINEFIT ? DE25_ZL_OFF : DE25_ZL_LINEFIT;
}

static int zl_selectable(int v)
{
	return v == DE25_ZL_OFF || (v == DE25_ZL_LINEFIT && zl_genlock);
}

/* The row selects, Apply opens the WARNING page (Back by
   default), its Apply switches and opens the PROBATION page (Cancel by default); a Cancel of any kind goes back to the
   PREVIOUS value in effect (zl_prev), not blindly to Off.  The cfg is written only by a Keep or by applying Off. */
static void zl_start_probation(int v, int prev)
{
	zl_prev     = prev;
	zl_value    = v;
	zl_sel      = v;
	zl_prob     = DE25_ZL_P_WAIT;
	zl_deadline = 0;
	printf("DE25: " DE25_ZL_NAME " %s requested: waiting for native video, then %d s to keep it (else %s)\n",
	       de25_zl_value_name(v), DE25_ZL_PROBATION_MS / 1000, de25_zl_value_name(prev));
}

static void zl_close_page(void)
{
	zl_page   = DE25_ZL_PG_NONE;
	zl_cursor = 0;
}

/* Off for good: the row's Apply of Off, or a slot.  keep_cfg: the slot's stored value stays in the RAM cfg (a Genlock
   the core cannot do, de25_zl_load) */
static void zl_to_off_ex(int why, int keep_cfg)
{
	const int was = zl_value;
	zl_value     = DE25_ZL_OFF;
	zl_sel       = DE25_ZL_OFF;
	zl_prev      = DE25_ZL_OFF;
	zl_prob      = DE25_ZL_P_NONE;
	zl_confirmed = DE25_ZL_OFF;
	zl_why       = why;
	zl_close_page();
	if (!keep_cfg) zl_persist(DE25_ZL_OFF);
	zl_reapply();
	printf("DE25: " DE25_ZL_NAME " " DE25_ZL_VAL_OFF " (was %s; %s): back to the MiSTer.ini behaviour\n", de25_zl_value_name(was),
	       why == DE25_ZL_WHY_LOAD ? (keep_cfg ? "the loaded slot holds Genlock, which this core does not report" :
	                                             "the loaded slot holds OFF") : "applied on the row");
}

static void zl_to_off(int why) { zl_to_off_ex(why, 0); }

/* the probation ends without a Keep: the previous value is in effect again.  The cfg is not touched: it still holds
   the previous value (the row never wrote the tried one; a boot / Load probation wrote Off, and its previous is Off). */
static int zl_cancel(int why)
{
	const int was = zl_value;
	zl_value     = zl_prev;
	zl_sel       = zl_prev;
	zl_confirmed = zl_prev;
	zl_prob      = DE25_ZL_P_NONE;
	zl_why       = why;
	zl_close_page();
	zl_reapply();
	printf("DE25: " DE25_ZL_NAME " %s (was %s; %s)\n", de25_zl_value_name(zl_value), de25_zl_value_name(was),
	       why == DE25_ZL_WHY_TIMEOUT ? "not kept in time" : why == DE25_ZL_WHY_KEY ? "another key" :
	       why == DE25_ZL_WHY_INI ? "MiSTer.ini decides" : "Cancel");
	return DE25_ZL_R_CANCELLED;
}

int de25_zl_selected(void) { return zl_sel; }

void de25_zl_row_cycle(int minus)
{
	if (zl_page != DE25_ZL_PG_NONE || zl_prob != DE25_ZL_P_NONE || !zl_genlock) return;   /* "n/a": unchangeable */
	if (zl_ini_decides()) return;               /* "Genlock (ini)" / "VRR (ini)": disabled */
	zl_sel = de25_zl_next(zl_sel, minus);       /* OFF <-> Genlock; nothing is switched */
}

void de25_zl_row_reset(void)
{
	if (zl_page == DE25_ZL_PG_NONE) zl_sel = zl_value;
}

int de25_zl_apply_shown(void)
{
	return zl_page == DE25_ZL_PG_NONE && zl_prob == DE25_ZL_P_NONE && zl_sel != zl_value && zl_selectable(zl_sel);
	/* no Apply row while the ini decides follows from the pick: the row does not cycle then and
	   de25_zl_set_ini() resets the pick to the value in effect */
}

int de25_zl_apply(void)
{
	if (!de25_zl_apply_shown()) return DE25_ZL_R_NONE;
	if (zl_sel == DE25_ZL_OFF)
	{
		zl_to_off(DE25_ZL_WHY_ROW);                /* the ini's own behaviour: no warning, no probation */
		return DE25_ZL_R_DONE;
	}
	zl_page   = DE25_ZL_PG_WARN;
	zl_cursor = 0;                                 /* Back */
	zl_t_page = zl_now();
	return DE25_ZL_R_PAGE;
}

int de25_zl_page(void)   { return zl_page; }
int de25_zl_cursor(void) { return zl_cursor; }
int de25_zl_prev(void)   { return zl_prev; }

/* an Enter inside the guard after the page (or its step) opened, or after the picture appeared, is not the user's
   answer: a held key, or a bounce of the press that opened it */
static int zl_enter_early(void)
{
	const uint32_t now = zl_now();
	uint32_t since = zl_t_page;
	if (zl_page == DE25_ZL_PG_TRY && zl_prob == DE25_ZL_P_COUNTING && zl_after(zl_t_count, since)) since = zl_t_count;
	return !zl_after(now, since + DE25_ZL_GUARD_MS);
}

int de25_zl_page_key(int key)
{
	if (zl_page == DE25_ZL_PG_WARN)
	{
		if (key == DE25_ZL_K_UP || key == DE25_ZL_K_DOWN) { zl_cursor ^= 1; return DE25_ZL_R_MOVED; }
		if (key == DE25_ZL_K_ENTER && zl_enter_early()) return DE25_ZL_R_NONE;
		if (key == DE25_ZL_K_ENTER && zl_cursor == 1)
		{
			zl_start_probation(zl_sel, zl_value);  /* switched: the previous value is the one in effect now */
			zl_page   = DE25_ZL_PG_TRY;
			zl_cursor = 0;                         /* Cancel */
			zl_t_page = zl_now();
			zl_reapply();
			return DE25_ZL_R_SWITCHED;
		}
		zl_close_page();                           /* Back, or any other key: nothing applied */
		zl_sel = zl_value;
		return DE25_ZL_R_BACK;
	}
	if (zl_page == DE25_ZL_PG_TRY && zl_prob != DE25_ZL_P_NONE)
	{
		if (key == DE25_ZL_K_UP || key == DE25_ZL_K_DOWN) { zl_cursor ^= 1; return DE25_ZL_R_MOVED; }
		if (key != DE25_ZL_K_ENTER) return zl_cancel(DE25_ZL_WHY_KEY);
		if (zl_enter_early()) return DE25_ZL_R_NONE;
		if (zl_cursor == 0) return zl_cancel(DE25_ZL_WHY_CANCEL);
		if (zl_prob != DE25_ZL_P_COUNTING) return DE25_ZL_R_NONE;   /* nothing on screen to keep yet */
		zl_prob      = DE25_ZL_P_NONE;
		zl_confirmed = zl_value;
		zl_sel       = zl_value;
		zl_close_page();
		zl_persist(zl_value);
		printf("DE25: " DE25_ZL_NAME " %s kept\n", de25_zl_value_name(zl_value));
		return DE25_ZL_R_KEPT;
	}
	return DE25_ZL_R_NONE;
}

void de25_zl_load(int stored)
{
	if (stored == DE25_ZL_RETIRED_1 || stored == DE25_ZL_RETIRED_2)
	{
		/* a code the row no longer offers: it loads as OFF and the RAM cfg is rewritten to OFF now, so the next
		   Save stores 0 and an older Main does not find it again. */
		printf("DE25: " DE25_ZL_NAME " the slot holds the retired code %d: " DE25_ZL_VAL_OFF " (stored as " DE25_ZL_VAL_OFF " at the next Save)\n", stored);
		zl_persist(DE25_ZL_OFF);
		if (zl_value != DE25_ZL_OFF || zl_prob != DE25_ZL_P_NONE) zl_to_off(DE25_ZL_WHY_LOAD);
		zl_sel = zl_value;
		return;
	}
	if (!zl_selectable(stored))
	{
		/* 3 (Genlock) on a core without DE25_ZL_CAP_GENLOCK acts as Off
		   and the row shows Off -- but the slot's value is NOT rewritten: the RAM cfg keeps the 3, so a Save (of anything
		   else) stores it unchanged and the slot gets Genlock back on a core that reports it.  As with MiSTer.ini's keys
		   (never rewritten, the row says what is in effect), only the user's own choice on the row changes it.  Nothing
		   unconfirmed can be saved this way: a stored 3 was confirmed (on a Genlock core) before it was saved. */
		printf("DE25: " DE25_ZL_NAME " the slot holds Genlock; this core does not report it: Off (the slot keeps it)\n");
		if (zl_value != DE25_ZL_OFF || zl_prob != DE25_ZL_P_NONE) zl_to_off_ex(DE25_ZL_WHY_LOAD, 1);
		zl_sel = zl_value;
		return;
	}
	if (stored == DE25_ZL_LINEFIT && zl_ini_decides())
	{
		/* MiSTer.ini decides (its Genlock or its VRR): the ini wins, the row is disabled and no boot confirm runs.
		   The slot's 3 is kept in the RAM cfg (not rewritten), as on a core without the bit: the user's confirmed
		   choice is not erased silently, and a later Main run whose ini decides nothing asks its boot confirm again
		   (Cancel by default). */
		printf("DE25: " DE25_ZL_NAME " the slot holds Genlock; MiSTer.ini decides (%s): no confirm, the row disabled (the slot keeps it)\n",
		       zl_ini == DE25_ZL_INI_VRR ? "VRR" : "vsync_adjust=2");
		if (zl_value != DE25_ZL_OFF || zl_prob != DE25_ZL_P_NONE) zl_to_off_ex(DE25_ZL_WHY_LOAD, 1);
		zl_sel = zl_value;
		return;
	}
	if (stored == DE25_ZL_OFF)
	{
		if (zl_value != DE25_ZL_OFF || zl_prob != DE25_ZL_P_NONE) zl_to_off(DE25_ZL_WHY_LOAD);
		zl_sel = zl_value;
		return;
	}
	if (stored == zl_confirmed && zl_prob == DE25_ZL_P_NONE)
	{
		/* kept in this Main run already: no second prompt */
		if (zl_value != stored) { zl_value = stored; zl_reapply(); }
		zl_sel = zl_value;
		return;
	}
	/* the boot (or a Load) brings a Genlock nobody kept in this Main run: the same probation, Cancel by
	   default, back to Off (the RAM cfg holds Off until the Keep, so nothing unkept can be saved). */
	zl_persist(DE25_ZL_OFF);
	zl_close_page();                               /* the hook opens the PROBATION page when the count starts */
	zl_start_probation(stored, DE25_ZL_OFF);
	zl_reapply();
}

void de25_zl_on_mode_set(int native_out)
{
	const uint32_t now = zl_now();
	if (zl_prob == DE25_ZL_P_WAIT && native_out)
	{
		zl_prob     = DE25_ZL_P_COUNTING;
		zl_t_count  = now;
		zl_deadline = now + DE25_ZL_PROBATION_MS;
		printf("DE25: " DE25_ZL_NAME " %s on screen: %d s to keep it\n", de25_zl_value_name(zl_value), DE25_ZL_PROBATION_MS / 1000);
	}
	else if (zl_prob == DE25_ZL_P_COUNTING && !native_out)
	{
		zl_prob = DE25_ZL_P_WAIT;   /* RTG on screen: paused; it restarts at the full time on native video */
		printf("DE25: " DE25_ZL_NAME " %s: countdown paused (no native output)\n", de25_zl_value_name(zl_value));
	}
}

void de25_zl_page_shown(void)
{
	const uint32_t now = zl_now();
	if (zl_prob == DE25_ZL_P_NONE) return;
	if (zl_page != DE25_ZL_PG_TRY)
	{
		zl_page   = DE25_ZL_PG_TRY;                /* the boot's page, taken by the hook */
		zl_cursor = 0;                             /* Cancel */
	}
	zl_t_page = now;
	/* the 15 s count after the page appears too, so the reading time is never eaten by a late draw */
	if (zl_prob == DE25_ZL_P_COUNTING && !zl_after(zl_deadline, now + DE25_ZL_PROBATION_MS))
		zl_deadline = now + DE25_ZL_PROBATION_MS;
}

int de25_zl_tick(void)
{
	if (zl_prob != DE25_ZL_P_COUNTING) return 0;
	if (!zl_after(zl_now(), zl_deadline)) return 0;
	zl_cancel(DE25_ZL_WHY_TIMEOUT);
	return 1;
}

int de25_zl_value(void)       { return zl_value; }
int de25_zl_probation(void)   { return zl_prob; }
int de25_zl_confirmed(void)   { return zl_confirmed; }
int de25_zl_last_revert(void) { return zl_why; }

int de25_zl_seconds_left(void)
{
	if (zl_prob != DE25_ZL_P_COUNTING) return DE25_ZL_PROBATION_MS / 1000;
	const uint32_t now = zl_now();
	if (zl_after(now, zl_deadline)) return 0;
	return (int)((zl_deadline - now + 999) / 1000);
}

/* The ini first: its vsync_adjust=2 runs as 1 (Genlock + bit 13 on a core that reports it, else exactly
   vsync_adjust=1) and its VRR as upstream, whatever the row holds; the row's Genlock acts only while the ini decides
   nothing (vsync_adjust 1, no SPD).  The ini's keys come in as arguments, so the wire follows MiSTer.ini even before
   de25_zl_set_ini() is told. */
static int zl_row_genlock(int ini_vsync_adjust, int ini_vrr_mode)
{
	return zl_value == DE25_ZL_LINEFIT && zl_genlock && de25_zl_ini_mode(ini_vsync_adjust, ini_vrr_mode) == DE25_ZL_INI_NONE;
}

int de25_zl_eff_vsync_adjust(int ini_vsync_adjust, int ini_vrr_mode)
{
	if (zl_row_genlock(ini_vsync_adjust, ini_vrr_mode)) return 1;   /* the row's Genlock: the matched raster */
	return ini_vsync_adjust == 2 ? 1 : ini_vsync_adjust;
}

int de25_zl_eff_vrr_mode(int ini_vrr_mode, int ini_vsync_adjust, int ini_genlock)
{
	return (zl_row_genlock(ini_vsync_adjust, ini_vrr_mode) || ini_genlock) ? 0 : ini_vrr_mode;  /* Genlock: no SPD */
}

int de25_zl_ini_genlock(int ini_vsync_adjust)
{
	return ini_vsync_adjust == 2;
}

int de25_zl_genlock_wanted(int ini_vsync_adjust, int ini_vrr_mode)
{
	return de25_zl_ini_genlock(ini_vsync_adjust) || zl_row_genlock(ini_vsync_adjust, ini_vrr_mode);
}

unsigned int de25_zl_word0_req(int de25_vrr, int genlock_ok)
{
	if (de25_vrr) return DE25_ZL_W0_VRR;                    /* bit 14 (the ini's VRR); never together with bit 13 */
	if (genlock_ok) return DE25_ZL_W0_GENLOCK;             /* bit 13 (Genlock); video.cpp gates it on core_has_genlock() */
	return 0;
}

const char *de25_zl_row_text(int value, int ini_vsync_adjust, int ini_vrr_mode, int direct_video)
{
	if (direct_video) return DE25_ZL_VAL_DV;
	if (!zl_genlock) return DE25_ZL_VAL_NA;     /* the row offers nothing on this core */
	/* the ini decides: the row says so and is disabled (video_zerolag_row_text locks it, not greyed) */
	const int ini = de25_zl_ini_mode(ini_vsync_adjust, ini_vrr_mode);
	if (ini == DE25_ZL_INI_GENLOCK) return DE25_ZL_VAL_INI_GENLOCK;
	if (ini == DE25_ZL_INI_VRR) return DE25_ZL_VAL_INI_VRR;
	return de25_zl_value_name(value);
}

/* The ini decides from now on (a slot load, the boot, or a per-mode section's keys): a trial in progress ends
   (back to the previous value, the cfg untouched), an open page closes, and the pick is the value in effect again. */
void de25_zl_set_ini(int ini_mode)
{
	zl_ini = ini_mode;
	if (!zl_ini_decides()) return;
	if (zl_prob != DE25_ZL_P_NONE) zl_cancel(DE25_ZL_WHY_INI);
	else if (zl_page != DE25_ZL_PG_NONE) zl_close_page();
	zl_sel = zl_value;
}
