/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: detects the AMP boot (core #1 reserved for Emu68). */

#include "emu68_amp.h"
#include <stdio.h>
#include <unistd.h>

#define AMP_FLAG_FILE "/media/fat/linux/hybrid_mode.txt"

extern "C" int emu68_amp_active(void)
{
	static int cached = -1;
	if (cached >= 0) return cached;

	cached = 0;

	/* Primary: the explicit boot-mode flag. */
	FILE *f = fopen(AMP_FLAG_FILE, "r");
	if (f) {
		int c = fgetc(f);
		fclose(f);
		if (c == '1') cached = 1;
	}

	if (!cached) {
		long onln = sysconf(_SC_NPROCESSORS_ONLN);
		long conf = sysconf(_SC_NPROCESSORS_CONF);
		if (conf >= 2 && onln == 1) cached = 1;
	}

	return cached;
}

extern "C" int emu68_killswitch_engaged(void)
{
	FILE *f = fopen(AMP_FLAG_FILE, "r");
	if (!f) return 0;
	int c = fgetc(f);
	fclose(f);
	return c == '0';
}
