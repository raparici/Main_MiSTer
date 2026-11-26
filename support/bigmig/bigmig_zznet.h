/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the ZZ9000 network function. */

#ifndef MINIMIG_ZZNET_H
#define MINIMIG_ZZNET_H
#include "bigmig_zznet_mode.h"
void bigmig_zznet_start(void);
void bigmig_zznet_poll(void);
void bigmig_zznet_stop(void);
void bigmig_zznet_set_mode(int mode);
#ifdef BIGMIG_DE25
void bigmig_zznet_start_de25(int amp_fd);
#endif
#endif
