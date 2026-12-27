/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: the Audio & Video page's Zero Lag row, which tries Genlock with a timed confirm. */

/* The OSD never overrides MiSTer.ini.  The precedence:
 *   Direct Video                    -> everything off, as upstream; the row reads "n/a (DV)", greyed;
 *   a core without the Genlock bit  -> the row reads "n/a", greyed; the ini rules (vsync_adjust=2 runs as 1);
 *   the ini's Genlock or VRR        -> the ini, exactly: vsync_adjust=2 on a core that reports DE25_ZL_CAP_GENLOCK,
 *                                      or vrr_mode 2..4 with vsync_adjust=0 (upstream's VRR); the row reads
 *                                      "Genlock (ini)" / "VRR (ini)", locked: drawn normal, its keys do nothing,
 *                                      no Apply row, no boot confirm;
 *   the row (the ini sets neither)  -> OFF = the ini's own keys; Genlock (Line Fit, code 3) = UIO_SET_VIDEO word 0
 *                                      bit 13, never with bit 14, effective vsync_adjust 1, no SPD.
 * The row only selects.  When the selection differs from the value in effect an " Apply" row appears below it;
 * Enter on it opens the WARNING step (Back / Apply, the cursor on Back), then the PROBATION step (the mode is
 * switched; Cancel / Keep, the cursor on Cancel).  The count runs once native video is sent (paused while RTG is on
 * screen); the timeout, Cancel or any key other than up / down / Enter go back to the previous value at once.  Only a
 * kept value reaches the cfg (ext_cfg[26:25]); a saved Genlock asks the same probation at boot.  The logic is pure
 * (no MiSTer headers, an injected clock).
 */
#ifndef DE25_ZEROLAG_H
#define DE25_ZEROLAG_H

#include <stdint.h>

/* The row's strings: the one place.  The row uses the short label form " Zero Lag: " (11 glyphs, like " Host
   Speed: ") + up to DE25_ZL_ROW_VALUE_MAX glyphs, in the 29-glyph OSD row.  ON / OFF in capitals. */
#define DE25_ZL_NAME            "Zero Lag"                 /* the page title, the log's name                         */
#define DE25_ZL_ROW_LABEL       " " DE25_ZL_NAME ": "       /* the Audio & Video row: " Zero Lag: "                  */
#define DE25_ZL_VAL_OFF         "OFF"
#define DE25_ZL_VAL_LINEFIT     "Genlock"                  /* Line Fit: offered only on a core with the cap bit */
#define DE25_ZL_VAL_INI_GENLOCK DE25_ZL_VAL_LINEFIT " (ini)"  /* the ini's vsync_adjust=2 on a Genlock core: disabled */
#define DE25_ZL_VAL_INI_VRR     "VRR (ini)"                /* the ini's vsync_adjust=0 + vrr_mode 2..4: disabled */
#define DE25_ZL_VAL_NA          "n/a"                      /* a core without DE25_ZL_CAP_GENLOCK: greyed, unchangeable */
#define DE25_ZL_VAL_DV          "n/a (DV)"
#define DE25_ZL_APPLY_ROW       " Apply"                   /* the Audio & Video row under Zero Lag, while selected != in effect */
/* the WARNING page (before switching): "<mode>: your display must support it; if the picture is lost it returns in
   15 s", split to the OSD width */
#define DE25_ZL_WARN1_FMT       " %s: your display"        /* the selected value                                    */
#define DE25_ZL_WARN2           " must support it; if the"
#define DE25_ZL_WARN3           " picture is lost it returns"
#define DE25_ZL_WARN4_FMT       " in %d s."                /* DE25_ZL_PROBATION_MS / 1000                           */
#define DE25_ZL_ITEM_BACK       " Back"                    /* DEFAULT: nothing applied                              */
#define DE25_ZL_ITEM_APPLY      " Apply"
/* the PROBATION page (switched) */
#define DE25_ZL_TRY_FMT         " Keep %s?"                /* the value under probation                             */
#define DE25_ZL_TRY_COUNT_FMT   " Back to %s in %2d s"     /* the previous value in effect, the countdown            */
#define DE25_ZL_TRY_OTHER       " Any other key: Cancel"
#define DE25_ZL_ASK_PAUSED      " Paused: RTG on screen"   /* the countdown waits for native video                  */
#define DE25_ZL_ASK_WAIT        " Waiting for the picture"  /* requested, not yet sent                             */
#define DE25_ZL_ITEM_CANCEL     " Cancel"                  /* DEFAULT: back to the previous value at once           */
#define DE25_ZL_ITEM_KEEP       " Keep"
#define DE25_ZL_DONE_KEPT_FMT   DE25_ZL_NAME ": %s kept"   /* Info() after the page                                 */
#define DE25_ZL_DONE_BACK_FMT   DE25_ZL_NAME ": %s"        /* after Cancel / timeout: the value in effect again     */
#define DE25_ZL_ROW_VALUE_MAX   18

/* values: ext_cfg[26:25] codes.  3 = Line Fit ("Genlock"): selectable, and loadable from a slot, only while
   the core reports DE25_ZL_CAP_GENLOCK; otherwise a stored 3 acts as Off and stays stored (de25_zl_load), so a
   saved Genlock is Genlock again on a core that reports it.  1 and 2 are retired: they load as Off and the RAM cfg
   is rewritten to Off at once.  Never written again. */
enum
{
	DE25_ZL_OFF       = 0,
	DE25_ZL_RETIRED_1 = 1,    /* retired: loads as Off, rewritten                                         */
	DE25_ZL_RETIRED_2 = 2,    /* retired: loads as Off, rewritten                                 */
	DE25_ZL_LINEFIT   = 3,
};
#define DE25_ZL_CAP_GENLOCK  0x0004u      /* the core's UIO_SET_VIDEO answer: bit 2 = it implements Line Fit  */
#define DE25_ZL_W0_VRR       0x4000u      /* UIO_SET_VIDEO word 0 bit 14: VRR (the ini's only)               */
#define DE25_ZL_W0_GENLOCK   0x2000u      /* UIO_SET_VIDEO word 0 bit 13: Genlock; never with bit 14        */
#define DE25_ZL_PROBATION_MS 15000
#define DE25_ZL_GUARD_MS     500          /* an Enter within 0.5 s of the page opening (or of the picture) is ignored  */

/* probation states */
enum
{
	DE25_ZL_P_NONE     = 0,   /* nothing to confirm                                                              */
	DE25_ZL_P_WAIT     = 1,   /* requested; not yet sent natively (or RTG on screen): the countdown is paused     */
	DE25_ZL_P_COUNTING = 2,   /* sent natively: the confirm page is due, the countdown runs                       */
};

/* why a revert happened (the log) */
enum
{
	DE25_ZL_WHY_NONE = 0,
	DE25_ZL_WHY_TIMEOUT,
	DE25_ZL_WHY_KEY,      /* a key other than up / down / Enter on the probation page                               */
	DE25_ZL_WHY_ROW,      /* the user applied Off on the row                                                       */
	DE25_ZL_WHY_LOAD,     /* a loaded slot holds Off (or a retired 1 / 2, or a Genlock the core cannot do)          */
	DE25_ZL_WHY_CANCEL,   /* Enter on Cancel                                                                       */
	DE25_ZL_WHY_INI,      /* MiSTer.ini decides now (a per-mode section): a trial ends, the row is disabled */
};

/* what MiSTer.ini decides by itself (de25_zl_ini_mode) */
enum
{
	DE25_ZL_INI_NONE    = 0,  /* the ini sets neither: the row offers OFF / Genlock                                 */
	DE25_ZL_INI_GENLOCK = 1,  /* vsync_adjust=2 (Genlock on a core that reports it)                                 */
	DE25_ZL_INI_VRR     = 2,  /* vsync_adjust=0 + vrr_mode 2..4 (upstream's VRR)                                    */
};

/* the page (one OSD page, two steps) */
enum
{
	DE25_ZL_PG_NONE = 0,
	DE25_ZL_PG_WARN = 1,      /* before switching: Back (default) / Apply                                          */
	DE25_ZL_PG_TRY  = 2,      /* switched, under probation: Cancel (default) / Keep                                */
};
/* the page's keys */
enum
{
	DE25_ZL_K_UP = 1,
	DE25_ZL_K_DOWN,
	DE25_ZL_K_ENTER,
	DE25_ZL_K_OTHER,          /* any other key PRESS, or the OSD / back hold                                      */
};
/* what a key (or de25_zl_apply / de25_zl_tick) did */
enum
{
	DE25_ZL_R_NONE = 0,       /* ignored                                                                           */
	DE25_ZL_R_MOVED,          /* the cursor moved: redraw                                                          */
	DE25_ZL_R_PAGE,           /* de25_zl_apply: the WARNING page is open                                           */
	DE25_ZL_R_SWITCHED,       /* Apply on the WARNING page: switched, the PROBATION page is up                     */
	DE25_ZL_R_BACK,           /* Back: closed, nothing applied                                                     */
	DE25_ZL_R_KEPT,           /* Keep: confirmed and persisted                                                     */
	DE25_ZL_R_CANCELLED,      /* Cancel / timeout / other key: the previous value is in effect again               */
	DE25_ZL_R_DONE,           /* de25_zl_apply of Off: applied at once, no page                                    */
};

typedef struct
{
	uint32_t (*now_ms)(void);       /* a monotonic millisecond clock                                                */
	void (*persist)(int value);     /* write the value into the RAM cfg (ext_cfg[26:25]); only called for a CONFIRMED
	                                   Genlock, or for Off                                                           */
	void (*reapply)(void);          /* re-send the video mode so the new effective value goes out                   */
} de25_zl_hooks_t;

void de25_zl_bind(const de25_zl_hooks_t *hooks);

/* the core's capabilities: the word it answers to UIO_SET_VIDEO.  With DE25_ZL_CAP_GENLOCK the row offers
   OFF / Genlock; without it the row is "n/a" (only OFF, unchangeable). */
void de25_zl_set_core_caps(unsigned int uio_set_video_answer);
int  de25_zl_has_genlock(void);
int  de25_zl_value_count(void);           /* 2 with Genlock (OFF / Genlock), else 1 (OFF only)                     */
int  de25_zl_next(int value, int minus);  /* the row's next value (Enter / + forward, - back), over the offered ones */

/* the row (it only selects) */
int  de25_zl_selected(void);              /* what the row shows: the value in effect, or the one picked to apply   */
void de25_zl_row_cycle(int minus);        /* Enter / + forward, - back, over the offered values; nothing switches  */
void de25_zl_row_reset(void);             /* leaving the page: the selection is the value in effect again          */
int  de25_zl_apply_shown(void);           /* 1 = the " Apply" row is drawn (selected != in effect, no page, no probation) */
int  de25_zl_apply(void);                 /* Enter on Apply: DE25_ZL_R_PAGE (the WARNING page), DE25_ZL_R_DONE (Off), or NONE */

/* the page */
int  de25_zl_page(void);                  /* DE25_ZL_PG_*                                                          */
int  de25_zl_cursor(void);                /* 0 = the safe item (Back / Cancel, the default), 1 = Apply / Keep         */
int  de25_zl_page_key(int key);           /* a key PRESS on the page (DE25_ZL_K_*): DE25_ZL_R_*                     */
int  de25_zl_prev(void);                  /* the value a Cancel goes back to                                        */

/* inputs */
void de25_zl_load(int stored);            /* a slot was applied (boot or Load): its stored code (1 / 2: retired)  */
void de25_zl_on_mode_set(int native_out); /* video_set_mode on BigMig: 1 = word-0 bit 14 or 13 went out natively */
void de25_zl_page_shown(void);            /* the PROBATION page appeared (the boot's, taken by the hook): cursor on Cancel */
int  de25_zl_tick(void);                  /* the timeout: 1 = it went back to the previous value now               */

/* state */
int  de25_zl_value(void);                 /* the value in effect (under probation: the one tried): 0 or 3          */
int  de25_zl_probation(void);             /* DE25_ZL_P_*                                                           */
int  de25_zl_seconds_left(void);          /* while counting; 15 while waiting                                      */
int  de25_zl_confirmed(void);             /* the value confirmed in this Main run (0 = none)                        */
int  de25_zl_last_revert(void);           /* DE25_ZL_WHY_* of the last revert                                       */

/* MiSTer.ini's own decision (pure): DE25_ZL_INI_GENLOCK for vsync_adjust=2, DE25_ZL_INI_VRR for
   vsync_adjust=0 + vrr_mode 2..4, else DE25_ZL_INI_NONE.  On a core without DE25_ZL_CAP_GENLOCK the row is "n/a" first. */
int  de25_zl_ini_mode(int ini_vsync_adjust, int ini_vrr_mode);
/* tell the module what the ini decides (video_zerolag_ini_sync); while it decides (on a Genlock core) the row
   is disabled: no cycle, no Apply, no boot confirm; a trial or an open page ends (DE25_ZL_WHY_INI). */
void de25_zl_set_ini(int ini_mode);
int  de25_zl_ini(void);
/* the effective ini keys on BigMig (video.cpp calls these only on BigMig, not under Direct Video): the row's Genlock
   (on a core that reports it, only while the ini decides nothing) -> vsync_adjust 1 / vrr_mode 0; else the ini's, with
   vsync_adjust=2 -> 1 (on a Genlock core that is the ini's Genlock; without the bit, exactly vsync_adjust=1).
   The ini's VRR is never overridden: the row's Genlock does not touch it. */
int  de25_zl_eff_vsync_adjust(int ini_vsync_adjust, int ini_vrr_mode);
/* ini_genlock: video.cpp's "the ini's vsync_adjust=2 on a core that reports Genlock" (then no SPD) */
int  de25_zl_eff_vrr_mode(int ini_vrr_mode, int ini_vsync_adjust, int ini_genlock);
/* 1 = Genlock is wanted: the ini's vsync_adjust=2, or the row's (kept or on trial, on a core the module saw report it,
   the ini deciding nothing).  video.cpp sends it only when core_has_genlock() too (the core's own answer, read there:
   the ini path does not wait for the module to be told the caps); without the bit the ini's 2 is exactly vsync_adjust=1. */
int  de25_zl_genlock_wanted(int ini_vsync_adjust, int ini_vrr_mode);
/* 1 = the ini's vsync_adjust=2 (it is the ini's Genlock where the core reports it, whatever the row holds) */
int  de25_zl_ini_genlock(int ini_vsync_adjust);

/* the request bits of UIO_SET_VIDEO word 0 (video.cpp ORs them in): DE25_ZL_W0_VRR when de25_vrr (the ini's VRR);
   else DE25_ZL_W0_GENLOCK when genlock_ok (video.cpp: de25_zl_genlock_wanted(), core_has_genlock(), effective
   vsync_adjust 1, BigMig, not the menu, not the RTG output); else 0.  Never both. */
unsigned int de25_zl_word0_req(int de25_vrr, int genlock_ok);

/* names */
const char *de25_zl_value_name(int value);
/* the row's value text: "n/a (DV)" under Direct Video; "n/a" without the core's bit; "Genlock (ini)" / "VRR (ini)"
   when the ini decides (the row disabled); else the value */
const char *de25_zl_row_text(int value, int ini_vsync_adjust, int ini_vrr_mode, int direct_video);

/* implemented in video.cpp (DE25): the glue that reads MiSTer.ini's cfg and the core */
unsigned int core_video_caps(void);       /* the core's answer to UIO_SET_VIDEO (cached once per Main run)           */
int  core_has_genlock(void);              /* core_video_caps() & DE25_ZL_CAP_GENLOCK                                */
void video_zerolag_reapply(void);
/* greyed: DV or no bit 2 (genuinely unavailable).  locked: the row accepts no change -- greyed, or the ini
   decides (then locked but not greyed, the FastRAM idiom) */
const char *video_zerolag_row_text(int *greyed, int *locked);
void video_zerolag_ini_sync(void);        /* de25_zl_set_ini(de25_zl_ini_mode(MiSTer.ini's keys))           */
int  video_zerolag_rtg(void);              /* 1 while the RTG output is on screen (no native video) */

#endif
