/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the wake protocol's run-time calls. */

#ifndef BIGMIG_WAKE_RT_H
#define BIGMIG_WAKE_RT_H

#include <stdint.h>

struct bigmig_waiter;
struct bigmig_wake_cfg;

extern struct bigmig_wake_cfg bigmig_wake;

void bigmig_wake_load(void);                          /* read the base file once (main thread, before threads)  */
int  bigmig_wake_eventfd(void);                       /* EFD_NONBLOCK|EFD_CLOEXEC; -1 = wake=kick falls to poll  */
void bigmig_wake_register(struct bigmig_waiter *w, const char *name);
void bigmig_wake_main_round(void);
void bigmig_wake_kick_now(struct bigmig_waiter *w);   /* a non-mailbox event (OSD open, stop) for a parked thread */
void bigmig_wake_refresh(uint64_t now_ns);

#endif
