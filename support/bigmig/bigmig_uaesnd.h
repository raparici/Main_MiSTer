/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the audio pump. */

#ifndef MINIMIG_UAESND_H
#define MINIMIG_UAESND_H

void bigmig_uaesnd_start(void);
void bigmig_uaesnd_stop(void);
#ifdef BIGMIG_DE25
void bigmig_uaesnd_start_de25(int amp_fd);
#endif

#endif
