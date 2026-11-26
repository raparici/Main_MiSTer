/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the audio pump to /dev/MrAudio, and the core #0 mixer when the firmware hands it the mixing. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <endian.h>
#include <time.h>
#include <sys/mman.h>
#include "bigmig_uaesnd.h"
#include "uaesnd_mixcore.h"
#include "mhi_decode_core0.h"

// ---- contract (must match Emu68-A9/src/pistorm/amiga_memmap.h UAESND_*) -----
#define UAESND_RING_PHYS    0x28630000u
#define UAESND_RING_BYTES   0x10000u
#define UAESND_CTRL_OFF     0x10000u        // CTRL sits right after the ring
#define UAESND_MAP_LEN      (UAESND_RING_BYTES + 0x1000u)
#ifdef BIGMIG_DE25
#include "../../de25/include/bigmig_de25.h"
#undef UAESND_RING_PHYS
#define UAESND_RING_PHYS ((uint32_t)BM25_UAESND_PA)
static_assert(UAESND_MAP_LEN == BM25_UAESND_SIZE, "the contract's UAESND window is the DE10's ring + ctrl page");
static volatile uint8_t *s_de25_ring;
#define BM25_MRAUDIO_KO "/media/fat/linux/mister_audio_de25.ko"
#endif
#define C_MAGIC   0x00u
#define C_PROD    0x04u
#define C_CONS    0x08u
#define C_STG_CONS_FRAMES_W 0x78u  /* Main's 48 kHz wall clock (fw timer source) */
#define C_MAINUP  0x0Cu
#define C_UNDER   0x10u
#define C_STATE   0x14u
#define C_TICKS   0x18u
#define C_MODE    0x1Cu
#define UAESND_MAGIC  0x424D4155u           // 'BMAU'

#define OUT_RATE        48000u
#define BYTES_FRAME     4u
#define BYTES_PER_MS    (OUT_RATE * BYTES_FRAME / 1000u)   /* 192 bytes/ms */

#define LEAD_TARGET_MS  40u
#define LEAD_TARGET_B   (LEAD_TARGET_MS * BYTES_PER_MS)   /* 7680 bytes        */
#define STG_LEAD_TARGET_MS  144u
#define STG_LEAD_TARGET_B   (STG_LEAD_TARGET_MS * BYTES_PER_MS)
#define STG_DEV_FLOOR_B     (20u * BYTES_PER_MS)   /* elastic sag floor */
#define STG_ON_FILE "/media/fat/config/bigmig-staging.on"
static int stg_disabled;
#define POLL_US          5000u
#define POLL_US_IDLE     20000u
#define STG_IDLE_STOP_WRITES 1

#define STG_IDLE_LEVERS 0

#define STG_IDLE_DWELL_BEATS 600u
#define CHECK_EVERY_US  250000u

#define STG_MAX_BEAT_FRAMES  4800u          /* 100 ms */

static volatile uint8_t *g_map;
static int         g_fd = -1;
static pthread_t   g_thread;
static volatile int g_quit;
static int         g_running;

static uaesnd_mc   g_mc;
static uint8_t     g_mixbuf[STG_MAX_BEAT_FRAMES * BYTES_FRAME]
                   __attribute__((aligned(16)));

static inline uint32_t c_r(uint32_t off)
{
	const volatile uint8_t *p = g_map + UAESND_CTRL_OFF + off;
	uint32_t v;
	memcpy(&v, (const void *)p, 4);
	return be32toh(v);                       // core#1 is BE8; control words are BE
}

static inline void c_w(uint32_t off, uint32_t val)
{
	volatile uint8_t *p = g_map + UAESND_CTRL_OFF + off;
	uint32_t v = htobe32(val);
	memcpy((void *)p, &v, 4);
}

static long mraudio_len(void)
{
	char buf[256];
	int fd = open("/dev/MrAudio", O_RDONLY);
	if (fd < 0) return -1;
	int n = (int)read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) return -1;
	buf[n] = 0;
	char *p = strstr(buf, "len:");
	if (!p) return -1;
	return strtol(p + 4, NULL, 10);
}
#ifdef BIGMIG_DE25
static uint64_t pump_device_frames(void)
{
	long len = mraudio_len();
	return (len > 0) ? (uint64_t)len / BYTES_FRAME : 0u;
}
#endif

#define UAESND_PUMP_FIFO_PRIO 47

static void pump_set_rt(int on)
{
	struct sched_param sp;
	memset(&sp, 0, sizeof sp);
	sp.sched_priority = UAESND_PUMP_FIFO_PRIO;
	int e = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
	if (e) printf("[uaesnd] SCHED_FIFO(%d) refused (%s) — the %s leg runs at normal priority\n",
	              UAESND_PUMP_FIFO_PRIO, strerror(e), on ? "mixer" : "legacy");
	else if (on) printf("[uaesnd] mixer leg: SCHED_FIFO(%d)\n", UAESND_PUMP_FIFO_PRIO);
}

static void *pump_thread(void *)
{
	int   wfd = -1;
	uint64_t written = 0;
	uint64_t t0_us = 0, last_check_us = 0;                    // frames handed to the device
	int   active = 0;
	int   stg_active = 0;
	uint64_t stg_written = 0, stg_t0_us = 0, stg_last_check_us = 0;
	uint32_t stg_idle_beats = 0;
	int      stg_was_idle = 0;
	int      combine_active = 0;             // 1 = MHI is engaged; wall-clock paced
	uint64_t cb_written = 0, cb_t0_us = 0, cb_last_check_us = 0;
#ifdef BIGMIG_DE25
	uint32_t cb_entries = 0;
#endif

	while (!g_quit)
	{
		if (!stg_disabled) uaesnd_mc_announce(&g_mc);

		if (c_r(C_MAGIC) != UAESND_MAGIC)    // firmware has not armed the ring
		{
			if (wfd >= 0) { close(wfd); wfd = -1; }
			active = 0;
			if (stg_active) { stg_active = 0; pump_set_rt(0); }
			usleep(200000);
			continue;
		}

		if (uaesnd_mc_fw_on(&g_mc))
		{
			if (active) { active = 0; }      // retire the legacy pacing leg

			if (!stg_active)
			{
				if (wfd < 0) wfd = open("/dev/MrAudio", O_WRONLY);
				if (wfd < 0) { usleep(500000); continue; }
				uaesnd_mc_rearm(&g_mc);
				struct timespec ts0;
				clock_gettime(CLOCK_MONOTONIC, &ts0);
				stg_t0_us = (uint64_t)ts0.tv_sec * 1000000ull + (uint64_t)ts0.tv_nsec / 1000ull;
				stg_last_check_us = stg_t0_us;
				stg_idle_beats = 0;
				stg_was_idle = 0;
				stg_written = 0;
				stg_active = 1;
				pump_set_rt(1);
				printf("[uaesnd] STAGING mixer active (%s, %u ms target in the device)\n",
				       g_mc.use_neon ? "NEON" : "scalar", STG_LEAD_TARGET_MS);
			}

			// same clock-paced beat + drift law as the legacy leg
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			uint64_t now_us = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
			uint64_t due = (now_us - stg_t0_us) * OUT_RATE / 1000000ull
			             + STG_LEAD_TARGET_B / BYTES_FRAME;

			if (now_us - stg_last_check_us >= CHECK_EVERY_US)
			{
				stg_last_check_us = now_us;
				long len = mraudio_len();
				if (len >= 0)
				{
					long want = (long)STG_LEAD_TARGET_B;
					if (len > want * 3 ||
					    (len < (long)STG_DEV_FLOOR_B &&
					     uaesnd_mc_headroom(&g_mc) == 0u))
					{
						stg_t0_us = now_us;
						stg_written = (uint64_t)len / BYTES_FRAME;
						printf("[uaesnd] staging re-baseline (device len %ld)\n", len);
						continue;
					}
				}
			}

			int stg_quiet = STG_IDLE_LEVERS && (c_r(C_MODE) == 0u) && (uaesnd_mc_headroom(&g_mc) == 0u);
			if (stg_quiet) { if (stg_idle_beats < STG_IDLE_DWELL_BEATS) stg_idle_beats++; }
			else stg_idle_beats = 0;
			int stg_idle = (stg_idle_beats >= STG_IDLE_DWELL_BEATS);
			if (stg_was_idle && !stg_idle)
			{
				stg_t0_us = now_us;
				stg_last_check_us = now_us;
				stg_written = 0;
			}
			stg_was_idle = stg_idle;

			if (stg_written < due)
			{
				uint32_t n = (uint32_t)(due - stg_written);
				if (n > STG_MAX_BEAT_FRAMES) n = STG_MAX_BEAT_FRAMES;
				uint32_t hr = uaesnd_mc_headroom(&g_mc);
				if (hr < n)
				{
					long len2 = mraudio_len();
					if (len2 >= 0 && len2 > (long)STG_DEV_FLOOR_B)
						n = hr;                    // sag: the device carries the gap
				}
				if (n)
				{
					if (stg_idle)
					{
						stg_written = due;
					}
					else
					{
						uaesnd_mc_mix(&g_mc, g_mixbuf, n);
						mhi_core0_set_sink_lead(STG_LEAD_TARGET_B / BYTES_FRAME);
						mhi_core0_mix((short*)g_mixbuf, n, /*replace=*/0);
						ssize_t w = write(wfd, g_mixbuf, (size_t)n * BYTES_FRAME);
						if (w > 0) stg_written += (uint64_t)w / BYTES_FRAME;
					}
				}
			}

			c_w(C_STG_CONS_FRAMES_W, (uint32_t)(due & 0xffffffffu));
			c_w(C_MAINUP, (uint32_t)(stg_written & 0xffffffffu));
			usleep(stg_idle ? POLL_US_IDLE : POLL_US);
			continue;
		}
		else if (stg_active)                 // firmware left staging (guest reset)
		{
			stg_active = 0;
			pump_set_rt(0);
			printf("[uaesnd] staging off — legacy pump resumes\n");
		}

		uint32_t prod = c_r(C_PROD), cons = c_r(C_CONS);
		uint32_t avail = prod - cons;        // free-running counters, wrap is fine
		if (avail > UAESND_RING_BYTES)
		{
			c_w(C_CONS, prod);
			active = 0;
			usleep(5000);
			continue;
		}

		if (mhi_core0_engaged())
		{
			if (active) active = 0;          // hand the sink to the combine leg
			if (wfd < 0) { wfd = open("/dev/MrAudio", O_WRONLY);
			               if (wfd < 0) { usleep(500000); continue; } }
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			uint64_t now_us = (uint64_t)ts.tv_sec*1000000ull + (uint64_t)ts.tv_nsec/1000ull;
			if (!combine_active)             // entering combine: baseline the clock
			{
				combine_active = 1;
#ifdef BIGMIG_DE25
				cb_t0_us = now_us; cb_last_check_us = now_us;
				cb_written = pump_device_frames();
				cb_entries++;
				if (cb_entries <= 8u || cb_entries % 100u == 0u)
					printf("[uaesnd] MHI combine leg on (#%u, the device holds %llu frames)\n", cb_entries,
					       (unsigned long long)cb_written);
#else
				cb_t0_us = now_us; cb_last_check_us = now_us; cb_written = 0;
#endif
			}
			uint64_t due = (now_us - cb_t0_us)*OUT_RATE/1000000ull
			             + LEAD_TARGET_B/BYTES_FRAME;
			if (now_us - cb_last_check_us >= CHECK_EVERY_US)
			{
				cb_last_check_us = now_us;
				long len = mraudio_len();
				if (len >= 0 && (len > (long)LEAD_TARGET_B*3 || len < (long)LEAD_TARGET_B/3))
				{
					cb_t0_us = now_us; cb_written = (uint64_t)len/BYTES_FRAME;
					c_w(C_MAINUP, (uint32_t)cb_written); usleep(POLL_US); continue;
				}
			}
			if (cb_written < due)
			{
				uint32_t n = (uint32_t)(due - cb_written);
				if (n > STG_MAX_BEAT_FRAMES) n = STG_MAX_BEAT_FRAMES;
				// AHI into g_mixbuf: S16LE bytes from the ring (silence for gaps).
				uint32_t got = 0;
				for (uint32_t i = 0; i < n; i++)
				{
					uint32_t inflight = prod - (cons + got*BYTES_FRAME);
					if (inflight != 0u && inflight <= UAESND_RING_BYTES)
					{
						uint32_t off = (cons + got*BYTES_FRAME) & (UAESND_RING_BYTES - 1u);
						memcpy(g_mixbuf + (size_t)i*BYTES_FRAME,
						       (const void*)(g_map + off), BYTES_FRAME);
						got++;
					}
					else memset(g_mixbuf + (size_t)i*BYTES_FRAME, 0, BYTES_FRAME);
				}
				// Sum the decoded MHI PCM (host S16, vol/pan applied, clamped).
				mhi_core0_set_sink_lead(LEAD_TARGET_B / BYTES_FRAME);
				mhi_core0_mix((short*)g_mixbuf, n, /*replace=*/0);
				ssize_t w = write(wfd, g_mixbuf, (size_t)n*BYTES_FRAME);
				if (w > 0)
				{
					cons += got*BYTES_FRAME;         // AHI consumed = frames taken
					cb_written += (uint64_t)w/BYTES_FRAME;
					c_w(C_CONS, cons);
				}
			}
			c_w(C_MAINUP, (uint32_t)cb_written);
			usleep(POLL_US);
			continue;
		}
		else if (combine_active)
		{
			combine_active = 0;              // MHI stopped: legacy leg re-baselines
			active = 0;
		}

		if (avail == 0)
		{
			if (active) { active = 0; if (wfd >= 0) { close(wfd); wfd = -1; } }
			usleep(50000);
			continue;
		}

		if (!active)
		{
			if (wfd < 0) wfd = open("/dev/MrAudio", O_WRONLY);
			if (wfd < 0) { usleep(500000); continue; }
			struct timespec ts0;
			clock_gettime(CLOCK_MONOTONIC, &ts0);
			t0_us = (uint64_t)ts0.tv_sec * 1000000ull + (uint64_t)ts0.tv_nsec / 1000ull;
			last_check_us = t0_us;
#ifdef BIGMIG_DE25
			written = pump_device_frames();
			active = 1;
			printf("[uaesnd] pump active (clock-paced, %u ms target in the device, holding %llu frames)\n",
			       LEAD_TARGET_MS, (unsigned long long)written);
#else
			written = 0;
			active = 1;
			printf("[uaesnd] pump active (clock-paced, %u ms target in the device)\n",
			       LEAD_TARGET_MS);
#endif
		}

		// ---- the beat: wall clock, not the status file ----------------------
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		uint64_t now_us = (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
		uint64_t el_us  = now_us - t0_us;
		uint64_t due = el_us * OUT_RATE / 1000000ull + LEAD_TARGET_B / BYTES_FRAME;

		if (now_us - last_check_us >= CHECK_EVERY_US)
		{
			last_check_us = now_us;
			long len = mraudio_len();
			if (len >= 0)
			{
				long want = (long)LEAD_TARGET_B;
				if (len > want * 3 || len < want / 3)
				{
					t0_us = now_us;
					written = (uint64_t)len / BYTES_FRAME;
					c_w(C_UNDER, c_r(C_UNDER) + 1u);   // visible, not silent
					continue;
				}
			}
		}

		if (written < due)
		{
			uint32_t want = (uint32_t)((due - written) * BYTES_FRAME);
			uint32_t n = (avail < want) ? avail : want;
			n -= n % BYTES_FRAME;

			uint32_t off = cons & (UAESND_RING_BYTES - 1u);
			uint32_t first = UAESND_RING_BYTES - off;
			if (first > n) first = n;
			ssize_t w = (n > 0) ? write(wfd, (const void *)(g_map + off), first) : 0;
			if (w > 0)
			{
				uint32_t done = (uint32_t)w;
				if (done == first && n > first)
				{
					ssize_t w2 = write(wfd, (const void *)g_map, n - first);
					if (w2 > 0) done += (uint32_t)w2;
				}
				done -= done % BYTES_FRAME;
				cons += done;
				written += done / BYTES_FRAME;
				c_w(C_CONS, cons);
			}
		}

		c_w(C_MAINUP, (uint32_t)(written & 0xffffffffu));
		usleep(POLL_US);
	}

	if (stg_active) pump_set_rt(0);
	if (wfd >= 0) close(wfd);
	return NULL;
}

#ifdef BIGMIG_DE25
/* DE25: /dev/MrAudio is a module of ours (de25/kmod/mister_audio_de25.ko), loaded here when absent, as the
 * loader loads bigmig_amp.ko. Loading touches no fabric (the module reads its LW-bridge block only at open);
 * a core without the ALSA player answers its open() for writing with ENODEV, and the pump keeps retrying. */
static void bm25_mraudio_load(void)
{
	if (access("/dev/MrAudio", F_OK) == 0) return;
	printf("[uaesnd] DE25: /dev/MrAudio absent -- insmod %s\n", BM25_MRAUDIO_KO);
	FILE *p = popen("insmod " BM25_MRAUDIO_KO " 2>&1", "r");
	if (!p) { printf("[uaesnd] DE25: popen(insmod) failed (%s)\n", strerror(errno)); return; }
	char line[256];
	while (fgets(line, sizeof line, p)) printf("[uaesnd] DE25: insmod: %s", line);
	int st = pclose(p);
	for (int i = 0; i < 100 && access("/dev/MrAudio", F_OK) != 0; i++) usleep(10000);
	printf("[uaesnd] DE25: insmod status %d, /dev/MrAudio %s\n", st,
	       access("/dev/MrAudio", F_OK) == 0 ? "present" : "STILL ABSENT (no audio)");
}

/* DE25: map the ring window with the loader's descriptor and MHI's windows
 * (mhi_decode_core0.c), from the loader once /dev/bigmig_amp is open -- before core identify's
 * bigmig_uaesnd_start() needs them. Idempotent: a relaunch finds them mapped. */
void bigmig_uaesnd_start_de25(int amp_fd)
{
	if (!s_de25_ring)
	{
		void *m = mmap(NULL, BM25_UAESND_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)BM25_UAESND_PA);
		if (m == MAP_FAILED)
		{
			printf("[uaesnd] DE25: cannot map the ring at %08X (%s) -- no audio pump\n", (uint32_t)BM25_UAESND_PA,
			       strerror(errno));
			return;
		}
		s_de25_ring = (volatile uint8_t *)m;
	}
	mhi_core0_map_de25(amp_fd);
}
#endif
void bigmig_uaesnd_start(void)
{
	if (g_running) return;

#ifdef BIGMIG_DE25
	if (!s_de25_ring) { printf("[uaesnd] DE25: the ring window is not mapped -- no audio pump\n"); return; }
	void *m = (void *)s_de25_ring;
	bm25_mraudio_load();
#else
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { printf("[uaesnd] /dev/mem open failed\n"); return; }
	void *m = mmap(0, UAESND_MAP_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd, UAESND_RING_PHYS);
	close(fd);
	if (m == MAP_FAILED) { printf("[uaesnd] mmap failed\n"); return; }
#endif
	g_map = (volatile uint8_t *)m;
	g_fd = 0;

	int use_neon = 1;
	stg_disabled = (access(STG_ON_FILE, F_OK) != 0);
	if (stg_disabled)
		printf("[uaesnd] mixing on core#1 (legacy pump); create %s to try staging\n", STG_ON_FILE);
	else
		printf("[uaesnd] STAGING ENABLED by %s — mixing on core#0\n", STG_ON_FILE);
	uaesnd_mc_init(&g_mc, g_map + UAESND_CTRL_OFF, g_map, use_neon);
	if (!stg_disabled) uaesnd_mc_announce(&g_mc);
	memset(g_mixbuf, 0, sizeof g_mixbuf);    // prefault: mlockall(MCL_CURRENT)

	mhi_core0_start();

	g_quit = 0;
	pthread_attr_t attr;
	struct sched_param sp;
	memset(&sp, 0, sizeof sp);
	sp.sched_priority = UAESND_PUMP_FIFO_PRIO;
	pthread_attr_init(&attr);
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
	pthread_attr_setschedparam(&attr, &sp);
	int rc = pthread_create(&g_thread, &attr, pump_thread, NULL);
	if (rc != 0)
	{
		printf("[uaesnd] SCHED_FIFO(%d) refused (%s) — retrying at default priority\n",
		       UAESND_PUMP_FIFO_PRIO, strerror(rc));
		memset(&sp, 0, sizeof sp);
		pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
		pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
		pthread_attr_setschedparam(&attr, &sp);
		rc = pthread_create(&g_thread, &attr, pump_thread, NULL);
	}
	pthread_attr_destroy(&attr);
	if (rc != 0)
	{
		printf("[uaesnd] pump thread would not start (%s)\n", strerror(rc));
		mhi_core0_stop();
#ifndef BIGMIG_DE25
		munmap(m, UAESND_MAP_LEN);
#endif
		g_map = NULL;
		return;
	}
	g_running = 1;
	printf("[uaesnd] pump thread up (SCHED_FIFO %d both legs; cap '%s' announced, %s)\n", UAESND_PUMP_FIFO_PRIO,
	       "B81a", uaesnd_mc_have_neon() ? (use_neon ? "NEON" : "scalar (forced)") : "scalar (no NEON build)");
}

void bigmig_uaesnd_stop(void)
{
	mhi_core0_stop();
	if (!g_running) return;
	g_quit = 1;
	pthread_join(g_thread, NULL);
#ifdef BIGMIG_DE25
	g_map = NULL;               /* the window stays mapped for the life of Main (bigmig_uaesnd_start_de25) */
#else
	if (g_map) { munmap((void *)g_map, UAESND_MAP_LEN); g_map = NULL; }
#endif
	g_running = 0;
	printf("[uaesnd] pump stopped\n");
}
