/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: MP3 decode on core #0 for the MHI library. */

#ifndef MHI_DECODE_CORE0_H
#define MHI_DECODE_CORE0_H

#ifdef __cplusplus
extern "C" {
#endif

void mhi_core0_start(void);
void mhi_core0_stop(void);

int  mhi_core0_engaged(void);
void mhi_core0_mix(short *dst, unsigned frames, int replace);

void mhi_core0_set_sink_lead(unsigned frames);

#ifdef BIGMIG_DE25
void mhi_core0_map_de25(int amp_fd);
#endif
#ifdef __cplusplus
}
#endif

#endif
