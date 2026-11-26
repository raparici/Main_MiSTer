/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: MP3 decode and resample on core #0 for the MHI library (minimp3). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>

#define MHI_DECODE_FIFO_PRIO 46
#include <time.h>
#include <endian.h>
#include <sys/mman.h>
#include "mhi_decode_core0.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_STDIO
#include "minimp3.h"
#ifdef MINIMP3_ONLY_MP3
#define MHI_DEC_CAPS_VAL    0x4u              // Layer III only
#else
#define MHI_DEC_CAPS_VAL    0x7u              // bit0 Layer I, bit1 Layer II, bit2 Layer III
#endif
#define MHI_MAIN_REV_VAL    2u

// ---- contract: MIRROR of amiga_memmap.h MHI_* (must match the fw) -----------
#define MHI_CTRL_PHYS       0x28650000u
#define MHI_SRC_PHYS        0x28660000u
#define MHI_PCM_PHYS        0x28670000u
#define MHI_SRC_BYTES       0x10000u          // 64 KB compressed, power of two
#define MHI_PCM_BYTES       0x10000u          // 64 KB PCM = 16384 frames (~341 ms)
#define MHI_PCM_FRAMES      (MHI_PCM_BYTES / 4u)
#define MHI_MAP_LEN         (MHI_PCM_PHYS + MHI_PCM_BYTES - MHI_CTRL_PHYS)  // 0x30000
#define MHI_CTRL_MAGIC_VAL  0x4D484932u       // 'MHI2'
#ifdef BIGMIG_DE25
#include "../../de25/include/bigmig_de25.h"
_Static_assert(MHI_MAP_LEN == BM25_MHI_SIZE, "the contract's MHI window is the DE10's ctrl page + SRC + PCM rings");
static volatile uint8_t *s_de25_mhi;
#endif
// ctrl-page offsets (all 32-bit big-endian)
#define C_MAGIC     0x00u
#define C_EPOCH     0x04u
#define C_SRC_PROD  0x08u   // fw writes
#define C_SRC_CONS  0x0Cu
#define C_PCM_PROD  0x10u   // decode thread writes
#define C_PCM_CONS  0x14u
#define C_EOF       0x18u   // fw writes
#define C_DEC_HZ    0x1Cu   // decode thread writes (telemetry)
#define C_MAIN_UP   0x20u   // decode thread writes (heartbeat)
#define C_UNDER     0x24u
#define C_GAIN      0x28u   // fw writes (lg_q<<16)|rg_q, per-channel 0..256
#define C_PAUSED          0x2Cu   // fw: 1 between MHI_CMD_PAUSE and PLAY/STOP/ALLOC/FREE/reset
#define C_EPOCH_SRC       0x30u
#define C_FW_REV          0x34u   // fw: 2 = PAUSED + EPOCH_SRC are published (an old fw: 0)
#define C_PLAYED_EPOCH    0x38u   // pump: the epoch PLAYED counts in
#define C_PLAYED          0x3Cu   // pump: frames taken from the PCM ring for the sink in that epoch
#define C_DEC_CAPS        0x40u   // decoder: bit0 L1, bit1 L2, bit2 L3 (rewritten every pass)
#define C_SINK_LEAD       0x44u   // pump: the frames the active leg keeps in /dev/MrAudio
#define C_DEC_EPOCH       0x48u   // decoder: the epoch it last reset for (written AFTER DEC_EPOCH_BASE)
#define C_DEC_EPOCH_BASE  0x4Cu   // decoder: its PCM_PROD at that reset = the epoch's first PCM frame
#define C_MAIN_REV        0x50u   // decoder: the ctrl-page revision this Main speaks (2)

#define OUT_HZ          48000u
#define PCM_RESERVE     4096u

// ---- big-endian control-word accessors (core#1 is BE8) ----------------------
static inline uint32_t c_r(volatile uint8_t *ctrl, uint32_t off)
{
	uint32_t v;
	memcpy(&v, (const void *)(ctrl + off), 4);
	return be32toh(v);
}
static inline void c_w(volatile uint8_t *ctrl, uint32_t off, uint32_t val)
{
	uint32_t v = htobe32(val);
	memcpy((void *)(ctrl + off), &v, 4);
}

// ---- module state -----------------------------------------------------------
static volatile uint8_t *g_map;
static volatile uint8_t *g_ctrl;
static volatile uint8_t *g_src;          // SRC ring base (compressed bytes)
static volatile uint8_t *g_pcm;          // PCM ring base (BE S16 stereo frames)
static pthread_t         g_thread;
static volatile int      g_quit;
static int               g_running;

static mp3dec_t  g_dec;
static uint8_t   g_feed[16384];          // linear working buffer for minimp3
static uint32_t  g_flen;
static uint32_t  g_src_cons;
static uint32_t  g_pcm_prod;
static uint32_t  g_epoch_seen;
static int       g_have_epoch;
// streaming linear resampler (source dec_hz -> 48 kHz), carried across frames
static int       g_dec_hz;
static uint32_t  g_res_step;             // 16.16 source frames per output frame
static uint32_t  g_res_phase;            // 16.16 accumulator in [0,1)
static int       g_have_cur;
static int32_t   g_cur_l, g_cur_r;       // last source sample (interpolation left end)
static uint32_t  g_resyncs;
static uint32_t  g_dec_epoch_base;
static uint32_t  g_src_head_kept;

static int mhi_log_this(uint32_t n)
{
	return n != 0u && (n & (n - 1u)) == 0u;
}

// ---- write one 48 kHz output frame (BIG-ENDIAN S16 stereo) into the PCM ring -
static void pcm_write(int32_t l, int32_t r)
{
	uint32_t idx = g_pcm_prod & (MHI_PCM_FRAMES - 1u);
	volatile uint8_t *p = g_pcm + idx * 4u;
	p[0] = (uint8_t)((uint16_t)l >> 8); p[1] = (uint8_t)((uint16_t)l & 0xFFu);  // BE
	p[2] = (uint8_t)((uint16_t)r >> 8); p[3] = (uint8_t)((uint16_t)r & 0xFFu);
	g_pcm_prod++;
}

// ---- push one source sample through the resampler; emits >=0 output frames --
static void resample_push(int32_t nl, int32_t nr)
{
	if (!g_have_cur) { g_cur_l = nl; g_cur_r = nr; g_have_cur = 1; return; }
	// Emit every output frame that falls inside the source interval [cur, nxt).
	while (g_res_phase < 0x10000u) {
		int32_t ol = g_cur_l + (((nl - g_cur_l) * (int32_t)g_res_phase) >> 16);
		int32_t orr = g_cur_r + (((nr - g_cur_r) * (int32_t)g_res_phase) >> 16);
		pcm_write(ol, orr);
		g_res_phase += g_res_step;
	}
	g_res_phase -= 0x10000u;
	g_cur_l = nl; g_cur_r = nr;
}

// ---- copy compressed bytes out of the SRC ring into the linear feed buffer --
static void feed_refill(void)
{
	uint32_t src_prod = c_r(g_ctrl, C_SRC_PROD);
	uint32_t avail = src_prod - g_src_cons;      // free-running counters
	if (avail > MHI_SRC_BYTES) {
		g_src_cons = src_prod;
		avail = 0;
	}
	while (g_flen < sizeof(g_feed) && avail > 0u) {
		uint32_t off = g_src_cons & (MHI_SRC_BYTES - 1u);
		uint32_t chunk = MHI_SRC_BYTES - off;    // to ring end (wrap handled below)
		if (chunk > avail) chunk = avail;
		if (chunk > (uint32_t)sizeof(g_feed) - g_flen) chunk = (uint32_t)sizeof(g_feed) - g_flen;
		memcpy(g_feed + g_flen, (const void *)(g_src + off), chunk);
		g_flen += chunk;
		g_src_cons += chunk;
		avail -= chunk;
	}
	c_w(g_ctrl, C_SRC_CONS, g_src_cons);
}

static uint32_t pcm_resync(uint32_t pcm_cons, const char *why)
{
	uint32_t was = g_pcm_prod;
	g_pcm_prod = pcm_cons;
	c_w(g_ctrl, C_PCM_PROD, g_pcm_prod);
	g_resyncs++;
	if (mhi_log_this(g_resyncs))
		printf("[mhi] PCM cursors resynced (ctrl page was reset): %s -- pcm_prod %u -> %u (resync #%u)\n",
		       why, was, g_pcm_prod, g_resyncs);
	return 0u;
}

// ---- decode + resample ahead until the PCM ring is nearly full or SRC dry ----
static int decode_ahead(void)
{
	int produced = 0;
	for (;;) {
		if (c_r(g_ctrl, C_EPOCH) != g_epoch_seen)
			break;
		uint32_t pcm_cons = c_r(g_ctrl, C_PCM_CONS);
		uint32_t pcm_fill = g_pcm_prod - pcm_cons;
		if (pcm_fill > MHI_PCM_FRAMES)
			pcm_fill = pcm_resync(pcm_cons, "fill > ring");
		if (pcm_fill + PCM_RESERVE > MHI_PCM_FRAMES)
			break;                               // no room for a worst-case frame

		feed_refill();
		uint32_t eof = c_r(g_ctrl, C_EOF);
		if (g_flen == 0u) break;
		if (g_flen < 1600u && !eof) break;       // wait for a healthy window

		mp3dec_frame_info_t info;
		static short pcm16[MINIMP3_MAX_SAMPLES_PER_FRAME];
		int samples = mp3dec_decode_frame(&g_dec, g_feed, (int)g_flen, pcm16, &info);

		if (info.frame_bytes > 0) {
			uint32_t fb = (uint32_t)info.frame_bytes;
			if (fb > g_flen) fb = g_flen;
			memmove(g_feed, g_feed + fb, g_flen - fb);
			g_flen -= fb;
		} else {
			if (eof) g_flen = 0;                 // true EOF: drop trailing junk
			break;                               // otherwise: need more data
		}

		if (samples > 0) {
			if (info.hz != g_dec_hz) {
				g_dec_hz = info.hz;
				g_res_step = g_dec_hz ? ((uint32_t)g_dec_hz << 16) / OUT_HZ
				                      : (1u << 16);
				c_w(g_ctrl, C_DEC_HZ, (uint32_t)g_dec_hz);
			}
			for (int i = 0; i < samples; i++) {
				int32_t sl, sr;
				if (info.channels >= 2) { sl = pcm16[2 * i]; sr = pcm16[2 * i + 1]; }
				else                    { sl = sr = pcm16[i]; }
				resample_push(sl, sr);
			}
			c_w(g_ctrl, C_PCM_PROD, g_pcm_prod);  // publish new PCM promptly
			produced = 1;
		}
	}
	return produced;
}

// The decoder + resampler, back to a clean start (shared by the two resets below).
static void decoder_state_reset(void)
{
	mp3dec_init(&g_dec);
	g_flen = 0u;
	g_res_phase = 0u;
	g_have_cur = 0;
	g_dec_hz = 0;
	c_w(g_ctrl, C_DEC_HZ, 0u);
}

static void dec_epoch_publish(void)
{
	c_w(g_ctrl, C_DEC_EPOCH_BASE, g_dec_epoch_base);
	c_w(g_ctrl, C_DEC_EPOCH, g_epoch_seen);
}

static void session_reset(uint32_t epoch)
{
	decoder_state_reset();
	uint32_t src_prod = c_r(g_ctrl, C_SRC_PROD);
	g_src_cons = src_prod;
	if (c_r(g_ctrl, C_FW_REV) >= 2u) {
		uint32_t es = c_r(g_ctrl, C_EPOCH_SRC);
		if (src_prod - es <= MHI_SRC_BYTES) { g_src_cons = es; g_src_head_kept++; }
	}
	c_w(g_ctrl, C_SRC_CONS, g_src_cons);
	g_epoch_seen = epoch;
	g_have_epoch = 1;
	g_dec_epoch_base = g_pcm_prod;
	dec_epoch_publish();
}

static int page_was_reset(void)
{
	return c_r(g_ctrl, C_PCM_PROD) != g_pcm_prod || c_r(g_ctrl, C_SRC_CONS) != g_src_cons;
}

static void page_resync(uint32_t epoch)
{
	uint32_t src_prod = c_r(g_ctrl, C_SRC_PROD);
	uint32_t src_cons = c_r(g_ctrl, C_SRC_CONS);
	decoder_state_reset();
	g_src_cons = (src_prod - src_cons <= MHI_SRC_BYTES) ? src_cons : src_prod;
	c_w(g_ctrl, C_SRC_CONS, g_src_cons);
	g_epoch_seen = epoch;
	g_have_epoch = 1;
	pcm_resync(c_r(g_ctrl, C_PCM_CONS), "the page no longer holds our PCM_PROD/SRC_CONS");
	g_dec_epoch_base = g_pcm_prod;
	dec_epoch_publish();
}

static uint32_t decode_pass(void)
{
	c_w(g_ctrl, C_DEC_CAPS, MHI_DEC_CAPS_VAL);
	c_w(g_ctrl, C_MAIN_REV, MHI_MAIN_REV_VAL);
	if (c_r(g_ctrl, C_MAGIC) != MHI_CTRL_MAGIC_VAL)
		return 100000u;                          // no MHI fw / ring not armed
	uint32_t epoch = c_r(g_ctrl, C_EPOCH);
	if (page_was_reset())
		page_resync(epoch);
	else if (!g_have_epoch || epoch != g_epoch_seen)
		session_reset(epoch);
	else
		dec_epoch_publish();

	int produced = decode_ahead();
	c_w(g_ctrl, C_MAIN_UP, g_pcm_prod);          // heartbeat

	return produced ? 4000u : 8000u;
}

static void *decode_thread(void *arg)
{
	(void)arg;
	// SCHED_FIFO 46, set EXPLICITLY when the thread is created (mhi_core0_start) -- see there.
	while (!g_quit)
		usleep(decode_pass());
	return NULL;
}

static uint32_t g_pump_cons;         // pump's PCM ring consume cursor (free-run)
static uint32_t g_pump_epoch;
static int      g_pump_have_epoch;
static uint32_t g_pump_under;
static uint32_t g_pump_resyncs;
static int      g_pump_await;        // 1 = a new epoch seen, the decoder has not published its base for it yet
static uint32_t g_pump_await_calls;
static uint32_t g_pump_played;       // PLAYED: frames taken from the PCM ring for the sink in this epoch
static uint32_t g_sink_lead = 1920u; // SINK_LEAD: frames the active leg keeps in /dev/MrAudio (40 ms legacy)
static uint32_t g_pump_valve;        // times the await rule gave up (telemetry: never expected)
#define PUMP_AWAIT_MAX  40u

static void pump_played_reset(uint32_t e)
{
	g_pump_played = 0u;
	c_w(g_ctrl, C_PLAYED, 0u);                  // the count first, its tag last (one reader: the fw)
	c_w(g_ctrl, C_PLAYED_EPOCH, e);
}

static void pump_sync_epoch(void)
{
	uint32_t e = c_r(g_ctrl, C_EPOCH);
	uint32_t pc = c_r(g_ctrl, C_PCM_CONS);
	if (g_pump_have_epoch && pc != g_pump_cons) {
		uint32_t was = g_pump_cons;
		g_pump_cons = pc;
		g_pump_epoch = e;
		g_pump_await = 0;
		pump_played_reset(e);
		g_pump_resyncs++;
		if (mhi_log_this(g_pump_resyncs))
			printf("[mhi] pump: PCM_CONS was reset under us -- cursor %u -> %u, epoch %u (resync #%u)\n",
			       was, pc, e, g_pump_resyncs);
		return;
	}
	if (!g_pump_have_epoch || e != g_pump_epoch) {
		g_pump_epoch = e;
		g_pump_have_epoch = 1;
		g_pump_await = 1;
		g_pump_await_calls = 0;
		pump_played_reset(e);
	}
	if (g_pump_await) {
		uint32_t prod = c_r(g_ctrl, C_PCM_PROD);
		uint32_t start;
		if (c_r(g_ctrl, C_DEC_EPOCH) == g_pump_epoch) {
			uint32_t b = c_r(g_ctrl, C_DEC_EPOCH_BASE);
			start = (prod - b <= MHI_PCM_FRAMES) ? b : prod;
		} else if (++g_pump_await_calls >= PUMP_AWAIT_MAX) {
			start = prod;
			g_pump_valve++;
			if (mhi_log_this(g_pump_valve))
				printf("[mhi] pump: the decoder did not publish epoch %u's base -- starting at PCM_PROD (#%u)\n",
				       g_pump_epoch, g_pump_valve);
		} else
			return;                              // keep awaiting: nothing is consumed meanwhile
		g_pump_cons = start;
		c_w(g_ctrl, C_PCM_CONS, g_pump_cons);
		g_pump_await = 0;
	}
}

void mhi_core0_set_sink_lead(unsigned frames)
{
	g_sink_lead = frames;
}

int mhi_core0_engaged(void)
{
	if (!g_map) return 0;
	if (c_r(g_ctrl, C_MAGIC) != MHI_CTRL_MAGIC_VAL) return 0;
	pump_sync_epoch();
	if (g_pump_await || c_r(g_ctrl, C_PAUSED) != 0u) return 0;
	uint32_t avail = c_r(g_ctrl, C_PCM_PROD) - g_pump_cons;
	return (avail != 0u && avail <= MHI_PCM_FRAMES);
}

void mhi_core0_mix(int16_t *dst, uint32_t frames, int replace)
{
	if (!g_map || c_r(g_ctrl, C_MAGIC) != MHI_CTRL_MAGIC_VAL) {
		if (replace) memset(dst, 0, (size_t)frames * 4u);
		return;
	}
	pump_sync_epoch();
	c_w(g_ctrl, C_SINK_LEAD, g_sink_lead);
	if (g_pump_await || c_r(g_ctrl, C_PAUSED) != 0u) {
		if (replace) memset(dst, 0, (size_t)frames * 4u);
		return;
	}
	uint32_t prod = c_r(g_ctrl, C_PCM_PROD);
	uint32_t gain = c_r(g_ctrl, C_GAIN);
	uint32_t gl = gain >> 16, gr = gain & 0xFFFFu;
	if (gl == 0u && gr == 0u) { gl = 256u; gr = 256u; }   // unpublished -> unity
	uint32_t under = 0u;
	for (uint32_t i = 0; i < frames; i++) {
		int32_t ml = 0, mr = 0;
		uint32_t inflight = prod - g_pump_cons;
		if (inflight != 0u && inflight <= MHI_PCM_FRAMES) {
			uint32_t idx = g_pump_cons & (MHI_PCM_FRAMES - 1u);
			const volatile uint8_t *p = g_pcm + (size_t)idx * 4u;
			int16_t sl = (int16_t)(((uint32_t)p[0] << 8) | p[1]);   // BE -> host
			int16_t sr = (int16_t)(((uint32_t)p[2] << 8) | p[3]);
			ml = ((int32_t)sl * (int32_t)gl) >> 8;                  // MHI vol/pan
			mr = ((int32_t)sr * (int32_t)gr) >> 8;
			g_pump_cons++;
			g_pump_played++;
		} else {
			under++;                                                // ring dry: silence
		}
		int32_t ol = replace ? ml : (int32_t)dst[2 * i]     + ml;
		int32_t orr = replace ? mr : (int32_t)dst[2 * i + 1] + mr;
		if (ol >  32767) ol =  32767; else if (ol < -32768) ol = -32768;
		if (orr > 32767) orr = 32767; else if (orr < -32768) orr = -32768;
		dst[2 * i]     = (int16_t)ol;
		dst[2 * i + 1] = (int16_t)orr;
	}
	c_w(g_ctrl, C_PCM_CONS, g_pump_cons);
	if (under) { g_pump_under += under; c_w(g_ctrl, C_UNDER, g_pump_under); }
	c_w(g_ctrl, C_PLAYED, g_pump_played);
	c_w(g_ctrl, C_PLAYED_EPOCH, g_pump_epoch);
}

static void mhi_bind(volatile uint8_t *m)
{
	g_map  = m;
	g_ctrl = g_map + (MHI_CTRL_PHYS - MHI_CTRL_PHYS);   // == g_map
	g_src  = g_map + (MHI_SRC_PHYS  - MHI_CTRL_PHYS);   // + 0x10000
	g_pcm  = g_map + (MHI_PCM_PHYS  - MHI_CTRL_PHYS);   // + 0x20000
	g_have_epoch = 0;
	g_pcm_prod = 0;
	g_src_cons = 0;
	g_pump_have_epoch = 0;                              // the pump meets the page through the epoch
	g_pump_cons = 0;                                    // rule on its first armed call, as at boot
	g_dec_epoch_base = 0;
	g_pump_await = 0;
	g_pump_await_calls = 0;
	g_pump_played = 0;
}

#ifdef BIGMIG_DE25
/* DE25: map the window with the AMP descriptor, once per launch. Idempotent. */
void mhi_core0_map_de25(int amp_fd)
{
	if (s_de25_mhi) return;
	void *m = mmap(NULL, BM25_MHI_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)BM25_MHI_PA);
	if (m == MAP_FAILED) {
		printf("[mhi] DE25: cannot map the MHI window at %08X (%s) -- no MHI decoder\n", (uint32_t)BM25_MHI_PA,
		       strerror(errno));
		return;
	}
	s_de25_mhi = (volatile uint8_t *)m;
}
#endif
void mhi_core0_start(void)
{
	if (g_running) return;

#ifdef BIGMIG_DE25
	if (!s_de25_mhi) { printf("[mhi] DE25: the MHI window is not mapped -- no MHI decoder\n"); return; }
	void *m = (void *)s_de25_mhi;
#else
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { printf("[mhi] /dev/mem open failed\n"); return; }
	void *m = mmap(0, MHI_MAP_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, MHI_CTRL_PHYS);
	close(fd);
	if (m == MAP_FAILED) { printf("[mhi] mmap failed\n"); return; }
#endif

	mhi_bind((volatile uint8_t *)m);

	g_quit = 0;
	pthread_attr_t attr;
	struct sched_param sp;
	memset(&sp, 0, sizeof sp);
	sp.sched_priority = MHI_DECODE_FIFO_PRIO;
	pthread_attr_init(&attr);
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
	pthread_attr_setschedparam(&attr, &sp);
	int rc = pthread_create(&g_thread, &attr, decode_thread, NULL);
	if (rc != 0) {
		printf("[mhi] SCHED_FIFO(%d) refused (%s) -- retrying at default priority\n",
		       MHI_DECODE_FIFO_PRIO, strerror(rc));
		memset(&sp, 0, sizeof sp);
		pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
		pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
		pthread_attr_setschedparam(&attr, &sp);
		rc = pthread_create(&g_thread, &attr, decode_thread, NULL);
	}
	pthread_attr_destroy(&attr);
	if (rc != 0) {
		printf("[mhi] decode thread would not start (%s)\n", strerror(rc));
#ifndef BIGMIG_DE25
		munmap(m, MHI_MAP_LEN);
#endif
		g_map = NULL;
		return;
	}
	g_running = 1;
	printf("[mhi] core#0 decode thread up (SCHED_FIFO %d, %u ms PCM lead, minimp3 caps 0x%x, ctrl rev %u)\n",
	       MHI_DECODE_FIFO_PRIO, (MHI_PCM_FRAMES - PCM_RESERVE) * 1000u / OUT_HZ, MHI_DEC_CAPS_VAL, MHI_MAIN_REV_VAL);
}

void mhi_core0_stop(void)
{
	if (!g_running) return;
	g_quit = 1;
	pthread_join(g_thread, NULL);
#ifdef BIGMIG_DE25
	g_map = NULL;               /* the window stays mapped for the life of Main (mhi_core0_map_de25) */
#else
	if (g_map) { munmap((void *)g_map, MHI_MAP_LEN); g_map = NULL; }
#endif
	g_running = 0;
	printf("[mhi] core#0 decode thread stopped\n");
}
