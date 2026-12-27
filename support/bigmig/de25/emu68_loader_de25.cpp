/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: the Emu68 loader (the contract window, the HEALTH and LAUNCH pages, PSCI through bigmig_amp.ko). */

#ifndef BIGMIG_DE25
#error "emu68_loader_de25.cpp is the DE25 loader: build it with -DBIGMIG_DE25 (see the Makefile)"
#endif

#include "../emu68_loader.h"
#include "../emu68_amp.h"
#include "../bigmig.h"               /* InfoQueued() */
#include "../bigmig_config.h"
#include "../bigmig_share.h"         /* bigmig_share_start_de25(): the Share's window (contract 1.2) */
#include "../bigmig_uaesnd.h"        /* bigmig_uaesnd_start_de25(): bigmigAHI's and MHI's windows (contract 1.5) */
#include "../bigmig_hostspeed.h"
#include "../../../menu.h"           /* Info() */
#include "../../../user_io.h"        /* HomeDir(), user_io_get_kbd_reset() */
#include "../../../hardware.h"       /* GetTimer()/CheckTimer(): the 100 ms watch */
#include "../../../file_io.h"        /* getFullPath() */
#include "../../../cfg.h"            /* cfg.bigmig_dtb (INI BIGMIG_DTB) */
#include "../../../de25/include/bigmig_de25.h"
#include "../../../de25/kmod/bigmig_amp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pthread.h>
#include <sched.h>

#include "bm25_affinity.h"

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "bm25_be32() swaps: the contract's words are big-endian and this Main is little-endian"
#endif

/* ---- the files and the bounds ------------------------------------------------------------- */
#define BM25_AMP_KO_PATH        "/media/fat/linux/bigmig_amp.ko"
/* The synthetic DTB handed to Emu68 in x0.  INI key BIGMIG_DTB overrides it (cfg.cpp), e.g. under
   [bigmig] for the first board test: /media/fat/linux/bigmig-de25-noseam.dtb never names the seam,
   so that launch cannot touch the h2f bridge. */
#define BM25_DTB_DEFAULT_PATH   "/media/fat/linux/bigmig-de25.dtb"
#define BM25_KILLSWITCH_FILE    "/media/fat/linux/hybrid_mode.txt"   /* the DE10's kill-switch, same meaning */
/* "<n>\n" = Linux cpu<n> was offlined BY this loader (this Main or an earlier one in this boot) and
   has not been given back.  /run is tmpfs: a reboot forgets it, as it should -- the CPU is Linux's
   again after a reboot. */
#define BM25_CPU_MARKER         "/run/bigmig-de25.cpu"
#define BM25_3D_MPIDR           0x300UL
#define BM25_CPU3_MARKER        "/run/bigmig-de25.cpu3"

#define BM25_HEALTH_TIMEOUT_MS  8000u
#define BM25_STOP_TIMEOUT_MS    1000u
#define BM25_POLL_MS            10u
#define BM25_LOG_TAIL_BYTES     4096u

#define PSCI_AFF_ON             0
#define PSCI_AFF_OFF            1
#define PSCI_AFF_ON_PENDING     2

/* ==== the boot log (the DE10's, unchanged in behaviour) ======================================
 * Every loader step + result goes to /media/fat/emu68_boot.log, timestamped, fsync'd per line (the
 * box may wedge on the next access), mirrored to stdout.  A new attempt rotates the previous log
 * to .prev; lines outside an attempt (stop, veto) append. */
#define EMU68_BOOT_LOG_PATH "/media/fat/emu68_boot.log"

static void emu68_vlog(int truncate, const char *fmt, va_list ap)
{
	char msg[512];
	vsnprintf(msg, sizeof msg, fmt, ap);

	printf("[emu68] %s\n", msg);

	if (truncate)
		rename(EMU68_BOOT_LOG_PATH, EMU68_BOOT_LOG_PATH ".prev");

	int fd = open(EMU68_BOOT_LOG_PATH, O_WRONLY | O_CREAT | O_CLOEXEC | (truncate ? O_TRUNC : O_APPEND), 0644);
	if (fd < 0) return;

	struct timeval tv;
	struct tm tm;
	gettimeofday(&tv, NULL);
	localtime_r(&tv.tv_sec, &tm);

	char line[600];
	int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03ld %s\n",
	                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
	                 tm.tm_hour, tm.tm_min, tm.tm_sec, (long)(tv.tv_usec / 1000), msg);
	if (n > 0) {
		if (n > (int)sizeof(line) - 1) n = (int)sizeof(line) - 1;
		if (write(fd, line, (size_t)n) < 0) { /* nothing more we can do */ }
		fsync(fd);
	}
	close(fd);

	if (truncate) {
		int dfd = open("/media/fat", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (dfd >= 0) { fsync(dfd); close(dfd); }
	}
}

void emu68_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	emu68_vlog(0, fmt, ap);
	va_end(ap);
}

static void emu68_log_begin(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void emu68_log_begin(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	emu68_vlog(1, fmt, ap);
	va_end(ap);
}

static char g_next_attempt_lines[2048];

void emu68_log_next_attempt(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	size_t used = strlen(g_next_attempt_lines), len = strlen(line);
	if (used + len + 2 > sizeof g_next_attempt_lines) return;
	memcpy(g_next_attempt_lines + used, line, len);
	g_next_attempt_lines[used + len] = '\n';
	g_next_attempt_lines[used + len + 1] = 0;
}

static void emu68_log_flush_next_attempt(void)
{
	for (char *p = g_next_attempt_lines; *p; )
	{
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		if (*p) emu68_log("%s", p);
		if (!nl) break;
		p = nl + 1;
	}
	g_next_attempt_lines[0] = 0;
}

static void emu68_popup_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void emu68_popup_fail(const char *fmt, ...)
{
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	emu68_log("OSD-POPUP(fail): %s", msg);
	Info(msg, 10000);
}

static void emu68_popup_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void emu68_popup_ok(const char *fmt, ...)
{
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	emu68_log("OSD-POPUP(ok): %s", msg);
	InfoQueued(msg, 4000);
}

/* ==== process-local records (the DE10's) ===================================================== */
static int g_emu68_started = 0;     /* advisory: the OSD's idempotency hint, never a safety gate */
static int g_launching = 0;

int emu68_is_started(void)        { return g_emu68_started; }
int emu68_launch_active(void)     { return g_launching; }
void emu68_seam_forget(void)      { /* DE25: nothing to forget -- this loader never probes the seam */ }

static char   g_staged_kick_path[1024];
static off_t  g_staged_kick_size;
static time_t g_staged_kick_mtime;

int emu68_staged_kick_matches(const char *kick_path)
{
	if (!kick_path) kick_path = EMU68_DEFAULT_KICK_PATH;
	if (!g_staged_kick_path[0]) return 0;
	if (strcmp(g_staged_kick_path, kick_path)) return 0;
	struct stat st;
	if (stat(kick_path, &st) != 0) return 0;
	return st.st_size == g_staged_kick_size && st.st_mtime == g_staged_kick_mtime;
}

/* The core's own game folder (games/Amiga for Minimig AND BigMig, user_io_get_core_path), as on the
   DE10.  DE25: "KICK.ROM", the name bigmig_cfg_defaults() writes, where the DE10 loader said
   "kick.rom" -- one name for one file. */
const char *emu68_default_kick_path(void)
{
	static char path[1024];
	char rel[1024];
	snprintf(rel, sizeof rel, "%s/KICK.ROM", HomeDir(NULL));
	snprintf(path, sizeof path, "%s", getFullPath(rel));
	return path;
}

static emu68_chipset_reset_fn g_chipset_reset = NULL;

void emu68_set_chipset_reset_hook(emu68_chipset_reset_fn fn)
{
	g_chipset_reset = fn;
	emu68_log("chipset-reset hook %s", fn ? "INSTALLED (staging will run with the chipset held)"
	                                      : "cleared (staging runs with the chipset live)");
}

/* ==== the contract's words: ONE swap ========================================================= */
static inline uint32_t bm25_be32(uint32_t v) { return __builtin_bswap32(v); }

static inline uint32_t bm25_rd32(const volatile uint8_t *page, uint32_t off)
{
	return bm25_be32(*(const volatile uint32_t *)(page + off));
}

static inline void bm25_wr32(volatile uint8_t *page, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(page + off) = bm25_be32(v);
}

/* Every store made through the window has left this CPU before what follows (the next store, the
   START ioctl).  The window is Normal-NC (write-combining): ordering needs a barrier, and the other
   observer is a core that starts with its MMU off, so a full-system DSB. */
static inline void bm25_barrier(void)
{
#if defined(__aarch64__)
	__asm__ __volatile__("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

/* The arm64 Image header and the FDT header are LITTLE- and BIG-endian file formats, not contract
   words; read them byte by byte so no second swap helper exists. */
static uint64_t le64_at(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
	return v;
}

static uint32_t be32_at(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* ==== /dev/bigmig_amp ======================================================================= */
static int bm25_insmod(void)
{
	if (access(BIGMIG_AMP_DEV, F_OK) == 0) return 0;
	if (access(BM25_AMP_KO_PATH, R_OK) != 0)
	{
		int e = errno;
		emu68_log("AMP: %s absent and %s not readable (%s) -- no CPU can be started",
		          BIGMIG_AMP_DEV, BM25_AMP_KO_PATH, strerror(e));
		return -1;
	}
	emu68_log("AMP: %s absent -- insmod %s", BIGMIG_AMP_DEV, BM25_AMP_KO_PATH);
	FILE *p = popen("insmod " BM25_AMP_KO_PATH " 2>&1", "r");
	if (!p)
	{
		int e = errno;
		emu68_log("AMP: popen(insmod) failed (%s)", strerror(e));
		return -1;
	}
	char line[256];
	while (fgets(line, sizeof line, p))
	{
		line[strcspn(line, "\r\n")] = 0;
		if (line[0]) emu68_log("AMP: insmod: %s", line);
	}
	int st = pclose(p);
	emu68_log("AMP: insmod exit status %d", (st != -1 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1);
	/* devtmpfs creates the node inside misc_register(); give udev a moment anyway. */
	for (int i = 0; i < 100 && access(BIGMIG_AMP_DEV, F_OK) != 0; i++) usleep(10000);
	if (access(BIGMIG_AMP_DEV, F_OK) != 0)
	{
		emu68_log("AMP: %s did not appear within 1 s of the insmod", BIGMIG_AMP_DEV);
		return -1;
	}
	return 0;
}

static int g_amp_pinned = -1;

static void bm25_dev_close(int fd)
{
	if (fd >= 0 && fd != g_amp_pinned) close(fd);
}

/* One opener at a time (the module's rule): another process may hold the device for a moment, so
   EBUSY is retried for up to 1 s.  Returns the fd or -1 (logged unless `quiet_absent` and the node
   simply does not exist). */
static int bm25_dev_open(int may_insmod, int quiet_absent)
{
	if (g_amp_pinned >= 0) return g_amp_pinned;
	if (may_insmod)
	{
		if (bm25_insmod() < 0) return -1;
	}
	else if (access(BIGMIG_AMP_DEV, F_OK) != 0)
	{
		if (!quiet_absent) emu68_log("AMP: %s absent", BIGMIG_AMP_DEV);
		return -1;
	}
	int fd = -1, e = 0;
	for (int i = 0; i < 50; i++)
	{
		fd = open(BIGMIG_AMP_DEV, O_RDWR | O_SYNC | O_CLOEXEC);
		e = errno;
		if (fd >= 0 || e != EBUSY) break;
		usleep(20000);
	}
	if (fd < 0) emu68_log("AMP: open %s failed (%s)%s", BIGMIG_AMP_DEV, strerror(e),
	                      e == EBUSY ? " -- another opener holds it (a probe?)" : "");
	return fd;
}

int emu68_de25_cpuclk(unsigned mhz, unsigned flags, struct bigmig_amp_cpuclk *out)
{
	int fd = bm25_dev_open(1, 1);
	if (fd < 0) return -ENODEV;
	struct bigmig_amp_cpuclk c;
	memset(&c, 0, sizeof c);
	c.mhz = mhz;
	c.flags = flags;
	int r = ioctl(fd, BIGMIG_AMP_CPUCLK, &c);
	int e = errno;
	if (fd != g_amp_pinned) close(fd);
	if (out) *out = c;
	if (r < 0)
	{
		emu68_log("cpuclk %u MHz%s: ioctl failed (%s); smc status %d, A76 %u MHz", mhz,
		          (flags & BIGMIG_AMP_CPUCLK_VALIDATE) ? " (validate)" : "", strerror(e), c.smc_status, c.mhz_now);
		return -e;
	}
	emu68_log("cpuclk %u MHz%s: OK, A76 %u MHz, DSU %u MHz, relock %u ticks (%.1f us)", mhz,
	          (flags & BIGMIG_AMP_CPUCLK_VALIDATE) ? " (validate)" : "", c.mhz_now, c.dsu_mhz, c.lock_ticks,
	          c.lock_ticks / 400.0);
	return 0;
}

static volatile uint8_t *g_board_launch;
static char g_hwmon_temp_path[96];
static int  g_hwmon_looked;
static volatile uint8_t *bm25_map(int fd, unsigned long pa, unsigned long len);   /* defined below */

static int bm25_hwmon_read_mc(void)
{
	if (!g_hwmon_looked)
	{
		g_hwmon_looked = 1;
		for (int i = 0; i < 16 && !g_hwmon_temp_path[0]; i++)
		{
			char p[64], name[32] = "";
			snprintf(p, sizeof p, "/sys/class/hwmon/hwmon%d/name", i);
			FILE *f = fopen(p, "r");
			if (!f) continue;
			if (!fgets(name, sizeof name, f)) name[0] = 0;
			fclose(f);
			if (!strncmp(name, "soc64hwmon", 10))
				snprintf(g_hwmon_temp_path, sizeof g_hwmon_temp_path, "/sys/class/hwmon/hwmon%d/temp1_input", i);
		}
		if (g_hwmon_temp_path[0]) emu68_log("board info: the die temperature from %s", g_hwmon_temp_path);
		else emu68_log("board info: no soc64hwmon in /sys/class/hwmon -- the temperature stays 0 (unknown)");
	}
	if (!g_hwmon_temp_path[0]) return 0;
	FILE *f = fopen(g_hwmon_temp_path, "r");
	if (!f) return 0;
	long v = 0;
	if (fscanf(f, "%ld", &v) != 1) v = 0;
	fclose(f);
	return (int)v;
}

static volatile int g_temp_mc;
static int g_temp_thread;   /* 0 = not started yet, 1 = running, -1 = refused (read inline, as before) */

static void *bm25_temp_thread(void *)
{
	for (;;)
	{
		sleep(2);
		__atomic_store_n(&g_temp_mc, bm25_hwmon_read_mc(), __ATOMIC_RELAXED);
	}
	return NULL;
}

static int bm25_hwmon_temp_mc(void)
{
	if (!g_temp_thread)
	{
		__atomic_store_n(&g_temp_mc, bm25_hwmon_read_mc(), __ATOMIC_RELAXED);   /* also finds the path, logs it */
		g_temp_thread = -1;
		if (g_hwmon_temp_path[0])
		{
			pthread_attr_t attr;
			struct sched_param sp;
			pthread_attr_init(&attr);
			bm25_attr_a55(&attr);
			memset(&sp, 0, sizeof(sp));
			pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
			pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
			pthread_attr_setschedparam(&attr, &sp);
			pthread_t t;
			int rc = pthread_create(&t, &attr, bm25_temp_thread, NULL);
			if (rc == 0)
			{
				pthread_detach(t);
				g_temp_thread = 1;
				emu68_log("board info: the die temperature is read every 2 s by its own thread (SCHED_OTHER, A55s), "
				          "off the input/OSD thread");
			}
			else
				emu68_log("board info: the temperature thread would not start (%s) -- read inline, as before", strerror(rc));
			pthread_attr_destroy(&attr);
		}
	}
	if (g_temp_thread < 0) return bm25_hwmon_read_mc();
	return __atomic_load_n(&g_temp_mc, __ATOMIC_RELAXED);
}

void emu68_de25_board_info_poll(void)
{
	if (!g_emu68_started || g_launching) return;
	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return;
	if (fd != g_amp_pinned) { close(fd); return; }   /* only through the pinned descriptor */
	if (!g_board_launch)
	{
		volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
		if (!c) return;
		g_board_launch = c + BM25_LAUNCH_OFF;
	}
	if (bm25_rd32(g_board_launch, BM25_L_MAGIC) != BM25_LAUNCH_MAGIC) return;
	static const char name[BM25_L_HOST_NAME_LEN] = "DE25-Nano";
	int temp_mc = bm25_hwmon_temp_mc();
	unsigned mhz = (unsigned)bigmig_host_speed_khz(bigmig_host_speed_idx()) / 1000u;
	bm25_wr32(g_board_launch, BM25_L_HOST_TEMP_MC, (uint32_t)temp_mc);
	bm25_wr32(g_board_launch, BM25_L_HOST_MHZ, mhz);
	for (unsigned i = 0; i < BM25_L_HOST_NAME_LEN; i++)
		g_board_launch[BM25_L_HOST_NAME + i] = (uint8_t)name[i];
	bm25_barrier();
}

int emu68_de25_host_temp_mc(void)
{
	return bm25_hwmon_temp_mc();
}

static int bm25_info_ok(int fd)
{
	struct bigmig_amp_info i;
	memset(&i, 0, sizeof i);
	if (ioctl(fd, BIGMIG_AMP_INFO, &i) < 0)
	{
		int e = errno;
		emu68_log("AMP: INFO failed (%s)", strerror(e));
		return 0;
	}
	emu68_log("AMP: api %u, window 0x%llx + 0x%llx", i.api_version,
	          (unsigned long long)i.window_pa, (unsigned long long)i.window_size);
	if (i.api_version < 1 ||
	    i.window_pa != BM25_OWN_PA || i.window_size != BM25_OWN_SIZE)
	{
		emu68_log("AMP: REFUSED -- this Main was built for api %d, window 0x%lx + 0x%lx "
		          "(bigmig_de25.h); module and Main disagree on the contract",
		          BIGMIG_AMP_API_VERSION, BM25_OWN_PA, BM25_OWN_SIZE);
		return 0;
	}
	if (i.api_version < BIGMIG_AMP_API_VERSION)
		emu68_log("AMP: module api %u < this Main's %d: no doorbells (the service threads poll, as before)",
		          i.api_version, BIGMIG_AMP_API_VERSION);
	return 1;
}

static const char *bm25_aff_name(int a)
{
	switch (a)
	{
	case PSCI_AFF_ON:         return "ON";
	case PSCI_AFF_OFF:        return "OFF";
	case PSCI_AFF_ON_PENDING: return "ON_PENDING";
	default:                  return "error";
	}
}

static int bm25_state_of(int fd, unsigned long mpidr, struct bigmig_amp_state *st)
{
	memset(st, 0, sizeof *st);
	st->mpidr = mpidr;
	if (ioctl(fd, BIGMIG_AMP_STATE, st) < 0)
	{
		int e = errno;
		emu68_log("AMP: STATE(0x%lx) failed (%s)", mpidr, strerror(e));
		return -1;
	}
	return 0;
}

static int bm25_state(int fd, struct bigmig_amp_state *st)
{
	memset(st, 0, sizeof *st);
	st->mpidr = BM25_EMU68_MPIDR;
	if (ioctl(fd, BIGMIG_AMP_STATE, st) < 0)
	{
		int e = errno;
		emu68_log("AMP: STATE failed (%s)", strerror(e));
		return -1;
	}
	return 0;
}

static volatile uint8_t *bm25_map(int fd, unsigned long pa, unsigned long len)
{
	void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)pa);
	if (m == MAP_FAILED)
	{
		int e = errno;
		emu68_log("AMP: mmap 0x%lx + 0x%lx failed (%s)", pa, len, strerror(e));
		return NULL;
	}
	return (volatile uint8_t *)m;
}

static void bm25_unmap(volatile uint8_t *p, unsigned long len)
{
	if (p) munmap((void *)p, len);
}

/* ==== the CPU: Linux <-> BigMig ============================================================== */
static int bm25_cpu_online_get(int cpu)
{
	char path[64];
	snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/online", cpu);
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int v = -1;
	if (fscanf(f, "%d", &v) != 1) v = -1;
	fclose(f);
	return v;
}

static int bm25_cpu_online_set(int cpu, int on)
{
	char path[64];
	snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/online", cpu);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
	{
		int e = errno;
		emu68_log("AMP: open %s failed (%s)", path, strerror(e));
		return -1;
	}
	ssize_t w = write(fd, on ? "1" : "0", 1);
	int e = errno;
	close(fd);
	if (w != 1)
	{
		emu68_log("AMP: echo %d > %s failed (%s)", on, path, strerror(e));
		return -1;
	}
	return 0;
}

static int bm25_marker_cpu(void)
{
	FILE *f = fopen(BM25_CPU_MARKER, "r");
	if (!f) return -1;
	int c = -1;
	if (fscanf(f, "%d", &c) != 1) c = -1;
	fclose(f);
	return c;
}

static void bm25_marker_set(int cpu)
{
	FILE *f = fopen(BM25_CPU_MARKER, "w");
	if (!f) { emu68_log("AMP: cannot write %s (%s)", BM25_CPU_MARKER, strerror(errno)); return; }
	fprintf(f, "%d\n", cpu);
	fclose(f);
}

int emu68_amp_active(void)
{
	return access(BM25_CPU_MARKER, F_OK) == 0;
}

int emu68_killswitch_engaged(void)
{
	FILE *f = fopen(BM25_KILLSWITCH_FILE, "r");
	if (!f) return 0;
	int c = fgetc(f);
	fclose(f);
	return c == '0';
}

/* Give back the CPU this loader took (the marker's), and only that one: a CPU that was offline
   before we came stays offline.  Onlining is safe even if something still runs there -- PSCI answers
   ALREADY_ON and Linux gives up (bigmig_amp.c) -- but emu68_stop only calls this once the CPU is OFF. */
static int bm25_give_back(void)
{
	int cpu = bm25_marker_cpu();
	if (cpu < 0) return 0;
	emu68_log("AMP: giving cpu%d back to Linux (echo 1 > .../cpu%d/online)", cpu, cpu);
	if (bm25_cpu_online_set(cpu, 1) < 0) return -1;
	int on = bm25_cpu_online_get(cpu);
	if (on != 1)
	{
		emu68_log("AMP: cpu%d/online reads %d after the write -- NOT given back", cpu, on);
		return -1;
	}
	unlink(BM25_CPU_MARKER);
	emu68_log("AMP: cpu%d is Linux's again", cpu);
	return 0;
}

/* Hand the CPU with MPIDR BM25_EMU68_MPIDR from Linux to PSCI.  Returns its Linux number, -1 if it
   cannot be had.  The marker is written right after the offline, BEFORE anything can be started
   there, so a Main that dies from here on still leaves the record that gives the CPU back. */
static int bm25_take_cpu(int fd)
{
	struct bigmig_amp_state st;
	if (bm25_state(fd, &st) < 0) return -1;
	emu68_log("AMP: MPIDR 0x%lx = Linux cpu%d, online %d, PSCI affinity %d (%s)",
	          BM25_EMU68_MPIDR, st.linux_cpu, st.linux_online, st.psci_affinity, bm25_aff_name(st.psci_affinity));
	if (st.linux_cpu < 0)
	{
		emu68_log("AMP: REFUSED -- no Linux CPU has MPIDR 0x%lx", BM25_EMU68_MPIDR);
		return -1;
	}
	int cpu = st.linux_cpu;
	if (cpu != 2)
		emu68_log("AMP: note -- the AMP layout expects cpu2 for MPIDR 0x%lx; the module says cpu%d, using it",
		          BM25_EMU68_MPIDR, cpu);

	int on = bm25_cpu_online_get(cpu);
	if (on == 1)
	{
		emu68_log("AMP: offlining cpu%d (echo 0 > /sys/devices/system/cpu/cpu%d/online)", cpu, cpu);
		if (bm25_cpu_online_set(cpu, 0) < 0) return -1;
		bm25_marker_set(cpu);
		on = bm25_cpu_online_get(cpu);
		if (on != 0)
		{
			emu68_log("AMP: cpu%d/online reads %d after the write -- REFUSED", cpu, on);
			bm25_give_back();
			return -1;
		}
		emu68_log("AMP: cpu%d/online reads 0", cpu);
	}
	else if (on == 0)
	{
		emu68_log("AMP: cpu%d already offline%s", cpu,
		          bm25_marker_cpu() == cpu ? " (taken by an earlier Main in this boot)"
		                                  : " -- NOT by this loader: it stays offline when Emu68 stops");
	}
	else
	{
		emu68_log("AMP: cannot read cpu%d/online -- REFUSED", cpu);
		return -1;
	}

	/* Linux's offline ends in PSCI CPU_OFF; AFFINITY_INFO says when the core is really down. */
	for (unsigned t = 0; ; t += BM25_POLL_MS)
	{
		if (bm25_state(fd, &st) < 0) { bm25_give_back(); return -1; }
		if (!st.linux_online && st.psci_affinity == PSCI_AFF_OFF) break;
		if (t >= 500)
		{
			emu68_log("AMP: cpu%d not OFF 500 ms after the offline (linux_online %d, affinity %d %s) -- REFUSED",
			          cpu, st.linux_online, st.psci_affinity, bm25_aff_name(st.psci_affinity));
			bm25_give_back();
			return -1;
		}
		usleep(BM25_POLL_MS * 1000);
	}
	emu68_log("AMP: STATE: linux_online 0, PSCI affinity OFF -- cpu%d is free for Emu68", cpu);
	return cpu;
}

static int bm25_marker3_cpu(void)
{
	FILE *f = fopen(BM25_CPU3_MARKER, "r");
	if (!f) return -1;
	int c = -1;
	if (fscanf(f, "%d", &c) != 1) c = -1;
	fclose(f);
	return c;
}

/* Give cpu3 back to Linux when this loader took it -- once PSCI says it is OFF (Emu68 stops it before its own CPU_OFF);
   still ON = the engine did not stop: left offline, logged (only a reboot reclaims it). fd < 0: no launcher to ask
   (PSCI then refuses an online of a CPU still running: ALREADY_ON, Linux gives up). */
static void bm25_give_back3(int fd)
{
	int cpu = bm25_marker3_cpu();
	if (cpu < 0) return;
	if (fd >= 0)
	{
		struct bigmig_amp_state st;
		unsigned t = 0;
		for (;; t += BM25_POLL_MS)
		{
			if (bm25_state_of(fd, BM25_3D_MPIDR, &st) < 0) return;
			if (st.psci_affinity == PSCI_AFF_OFF || t >= 500) break;
			usleep(BM25_POLL_MS * 1000);
		}
		if (st.psci_affinity != PSCI_AFF_OFF)
		{
			emu68_log("AMP: cpu%d (the 3D engine's) is still %s 500 ms after the stop -- left offline; only a reboot "
			          "reclaims it", cpu, bm25_aff_name(st.psci_affinity));
			return;
		}
	}
	emu68_log("AMP: giving cpu%d (the 3D engine's) back to Linux", cpu);
	if (bm25_cpu_online_set(cpu, 1) < 0) return;
	if (bm25_cpu_online_get(cpu) != 1)
	{
		emu68_log("AMP: cpu%d/online does not read 1 after the write -- NOT given back", cpu);
		return;
	}
	unlink(BM25_CPU3_MARKER);
	emu68_log("AMP: cpu%d is Linux's again", cpu);
}

/* Offline cpu3 for the launch, so Emu68 finds it PSCI OFF and starts its 3D engine there. Never fatal. */
static void bm25_take_cpu3(int fd)
{
	struct bigmig_amp_state st;
	if (bm25_state_of(fd, BM25_3D_MPIDR, &st) < 0) return;
	if (st.linux_cpu < 0)
	{
		emu68_log("AMP: no Linux CPU has MPIDR 0x%lx -- the 3D engine stays on Emu68's own core", BM25_3D_MPIDR);
		return;
	}
	const int cpu = st.linux_cpu;
	const int on = bm25_cpu_online_get(cpu);
	if (on == 1)
	{
		emu68_log("AMP: offlining cpu%d for the 3D engine (echo 0 > /sys/devices/system/cpu/cpu%d/online)", cpu, cpu);
		if (bm25_cpu_online_set(cpu, 0) < 0) return;
		FILE *f = fopen(BM25_CPU3_MARKER, "w");
		if (f) { fprintf(f, "%d\n", cpu); fclose(f); }
		if (bm25_cpu_online_get(cpu) != 0)
		{
			emu68_log("AMP: cpu%d/online does not read 0 after the write -- the 3D engine stays on Emu68's own core", cpu);
			bm25_give_back3(-1);
			return;
		}
	}
	else if (on == 0)
		emu68_log("AMP: cpu%d (the 3D engine's) already offline%s", cpu,
		          bm25_marker3_cpu() == cpu ? " (taken by an earlier Main in this boot)"
		                                   : " -- NOT by this loader: it stays offline when Emu68 stops");
	else
		return;
	for (unsigned t = 0; ; t += BM25_POLL_MS)
	{
		if (bm25_state_of(fd, BM25_3D_MPIDR, &st) < 0) return;
		if (!st.linux_online && st.psci_affinity == PSCI_AFF_OFF) break;
		if (t >= 500)
		{
			emu68_log("AMP: cpu%d not OFF 500 ms after the offline (affinity %d %s) -- Emu68 will keep its 3D engine "
			          "on its own core", cpu, st.psci_affinity, bm25_aff_name(st.psci_affinity));
			return;
		}
		usleep(BM25_POLL_MS * 1000);
	}
	emu68_log("AMP: cpu%d is OFF -- free for the 3D engine (Emu68 starts it)", cpu);
}

/* ==== HEALTH ================================================================================= */
static const char *bm25_park_kind_name(uint32_t kind)
{
	static char buf[48];
	switch (kind)
	{
	case BM25_PK_SYNC_EXC:     return "SYNC_EXC (unexpected synchronous exception)";
	case BM25_PK_SEAM_TIMEOUT: return "SEAM_TIMEOUT (the seam did not retire a cycle)";
	case BM25_PK_NO_DTB:       return "NO_DTB (x0 did not point at a valid DTB)";
	case BM25_PK_ASSERT:       return "ASSERT (an internal check failed)";
	case BM25_PK_NO_SEAM:      return "NO_SEAM (a chip access with no seam in the DTB)";
	case BM25_PK_SERROR:       return "SERROR (an SError storm: more than 64 in one second)";
	}
	if ((kind & 0xFF00u) == 0x0100u)
	{
		snprintf(buf, sizeof buf, "M68K_EXC (unhandled guest vector %u)", kind & 0xFFu);
		return buf;
	}
	return "unknown kind";
}

static const char *bm25_stage_name(uint32_t v)
{
	static char buf[96];
	switch (v)
	{
	case 0:                    return "(nothing written yet)";
	case BM25_HS_ENTERED:      return "ENTERED (first C code ran)";
	case BM25_HS_MMU_ON:       return "MMU_ON (MMU and caches on)";
	case BM25_HS_DT_OK:        return "DT_OK (DTB parsed, contract found)";
	case BM25_HS_M68K_START:   return "M68K_START (about to enter the guest)";
	case BM25_HS_STOPPED:      return "STOPPED (cooperative stop, before CPU_OFF)";
	case BM25_HS_RESET:        return "RESET (left on an external chipset reset: relaunch)";
	}
	if ((v & 0xFFFF0000u) == 0xB0080000u)
	{
		snprintf(buf, sizeof buf, "DISPATCH %u (the JIT is dispatching)", v & 0xFFFFu);
		return buf;
	}
	if ((v & 0xFFFF0000u) == 0xB00F0000u)
	{
		snprintf(buf, sizeof buf, "PARKED, kind 0x%04x %s", v & 0xFFFFu, bm25_park_kind_name(v & 0xFFFFu));
		return buf;
	}
	return "(not a stage word of contract 1.0)";
}

static void bm25_log_park(const volatile uint8_t *h)
{
	uint32_t w[BM25_H_PARK_WORDS];
	for (unsigned i = 0; i < BM25_H_PARK_WORDS; i++) w[i] = bm25_rd32(h, BM25_H_PARK + 4 * i);
	if (w[0] != BM25_PARK_MAGIC)
	{
		emu68_log("park beacon: magic 0x%08x, not 0x%08x -- no beacon written", w[0], BM25_PARK_MAGIC);
		return;
	}
	emu68_log("park beacon: kind 0x%04x = %s", w[1], bm25_park_kind_name(w[1]));
	switch (w[1])
	{
	case BM25_PK_SYNC_EXC:     emu68_log("park beacon: ESR 0x%08x FAR 0x%08x%08x ELR 0x%08x%08x", w[2], w[4], w[3], w[5], w[6]); break;
	case BM25_PK_SERROR:       emu68_log("park beacon: ESR 0x%08x, SErrors so far %u", w[2], w[3]); break;
	case BM25_PK_SEAM_TIMEOUT: emu68_log("park beacon: seam offset 0x%08x status 0x%08x", w[2], w[3]); break;
	case BM25_PK_ASSERT:       emu68_log("park beacon: line %u", w[2]); break;
	case BM25_PK_NO_SEAM:      emu68_log("park beacon: m68k address 0x%08x, size %u, %s", w[2], w[3], w[4] ? "write" : "read"); break;
	default: break;
	}
	emu68_log("park beacon: a..d 0x%08x 0x%08x 0x%08x 0x%08x, ELR[31:0] 0x%08x, m68k PC 0x%08x",
	          w[2], w[3], w[4], w[5], w[6], w[7]);
}

static int bm25_a3d_words(const volatile uint8_t *h, uint32_t w[BM25_H_A3D_WORDS])
{
	for (unsigned i = 0; i < BM25_H_A3D_WORDS; i++) w[i] = bm25_rd32(h, BM25_H_A3D + 4 * i);
	return w[0] == BM25_A3D_MAGIC;
}

static void bm25_log_health_page(const volatile uint8_t *h)
{
	char build[33];
	for (int i = 0; i < 32; i++)
	{
		char c = (char)h[BM25_H_BUILD + i];
		build[i] = (c >= 32 && c < 127) ? c : (c ? '?' : 0);
	}
	build[32] = 0;
	uint32_t magic = bm25_rd32(h, BM25_H_MAGIC);
	uint32_t ver   = bm25_rd32(h, BM25_H_VERSION);
	emu68_log("HEALTH page: magic 0x%08x (%s), contract 0x%08x (%s), build '%s'", magic,
	          magic == BM25_FW_MAGIC ? "E68D" : "NOT 'E68D'", ver,
	          ver == BM25_CONTRACT_VERSION ? "as this Main" : "NOT this Main's", build);
	emu68_log("HEALTH page: entries %u, MPIDR 0x%08x, MIDR 0x%08x, core %u MHz, CNTFRQ %u Hz, EL%u, heartbeat %u",
	          bm25_rd32(h, BM25_H_ENTRIES), bm25_rd32(h, BM25_H_MPIDR), bm25_rd32(h, BM25_H_MIDR),
	          bm25_rd32(h, BM25_H_CORE_MHZ), bm25_rd32(h, BM25_H_CNTFRQ), bm25_rd32(h, BM25_H_EL),
	          bm25_rd32(h, BM25_H_HEARTBEAT));
	emu68_log("HEALTH page: seam give-ups %u, SErrors %u (last ESR 0x%08x), external resets latched %u",
	          bm25_rd32(h, BM25_H_SEAM_GIVEUPS), bm25_rd32(h, BM25_H_SERRORS),
	          bm25_rd32(h, BM25_H_SERROR_ESR), bm25_rd32(h, BM25_H_EXT_RESETS));
	/* bigmigHD (contract 1.1; zero on an older image). */
	emu68_log("HEALTH page: bigmigHD rings %u, rejected %u, most polls %u, abandoned %u",
	          bm25_rd32(h, BM25_H_HD_RINGS), bm25_rd32(h, BM25_H_HD_REJECTS),
	          bm25_rd32(h, BM25_H_HD_MAXPOLLS), bm25_rd32(h, BM25_H_HD_ABANDONED));
	uint32_t a[BM25_H_A3D_WORDS];
	if (bm25_a3d_words(h, a))
	{
		static const char *be[4] = { "NULL", "SOFT", "FABRIC", "?" };
		const unsigned b = (a[1] >> 4) & 0xFu;
		emu68_log("HEALTH page: 3D engine up (caps 0x%08x: backend %s, heap %u MB, agent v%u), wait %s%s, %s%s%s, 3D VSync %s",
		          a[1], be[b < 3 ? b : 3], (a[1] >> 8) & 0xFFu, (a[1] >> 16) & 0xFFu,
		          (a[2] & 0xFFu) ? "EXACT" : "AUTO", (a[2] & 0x100u) ? " (protection on)" : " (protection OFF)",
		          (a[3] & 1u) ? "on cpu3" : "on cpu2", (a[3] & 2u) ? ", stage B" : "", (a[3] & 4u) ? ", frame pipeline" : "",
		          (a[3] & 8u) ? "ON (every flip waits for the vertical blank)" : "off (A')");
	}
	else
		emu68_log("HEALTH page: no 3D engine status (the engine is down, or the Emu68 image is too old to report it)");
}

/* The tail of Emu68's serial log ring, into the boot log.  Header (big-endian words): magic, data
   size, total bytes ever written; the bytes follow; position = total % size. */
static void bm25_log_ring_tail(const volatile uint8_t *contract)
{
	const volatile uint8_t *r = contract + BM25_LOG_OFF;
	uint32_t magic = bm25_rd32(r, 0), size = bm25_rd32(r, 4), total = bm25_rd32(r, 8);
	if (magic != BM25_LOG_MAGIC)
	{
		emu68_log("log ring: magic 0x%08x, not 'BMLG' -- Emu68 wrote no log", magic);
		return;
	}
	if (!size || size > BM25_LOG_SIZE - BM25_LOG_HDR)
	{
		emu68_log("log ring: size %u out of range (max %lu) -- not read", size, BM25_LOG_SIZE - BM25_LOG_HDR);
		return;
	}
	uint32_t n = total < size ? total : size;
	if (n > BM25_LOG_TAIL_BYTES) n = BM25_LOG_TAIL_BYTES;
	emu68_log("log ring: %u bytes written in all, ring %u; the last %u follow", total, size, n);
	static char buf[BM25_LOG_TAIL_BYTES + 1];
	const volatile uint8_t *data = r + BM25_LOG_HDR;
	uint32_t start = total - n;
	for (uint32_t i = 0; i < n; i++)
	{
		char c = (char)data[(start + i) % size];
		buf[i] = (c == '\n' || (c >= 32 && c < 127)) ? c : '.';
	}
	buf[n] = 0;
	for (char *p = buf; *p; )
	{
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		if (*p) emu68_log("ring| %s", p);
		if (!nl) break;
		p = nl + 1;
	}
}

/* Poll HEALTH until the JIT dispatches, the image parks or stops, the CPU goes OFF, or the bound.
   Logs every stage word as it changes.  Returns 0 = dispatching, -1 otherwise. */
static int bm25_wait_healthy(const volatile uint8_t *contract, int fd, unsigned timeout_ms)
{
	const volatile uint8_t *h = contract + BM25_HEALTH_OFF;
	uint32_t last = 0xFFFFFFFFu, v = 0;
	int rc = -1;
	for (unsigned t = 0; ; t += BM25_POLL_MS)
	{
		v = bm25_rd32(h, BM25_H_HEALTH);
		if (v != last)
		{
			emu68_log("HEALTH +%u ms: 0x%08x %s", t, v, bm25_stage_name(v));
			last = v;
		}
		if ((v & 0xFFFF0000u) == 0xB0080000u) { rc = 0; break; }
		if ((v & 0xFFFF0000u) == 0xB00F0000u) { bm25_log_park(h); break; }
		if (v == BM25_HS_STOPPED) { emu68_log("HEALTH: the image stopped itself"); break; }
		if (v == BM25_HS_RESET) { emu68_log("HEALTH: the image left on an external chipset reset during the launch (is the reset held?)"); break; }
		if (fd >= 0 && (t % 100) == 0)
		{
			struct bigmig_amp_state st;
			if (bm25_state(fd, &st) == 0 && st.psci_affinity == PSCI_AFF_OFF)
			{
				emu68_log("HEALTH: PSCI reports the core OFF at +%u ms without a STOPPED stage word", t);
				break;
			}
		}
		if (t >= timeout_ms)
		{
			emu68_log("HEALTH: no DISPATCH within %u ms (last 0x%08x %s)%s", timeout_ms, v, bm25_stage_name(v),
			          v == 0 ? " -- the image never wrote HEALTH: wrong entry point, image or DTB, "
			                   "or the core did not start" : "");
			break;
		}
		usleep(BM25_POLL_MS * 1000);
	}
	if (rc == 0)
	{
		uint32_t hb0 = bm25_rd32(h, BM25_H_HEARTBEAT);
		usleep(100000);
		uint32_t hb1 = bm25_rd32(h, BM25_H_HEARTBEAT);
		emu68_log("HEALTH: heartbeat %u -> %u in 100 ms%s", hb0, hb1, hb1 == hb0 ? " (NOT moving)" : "");
	}
	bm25_log_health_page(h);
	return rc;
}

int emu68_wait_healthy(unsigned timeout_ms)
{
	int fd = bm25_dev_open(0, 0);
	if (fd < 0) return -1;
	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	int rc = -1;
	if (c)
	{
		rc = bm25_wait_healthy(c, fd, timeout_ms);
		bm25_log_ring_tail(c);
		bm25_unmap(c, BM25_CONTRACT_SIZE);
	}
	bm25_dev_close(fd);
	return rc;
}

void emu68_watch_poll(void)
{
	static unsigned long next = 0;
	if (!g_emu68_started || g_launching) return;
	if (next && !CheckTimer(next)) return;
	next = GetTimer(100);

	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return;
	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	uint32_t h = c ? bm25_rd32(c + BM25_HEALTH_OFF, BM25_H_HEALTH) : 0;
	bm25_unmap(c, BM25_CONTRACT_SIZE);
	bm25_dev_close(fd);
	if (h != BM25_HS_RESET) return;
	if (user_io_get_kbd_reset() || user_io_user_button())
	{
		static int said = 0;
		if (!said) { emu68_log("RESET: the guest left on the reset button; its release relaunches"); said = 1; }
		return;
	}
	g_emu68_started = 0;
	emu68_log("RESET: the guest left on an external chipset reset (Ctrl-Amiga-Amiga) -- relaunching (full reload)");
	bigmig_reset();
}

/* ==== STOP =================================================================================== */
/* Ask a running Emu68 to stop (LAUNCH.REQUEST = 'STOP': it parks and calls PSCI CPU_OFF itself)
   and wait, bounded, for PSCI to report its core OFF.
   Returns 0 = OFF (now or already), 1 = Linux owns the core (nothing of ours), -1 = still ON after
   the bound (wedged), -2 = could not ask. */
static int bm25_request_stop(int fd)
{
	struct bigmig_amp_state st;
	if (bm25_state(fd, &st) < 0) return -2;
	if (st.linux_online) return 1;
	if (st.psci_affinity == PSCI_AFF_OFF) return 0;

	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	if (!c) return -2;
	volatile uint8_t *h = c + BM25_HEALTH_OFF;
	volatile uint8_t *l = c + BM25_LAUNCH_OFF;
	uint32_t h0 = bm25_rd32(h, BM25_H_HEALTH), hb0 = bm25_rd32(h, BM25_H_HEARTBEAT);
	bm25_wr32(l, BM25_L_REQUEST, BM25_REQ_STOP);
	bm25_barrier();
	emu68_log("stop: STOP requested (affinity %s, HEALTH 0x%08x %s)",
	          bm25_aff_name(st.psci_affinity), h0, bm25_stage_name(h0));

	int rc = -1;
	unsigned t;
	for (t = 0; t <= BM25_STOP_TIMEOUT_MS; t += BM25_POLL_MS)
	{
		if (bm25_state(fd, &st) < 0) { rc = -2; break; }
		if (st.psci_affinity == PSCI_AFF_OFF) { rc = 0; break; }
		usleep(BM25_POLL_MS * 1000);
	}
	uint32_t h1 = bm25_rd32(h, BM25_H_HEALTH), hb1 = bm25_rd32(h, BM25_H_HEARTBEAT);
	if (rc == 0)
		emu68_log("stop: core OFF after %u ms, HEALTH 0x%08x %s", t, h1, bm25_stage_name(h1));
	else if (rc == -1)
		emu68_log("stop: the core did NOT stop within %u ms (affinity %s, HEALTH 0x%08x %s, heartbeat %u -> %u). "
		          "It is wedged or ignores STOP. Linux cannot reclaim it and Main cannot reset it on Agilex 5 "
		          "(the reset manager belongs to ATF): ONLY A REBOOT reclaims this CPU.",
		          BM25_STOP_TIMEOUT_MS, bm25_aff_name(st.psci_affinity), h1, bm25_stage_name(h1), hb0, hb1);
	bm25_unmap(c, BM25_CONTRACT_SIZE);
	return rc;
}

/*
 * emu68_stop — the DE25 form of the DE10's stateless stop.  Called before every core load
 * (fpga_io.cpp) and by bigmig_config.cpp, so it is SILENT when there is nothing of ours to stop.
 * Returns 0 = stopped (or nothing ran) and the CPU we took is Linux's again; 1 = nothing to do;
 * -1 = NOT verified (wedged core, or the launcher could not be asked) -- the CPU stays given away.
 */
int emu68_stop(void)
{
	g_emu68_started = 0;
	int mcpu = bm25_marker_cpu();

	if (access(BIGMIG_AMP_DEV, F_OK) != 0)
	{
		bm25_give_back3(-1);
		if (mcpu < 0) return 1;
		emu68_log("stop: %s absent but cpu%d is marked as taken -- giving it back "
		          "(PSCI refuses with ALREADY_ON if anything still runs there)", BIGMIG_AMP_DEV, mcpu);
		return bm25_give_back() == 0 ? 0 : -1;
	}

	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return mcpu < 0 ? 1 : -1;
	struct bigmig_amp_state st;
	if (bm25_state(fd, &st) < 0) { bm25_dev_close(fd); return -1; }
	if (st.linux_online && mcpu < 0) { bm25_give_back3(fd); bm25_dev_close(fd); return 1; }   /* Linux's CPU, nothing of ours */

	int rc = bm25_request_stop(fd);
	bm25_give_back3(fd);
	bm25_dev_close(fd);
	if (rc < 0) return -1;
	if (mcpu >= 0) return bm25_give_back() == 0 ? 0 : -1;
	if (rc == 0 && !st.linux_online)
		emu68_log("stop: cpu%d is OFF and stays offline -- it was offline before this loader took it", st.linux_cpu);
	return rc == 0 ? 0 : 1;
}

/* ==== the wash =============================================================================== */
static void bm25_wash(volatile uint8_t *win, int full)
{
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	memset((void *)(win + (BM25_CONTRACT_PA - BM25_OWN_PA)), 0, BM25_CONTRACT_SIZE);
	memset((void *)(win + (BM25_STAGE_PA - BM25_OWN_PA)), 0, BM25_STAGE_END - BM25_STAGE_PA);
	unsigned long total = BM25_CONTRACT_SIZE + (BM25_STAGE_END - BM25_STAGE_PA);
	if (full)
	{
		memset((void *)(win + (BM25_EMU68_MEM_PA - BM25_OWN_PA)), 0, BM25_EMU68_MEM_SIZE);
		total += BM25_EMU68_MEM_SIZE;
	}
	bm25_barrier();
	clock_gettime(CLOCK_MONOTONIC, &t1);
	char extra[48] = "";
	if (full) snprintf(extra, sizeof extra, " + Emu68's %lu MB", (unsigned long)(BM25_EMU68_MEM_SIZE >> 20));
	emu68_log("wash: %lu MB zeroed in %ld ms (contract + staging%s)", total >> 20,
	          (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L, extra);
}

static void bm25_cache_civac(volatile uint8_t *va, unsigned long len, const char *when)
{
#if defined(__aarch64__)
	uint64_t ctr;
	__asm__ volatile("mrs %0, CTR_EL0" : "=r"(ctr));
	unsigned line = 4u << ((ctr >> 16) & 0xFu);        /* DminLine: log2 of the line in words */
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (unsigned long off = 0; off < len; off += line)
		__asm__ volatile("dc civac, %0" :: "r"(va + off) : "memory");
	__asm__ volatile("dsb ish" ::: "memory");
	clock_gettime(CLOCK_MONOTONIC, &t1);
	emu68_log("cache: %lu MB cleaned+invalidated to the point of coherency %s (%ld ms, %u-byte lines)",
	          len >> 20, when, (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L, line);
#else
	(void)va; (void)len; (void)when;
#endif
}

/* The public wash: only with nothing of ours running (the window is Emu68's memory). */
void emu68_wash_ddr(int full)
{
	int fd = bm25_dev_open(0, 0);
	if (fd < 0) return;
	struct bigmig_amp_state st;
	if (bm25_state(fd, &st) == 0 && !st.linux_online && st.psci_affinity != PSCI_AFF_OFF)
	{
		emu68_log("wash REFUSED: the core is %s -- stop it first", bm25_aff_name(st.psci_affinity));
		bm25_dev_close(fd);
		return;
	}
	volatile uint8_t *w = bm25_map(fd, BM25_OWN_PA, BM25_OWN_SIZE);
	if (w)
	{
		bm25_wash(w, full);
		bm25_unmap(w, BM25_OWN_SIZE);
	}
	bm25_dev_close(fd);
}

/* ==== files ================================================================================== */
struct bm25_blob
{
	uint8_t *data;
	size_t   size;
	time_t   mtime;
};

static void bm25_blob_free(bm25_blob *b)
{
	free(b->data);
	b->data = NULL;
	b->size = 0;
}

static int bm25_read_file(const char *path, size_t max, bm25_blob *b, const char *what)
{
	memset(b, 0, sizeof *b);
	struct stat st;
	if (stat(path, &st) != 0)
	{
		int e = errno;
		emu68_log("PRE-CHECK FAIL: %s missing: '%s' (%s)", what, path, strerror(e));
		return -1;
	}
	if (st.st_size <= 0 || (size_t)st.st_size > max)
	{
		emu68_log("PRE-CHECK FAIL: %s size %lld invalid (max %zu): '%s'", what, (long long)st.st_size, max, path);
		return -1;
	}
	b->data = (uint8_t *)malloc((size_t)st.st_size);
	if (!b->data) { emu68_log("PRE-CHECK FAIL: no memory for %s", what); return -1; }
	FILE *f = fopen(path, "rb");
	size_t got = f ? fread(b->data, 1, (size_t)st.st_size, f) : 0;
	if (f) fclose(f);
	if (got != (size_t)st.st_size)
	{
		emu68_log("PRE-CHECK FAIL: %s short read (%zu of %lld): '%s'", what, got, (long long)st.st_size, path);
		bm25_blob_free(b);
		return -1;
	}
	b->size = got;
	b->mtime = st.st_mtime;
	return 0;
}

/* The arm64 Image header (Linux Documentation/arch/arm64/booting.rst): every field little-endian;
   text_offset at 8, image_size at 16, flags at 24, magic "ARM\x64" at 56. */
static int bm25_check_image(const bm25_blob *b)
{
	if (b->size < 64)
	{
		emu68_log("PRE-CHECK FAIL: Emu68.img is %zu bytes, shorter than an arm64 Image header", b->size);
		return 0;
	}
	const uint8_t *p = b->data;
	if (memcmp(p + 56, "ARM\x64", 4))
	{
		emu68_log("PRE-CHECK FAIL: Emu68.img magic at 56 is %02x %02x %02x %02x, not 'ARM\\x64' -- not an arm64 Image",
		          p[56], p[57], p[58], p[59]);
		return 0;
	}
	uint64_t text_offset = le64_at(p + 8), image_size = le64_at(p + 16), flags = le64_at(p + 24);
	static const char *pg[4] = { "unspecified", "4K", "16K", "64K" };
	emu68_log("pre-check: Emu68.img is an arm64 Image: text_offset 0x%llx, image_size 0x%llx, flags 0x%llx "
	          "(%s-endian, page size %s)", (unsigned long long)text_offset, (unsigned long long)image_size,
	          (unsigned long long)flags, (flags & 1) ? "big" : "little", pg[(flags >> 1) & 3]);
	if (text_offset != BM25_EMU68_TEXT_OFFSET)
	{
		emu68_log("PRE-CHECK FAIL: text_offset 0x%llx, the contract needs 0x%lx (the image is copied to "
		          "0x%lx and entered there, bigmig_de25.h)", (unsigned long long)text_offset,
		          BM25_EMU68_TEXT_OFFSET, BM25_EMU68_IMAGE_PA);
		return 0;
	}
	if (image_size > BM25_EMU68_MEM_SIZE - BM25_EMU68_TEXT_OFFSET)
	{
		emu68_log("PRE-CHECK FAIL: image_size 0x%llx does not fit Emu68's memory above 0x%lx",
		          (unsigned long long)image_size, BM25_EMU68_IMAGE_PA);
		return 0;
	}
	return 1;
}

static int bm25_check_dtb(const bm25_blob *b)
{
	if (b->size < 40 || be32_at(b->data) != 0xD00DFEEDu)
	{
		emu68_log("PRE-CHECK FAIL: the DTB has no FDT magic 0xd00dfeed (reads 0x%08x)",
		          b->size >= 4 ? be32_at(b->data) : 0);
		return 0;
	}
	uint32_t total = be32_at(b->data + 4);
	if (total > b->size || total > BM25_STAGE_DTB_SIZE)
	{
		emu68_log("PRE-CHECK FAIL: FDT totalsize %u > file %zu or the %lu-byte DTB slot", total, b->size, BM25_STAGE_DTB_SIZE);
		return 0;
	}
	emu68_log("pre-check: DTB OK (FDT, totalsize %u, version %u)", total, be32_at(b->data + 20));
	return 1;
}

/* INI BIGMIG_DTB, else the default; a relative INI value is taken from the card's root, like
   every other path Main reads (getFullPath). */
static const char *bm25_dtb_path(void)
{
	static char path[1024];
	if (!cfg.bigmig_dtb[0]) return BM25_DTB_DEFAULT_PATH;
	snprintf(path, sizeof path, "%s", getFullPath(cfg.bigmig_dtb));
	return path;
}

static int bm25_stage(volatile uint8_t *win, unsigned long pa, const uint8_t *src, size_t n, const char *what)
{
	volatile uint8_t *dst = win + (pa - BM25_OWN_PA);
	memcpy((void *)dst, src, n);
	bm25_barrier();
	if (memcmp((const void *)dst, src, n))
	{
		emu68_log("STAGE FAIL: %s at 0x%lx (%zu bytes) does not read back as written", what, pa, n);
		return -1;
	}
	emu68_log("staged %s at 0x%lx, %zu bytes, read back OK", what, pa, n);
	return 0;
}

/* ==== the FEAT words (the DE10's builder) ==================================================== */
/* DE25: the contract has no feature descriptor (BM25_L_FEATURES is reserved and written 0); the words
   are BUILT exactly as on the DE10 -- the OSD reads them back (emu68_feats_word) and derives its Reset
   row from them (emu68_reset_pending) -- and reach Emu68 as upstream bootargs (bm25_dtb_bootargs). */
static uint32_t g_feats = 0, g_feats_at_reset = 0;
static uint32_t g_feats2 = 0, g_feats2_at_reset = 0;
static int      g_reset_arm_extra = 0;

/* DE25: nothing is live (no live-apply mailbox in the contract): a setting that reaches Emu68 as a
   bootarg takes effect at the next launch, so a change to it arms the Reset row like a non-live one. */
#define BM25_FEAT_BOOTARGS  (EMU68_FEAT_FPU_OFF | EMU68_FEAT_JIT_DEPTH_MASK | EMU68_FEAT_CCR_SCAN_MASK \
                            | EMU68_FEAT_DBF_SLOWDOWN | EMU68_FEAT_CHIP_SLOW_MASK | EMU68_FEAT_BLITWAIT \
                            | EMU68_FEAT_CACR_POLICY_MASK)
/* The same for feats2: the main page's " 3D GPU Wait" row (bit 17) travels as the bootarg bm25_a3d_exact, the
   " 3D VSync" row (bit 18) as bm25_a3dflip_beam and the Emu68 page's " PPC" row (bit 20) as bm25_cpu3=ppc, so a
   change of any of them waits for the relaunch too. */
#define BM25_FEAT2_BOOTARGS (EMU68_FEAT2_A3D_WAIT_EXACT | EMU68_FEAT2_A3D_FLIP_VSYNC | EMU68_FEAT2_PPC)

#define BM25_FEAT_LIVE_DE25 (EMU68_FEAT_JIT_DEPTH_MASK | EMU68_FEAT_CCR_SCAN_MASK | EMU68_FEAT_DBF_SLOWDOWN \
                            | EMU68_FEAT_CHIP_SLOW_MASK | EMU68_FEAT_BLITWAIT)
static int bm25_jit_block(uint32_t w[BM25_H_JIT_WORDS]);   /* below: the readback, 1 = valid */
int emu68_de25_jit_live(void)
{
	uint32_t w[BM25_H_JIT_WORDS];
	return bm25_jit_block(w) && (w[2] & BM25_JF_LIVE);
}

int emu68_reset_pending(void)
{
	const uint32_t live = emu68_de25_jit_live() ? BM25_FEAT_LIVE_DE25 : 0u;
	return (((g_feats ^ g_feats_at_reset) & (~EMU68_FEAT_LIVE_MASK | BM25_FEAT_BOOTARGS) & ~live) != 0u)
	    || (((g_feats2 ^ g_feats2_at_reset) & (~EMU68_FEAT2_LIVE_MASK | BM25_FEAT2_BOOTARGS)) != 0u)
	    || g_reset_arm_extra;
}
void emu68_reset_arm(void)       { g_reset_arm_extra = 1; }
uint32_t emu68_feats_word(void)  { return g_feats; }
uint32_t emu68_feats2_word(void) { return g_feats2; }

void emu68_set_features(int fpu_off, int ommx_on, int cpu_model,
                        int rtg_off, int ahi_off, int jitstats_off, int chip_compat,
                        int jit_depth, int dbf_slow, int chip_slow, int ccr_scan_idx,
                        int cacr_policy, int nocache_depth_idx, int blitwait, int lcnt, int fp_resident_off,
                        int blt_pace_code, int inloop_off, int dtree_on, int a3d_wait_exact, int a3d_flip_vsync,
                        int ppc_on)
{
	/* Clamps and packing byte-for-byte the DE10's (emu68_loader.cpp emu68_set_features); the
	   reasons for each are there. + feats2 bit 18, the 3D VSync row, and bit 20, the PPC row. */
	if (lcnt < 0 || lcnt > 15) lcnt = 0;
	g_feats2 = ((uint32_t)lcnt & EMU68_FEAT2_LCNT_MASK) << EMU68_FEAT2_LCNT_SHIFT;
	if (blt_pace_code < 0 || blt_pace_code > 255) blt_pace_code = (int)EMU68_BLTPACE_TUNED;
	g_feats2 |= ((uint32_t)blt_pace_code & EMU68_FEAT2_BLTPACE_MASK) << EMU68_FEAT2_BLTPACE_SHIFT;
	if (inloop_off) g_feats2 |= EMU68_FEAT2_NO_BACKEDGE;
	if (dtree_on) g_feats2 |= EMU68_FEAT2_DTREE_ON;
	if (a3d_wait_exact) g_feats2 |= EMU68_FEAT2_A3D_WAIT_EXACT;
	if (a3d_flip_vsync) g_feats2 |= EMU68_FEAT2_A3D_FLIP_VSYNC;
	if (ppc_on) g_feats2 |= EMU68_FEAT2_PPC;
	if (cacr_policy < 0 || cacr_policy > 3) cacr_policy = EMU68_CACR_IGNORE;
	if (nocache_depth_idx < 0 || nocache_depth_idx > 15) nocache_depth_idx = 0;
	if (ccr_scan_idx < 0 || ccr_scan_idx > 7) ccr_scan_idx = 0;
	if (chip_slow < 0 || chip_slow > 8) chip_slow = 0;
	if (cpu_model < 0 || cpu_model > 2) cpu_model = 0;
	cpu_model = 1;
	if (cpu_model) fpu_off = 0;
	/* DE25: no "!cpu_model => fp_resident_off" -- upstream Emu68 is always a 68040, the very case the
	   FPU ROM exists for, whatever the Mode row says. */
	g_feats = (fpu_off ? EMU68_FEAT_FPU_OFF : 0u) | (ommx_on ? EMU68_FEAT_OMMX_DECODE : 0u)
	        | (cpu_model ? EMU68_FEAT_CPU040 : 0u)
	        | ((cpu_model == 2) ? EMU68_FEAT_CPU060 : 0u)
	        | (rtg_off ? EMU68_FEAT_RTG_OFF : 0u) | (ahi_off ? EMU68_FEAT_AHI_OFF : 0u)
	        | (jitstats_off ? EMU68_FEAT_JITSTATS_OFF : 0u)
	        | (chip_compat ? EMU68_FEAT_CHIP_COMPAT : 0u)
	        | (((uint32_t)jit_depth & 15u) << EMU68_FEAT_JIT_DEPTH_SHIFT)
	        | ((((uint32_t)jit_depth >> 4) & 7u) << EMU68_FEAT_IPL_POLL_SHIFT)
	        | (dbf_slow ? EMU68_FEAT_DBF_SLOWDOWN : 0u)
	        | (((uint32_t)chip_slow & 15u) << EMU68_FEAT_CHIP_SLOW_SHIFT)
	        | (((uint32_t)ccr_scan_idx & 7u) << EMU68_FEAT_CCR_SCAN_SHIFT)
	        | (blitwait ? EMU68_FEAT_BLITWAIT : 0u)
	        | (((uint32_t)cacr_policy & 3u) << EMU68_FEAT_CACR_POLICY_SHIFT)
	        | (((uint32_t)nocache_depth_idx & 15u) << EMU68_FEAT_NOCACHE_DEPTH_SHIFT)
	        | (fp_resident_off ? EMU68_FEAT_FP_RESIDENT_OFF : 0u);
	emu68_log("features: feats 0x%08x feats2 0x%08x recorded -- they reach Emu68 as bootargs at the "
	          "next launch (bm25_dtb_bootargs)", g_feats, g_feats2);
}

#include "../bigmig_menu.h"     /* config_jit_depth_val[], JIT_DEPTH_COUNT */

static const unsigned char bm25_ccrd_tab[8] = { 20, 0, 1, 2, 4, 8, 12, 16 };

static void bm25_dtb_bootargs(uint8_t *d, size_t n)
{
	static const char mark[] = "BM25ARGS";
	uint8_t *p = (uint8_t *)memmem(d, n, mark, sizeof mark - 1);
	if (!p)
	{
		emu68_log("bootargs: the DTB has no BM25ARGS placeholder -- upstream defaults, the OSD's settings are NOT applied");
		return;
	}
	size_t room = strnlen((const char *)p, (size_t)(d + n - p));

	char a[256];
	int len = 0;
#define BM25_ARG(...) do { if (len < (int)sizeof a) len += snprintf(a + len, sizeof a - len, __VA_ARGS__); } while (0)
	unsigned depth = (g_feats & EMU68_FEAT_JIT_DEPTH_MASK) >> EMU68_FEAT_JIT_DEPTH_SHIFT;
	unsigned ccr   = (g_feats & EMU68_FEAT_CCR_SCAN_MASK) >> EMU68_FEAT_CCR_SCAN_SHIFT;
	unsigned cs    = (g_feats & EMU68_FEAT_CHIP_SLOW_MASK) >> EMU68_FEAT_CHIP_SLOW_SHIFT;
	if (g_feats & EMU68_FEAT_FPU_OFF) BM25_ARG("nofpu ");
	BM25_ARG("ICNT=%u CCRD=%u ", depth < JIT_DEPTH_COUNT ? config_jit_depth_val[depth] : 256u, bm25_ccrd_tab[ccr & 7]);
	if (g_feats & EMU68_FEAT_DBF_SLOWDOWN) BM25_ARG("dbf_slowdown ");
	if (cs) BM25_ARG("chip_slowdown cs_dist=%u ", cs > 8 ? 8 : cs);
	if (g_feats & EMU68_FEAT_BLITWAIT) BM25_ARG("blitwait ");
	if (((g_feats & EMU68_FEAT_CACR_POLICY_MASK) >> EMU68_FEAT_CACR_POLICY_SHIFT) == EMU68_CACR_IGNORE)
		BM25_ARG("bm25_guest_ignore enable_cache ");
	if (g_feats2 & EMU68_FEAT2_DTREE_ON) BM25_ARG("bm25_dtree ");
	if (!(g_feats & EMU68_FEAT_FP_RESIDENT_OFF)) BM25_ARG("bm25_fpres ");
	if (g_feats & EMU68_FEAT_AHI_OFF) BM25_ARG("bm25_noahi ");
	if (g_feats2 & EMU68_FEAT2_A3D_WAIT_EXACT) BM25_ARG("bm25_a3d_exact ");
	if (g_feats2 & EMU68_FEAT2_A3D_FLIP_VSYNC) BM25_ARG("bm25_a3dflip_beam ");
	if (g_feats2 & EMU68_FEAT2_PPC) BM25_ARG("bm25_cpu3=ppc ");   /* the PPC row (Ruben Aparicio (@raparici)) */
	if (!(g_feats & EMU68_FEAT_OMMX_DECODE)) BM25_ARG("bm25_noommx2 ");
	if (g_feats & EMU68_FEAT_CHIP_COMPAT) BM25_ARG("bm25_nochipmirror ");
#undef BM25_ARG
	if (len > 0 && a[len - 1] == ' ') a[--len] = 0;
	if ((size_t)len > room)
	{
		emu68_log("bootargs: '%s' (%d chars) does not fit the placeholder (%zu) -- upstream defaults", a, len, room);
		return;
	}
	memset(p, ' ', room);
	memcpy(p, a, (size_t)len);
	emu68_log("bootargs: '%s' (feats 0x%08x feats2 0x%08x)", a, g_feats, g_feats2);

	uint32_t na = g_feats & (EMU68_FEAT_CPU060 | EMU68_FEAT_IPL_POLL_MASK);   /* chip compat left too: bm25_nochipmirror */
	if (na)
		emu68_log("bootargs: NOT applied, these features have no setting on the DE25: feats 0x%08x "
		          "(68060 / IPL poll: the DE25 checks for an interrupt at every unit boundary)", na);
}

static uint32_t g_jit_seq;     /* Main's request counter; never 0 on the wire (0 = no request) */
static int g_jit_fwmode = 5;
static unsigned bm25_jit_cache_wire(void)
{
	switch (g_jit_fwmode)
	{
	case 0:  return 1u;                 /* Hard Flush */
	case 1:                             /* No cache (re-translate; the DE10's debug row): the nearest is Verify */
	case 2:
	case 4:  return 2u;                 /* Verify */
	default: return 0u;                 /* 5 Soft = Normal, 3 Chip speed: the DE25 has no chip-code mode */
	}
}

/* The two words from the FEAT words in force (bigmig_de25.h BM25_L_JIT_A/B). The NOCACHE window is the policy AT
   LAUNCH's (the firmware's Guest Req is a launch decision; a changed row waits for the Reset like the policy): `launch`
   = the FEAT word the bootargs of that launch were built from -- g_feats while launching, g_feats_at_reset after. */
static void bm25_jit_words(uint32_t *pa, uint32_t *pb, uint32_t launch)
{
	unsigned depth = (g_feats & EMU68_FEAT_JIT_DEPTH_MASK) >> EMU68_FEAT_JIT_DEPTH_SHIFT;
	unsigned ccr   = (g_feats & EMU68_FEAT_CCR_SCAN_MASK) >> EMU68_FEAT_CCR_SCAN_SHIFT;
	unsigned cs    = (g_feats & EMU68_FEAT_CHIP_SLOW_MASK) >> EMU68_FEAT_CHIP_SLOW_SHIFT;
	unsigned pol   = (launch & EMU68_FEAT_CACR_POLICY_MASK) >> EMU68_FEAT_CACR_POLICY_SHIFT;
	unsigned ncw   = (launch & EMU68_FEAT_NOCACHE_DEPTH_MASK) >> EMU68_FEAT_NOCACHE_DEPTH_SHIFT;
	unsigned lcnt  = (g_feats2 & EMU68_FEAT2_LCNT_MASK) >> EMU68_FEAT2_LCNT_SHIFT;   /* the VALUE, 0 = leave */
	unsigned d  = depth < JIT_DEPTH_COUNT ? config_jit_depth_val[depth] : 256u;
	unsigned nc = (pol == EMU68_CACR_VERIFY_DEPTH && ncw < JIT_DEPTH_COUNT) ? config_jit_depth_val[ncw] : 0u;
	if (cs > 8) cs = 8;
	*pa = (d & 0x1FFu) | ((nc & 0x1FFu) << 9) | (((unsigned)bm25_ccrd_tab[ccr & 7] & 0x1Fu) << 18) | ((lcnt & 0x1Fu) << 24);
	*pb = ((g_feats & EMU68_FEAT_DBF_SLOWDOWN) ? 1u : 0u) | ((g_feats & EMU68_FEAT_BLITWAIT) ? 2u : 0u) | ((cs & 0xFu) << 4);
	*pb |= (bm25_jit_cache_wire() & 3u) << 8;
	if (g_feats2 & EMU68_FEAT2_NO_BACKEDGE) *pb |= 1u << 11;
	*pb |= ((g_feats2 >> EMU68_FEAT2_BLTPACE_SHIFT) & EMU68_FEAT2_BLTPACE_MASK) << 16;
}

/* Into a LAUNCH page Main is filling (the launch path, before the magic): the settings no bootarg carries -- LCNT and the
   NOCACHE window -- reach the firmware at its first millisecond; an older firmware never reads them. */
static void bm25_jit_words_launch(volatile uint8_t *launch)
{
	uint32_t a, b;
	bm25_jit_words(&a, &b, g_feats);
	if (++g_jit_seq == 0) g_jit_seq = 1;
	bm25_wr32(launch, BM25_L_JIT_A, a);
	bm25_wr32(launch, BM25_L_JIT_B, b);
	bm25_barrier();
	bm25_wr32(launch, BM25_L_JIT_SEQ, g_jit_seq);
	emu68_log("LAUNCH page: JIT words A 0x%08x B 0x%08x seq %u (depth %u, window %u, CCRD %u, LCNT %u)",
	          a, b, g_jit_seq, a & 0x1FFu, (a >> 9) & 0x1FFu, (a >> 18) & 0x1Fu, (a >> 24) & 0x1Fu);
}

/* The 'JLV1' block, valid only with its magic AND a dispatching image (as emu68_a3d_readback). */
static int bm25_jit_block(uint32_t w[BM25_H_JIT_WORDS])
{
	int ok = 0;
	memset(w, 0, BM25_H_JIT_WORDS * sizeof(uint32_t));
	if (!g_emu68_started || g_launching) return 0;
	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return 0;
	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	if (c)
	{
		const volatile uint8_t *h = c + BM25_HEALTH_OFF;
		if (bm25_rd32(h, BM25_H_JIT) == BM25_JIT_MAGIC && (bm25_rd32(h, BM25_H_HEALTH) & 0xFFFF0000u) == 0xB0080000u)
		{
			for (unsigned i = 0; i < BM25_H_JIT_WORDS; i++) w[i] = bm25_rd32(h, BM25_H_JIT + 4 * i);
			ok = 1;
		}
		bm25_unmap(c, BM25_CONTRACT_SIZE);
	}
	bm25_dev_close(fd);
	return ok;
}

/* 1 = the firmware echoed the request (in force), 0 = no echo inside the bound (the Reset row arms), -1 = a firmware
   with no live channel (the change rides the next launch's bootargs; the predicate already arms the Reset row). */
int emu68_live_apply(void)
{
	uint32_t w[BM25_H_JIT_WORDS];
	if (!bm25_jit_block(w) || !(w[2] & BM25_JF_LIVE))
	{
		emu68_log("live-apply: the running firmware has no live channel (no 'JLV1') -- at the next Reset");
		return -1;
	}
	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return -1;
	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	if (!c) { bm25_dev_close(fd); return -1; }
	volatile uint8_t *l = c + BM25_LAUNCH_OFF;
	const volatile uint8_t *h = c + BM25_HEALTH_OFF;
	uint32_t a, b;
	bm25_jit_words(&a, &b, g_feats_at_reset);
	if (++g_jit_seq == 0) g_jit_seq = 1;
	bm25_wr32(l, BM25_L_JIT_A, a);
	bm25_wr32(l, BM25_L_JIT_B, b);
	bm25_barrier();
	bm25_wr32(l, BM25_L_JIT_SEQ, g_jit_seq);
	bm25_barrier();
	int ack = 0;
	unsigned t;
	for (t = 0; t < 300; t += 2)    /* the tick looks every ms; a guest in translated code answers within a few */
	{
		if (bm25_rd32(h, BM25_H_JIT + 4) == g_jit_seq) { ack = 1; break; }
		usleep(2000);
	}
	uint32_t jc = bm25_rd32(h, BM25_H_JIT + 12), jc2 = bm25_rd32(h, BM25_H_JIT + 16);
	bm25_unmap(c, BM25_CONTRACT_SIZE);
	bm25_dev_close(fd);
	emu68_log("live-apply: A 0x%08x B 0x%08x seq %u -> %s after %u ms (JIT_CONTROL %08x JIT_CONTROL2 %08x)",
	          a, b, g_jit_seq, ack ? "applied" : "NO ECHO, armed for the next Reset", t, jc, jc2);
	if (!ack) emu68_reset_arm();
	return ack;
}

/* The DE10's readback triple (emu68_loader.h EMU68_LIVE_RB_*) from 'JLV1': the settings word in the FEAT layout with the
   settings IN FORCE where the firmware owns them (depth, CCRD, chip slowdown, DBF, blitwait) and the configured value
   where it does not (JIT Poll, the JITSTATS bit, Guest Req and its window: launch decisions, the Reset row says when
   they differ), the flags (bits 0-2 = the DE10's, same values), the loop count in force. bigmig_jit_live() derives
   every "(Guest)" tag from these, unchanged. */
int emu68_live_readback(uint32_t *feat, uint32_t *flags, uint32_t *lcnt)
{
	uint32_t w[BM25_H_JIT_WORDS];
	if (!bm25_jit_block(w) || !(w[2] & BM25_JF_LIVE)) return 0;
	const uint32_t jc = w[3], jc2 = w[4];
	unsigned d = (jc >> 24) & 0xFFu;
	if (!d) d = 256;
	const unsigned ccrd = (jc2 >> 3) & 0x1Fu;
	unsigned ci = 0, best = 0;
	for (unsigned i = 0; i < 8; i++)
	{
		if (bm25_ccrd_tab[i] == ccrd) { ci = i; best = 99; break; }
		if (bm25_ccrd_tab[i] < ccrd && bm25_ccrd_tab[i] >= best) { best = bm25_ccrd_tab[i]; ci = i; }
	}
	const unsigned cs = (jc2 & 1u) ? ((jc2 >> 8) & 7u) + 1u : 0u;
	uint32_t lw = g_feats & (EMU68_FEAT_JITSTATS_OFF | EMU68_FEAT_IPL_POLL_MASK | EMU68_FEAT_CACR_POLICY_MASK
	                         | EMU68_FEAT_NOCACHE_DEPTH_MASK);
	unsigned di = 0;     /* the table's nearest depth: a guest ICNT=3 shows as 2 or 4, never as the table's smallest */
	for (unsigned i = 1; i < JIT_DEPTH_COUNT; i++)
	{
		const int e = (int)config_jit_depth_val[i] - (int)d, eb = (int)config_jit_depth_val[di] - (int)d;
		if ((e < 0 ? -e : e) < (eb < 0 ? -eb : eb)) di = i;
	}
	lw |= ((uint32_t)di & 15u) << EMU68_FEAT_JIT_DEPTH_SHIFT;
	lw |= ((uint32_t)ci & 7u) << EMU68_FEAT_CCR_SCAN_SHIFT;
	lw |= ((uint32_t)cs & 15u) << EMU68_FEAT_CHIP_SLOW_SHIFT;
	if (jc2 & 2u) lw |= EMU68_FEAT_DBF_SLOWDOWN;
	if (jc2 & (1u << 11)) lw |= EMU68_FEAT_BLITWAIT;
	*feat = lw;
	*flags = w[2] & (EMU68_LIVE_RB_GUEST_OVERRIDE | EMU68_LIVE_RB_CACHE_OFF | EMU68_LIVE_RB_TEMP_DEPTH);
	unsigned lc = (jc >> 4) & 0xFu;
	*lcnt = lc ? lc : 16u;
	return 1;
}

static_assert(BM25_H_A3D_WORDS <= EMU68_A3D_WORDS, "the DE25's A3D words must fit emu68_a3d_live_t");
int emu68_a3d_readback(emu68_a3d_live_t *out)
{
	memset(out, 0, sizeof(*out));
	int fd = bm25_dev_open(0, 1);
	if (fd < 0) return 0;
	volatile uint8_t *c = bm25_map(fd, BM25_CONTRACT_PA, BM25_CONTRACT_SIZE);
	if (c)
	{
		const volatile uint8_t *h = c + BM25_HEALTH_OFF;
		uint32_t a[BM25_H_A3D_WORDS];
		if (bm25_a3d_words(h, a) && (bm25_rd32(h, BM25_H_HEALTH) & 0xFFFF0000u) == 0xB0080000u)
		{
			for (unsigned i = 0; i < BM25_H_A3D_WORDS; i++) out->w[i] = a[i];
			out->caps = a[1];
			out->wait_exact = (a[2] & 0xFFu) ? 1u : 0u;
			out->valid = 1;
		}
		bm25_unmap(c, BM25_CONTRACT_SIZE);
	}
	bm25_dev_close(fd);
	return out->valid;
}

void emu68_set_jit_mode(int mode)
{
	g_jit_fwmode = mode;
	emu68_log("jit-mode %d: stored (JIT words B bits 8-9 = %u)", mode, bm25_jit_cache_wire());
}

/* The JIT Cache row IN FORCE, as a Main CODE (bigmig_config.h: 0 Normal, 6 Hard, 2 Verify), from 'JLV1'/'JLV2': -1 = no
   firmware that takes the row (then the row has no effect). *guest = 1 when the guest made it so (its cache off -- CACR
   or, on a 68040, its MMU -- or its own SF/NSF write), not the OSD. */
int emu68_de25_jit_cache_live(int *guest)
{
	uint32_t w[BM25_H_JIT_WORDS];
	*guest = 0;
	if (!bm25_jit_block(w) || !(w[2] & BM25_JF_LIVE) || !(w[2] & BM25_JF_CACHE_ROW)) return -1;
	if ((w[2] & BM25_JF_CACHE_OFF) && !(w[2] & BM25_JF_GUEST_IGNORE)) { *guest = 1; return 2; }
	if (w[2] & BM25_JF_VERIFY) return 2;
	const int soft = (w[3] & 1u) != 0;
	const unsigned asked = bm25_jit_cache_wire();
	if (asked != 2u && (soft ? 0u : 1u) != asked) *guest = 1;   /* the guest's EmuControl SF / NSF */
	return soft ? 0 : 6;
}

int emu68_de25_jit_caps(void)
{
	uint32_t w[BM25_H_JIT_WORDS];
	return bm25_jit_block(w) && (w[2] & BM25_JF_LIVE) && (w[2] & BM25_JF_CACHE_ROW);
}

/* A warm Kickstart swap needs a "parked under a held chipset reset" state and a restage
   path; contract 1.0 has neither.  Both answer "not possible", and bigmig_config.cpp's own fallback
   (stop + full relaunch) takes over. */
int emu68_wait_parked(unsigned timeout_ms)
{
	(void)timeout_ms;
	emu68_log("warm swap: no park-for-swap state in contract 1.0 -- full restart instead");
	return -1;
}

int emu68_restage_kick(const char *kick_path)
{
	(void)kick_path;
	return -1;
}

int emu68_load_and_start(const char *img_path, const char *kick_path)
{
	char img_buf[1024], kick_buf[1024];
	snprintf(img_buf,  sizeof img_buf,  "%s", img_path  ? img_path  : EMU68_DEFAULT_IMG_PATH);
	snprintf(kick_buf, sizeof kick_buf, "%s", kick_path ? kick_path : EMU68_DEFAULT_KICK_PATH);
	img_path = img_buf; kick_path = kick_buf;
	const char *dtb_path = bm25_dtb_path();

	emu68_log_begin("=== Emu68 start attempt (DE25) === img='%s' kick='%s' dtb='%s'%s", img_path, kick_path,
	                dtb_path, cfg.bigmig_dtb[0] ? " (INI BIGMIG_DTB)" : "");
	emu68_log_flush_next_attempt();
	g_staged_kick_path[0] = 0;

	/* (1) the files */
	bm25_blob img, kick, dtb;
	memset(&img, 0, sizeof img); memset(&kick, 0, sizeof kick); memset(&dtb, 0, sizeof dtb);
	if (bm25_read_file(img_path, BM25_EMU68_IMAGE_MAX, &img, "Emu68.img") < 0 || !bm25_check_image(&img))
	{
		bm25_blob_free(&img);
		emu68_popup_fail("Emu68: Emu68.img missing or not\nan arm64 Image (see emu68_boot.log)");
		return -1;
	}
	if (bm25_read_file(kick_path, 0x100000, &kick, "Kickstart") < 0 ||
	    (kick.size != 0x40000 && kick.size != 0x80000 && kick.size != 0x100000))
	{
		if (kick.data) emu68_log("PRE-CHECK FAIL: Kickstart size %zu invalid (need 256K, 512K or 1M)", kick.size);
		bm25_blob_free(&img); bm25_blob_free(&kick);
		emu68_popup_fail("Emu68: Kickstart missing or bad\nsize: %s", kick_path);
		return -1;
	}
	emu68_log("pre-check: Kickstart OK ('%s', %zu bytes)", kick_path, kick.size);
	if (bm25_read_file(dtb_path, BM25_STAGE_DTB_SIZE, &dtb, "DTB") < 0 || !bm25_check_dtb(&dtb))
	{
		bm25_blob_free(&img); bm25_blob_free(&kick); bm25_blob_free(&dtb);
		emu68_popup_fail("Emu68: DTB missing or bad:\n%s", dtb_path);
		return -1;
	}
	bm25_dtb_bootargs(dtb.data, dtb.size);     /* the OSD's settings, as upstream reads them */

	int rc = -1;
	int fd = -1;
	volatile uint8_t *win = NULL;
	int took = 0;
	int core_no = -1;   /* the CPU's Linux number once taken: the popup's "core #n" (the DE10's "core #1") */

	/* (2) the launcher */
	fd = bm25_dev_open(1, 0);
	if (fd < 0 || !bm25_info_ok(fd))
	{
		emu68_popup_fail("Emu68: AMP launcher unavailable\n(see emu68_boot.log)");
		goto out;
	}

	/* (3) a previous life still on the CPU */
	{
		struct bigmig_amp_state st;
		if (bm25_state(fd, &st) < 0) goto out;
		if (!st.linux_online && st.psci_affinity != PSCI_AFF_OFF)
		{
			emu68_log("an earlier Emu68 still runs (affinity %s) -- stopping it before its image is overwritten",
			          bm25_aff_name(st.psci_affinity));
			if (bm25_request_stop(fd) != 0)
			{
				emu68_popup_fail("Emu68: the CPU is busy and\ndoes not stop - reboot needed");
				goto out;
			}
		}
	}

	/* (4) the CPU */
	core_no = bm25_take_cpu(fd);
	if (core_no < 0)
	{
		emu68_popup_fail("Emu68: cannot take the CPU\nfrom Linux (see emu68_boot.log)");
		goto out;
	}
	took = 1;
	g_launching = 1;
	bm25_take_cpu3(fd);

	/* (5) the chipset, held through the staging */
	if (g_chipset_reset) g_chipset_reset(1);

	/* (6) map, wash, stage, read back */
	win = bm25_map(fd, BM25_OWN_PA, BM25_OWN_SIZE);
	if (!win)
	{
		emu68_popup_fail("Emu68: window mmap FAILED\n(see emu68_boot.log)");
		goto out;
	}
	{
		volatile uint8_t *contract = win + (BM25_CONTRACT_PA - BM25_OWN_PA);
		volatile uint8_t *launch = contract + BM25_LAUNCH_OFF;
		uint32_t gen = (bm25_rd32(launch, BM25_L_MAGIC) == BM25_LAUNCH_MAGIC) ? bm25_rd32(launch, BM25_L_GENERATION) : 0;

		bm25_cache_civac(win, BM25_OWN_SIZE, "before the contract area is cleared");
		bm25_wash(win, 1);

		uint32_t rom_size = 0, ext_size = 0;
		int bad = bm25_stage(win, BM25_EMU68_IMAGE_PA, img.data, img.size, "Emu68.img") < 0;
		if (!bad && kick.size == 0x40000)
		{
			/* 256K (KS1.x, reset PC $FC00D2): mirrored into the 512K window, as UploadKickstart
			   does for the fabric's copy and as the DE10 loader did. */
			bad = bm25_stage(win, BM25_STAGE_ROM_PA, kick.data, 0x40000, "Kickstart 256K") < 0 ||
			      bm25_stage(win, BM25_STAGE_ROM_PA + 0x40000, kick.data, 0x40000, "Kickstart 256K mirror ($FC0000)") < 0;
			rom_size = 0x40000;
		}
		else if (!bad && kick.size == 0x80000)
		{
			bad = bm25_stage(win, BM25_STAGE_ROM_PA, kick.data, 0x80000, "Kickstart 512K") < 0;
			rom_size = 0x80000;
		}
		else if (!bad)
		{
			bad = bm25_stage(win, BM25_STAGE_ROM_PA, kick.data + 0x80000, 0x80000, "Kickstart (upper half of 1M)") < 0 ||
			      bm25_stage(win, BM25_STAGE_EXTROM_PA, kick.data, 0x80000, "ext ROM (lower half of 1M)") < 0;
			rom_size = 0x80000;
			ext_size = 0x80000;
		}
		if (!bad) bad = bm25_stage(win, BM25_STAGE_DTB_PA, dtb.data, dtb.size, "DTB") < 0;
		if (bad)
		{
			emu68_popup_fail("Emu68: staging read-back FAILED\n(see emu68_boot.log)");
			goto out;
		}

		/* (7) the LAUNCH page, magic last */
		bm25_wr32(launch, BM25_L_REQUEST, 0);
		bm25_wr32(launch, BM25_L_GENERATION, gen + 1);
		bm25_wr32(launch, BM25_L_ROM_SIZE, rom_size);
		bm25_wr32(launch, BM25_L_EXTROM_SIZE, ext_size);
		bm25_wr32(launch, BM25_L_FEATURES, 0);
		bm25_jit_words_launch(launch);
		bm25_barrier();
		bm25_wr32(launch, BM25_L_MAGIC, BM25_LAUNCH_MAGIC);
		bm25_barrier();
		emu68_log("LAUNCH page: magic 'BMLA', generation %u, ROM 0x%x, ext ROM 0x%x, features 0 (reserved in 1.0)",
		          gen + 1, rom_size, ext_size);

		/* (8) chipset first (the firmware's first chip access must find it running), then the CPU */
		if (g_chipset_reset)
		{
			g_chipset_reset(0);
			emu68_log("chipset released (staging + read-back ran with it held)");
		}
		bm25_cache_civac(win, BM25_OWN_SIZE, "before the Emu68 core is started");
		/* bigmigHD's service thread before the CPU (the DE10's main.cpp started it at boot; here the
		   window it maps exists only once this loader has loaded the module): the firmware answers
		   "no units" to a guest that rings before the mailbox carries the thread's magic. Idempotent;
		   it maps through our descriptor (the module takes one opener at a time). */
		bigmighd_start_de25(fd);
		bigmig_share_start_de25(fd);   /* the Share's window, mapped now with this descriptor; idempotent */
		bigmig_zznet_start_de25(fd);   /* the ZZ9000's Ethernet rings (contract 1.4), the bridge if the row is ON */
		bigmig_uaesnd_start_de25(fd);  /* bigmigAHI's ring and MHI's (contract 1.5); core identify starts the pump */
		g_amp_pinned = fd;      /* its mappings keep this file open: see bm25_dev_close() */
		struct bigmig_amp_start s;
		memset(&s, 0, sizeof s);
		s.mpidr = BM25_EMU68_MPIDR;
		s.entry_pa = BM25_EMU68_ENTRY_PA;
		s.context_pa = BM25_STAGE_DTB_PA;
		bm25_barrier();
		if (ioctl(fd, BIGMIG_AMP_START, &s) < 0)
		{
			int e = errno;
			emu68_log("START FAILED: PSCI CPU_ON(0x%lx, 0x%lx, x0 0x%lx): %s", BM25_EMU68_MPIDR,
			          BM25_EMU68_ENTRY_PA, BM25_STAGE_DTB_PA, strerror(e));
			emu68_popup_fail("Emu68: PSCI CPU_ON refused\n(%s)", strerror(e));
			goto out;
		}
		emu68_log("START: PSCI CPU_ON(mpidr 0x%lx, entry 0x%lx, x0 0x%lx) accepted -- polling HEALTH",
		          BM25_EMU68_MPIDR, BM25_EMU68_ENTRY_PA, BM25_STAGE_DTB_PA);

		/* (9) HEALTH */
		rc = bm25_wait_healthy(contract, fd, BM25_HEALTH_TIMEOUT_MS);
		bm25_log_ring_tail(contract);
		if (rc == 0)
		{
			g_emu68_started = 1;
			g_feats_at_reset = g_feats;
			g_feats2_at_reset = g_feats2;
			g_reset_arm_extra = 0;
			snprintf(g_staged_kick_path, sizeof g_staged_kick_path, "%s", kick_path);
			g_staged_kick_size = (off_t)kick.size;
			g_staged_kick_mtime = kick.mtime;
			emu68_log("START: healthy on cpu%d (MPIDR 0x%lx)", core_no, BM25_EMU68_MPIDR);
			emu68_popup_ok(BIGMIG_EMU68_NAME " started (core #%d)", core_no);
			/* With the Turbo Blitter ON (the default) every guest start says so, queued right behind the line above
			   (InfoQueued plays them one after the other), so a user whose demo breaks knows where to look; a Reset and a
			   config load relaunch the guest through here too.  Nothing when OFF.  The core already has the bit:
			   ApplyConfiguration pushed ext_cfg before this launch. */
			if (bigmig_turbo_blit_on(bigmig_get_extcfg()))
				emu68_popup_ok("Turbo Blitter ON");
			took = 0;   /* it is Emu68's now; emu68_stop gives it back */
			goto out;
		}

		/* (10) not dispatching */
		uint32_t last = bm25_rd32(contract + BM25_HEALTH_OFF, BM25_H_HEALTH);
		emu68_popup_fail("Emu68: no healthy launch\n(HEALTH 0x%08x) - see emu68_boot.log", last);
	}

out:
	if (win) bm25_unmap(win, BM25_OWN_SIZE);
	if (fd >= 0 && took)
	{
		/* Never leave the machine held, and never keep a CPU we could not use. */
		if (g_chipset_reset) g_chipset_reset(0);
		int s = bm25_request_stop(fd);
		if (s == 0 || s == 1) bm25_give_back();
		bm25_give_back3(fd);
	}
	bm25_dev_close(fd);
	g_launching = 0;
	bm25_blob_free(&img);
	bm25_blob_free(&kick);
	bm25_blob_free(&dtb);
	if (rc != 0) emu68_log("start FAILED -- see the lines above");
	return rc == 0 ? 0 : -1;
}
