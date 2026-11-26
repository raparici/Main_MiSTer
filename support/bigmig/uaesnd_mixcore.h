/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the core #0 audio mixer. */

#ifndef UAESND_MIXCORE_H
#define UAESND_MIXCORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- mirror of amiga_memmap.h UAESND_STG_* (ctrl-page offsets) ------------ */
#define UAESND_MC_STREAMS       8u
#define UAESND_MC_STRIDE        0x2000u     /* 8 KB of raw source bytes/stream  */
#define UAESND_MC_MAGIC         0x42383161u /* 'B81a'                           */
#define UAESND_MC_MAIN_CAP      0x70u       /* Main: 'B81a' = can mix staging   */
#define UAESND_MC_FW_ON         0x74u       /* fw: 1 = staging active           */
#define UAESND_MC_CONS_FRAMES   0x78u       /* Main: 48 kHz frames out, free-run */
#define UAESND_MC_UNDER         0x7Cu       /* Main: silence mixed, ring dry    */
#define UAESND_MC_DESC_BASE     0x100u
#define UAESND_MC_DESC_STRIDE   0x20u
#define UAESND_MC_S_PROD        0x00u
#define UAESND_MC_S_CONS        0x04u
#define UAESND_MC_S_FMT         0x08u       /* bit0 SIXTEEN, bit1 STEREO        */
#define UAESND_MC_S_STEP        0x0Cu       /* 16.16 source frames/output frame */
#define UAESND_MC_S_VOL         0x10u       /* (volR<<16)|volL, 0..255 each     */
#define UAESND_MC_S_EPOCH       0x14u
#define UAESND_MC_S_EPOCH_BASE  0x18u
#define UAESND_MC_S_FLAGS       0x1Cu       /* bit0 ACTIVE                      */

#define UAESND_MC_FMT_SIXTEEN   0x1u
#define UAESND_MC_FMT_STEREO    0x2u

static inline uint32_t uaesnd_mc_rd32(const volatile uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}
static inline void uaesnd_mc_wr32(volatile uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

typedef struct uaesnd_mc_stream {
	uint32_t epoch;         /* last accepted S_EPOCH                            */
	uint32_t cons;          /* local S_CONS (free-running bytes)                */
	uint32_t step;          /* accepted S_STEP                                  */
	uint32_t fmt;           /* accepted S_FMT                                   */
	uint32_t mull, mulr;    /* volume multipliers 0..256 (see VOLUME LAW)       */
	uint32_t phase;         /* 16.16 accumulator; 0x10000 = fetch on next frame */
	int32_t  pl, pr, cl, cr;/* the two source frames interpolation sits between */
	uint8_t  have_epoch;    /* 0 until the first accept after (re)arm           */
	uint8_t  dry;           /* froze at least once during the current mix call  */
} uaesnd_mc_stream;

typedef struct uaesnd_mc {
	volatile uint8_t *ctrl;     /* ctrl page base (contract offset 0)           */
	volatile uint8_t *ring;     /* staging data base (stream n at n*STRIDE)     */
	uaesnd_mc_stream  s[UAESND_MC_STREAMS];
	uint32_t cons_frames;       /* mirrors STG_CONS_FRAMES, free-running        */
	uint32_t under;             /* mirrors STG_UNDER                            */
	int      use_neon;
	/* diagnostics - cheap, because "it outputs silence" is not a diagnosis     */
	uint32_t stat_epoch_accepts;
	uint32_t stat_epoch_retries;    /* torn reads caught by the re-read         */
	uint32_t stat_resyncs;          /* OVERRUN LAW hits                         */
	void   (*test_hook)(void *u, unsigned stream);
	void    *test_hook_u;
} uaesnd_mc;

/* Bind to a mapped ctrl page + staging region.  No I/O, no allocation. */
void uaesnd_mc_init(uaesnd_mc *c, volatile uint8_t *ctrl, volatile uint8_t *ring,
                    int use_neon);
void uaesnd_mc_announce(uaesnd_mc *c);
/* 1 iff the fw negotiated staging (STG_FW_ON == 1). */
int  uaesnd_mc_fw_on(const uaesnd_mc *c);
void uaesnd_mc_rearm(uaesnd_mc *c);
void uaesnd_mc_mix(uaesnd_mc *c, uint8_t *dst, uint32_t frames);
/* max output frames mixable before an ACTIVE stream runs dry (elastic pacing) */
uint32_t uaesnd_mc_headroom(uaesnd_mc *c);

int  uaesnd_mc_have_neon(void);

#ifdef __cplusplus
}
#endif
#endif /* UAESND_MIXCORE_H */
