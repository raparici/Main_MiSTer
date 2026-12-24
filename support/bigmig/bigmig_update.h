/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Check Updates, the OSD side. */

#ifndef __BIGMIG_UPDATE_H__
#define __BIGMIG_UPDATE_H__

#include <sys/types.h>

#define BIGMIG_UPDATE_PROTO   1

#define BIGMIG_UPDATE_SCRIPT  "/media/fat/Scripts/bigmig_update.sh"
#define BIGMIG_UPDATE_RESULT  "/tmp/bigmig_update.result"
#define BIGMIG_UPDATE_LOG     "/tmp/bigmig_update.log"

#define BIGMIG_UPDATE_TIMEOUT_MS  90000

enum bigmig_update_status
{
	BIGMIG_UPD_IDLE = 0,
	BIGMIG_UPD_CHECKING,
	BIGMIG_UPD_CURRENT,      /* every artefact is byte-identical to the manifest   */
	BIGMIG_UPD_AVAILABLE,    /* a newer set is published                           */
	BIGMIG_UPD_REPAIR,       /* the stamp and the files disagree -> reinstall      */
	BIGMIG_UPD_ERROR,        /* named reason; NEVER reported as "up to date"       */
};

#define BIGMIG_UPD_CHANGE_SET    0x01    /* Main / core / firmware */
#define BIGMIG_UPD_CHANGE_TXT    0x02    /* the .txt beside the core */
#define BIGMIG_UPD_CHANGE_GUEST  0x04    /* the guest HDF */

struct bigmig_update_info
{
	int  status;             /* enum bigmig_update_status */
	char installed[32];
	char latest[32];         /* the tag on the channel            */
	char channel[16];
	char reason[256];
	int  changes;
#ifndef BIGMIG_DE25
	int  map_ask;
	char map_min[8];         /* the Share handler the new map needs ("1.6"), for the page; "" = not said */
#endif
};

#define BIGMIG_UPDATE_WRAP_COLS  28
#define BIGMIG_UPDATE_WRAP_ROWS  8
int bigmig_update_wrap(const char *text, int width, char rows[][BIGMIG_UPDATE_WRAP_COLS + 1],
                       int maxrows);

int bigmig_update_script_ok(void);

int bigmig_update_start_check(void);

/* Non-blocking reap.  Returns 1 once the child has exited AND the result has been parsed. */
int bigmig_update_poll(void);

/* Kill and reap a check that overran, or that the user walked away from. */
void bigmig_update_abandon(void);

/* The last parsed result.  Never NULL. */
const struct bigmig_update_info *bigmig_update_get(void);

/* Set an error state by hand (used by the page for its own failures, e.g. the timeout). */
void bigmig_update_set_error(const char *reason);

pid_t bigmig_update_spawn(const char *result, const char *log, const char *manifest_file);

void bigmig_update_parse_file(const char *path, struct bigmig_update_info *out);

#endif
