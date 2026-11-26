/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: the entry points of the modules it does not build yet. */

#ifndef BIGMIG_DE25
#error "bigmig_de25_stubs.cpp stands in for the modules M1 defers on the DE25: build with -DBIGMIG_DE25"
#endif

#include <string.h>
#include <stdio.h>
#include <stdint.h>

#include "../bigmig.h"
#include "../bigmig_update.h"
#include "../../../ide.h"

/* ---- Check Updates --------------------------------------------------------------------------- */
static struct bigmig_update_info s_upd = { BIGMIG_UPD_ERROR, "unknown", "", "", "", 0 };

void bigmig_update_set_error(const char *reason)
{
	s_upd.status = BIGMIG_UPD_ERROR;
	snprintf(s_upd.reason, sizeof s_upd.reason, "%s", reason ? reason : "");
}

int bigmig_update_script_ok(void) { return 0; }

int bigmig_update_start_check(void)
{
	bigmig_update_set_error("not on the DE25 yet");
	return 0;
}

int  bigmig_update_poll(void) { return 1; }
void bigmig_update_abandon(void) {}
const struct bigmig_update_info *bigmig_update_get(void) { return &s_upd; }

/* The DE10's bigmig_update_wrap() (support/bigmig/bigmig_update.cpp, MiSTer_BigMig 0b14a75), copied
   byte for byte: a pure function the result page uses, kept so the page draws as it does there. */
int bigmig_update_wrap(const char *text, int width, char rows[][BIGMIG_UPDATE_WRAP_COLS + 1],
                       int maxrows)
{
	if (!text || maxrows < 1) return 0;
	if (width > BIGMIG_UPDATE_WRAP_COLS) width = BIGMIG_UPDATE_WRAP_COLS;
	if (width < 4) return 0;

	int n = 0;
	const char *p = text;
	for (;;)
	{
		while (*p == ' ' || *p == '\t') p++;            /* a row never starts with a blank */
		if (!*p) break;
		if (n == maxrows)
		{
			/* more text than rows: mark the last row, visibly, inside the width */
			char *last = rows[n - 1];
			size_t keep = strlen(last);
			if (keep > (size_t)(width - 3)) keep = (size_t)(width - 3);
			memcpy(last + keep, "...", 4);
			break;
		}
		/* the longest prefix that fits and ends where a word ends */
		int i = 0, take = 0;
		while (i < width && p[i])
		{
			i++;
			if (!p[i] || p[i] == ' ' || p[i] == '\t') take = i;
		}
		if (!take) take = i;                             /* one word wider than a row: break it */
		int len = take;
		while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
		memcpy(rows[n], p, (size_t)len);
		rows[n][len] = 0;
		n++;
		p += take;
	}
	return n;
}

void bigmig_update_auto_start(void) {}
void bigmig_update_auto_tick(void) {}
void bigmig_update_auto_seen(void) {}
