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

#ifdef BIGMIG_DE25
/* DE25: map the contract's Share window through /dev/bigmig_amp (the loader lends its descriptor
 * before CPU_ON, like bigmighd_start_de25), then bigmig_share_start(). */
void bigmig_share_start_de25(int amp_fd);
#endif
#endif
