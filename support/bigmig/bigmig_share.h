/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the host share (SHARE:) server. */

#ifndef __BIGMIG_SHARE_H__
#define __BIGMIG_SHARE_H__

#include <stdint.h>

void bigmig_share_poll();
void bigmig_share_reset();

void bigmig_share_start();

#endif
