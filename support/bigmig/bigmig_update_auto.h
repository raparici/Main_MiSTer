/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Check Updates at core start. */

#ifndef __BIGMIG_UPDATE_AUTO_H__
#define __BIGMIG_UPDATE_AUTO_H__

#include "bigmig_update.h"

#define BIGMIG_AUTOUPD_LEVER      "/media/fat/config/bigmig-checkupdates.txt"
#define BIGMIG_AUTOUPD_RESULT     "/tmp/bigmig_update.auto.result"
#define BIGMIG_AUTOUPD_LOG        "/tmp/bigmig_update.auto.log"
#define BIGMIG_AUTOUPD_POSTED     "/tmp/bigmig_update.auto.posted"   /* the notice queued, and when */

#define BIGMIG_AUTOUPD_DELAY_S    0
#define BIGMIG_AUTOUPD_RETRY_S    10      /* between attempts that failed for a TRANSIENT reason   */
#define BIGMIG_AUTOUPD_TRIES      13      /* => DHCP + NTP get ~2 min after the core start, then silence */
#define BIGMIG_AUTOUPD_NOTICE_MS  8000

#define BIGMIG_AUTOUPD_MSG_MAX    63
#define BIGMIG_AUTOUPD_LINE_MAX   30

struct bigmig_autoupd_cfg
{
	int  on;
	int  delay_s;
	int  verbose;
	char manifest_file[256];
};

void bigmig_autoupd_cfg_parse(const char *text, struct bigmig_autoupd_cfg *c);  /* text may be NULL */
int  bigmig_autoupd_transient(const char *reason);       /* 1 = worth another try later   */
/* 1 = the card is on a known release and the channel names a newer one (the only news by default) */
int  bigmig_autoupd_new_release(const struct bigmig_update_info *u);
int  bigmig_autoupd_message(const struct bigmig_update_info *u, int verbose, char *out, int size);

/* ── the hooks ─────────────────────────────────────────────────────────────────────────────── */
void bigmig_update_auto_start(void);
void bigmig_update_auto_tick(void);
void bigmig_update_auto_seen(void);

int  bigmig_osd_idle(void);

#endif
