/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD geometry. */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include "bigmig_osd.h"
#include "../../video.h"

int bigmig_info_x(int width_cells)
{
	(void)width_cells;
	return BIGMIG_INFO_RALIGN_FLAG | BIGMIG_INFO_MARGIN;
}
