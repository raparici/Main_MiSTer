/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the core #0 audio mixer (resample, volume, mix). */

#include <string.h>
#include "uaesnd_mixcore.h"

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define MC_HAVE_NEON 1
#else
#define MC_HAVE_NEON 0
#endif

#define MC_BLK 32u            /* output frames per inner block (stack arrays) */

int uaesnd_mc_have_neon(void) { return MC_HAVE_NEON; }

void uaesnd_mc_init(uaesnd_mc *c, volatile uint8_t *ctrl, volatile uint8_t *ring,
                    int use_neon)
{
	memset(c, 0, sizeof *c);
	c->ctrl = ctrl;
	c->ring = ring;
	c->use_neon = MC_HAVE_NEON ? use_neon : 0;
}

void uaesnd_mc_announce(uaesnd_mc *c)
{
	uaesnd_mc_wr32(c->ctrl + UAESND_MC_MAIN_CAP, UAESND_MC_MAGIC);
}

int uaesnd_mc_fw_on(const uaesnd_mc *c)
{
	return uaesnd_mc_rd32(c->ctrl + UAESND_MC_FW_ON) == 1u;
}

static inline volatile uint8_t *mc_desc(const uaesnd_mc *c, unsigned n)
{
	return c->ctrl + UAESND_MC_DESC_BASE + n * UAESND_MC_DESC_STRIDE;
}

void uaesnd_mc_rearm(uaesnd_mc *c)
{
	for (unsigned n = 0; n < UAESND_MC_STREAMS; n++) {
		uaesnd_mc_stream *st = &c->s[n];
		volatile uint8_t *d = mc_desc(c, n);
		st->have_epoch = 0;                 /* force a param accept next mix  */
		st->cons  = uaesnd_mc_rd32(d + UAESND_MC_S_PROD);
		st->phase = 0x10000u;
		st->pl = st->pr = st->cl = st->cr = 0;
		st->dry = 0;
		uaesnd_mc_wr32(d + UAESND_MC_S_CONS, st->cons);
	}
}

static void mc_sync_epoch(uaesnd_mc *c, unsigned n)
{
	uaesnd_mc_stream *st = &c->s[n];
	volatile uint8_t *d = mc_desc(c, n);
	uint32_t e1 = uaesnd_mc_rd32(d + UAESND_MC_S_EPOCH);
	if (st->have_epoch && e1 == st->epoch)
		return;

	uint32_t fmt, step, vol, base, e2;
	for (;;) {
		fmt  = uaesnd_mc_rd32(d + UAESND_MC_S_FMT);
		step = uaesnd_mc_rd32(d + UAESND_MC_S_STEP);
		vol  = uaesnd_mc_rd32(d + UAESND_MC_S_VOL);
		base = uaesnd_mc_rd32(d + UAESND_MC_S_EPOCH_BASE);
		if (c->test_hook)
			c->test_hook(c->test_hook_u, n);
		e2 = uaesnd_mc_rd32(d + UAESND_MC_S_EPOCH);
		if (e2 == e1)
			break;
		e1 = e2;
		c->stat_epoch_retries++;
	}

	st->fmt  = fmt;
	st->step = step;
	{
		uint32_t vl = vol & 0xFFu, vr = (vol >> 16) & 0xFFu;
		st->mull = vl + (vl == 255u);       /* VOLUME LAW: 255 -> 256 (unity) */
		st->mulr = vr + (vr == 255u);
	}
	st->phase = 0x10000u;
	st->pl = st->pr = st->cl = st->cr = 0;
	if ((int32_t)(st->cons - base) < 0)
		st->cons = base;
	uaesnd_mc_wr32(d + UAESND_MC_S_CONS, st->cons);
	st->epoch = e1;
	st->have_epoch = 1;
	c->stat_epoch_accepts++;
}

static void mc_walk(uaesnd_mc_stream *st, const volatile uint8_t *ring, uint32_t prod,
                    uint32_t n, int32_t *pl, int32_t *cl, int32_t *pr, int32_t *cr,
                    int32_t *f)
{
	const uint32_t sixteen = st->fmt & UAESND_MC_FMT_SIXTEEN;
	const uint32_t stereo  = st->fmt & UAESND_MC_FMT_STEREO;
	const uint32_t fb = (sixteen ? 2u : 1u) * (stereo ? 2u : 1u);
	uint32_t i = 0;

	while (i < n) {
		int dry = 0;
		while (st->phase >= 0x10000u) {
			if (prod - st->cons < fb) { dry = 1; break; }
			st->phase -= 0x10000u;
			st->pl = st->cl;
			st->pr = st->cr;
			{
				const uint32_t a = st->cons;
				int32_t l, r;
				if (sixteen) {
					uint8_t b0 = ring[a & (UAESND_MC_STRIDE - 1u)];
					uint8_t b1 = ring[(a + 1u) & (UAESND_MC_STRIDE - 1u)];
					l = (int16_t)(((uint16_t)b0 << 8) | b1);
					if (stereo) {
						uint8_t b2 = ring[(a + 2u) & (UAESND_MC_STRIDE - 1u)];
						uint8_t b3 = ring[(a + 3u) & (UAESND_MC_STRIDE - 1u)];
						r = (int16_t)(((uint16_t)b2 << 8) | b3);
					} else {
						r = l;
					}
				} else {
					uint8_t b0 = ring[a & (UAESND_MC_STRIDE - 1u)];
					l = (int16_t)(((uint16_t)b0 << 8) | b0);
					if (stereo) {
						uint8_t b1 = ring[(a + 1u) & (UAESND_MC_STRIDE - 1u)];
						r = (int16_t)(((uint16_t)b1 << 8) | b1);
					} else {
						r = l;
					}
				}
				st->cl = l;
				st->cr = r;
			}
			st->cons += fb;
		}
		if (dry) {
			st->dry = 1;      /* phase/cursor frozen; resumes when bytes land */
			break;
		}
		pl[i] = st->pl; cl[i] = st->cl;
		pr[i] = st->pr; cr[i] = st->cr;
		f[i]  = (int32_t)(st->phase & 0xFFFFu);
		st->phase += st->step;
		i++;
	}
	for (; i < n; i++)
		pl[i] = cl[i] = pr[i] = cr[i] = f[i] = 0;
}

/* interp + volume + accumulate, one channel of one stream over a block */
static void mc_kern_scalar(int32_t *acc, const int32_t *p, const int32_t *cur,
                           const int32_t *f, uint32_t mul, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		int32_t v = p[i] + (int32_t)(((int64_t)(cur[i] - p[i]) * (int64_t)f[i]) >> 16);
		acc[i] += (v * (int32_t)mul) >> 8;
	}
}

/* clamp + S16LE interleave, one block */
static void mc_emit_scalar(uint8_t *dst, const int32_t *al, const int32_t *ar,
                           uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		int32_t l = al[i], r = ar[i];
		if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
		if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
		dst[0] = (uint8_t)((uint16_t)l & 0xFFu);
		dst[1] = (uint8_t)(((uint16_t)l >> 8) & 0xFFu);
		dst[2] = (uint8_t)((uint16_t)r & 0xFFu);
		dst[3] = (uint8_t)(((uint16_t)r >> 8) & 0xFFu);
		dst += 4;
	}
}

#if MC_HAVE_NEON
static void mc_kern_neon(int32_t *acc, const int32_t *p, const int32_t *cur,
                         const int32_t *f, uint32_t mul, uint32_t n)
{
	const int32x4_t vmul = vdupq_n_s32((int32_t)mul);
	uint32_t i = 0;
	for (; i + 4u <= n; i += 4u) {
		int32x4_t vp = vld1q_s32(p + i);
		int32x4_t vc = vld1q_s32(cur + i);
		int32x4_t vf = vld1q_s32(f + i);
		int32x4_t d  = vsubq_s32(vc, vp);
		int64x2_t lo = vshrq_n_s64(vmull_s32(vget_low_s32(d),  vget_low_s32(vf)),  16);
		int64x2_t hi = vshrq_n_s64(vmull_s32(vget_high_s32(d), vget_high_s32(vf)), 16);
		int32x4_t v  = vaddq_s32(vp, vcombine_s32(vmovn_s64(lo), vmovn_s64(hi)));
		int32x4_t sc = vshrq_n_s32(vmulq_s32(v, vmul), 8);
		vst1q_s32(acc + i, vaddq_s32(vld1q_s32(acc + i), sc));
	}
	if (i < n)
		mc_kern_scalar(acc + i, p + i, cur + i, f + i, mul, n - i);
}

static void mc_emit_neon(uint8_t *dst, const int32_t *al, const int32_t *ar,
                         uint32_t n)
{
	uint32_t i = 0;
	for (; i + 4u <= n; i += 4u) {
		int16x4x2_t z;
		z.val[0] = vqmovn_s32(vld1q_s32(al + i));
		z.val[1] = vqmovn_s32(vld1q_s32(ar + i));
		vst2_s16((int16_t *)(void *)(dst + i * 4u), z);
	}
	if (i < n)
		mc_emit_scalar(dst + i * 4u, al + i, ar + i, n - i);
}
#endif

uint32_t uaesnd_mc_headroom(uaesnd_mc *c)
{
	uint32_t hr = 0xFFFFFFFFu;
	for (unsigned n = 0; n < UAESND_MC_STREAMS; n++) {
		uaesnd_mc_stream *st = &c->s[n];
		volatile uint8_t *d = mc_desc(c, n);
		mc_sync_epoch(c, n);
		if (!(uaesnd_mc_rd32(d + UAESND_MC_S_FLAGS) & 1u))
			continue;                          /* inactive or draining     */
		uint32_t fb    = (1u + (st->fmt & 1u)) * (1u + ((st->fmt >> 1) & 1u));
		uint32_t step  = st->step ? st->step : 0x10000u;
		uint32_t avail = uaesnd_mc_rd32(d + UAESND_MC_S_PROD) - st->cons;
		if (avail > UAESND_MC_STRIDE)
			avail = 0;                         /* overrun: resync at mix   */
		uint32_t srcf = avail / fb;
		uint32_t outf = (uint32_t)(((uint64_t)srcf << 16) / step);
		if (outf < hr)
			hr = outf;
	}
	return hr;
}

void uaesnd_mc_mix(uaesnd_mc *c, uint8_t *dst, uint32_t frames)
{
	uint32_t prod[UAESND_MC_STREAMS];
	uint8_t  elig[UAESND_MC_STREAMS];
	uint8_t  act[UAESND_MC_STREAMS];
	uint32_t cons0[UAESND_MC_STREAMS];

	for (unsigned n = 0; n < UAESND_MC_STREAMS; n++) {
		uaesnd_mc_stream *st = &c->s[n];
		volatile uint8_t *d = mc_desc(c, n);
		st->dry = 0;
		mc_sync_epoch(c, n);        /* a STOP's BASE=S_PROD snap empties here */
		cons0[n] = st->cons;
		act[n]  = (uint8_t)(uaesnd_mc_rd32(d + UAESND_MC_S_FLAGS) & 1u);
		prod[n] = uaesnd_mc_rd32(d + UAESND_MC_S_PROD);
		elig[n] = (uint8_t)(act[n] || prod[n] != st->cons);
		if (!elig[n])
			continue;
		if (prod[n] - st->cons > UAESND_MC_STRIDE) {   /* OVERRUN LAW */
			st->cons  = prod[n];
			st->phase = 0x10000u;
			st->pl = st->pr = st->cl = st->cr = 0;
			c->stat_resyncs++;
		}
	}

	uint32_t left = frames;
	while (left) {
		const uint32_t blk = (left < MC_BLK) ? left : MC_BLK;
		int32_t accl[MC_BLK], accr[MC_BLK];
		int32_t wpl[MC_BLK], wcl[MC_BLK], wpr[MC_BLK], wcr[MC_BLK], wf[MC_BLK];
		memset(accl, 0, blk * sizeof accl[0]);
		memset(accr, 0, blk * sizeof accr[0]);

		for (unsigned n = 0; n < UAESND_MC_STREAMS; n++) {
			if (!elig[n])
				continue;
			uaesnd_mc_stream *st = &c->s[n];
			mc_walk(st, c->ring + n * UAESND_MC_STRIDE, prod[n], blk,
			        wpl, wcl, wpr, wcr, wf);
#if MC_HAVE_NEON
			if (c->use_neon) {
				mc_kern_neon(accl, wpl, wcl, wf, st->mull, blk);
				mc_kern_neon(accr, wpr, wcr, wf, st->mulr, blk);
			} else
#endif
			{
				mc_kern_scalar(accl, wpl, wcl, wf, st->mull, blk);
				mc_kern_scalar(accr, wpr, wcr, wf, st->mulr, blk);
			}
		}

#if MC_HAVE_NEON
		if (c->use_neon)
			mc_emit_neon(dst, accl, accr, blk);
		else
#endif
			mc_emit_scalar(dst, accl, accr, blk);

		dst += blk * 4u;
		left -= blk;
	}

	{
		uint32_t under0 = c->under;
		for (unsigned n = 0; n < UAESND_MC_STREAMS; n++) {
			if (elig[n] && c->s[n].cons != cons0[n])
				uaesnd_mc_wr32(mc_desc(c, n) + UAESND_MC_S_CONS, c->s[n].cons);
			if (c->s[n].dry && act[n])
				c->under++;
		}
		c->cons_frames += frames;
		if (c->under != under0)
			uaesnd_mc_wr32(c->ctrl + UAESND_MC_UNDER, c->under);
	}
}
