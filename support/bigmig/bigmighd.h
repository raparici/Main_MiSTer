/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: bigmigHD.device, the Main side. */

#ifndef BIGMIGHD_H
#define BIGMIGHD_H

void bigmighd_start(void);      /* call AFTER main() has gone SCHED_FIFO */
void bigmighd_stop(void);
void bigmighd_reset(void);      /* on core load / guest reset: drop cached geometry */

int  bigmighd_quiesce(unsigned timeout_ms);

unsigned bigmighd_served(void);
unsigned bigmighd_errors(void);

void bigmighd_request_open(int slot, const char *path);

int  bigmighd_open(int unit, const char *path);

extern volatile int bigmighd_reject_slot;
extern char         bigmighd_reject_msg[96];

int bigmig_hdd_present(int unit);

#ifdef BIGMIG_DE25
/* DE25: bigmighd_start() through the loader's open /dev/bigmig_amp (bigmighd.cpp de25_map). */
void bigmighd_start_de25(int amp_fd);
#endif
#endif
