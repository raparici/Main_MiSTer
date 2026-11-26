/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Host Speed, the HPS Cortex-A9 clock. */

#ifndef BIGMIG_HOSTSPEED_H
#define BIGMIG_HOSTSPEED_H

// What bigmig_host_speed_set() actually did, so the OSD can say the truth.
#define BIGMIG_HS_APPLIED    0
#define BIGMIG_HS_DEFERRED   1   // saved only - takes effect at the next Reset (seam-clock guard)
#define BIGMIG_HS_NO_DRIVER  2   // saved, but this kernel exposes no cpufreq policy at all

int         bigmig_host_speed_count(void);       // number of steps (800/1000/1200)
const char *bigmig_host_speed_label(int idx);    // menu label for a step
int         bigmig_host_speed_khz(int idx);      // kHz for a step
int         bigmig_host_speed_idx(void);         // persisted index (0 = 800 MHz default)
int         bigmig_host_speed_apply(int idx);
int         bigmig_host_speed_set(int idx);      // persist + maybe apply (OSD toggle); BIGMIG_HS_*
int         bigmig_host_speed_apply_saved(void);
void        bigmig_host_speed_boot_survived(void);
const char *bigmig_host_speed_notice(void);

#endif
