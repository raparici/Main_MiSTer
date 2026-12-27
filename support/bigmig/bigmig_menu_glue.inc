/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD glue menu.cpp includes (its static state reached by the BigMig pages). */

extern unsigned char drives;

#define HELPTEXT_BIGMIG_DRIVES  (HELPTEXT_CLEAR + 1)
#define HELPTEXT_BIGMIG_SYSTEM  (HELPTEXT_CLEAR + 2)
#define HELPTEXT_BIGMIG_EMU68   (HELPTEXT_CLEAR + 3)
static_assert((int)(sizeof(helptexts) / sizeof(helptexts[0])) == HELPTEXT_BIGMIG_EMU68 + 1,
              "helptexts[] must end with BigMig's three pages: if upstream appended an "
              "enumerator after HELPTEXT_CLEAR, BigMig's indices now collide with it");
static_assert((int)(sizeof(helptext_timeouts) / sizeof(helptext_timeouts[0]))
              == HELPTEXT_BIGMIG_EMU68 + 1,
              "helptext_timeouts[] must be as long as helptexts[]");

static uint32_t update_timer = 0;
#ifndef BIGMIG_DE25
static char update_map_pick = 0;
static char update_map_ran = 0;
static int  update_d_done = 0;
static const char update_d_done_text[] = "guest disk delivered; the update is still pending";
#endif

#define MSGQ_MAX  6
#define MSGQ_TEXT 64
struct msgq_entry { char text[MSGQ_TEXT]; int timeout; };
static struct msgq_entry msgq[MSGQ_MAX];
static int msgq_head = 0, msgq_count = 0;

/* pop the next queued message into a caller buffer; returns 0 when empty */
static int msgq_pop(char *out, int outsz, int *timeout)
{
	if (msgq_count <= 0) return 0;
	strncpy(out, msgq[msgq_head].text, outsz - 1);
	out[outsz - 1] = 0;
	*timeout = msgq[msgq_head].timeout;
	msgq_head = (msgq_head + 1) % MSGQ_MAX;
	msgq_count--;
	return 1;
}

void InfoQueued(const char *message, int timeout)
{
	if (!message) return;
#ifdef BIGMIG_DE25
	/* the Zero Lag confirm page must not lose the start popups (Emu68 started, Turbo Blitter): they wait behind it */
	if (menustate == MENU_INFO || menustate == MENU_BIGMIG_ZEROLAG1 || menustate == MENU_BIGMIG_ZEROLAG2 ||
	    menustate == MENU_BIGMIG_ZEROLAG3)
#else
	if (menustate == MENU_INFO)
#endif
	{
		if (msgq_count > 0)
		{
			int tail = (msgq_head + msgq_count - 1) % MSGQ_MAX;
			if (!strncmp(msgq[tail].text, message, MSGQ_TEXT - 1)) return;
		}
		if (msgq_count >= MSGQ_MAX) return;            /* queue full: drop newest */
		int i = (msgq_head + msgq_count) % MSGQ_MAX;
		strncpy(msgq[i].text, message, MSGQ_TEXT - 1);
		msgq[i].text[MSGQ_TEXT - 1] = 0;
		msgq[i].timeout = timeout;
		msgq_count++;
	}
	else
	{
		Info(message, timeout);
	}
}

int bigmig_osd_idle(void)
{
	return menustate <= MENU_INFO;
}

static int bigmig_info_next(void)
{
	if (!is_bigmig() || !CheckTimer(menu_timer)) return 0;
	char qmsg[MSGQ_TEXT];
	int qto;
	if (!msgq_pop(qmsg, sizeof qmsg, &qto)) return 0;
	Info(qmsg, qto);       /* stays MENU_INFO, with a fresh timer */
	return 1;
}

#define BIGMIG_NOTE_TEXT_MAX  28
#define BIGMIG_NOTE_MS        2500
static char     bigmig_note_txt[BIGMIG_NOTE_TEXT_MAX + 2];   /* " " + text + NUL */
static uint32_t bigmig_note_timer = 0;
static uint32_t bigmig_note_page  = 0;
static uint32_t bigmig_note_row   = 0;                       /* the menusub it answers */

static void bigmig_page_note(uint32_t page, const char *text, int ms)
{
	snprintf(bigmig_note_txt, sizeof(bigmig_note_txt), " %s", text ? text : "");
	bigmig_note_page  = page;
	bigmig_note_row   = menusub;
	bigmig_note_timer = GetTimer(ms);
}

static void bigmig_live_note(uint32_t page, const char *label, int ack)
{
	char t[BIGMIG_NOTE_TEXT_MAX + 1];
	snprintf(t, sizeof(t), "%s: %s", label, bigmig_live_verdict(ack));
	bigmig_page_note(page, t, BIGMIG_NOTE_MS);
}

static void bigmig_page_note_draw(uint32_t page)
{
	if (bigmig_note_page != page) return;
	if (menusub != bigmig_note_row || CheckTimer(bigmig_note_timer))
	{
		bigmig_note_page = 0;          /* the cursor moved, or it ran out: the page's own row stays */
		return;
	}
	OsdWrite(OsdGetSize() - 1, bigmig_note_txt, 0, 0);
}

static int bigmig_page_note_due(uint32_t page)
{
	if (bigmig_note_page != page || !CheckTimer(bigmig_note_timer)) return 0;
	bigmig_note_page = 0;
	return 1;
}

#ifdef BIGMIG_DE25
/* ---- DE25: the Zero Lag confirm page, the OSD side of de25/de25_zerolag.cpp (strings: de25/de25_zerolag.h) ------
 *   - bigmig_zerolag_hook(), called by HandleUI() every pass before its page switch: runs the timeout (a revert never
 *     depends on the page being drawn) and, while a probation counts, takes the OSD for the page (not from the update
 *     console, whose child owns the screen: the timeout still reverts there).
 *   - the page (bigmig_menu.inc): two steps, WARNING (Back / Apply) and PROBATION (Cancel / Keep), the cursor on the
 *     safe item; the answer stays up until its key is released, so the release does not reach the closed OSD.
 * New code: Ruben Aparicio (@raparici). */
#include "../../de25/de25_zerolag.h"
static int      zl_page_fresh  = 0;   /* the next draw is the page's first: tell the state machine it is on screen */
static int      zl_return_av   = 0;   /* 1 = opened from the Audio & Video row: go back there, at the row         */
static int      zl_drawn_secs  = -1;
static int      zl_drawn_prob  = -1;
static int      zl_drawn_page  = -1;
static int      zl_answer      = 0;   /* DE25_ZL_R_KEPT / _CANCELLED / _BACK */
static uint32_t zl_answer_timer = 0;

static int bigmig_zerolag_page_up(void)
{
	return menustate == MENU_BIGMIG_ZEROLAG1 || menustate == MENU_BIGMIG_ZEROLAG2 || menustate == MENU_BIGMIG_ZEROLAG3;
}

static void bigmig_zerolag_open(int from_av_row)
{
	zl_page_fresh = 1;
	zl_return_av  = from_av_row;
	zl_drawn_secs = -1;
	zl_drawn_prob = -1;
	zl_drawn_page = -1;
	if (!from_av_row)
	{
		OsdSetSize(16);
		OsdClear();
		OsdEnable(DISABLE_KEYBOARD);
	}
	menusub   = 0;
	menustate = MENU_BIGMIG_ZEROLAG1;
}

static void bigmig_zerolag_answer(int answer)
{
	zl_answer       = answer;
	zl_answer_timer = GetTimer(answer == DE25_ZL_R_CANCELLED ? 2500 : 1000);
	menustate       = MENU_BIGMIG_ZEROLAG3;
}

static void bigmig_zerolag_close(void)
{
	char msg[40];
	if (zl_answer == DE25_ZL_R_KEPT) snprintf(msg, sizeof(msg), DE25_ZL_DONE_KEPT_FMT, de25_zl_value_name(de25_zl_value()));
	else snprintf(msg, sizeof(msg), DE25_ZL_DONE_BACK_FMT, de25_zl_value_name(de25_zl_value()));
	if (zl_return_av)
	{
		menustate = MENU_BIGMIG_VIDEO1;
		menusub   = 1;
	}
	else
	{
		menustate = MENU_NONE1;
		Info(msg, 2500);   /* draws: menustate <= MENU_INFO now */
	}
}

static void bigmig_zerolag_hook(void)
{
	if (!is_bigmig()) return;
	if (de25_zl_tick() && !bigmig_zerolag_page_up()) printf("DE25: " DE25_ZL_NAME " reverted with the page not up\n");
	if (de25_zl_probation() != DE25_ZL_P_COUNTING || bigmig_zerolag_page_up()) return;
	if (menustate == MENU_BIGMIG_UPDATE_RUN || menustate == MENU_BIGMIG_UPDATE_RUN2) return;
	bigmig_zerolag_open(0);
}
#endif
