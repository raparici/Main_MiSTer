/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD geometry. */

#ifndef __BIGMIG_OSD_H__
#define __BIGMIG_OSD_H__

#define BIGMIG_INFO_MARGIN     20
#define BIGMIG_INFO_RALIGN_FLAG 0x800
#define BIGMIG_INFO_MAX_CELLS  63
/* sys/osd.v: infox <= io_din[11:0] - a 12-bit column. */
#define BIGMIG_INFO_MAX_WIDTH  4095
/* Below this, either no video mode is set yet or the number is not a display width. */
#define BIGMIG_INFO_MIN_WIDTH  256
#define BIGMIG_INFO_SAFE_WIDTH 640

int bigmig_info_x(int width_cells);

#endif
