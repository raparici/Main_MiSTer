/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: AMP boot detection. */

#ifndef EMU68_AMP_H
#define EMU68_AMP_H

#ifdef __cplusplus
extern "C" {
#endif

#ifdef BIGMIG_DE25
#else
#endif
int emu68_amp_active(void);

int emu68_killswitch_engaged(void);

#ifdef __cplusplus
}
#endif

#endif /* EMU68_AMP_H */
