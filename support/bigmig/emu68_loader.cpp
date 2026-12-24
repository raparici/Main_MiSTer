/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: loads and starts the Emu68 firmware on HPS core #1, and watches its health. */

#include "emu68_loader.h"
#include "emu68_amp.h"
#include "../../menu.h"
#include "bigmig.h"      
#include "../../user_io.h"
#include "bigmig_fpga.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <setjmp.h>
#include <signal.h>
#include <time.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define EMU68_PAGE 0x1000u

#define EMU68_BOOT_LOG_PATH "/media/fat/emu68_boot.log"

static void emu68_vlog(int truncate, const char *fmt, va_list ap)
{
	char msg[512];
	vsnprintf(msg, sizeof msg, fmt, ap);

	printf("[emu68] %s\n", msg);                 /* mirror to the normal MiSTer console */

	if (truncate)
		rename(EMU68_BOOT_LOG_PATH, EMU68_BOOT_LOG_PATH ".prev");

	int fd = open(EMU68_BOOT_LOG_PATH,
	              O_WRONLY | O_CREAT | (truncate ? O_TRUNC : O_APPEND), 0644);
	if (fd < 0) return;                          /* /media/fat not there - console only */

	struct timeval tv;
	struct tm tm;
	gettimeofday(&tv, NULL);
	localtime_r(&tv.tv_sec, &tm);

	char line[600];
	int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03ld %s\n",
	                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
	                 tm.tm_hour, tm.tm_min, tm.tm_sec, (long)(tv.tv_usec / 1000), msg);
	if (n > 0) {
		if (write(fd, line, (size_t)n) < 0) {  }
		fsync(fd);                           /* survive an immediate hang */
	}
	close(fd);

	if (truncate) {
		int dfd = open("/media/fat", O_RDONLY | O_DIRECTORY);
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
	if (used + len + 2 > sizeof g_next_attempt_lines) return;   /* full: drop, never overflow */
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

static void emu68_popup_ok(const char *fmt, ...)
{
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof msg, fmt, ap);
	va_end(ap);
	emu68_log("OSD-POPUP(ok): %s", msg);
	InfoQueued(msg, 4000);   // queue behind / ahead of the video-type tag, don't clobber
}

static int g_emu68_started = 0;

int emu68_is_started(void)
{
	return g_emu68_started;
}

static char   g_staged_kick_path[1024];
static off_t  g_staged_kick_size;
static time_t g_staged_kick_mtime;

int emu68_staged_kick_matches(const char *kick_path)
{
	if (!kick_path) kick_path = EMU68_DEFAULT_KICK_PATH;
	if (!g_staged_kick_path[0]) return 0;           /* nothing recorded - force a restage */
	if (strcmp(g_staged_kick_path, kick_path)) return 0;
	struct stat st;
	if (stat(kick_path, &st) != 0) return 0;        /* vanished - let the pre-checks decide */
	return st.st_size == g_staged_kick_size && st.st_mtime == g_staged_kick_mtime;
}

const char *emu68_default_kick_path(void)
{
	static char path[1024];
	const char *home = HomeDir(NULL);
	if (home && home[0]) snprintf(path, sizeof(path), "%s/kick.rom", home);
	else                 snprintf(path, sizeof(path), "/media/fat/games/Amiga/kick.rom");
	return path;
}

static int emu68_hw_precondition(const char *who)
{
	long onln = sysconf(_SC_NPROCESSORS_ONLN);
	long conf = sysconf(_SC_NPROCESSORS_CONF);
	if (onln == 1 && conf >= 2) {
		emu68_log("%s: core #1 reserved (nproc online=%ld conf=%ld)",
		          who, onln, conf);
		return 1;
	}
	emu68_log("%s REFUSED: hardware precondition failed (nproc online=%ld conf=%ld; "
	          "need online==1, conf>=2). This boot did NOT reserve core #1 (maxcpus=1) — "
	          "core #1 is a live Linux CPU; touching it would kill the kernel. "
	          "The [boot-diag] line names the likely cause (do NOT add maxcpus=1 to u-boot.txt: "
	          "that takes the second CPU from every other core).",
	          who, onln, conf);
	return 0;
}

/* ---- low-level /dev/mem helpers (lifted from de10_amp_test.c) ---- */

static volatile uint8_t *emu68_map_phys(int fd, uint32_t phys, uint32_t len)
{
	uint32_t base = phys & ~(EMU68_PAGE - 1);
	uint32_t off  = phys &  (EMU68_PAGE - 1);
	void *m = mmap(NULL, len + off, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
	if (m == MAP_FAILED) {
		emu68_log("mmap(phys=%08x len=%u) failed: %s", phys, len, strerror(errno));
		return NULL;
	}
	return (volatile uint8_t *)m + off;
}

static void emu68_unmap(volatile uint8_t *p, uint32_t phys, uint32_t len)
{
	if (!p) return;
	uint32_t off = phys & (EMU68_PAGE - 1);
	munmap((void *)(p - off), len + off);
}

static inline uint32_t rd32(volatile uint8_t *b, uint32_t o) { return *(volatile uint32_t *)(b + o); }
static inline void     wr32(volatile uint8_t *b, uint32_t o, uint32_t v) { *(volatile uint32_t *)(b + o) = v; }

static int emu68_ungate_h2f(int fd)
{
	volatile uint8_t *rst = emu68_map_phys(fd, EMU68_RSTMGR_BASE, EMU68_PAGE);
	volatile uint8_t *l3  = emu68_map_phys(fd, EMU68_L3REGS_BASE, EMU68_PAGE);
	if (!rst || !l3) {
		emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
		emu68_unmap(l3,  EMU68_L3REGS_BASE, EMU68_PAGE);
		return -1;
	}

	uint32_t brg = rd32(rst, EMU68_RSTMGR_BRGMODRST);
	emu68_log("brgmodrst before un-gate = 0x%08x", brg);
	brg &= ~EMU68_BRGMODRST_HPS2FPGA;           /* de-assert the h2f bridge reset */
	wr32(rst, EMU68_RSTMGR_BRGMODRST, brg);
	__sync_synchronize();

	wr32(l3, EMU68_L3_REMAP_OFF, EMU68_L3_REMAP_ENABLE);   /* expose the h2f window */
	__sync_synchronize();

	emu68_log("h2f bridge un-gated (brgmodrst bit0 cleared -> 0x%08x, remap=0x%08x)",
	          rd32(rst, EMU68_RSTMGR_BRGMODRST), EMU68_L3_REMAP_ENABLE);

	emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
	emu68_unmap(l3,  EMU68_L3REGS_BASE, EMU68_PAGE);
	return 0;
}

static uint32_t g_img_pa  = 0;
static uint32_t g_img_len = 0;

static int emu68_in_image_window(uint32_t phys, uint32_t len)
{
	if (!g_img_len) return 0;
	return (phys < g_img_pa + g_img_len) && (phys + len > g_img_pa);
}

static long emu68_verify_staged(const char *path, uint32_t phys,
                                uint32_t *first, uint8_t *expv, uint8_t *gotv,
                                uint32_t file_off, uint32_t span)
{
	FILE *f = fopen(path, "rb");
	if (!f) return -1;
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	if (sz <= 0 || (long)file_off >= sz) { fclose(f); return -1; }
	if (span == 0) span = (uint32_t)(sz - (long)file_off);
	if ((long)file_off + (long)span > sz) { fclose(f); return -1; }
	fseek(f, (long)file_off, SEEK_SET);

	int sfd = open("/dev/mem", O_RDWR | O_SYNC);
	if (sfd < 0) { fclose(f); return -1; }
	volatile uint8_t *src = emu68_map_phys(sfd, phys, span);
	if (!src) { close(sfd); fclose(f); return -1; }

	static uint8_t buf[64 * 1024];
	long   bad = 0;
	uint32_t off = 0;
	size_t n;
	while (off < span &&
	       (n = fread(buf, 1, (span - off) < sizeof buf ? (span - off) : sizeof buf, f)) > 0) {
		for (size_t i = 0; i < n; i++) {
			uint8_t v = src[off + i];
			if (v != buf[i]) {
				if (!bad) {
					if (first) *first = (uint32_t)(off + i);
					if (expv)  *expv  = buf[i];
					if (gotv)  *gotv  = v;
				}
				bad++;
			}
		}
		off += (uint32_t)n;
	}
	emu68_unmap(src, phys, span);
	close(sfd);
	fclose(f);
	return bad;
}

static int emu68_load_file_to_phys(int fd, const char *path, uint32_t phys, uint32_t maxlen,
                                   uint32_t file_off, uint32_t span)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		emu68_log("cannot open '%s': %s", path, strerror(errno));
		return -1;
	}
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	if (sz <= 0 || (long)file_off >= sz) {
		emu68_log("'%s' size %ld / offset %u invalid — NOT loading", path, sz, file_off);
		fclose(f);
		return -1;
	}
	if (span == 0) span = (uint32_t)(sz - (long)file_off);
	fseek(f, (long)file_off, SEEK_SET);
	emu68_log("'%s' opened, size %ld bytes, staging +0x%x..+0x%x (max %u) -> phys 0x%08x",
	          path, sz, file_off, file_off + span, maxlen, phys);
	if (span > maxlen || (long)file_off + (long)span > sz) {
		emu68_log("'%s' slice +0x%x len %u invalid (file %ld, max %u) — NOT loading",
		          path, file_off, span, sz, maxlen);
		fclose(f);
		return -1;
	}

	int sfd = open("/dev/mem", O_RDWR | O_SYNC);
	if (sfd < 0) { emu68_log("O_SYNC /dev/mem open failed: %s", strerror(errno)); fclose(f); return -1; }
	volatile uint8_t *dst = emu68_map_phys(sfd, phys, span);
	if (!dst) { close(sfd); fclose(f); return -1; }

	const int MAX_TRIES = 4;
	uint32_t done = 0;
	int      tries = 0;
	int      ok = 0;

	for (tries = 1; tries <= MAX_TRIES && !ok; tries++) {
		uint8_t buf[64 * 1024];
		size_t  n;

		fseek(f, (long)file_off, SEEK_SET);
		done = 0;
		while (done < span &&
		       (n = fread(buf, 1, (span - done) < sizeof buf ? (span - done) : sizeof buf, f)) > 0) {
			memcpy((void *)(dst + done), buf, n);
			done += (uint32_t)n;
		}
		__sync_synchronize();

		if (done != span) {
			emu68_log("SHORT READ on '%s' (%u/%u) — NOT proceeding", path, done, span);
			break;
		}

		/* Read back through an uncached mapping and compare against the file. */
		uint32_t first = 0;
		uint8_t  exp = 0, got = 0;
		long bad = emu68_verify_staged(path, phys, &first, &exp, &got, file_off, span);

		if (bad == 0) {
			ok = 1;
			if (tries > 1)
				emu68_log("verify OK on attempt %d — DRAM did not hold the first copy", tries);
		} else if (bad < 0) {
			emu68_log("VERIFY UNAVAILABLE on '%s' (file/mapping) — NOT proceeding", path);
			break;
		} else {
			emu68_log("VERIFY FAILED on '%s' attempt %d: %ld bytes differ, first at +0x%x "
			          "(file %02x, DRAM %02x) — retrying", path, tries, bad, first, exp, got);
		}
	}

	fclose(f);
	emu68_unmap(dst, phys, span);
	close(sfd);

	if (!ok) {
		emu68_log("'%s' could NOT be staged intact after %d attempts — NOT proceeding",
		          path, MAX_TRIES);
		return -1;
	}
	emu68_log("loaded '%s' (%u bytes) -> phys 0x%08x OK, verified", path, done, phys);
	return 0;
}

static int emu68_zero_phys(int fd, uint32_t phys, uint32_t len)
{
	if (emu68_in_image_window(phys, len)) {
		emu68_log("REFUSED zero-fill of 0x%08x+%u: it lands INSIDE the staged Emu68.img "
		          "window (0x%08x..0x%08x): a hardcoded physical address "
		          "that drifted into the image. FIX THE CONSTANT.",
		          phys, len, g_img_pa, g_img_pa + g_img_len);
		return -1;
	}
	volatile uint8_t *dst = emu68_map_phys(fd, phys, len);
	if (!dst) return -1;
	memset((void *)dst, 0, len);
	__sync_synchronize();
	emu68_unmap(dst, phys, len);
	return 0;
}

static sigjmp_buf   emu68_probe_jb;
static volatile int emu68_probe_faulted;

static void emu68_probe_sig(int sig)
{
	(void)sig;
	emu68_probe_faulted = 1;
	siglongjmp(emu68_probe_jb, 1);
}

static int g_seam_alive = 0;

static volatile int g_launching = 0;
int emu68_launch_active(void) { return g_launching; }

void emu68_seam_forget(void)
{
	g_seam_alive = 0;
}

int emu68_smoke_check(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		emu68_log("smoke: /dev/mem open failed (%s) — run as root", strerror(errno));
		return -1;
	}
	if (emu68_ungate_h2f(fd) < 0) {
		emu68_log("smoke: h2f un-gate FAILED (HPS reg mmap)");
		close(fd);
		return -1;
	}

	volatile uint8_t *seam = emu68_map_phys(fd, EMU68_AXI_SEAM_BASE, EMU68_SEAM_MAPLEN);
	if (!seam) {
		emu68_log("smoke: seam mmap(0x%08x) FAILED", EMU68_AXI_SEAM_BASE);
		close(fd);
		return -1;
	}
	emu68_log("smoke: probing seam @0x%08x (SIGBUS-guarded)...", EMU68_AXI_SEAM_BASE);

	struct sigaction sa, old_bus, old_segv;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = emu68_probe_sig;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGBUS,  &sa, &old_bus);
	sigaction(SIGSEGV, &sa, &old_segv);

	int rc;
	emu68_probe_faulted = 0;
	if (sigsetjmp(emu68_probe_jb, 1) == 0) {
		uint32_t status = rd32(seam, EMU68_REG_STATUS_OFF);
		uint32_t ipl    = rd32(seam, EMU68_REG_IPL_OFF);
		emu68_log("SMOKE PASS: REG_STATUS@+0x10 = 0x%08x (expect 0/idle), "
		          "REG_IPL@+0x1000000 = 0x%08x (bit3=reset_n, [2:0]=IPL a-low)", status, ipl);
		g_seam_alive = 1;
		rc = 0;
	} else {
		emu68_log("SMOKE FAULT: access to 0xC0000000 bus-faulted — "
		          "h2f gated or miswired (see H2F-QSYS-MASTER.md §7). NOT proceeding.");
		rc = -1;
	}

	sigaction(SIGBUS,  &old_bus,  NULL);
	sigaction(SIGSEGV, &old_segv, NULL);
	emu68_unmap(seam, EMU68_AXI_SEAM_BASE, EMU68_SEAM_MAPLEN);
	close(fd);
	return rc;
}

static void emu68_pl310_prefetch_check(int fd)
{
	volatile uint8_t *l2 = emu68_map_phys(fd, EMU68_PL310_BASE, EMU68_PAGE);
	if (!l2) {
		emu68_log("PL310: map failed — skipping prefetch check");
		return;
	}

	uint32_t pf = rd32(l2, EMU68_PL310_PREFETCH_CTRL);
	emu68_log("PL310 Prefetch Control @0xFFFEFF60 = 0x%08x (DLF=%u IPF=%u DPF=%u)",
	          pf,
	          !!(pf & EMU68_PL310_PF_DBL_LINEFILL),
	          !!(pf & EMU68_PL310_PF_INSTR),
	          !!(pf & EMU68_PL310_PF_DATA));

	uint32_t want = pf | EMU68_PL310_PF_DBL_LINEFILL | EMU68_PL310_PF_INSTR | EMU68_PL310_PF_DATA;
	if (want != pf) {
		wr32(l2, EMU68_PL310_PREFETCH_CTRL, want);
		__sync_synchronize();
		uint32_t rb = rd32(l2, EMU68_PL310_PREFETCH_CTRL);
		if (rb == want)
			emu68_log("PL310: enabled double-linefill + I/D prefetch -> 0x%08x", rb);
		else
			emu68_log("PL310: prefetch write did NOT stick (read back 0x%08x) — "
			          "likely NS-world access denied (secure-only register); continuing "
			          "with the boot value.", rb);
	} else {
		emu68_log("PL310: prefetch already fully enabled — nothing to do");
	}

	emu68_unmap(l2, EMU68_PL310_BASE, EMU68_PAGE);
}

int emu68_stop(void)
{
	g_emu68_started = 0;

	if (!emu68_hw_precondition("emu68_stop"))
		return 1;               /* 2-core boot: core #1 is live Linux - never touch it */

	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		emu68_log("stop: /dev/mem open failed (%s) — stop NOT verified", strerror(errno));
		return -1;
	}

	int rc = -1;
	volatile uint8_t *rst = emu68_map_phys(fd, EMU68_RSTMGR_BASE, EMU68_PAGE);
	if (rst) {
		uint32_t mod = rd32(rst, EMU68_RSTMGR_MPUMODRST);
		if (mod & EMU68_MPUMODRST_CPU1) {
			emu68_log("stop: core #1 already in reset (mpumodrst=0x%08x)", mod);
			rc = 0;
		} else {
			int held = 0;
			if (g_seam_alive) {
				volatile uint8_t *seam = emu68_map_phys(fd, EMU68_AXI_SEAM_BASE, EMU68_PAGE);
				if (seam) {
					struct sigaction sa, old_bus, old_segv;
					memset(&sa, 0, sizeof sa);
					sa.sa_handler = emu68_probe_sig;
					sigemptyset(&sa.sa_mask);
					sigaction(SIGBUS,  &sa, &old_bus);
					sigaction(SIGSEGV, &sa, &old_segv);
					emu68_probe_faulted = 0;
					if (sigsetjmp(emu68_probe_jb, 1) == 0) {
						for (int i = 0; i < 256; i++)
							wr32(seam, EMU68_REG_OVL_OFF, 0x2u);   /* reload the stretch */
						wr32(rst, EMU68_RSTMGR_MPUMODRST, mod | EMU68_MPUMODRST_CPU1);
						__sync_synchronize();
						wr32(seam, EMU68_REG_OVL_OFF, 0x0u);       /* release the strobe */
						__sync_synchronize();
						held = 1;
						emu68_log("stop: core #1 reset within a HELD seam soft-reset "
						          "(drain + no-fresh-park window closed)");
					} else {
						emu68_log("stop: seam strobe bus-faulted — falling back to a plain reset");
					}
					sigaction(SIGBUS,  &old_bus,  NULL);
					sigaction(SIGSEGV, &old_segv, NULL);
					emu68_unmap(seam, EMU68_AXI_SEAM_BASE, EMU68_PAGE);
				}
			}
			if (!held) {
				wr32(rst, EMU68_RSTMGR_MPUMODRST, mod | EMU68_MPUMODRST_CPU1);
				__sync_synchronize();
			}
			mod = rd32(rst, EMU68_RSTMGR_MPUMODRST);    /* hardware read-back VERIFY */
			if (mod & EMU68_MPUMODRST_CPU1) {
				emu68_log("stop: core #1 held in reset (mpumodrst=0x%08x)", mod);
				rc = 0;
			} else {
				emu68_log("stop: CPU1 reset write did NOT stick (mpumodrst=0x%08x) — "
				          "stop NOT verified!", mod);
			}
		}
		emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
		usleep(EMU68_STOP_SETTLE_US);
	} else {
		emu68_log("stop: RstMgr mmap failed — core #1 NOT touched, stop NOT verified");
	}
	close(fd);
	return rc;
}

#define EMU68_JITCACHE_PA   (EMU68_HEALTH_PA + 0xB0Cu)
#define EMU68_JITCACHE_MAGIC 0x4A4D0000u        /* 'JM' in the high half, 2-bit mode in [1:0] */
#define EMU68_JITCACHE_MAGIC3 0x4A4E0000u       /* 'JN' in the high half, 3-bit mode in [2:0] */

static uint32_t g_feats = 0;
static uint32_t g_feats_at_reset = 0;
static int      g_reset_arm_extra = 0;
static uint32_t g_feats2 = 0;
static uint32_t g_feats2_at_reset = 0;
static int      g_live_unacked = 0;
static uint16_t g_live_gen = 0;        /* the generation of the last request, +1 per request */
int  emu68_reset_pending(void)
{
	return (((g_feats ^ g_feats_at_reset) & ~EMU68_FEAT_LIVE_MASK) != 0u)
	    || (((g_feats2 ^ g_feats2_at_reset) & ~EMU68_FEAT2_LIVE_MASK) != 0u)
	    || g_reset_arm_extra || g_live_unacked;
}
void emu68_reset_arm(void)     { g_reset_arm_extra = 1; }
uint32_t emu68_feats_word(void)  { return g_feats; }
uint32_t emu68_feats2_word(void) { return g_feats2; }

static void emu68_publish_features(int fd)
{
	int own_fd = 0;
	if (fd < 0) { fd = open("/dev/mem", O_RDWR | O_SYNC); own_fd = 1; }
	if (fd < 0) { emu68_log("features: /dev/mem open failed (%s)", strerror(errno)); return; }
	volatile uint8_t *d = emu68_map_phys(fd, EMU68_FEAT_DESC_PA, 16);
	if (d) {
		volatile uint32_t *w = (volatile uint32_t *)d;
		w[0] = 0u;                          /* invalidate FIRST */
		__sync_synchronize();
		w[1] = g_feats;
		w[2] = g_feats2;
		w[3] = 0u;
		__sync_synchronize();
		w[0] = EMU68_FEAT_DESC_MAGIC;       /* publish magic LAST */
		__sync_synchronize();
		emu68_unmap(d, EMU68_FEAT_DESC_PA, 16);
		emu68_log("feature descriptor published: 68882 %s, OMMX decode %s, CPU %s (feats 0x%x)",
		          (g_feats & EMU68_FEAT_FPU_OFF) ? "OFF" : "on",
		          (g_feats & EMU68_FEAT_OMMX_DECODE) ? "ON" : "off",
		          (g_feats & EMU68_FEAT_CPU060) ? "68060+"
		            : ((g_feats & EMU68_FEAT_CPU040) ? "68040" : "68EC020"), g_feats);
		emu68_log("boards: RTG %s, bigmigAHI %s, Emu68 DevTree %s, JIT counters %s; feats2 0x%x (LCNT %u, 0 = fw default; "
		          "Blt Pace code %u: 0 tuned, 255 off, else x 100 ns; InnerLoop %s)",
		          (g_feats & EMU68_FEAT_RTG_OFF) ? "OFF" : "on",
		          (g_feats & EMU68_FEAT_AHI_OFF) ? "OFF" : "on",
		          (g_feats2 & EMU68_FEAT2_DTREE_ON) ? "ON" : "OFF",
		          (g_feats & EMU68_FEAT_JITSTATS_OFF) ? "OFF" : "on",
		          g_feats2, (g_feats2 & EMU68_FEAT2_LCNT_MASK) >> EMU68_FEAT2_LCNT_SHIFT,
		          (g_feats2 >> EMU68_FEAT2_BLTPACE_SHIFT) & EMU68_FEAT2_BLTPACE_MASK,
		          (g_feats2 & EMU68_FEAT2_NO_BACKEDGE) ? "OFF" : "on");
	} else {
		emu68_log("feature descriptor page 0x%08x not mappable — firmware keeps its defaults "
		          "(68882 on, OMMX off)", EMU68_FEAT_DESC_PA);
	}
	if (own_fd) close(fd);
}

void emu68_set_features(int fpu_off, int ommx_on, int cpu_model,
                        int rtg_off, int ahi_off, int jitstats_off, int chip_compat,
                        int jit_depth, int dbf_slow, int chip_slow, int ccr_scan_idx,
                        int cacr_policy, int nocache_depth_idx, int blitwait, int lcnt, int fp_resident_off,
                        int blt_pace_code, int inloop_off, int dtree_on, int a3d_wait_exact, int guest_mmu)
{
	if (lcnt < 0 || lcnt > 15) lcnt = 0;
	g_feats2 = ((uint32_t)lcnt & EMU68_FEAT2_LCNT_MASK) << EMU68_FEAT2_LCNT_SHIFT;
	if (blt_pace_code < 0 || blt_pace_code > 255) blt_pace_code = (int)EMU68_BLTPACE_TUNED;
	g_feats2 |= ((uint32_t)blt_pace_code & EMU68_FEAT2_BLTPACE_MASK) << EMU68_FEAT2_BLTPACE_SHIFT;
	if (inloop_off) g_feats2 |= EMU68_FEAT2_NO_BACKEDGE;
	if (dtree_on) g_feats2 |= EMU68_FEAT2_DTREE_ON;
	if (a3d_wait_exact) g_feats2 |= EMU68_FEAT2_A3D_WAIT_EXACT;
	if (guest_mmu) g_feats2 |= EMU68_FEAT2_GUEST_MMU;
	if (cacr_policy < 0 || cacr_policy > 3) cacr_policy = EMU68_CACR_IGNORE;
	if (nocache_depth_idx < 0 || nocache_depth_idx > 15) nocache_depth_idx = 0;
	if (ccr_scan_idx < 0 || ccr_scan_idx > 7) ccr_scan_idx = 0;
	if (chip_slow < 0 || chip_slow > 8) chip_slow = 0;
	if (cpu_model < 0 || cpu_model > 2) cpu_model = 0;
	if (cpu_model) fpu_off = 0;
	if (!cpu_model) fp_resident_off = 1;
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
	emu68_publish_features(-1);
}

static inline uint32_t emu68_fw_word(volatile uint8_t *p)   /* a word the FIRMWARE wrote */
{
	return __builtin_bswap32(*(volatile uint32_t *)p);
}

int emu68_live_apply(void)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { emu68_log("live-apply: /dev/mem open failed (%s)", strerror(errno)); return -1; }
	/* one mapping spans the request (+0x5140) and the ack (+0x5144) */
	volatile uint8_t *w = emu68_map_phys(fd, EMU68_LIVE_REQ_PA, 8);
	if (!w) { close(fd); return -1; }
	g_live_gen = (uint16_t)(g_live_gen + 1u);
	if (g_live_gen == 0) g_live_gen = 1;           /* 0 is never a generation: an all-zero page must not ack */
	const uint32_t want = (EMU68_LIVE_ACK_MAGIC << 16) | g_live_gen;
	*(volatile uint32_t *)w = (EMU68_LIVE_REQ_MAGIC << 16) | g_live_gen;
	__sync_synchronize();
	int acked = 0;
	uint32_t elapsed_us = 0, seen = 0;
	for (;;) {
		seen = emu68_fw_word(w + 4);
		if (seen == want) { acked = 1; break; }
		if (elapsed_us >= EMU68_LIVE_ACK_TIMEOUT_MS * 1000u) break;
		usleep(EMU68_LIVE_ACK_POLL_US);
		elapsed_us += EMU68_LIVE_ACK_POLL_US;
	}
	emu68_unmap(w, EMU68_LIVE_REQ_PA, 8);
	close(fd);
	g_live_unacked = !acked;
	if (acked)
		emu68_log("live-apply gen %u ACKED after <= %u us (feats 0x%08x, live mask 0x%08x)",
		          g_live_gen, elapsed_us, g_feats, (unsigned)EMU68_FEAT_LIVE_MASK);
	else
		emu68_log("live-apply gen %u NOT acked within %u ms (ack word reads 0x%08x, wanted 0x%08x) "
		          "— published, lands at the next m68k reset; Reset row armed",
		          g_live_gen, (unsigned)EMU68_LIVE_ACK_TIMEOUT_MS, seen, want);
	return acked;
}

#ifndef BIGMIG_DE25     /* the DE10's park (the DE25 builds de25/emu68_loader_de25.cpp, not this file) */
#define HQ_SPAN  (EMU68_HOSTQ_TIMEOUTS_PA + 4u - EMU68_HOSTQ_REQ_PA)
#define HQ_AT(w, pa) ((volatile uint32_t *)((w) + ((pa) - EMU68_HOSTQ_REQ_PA)))
static uint16_t g_hostq_gen = 0;        /* the generation of the last park request */
static int      g_hostq_parked = 0;     /* 1 between a park that acked and its release */
static uint32_t g_hostq_ack_us = 0;     /* how long the ack took */
static struct timespec g_hostq_t_ack;   /* when it came */
static int      g_hostq_fd = -1;        /* the park's /dev/mem fd and mapping, kept open until the release (261124.1):  */
static volatile uint8_t *g_hostq_w = 0; /* the release then cannot fail on an open() or mmap() and leave core #1 parked */

static uint32_t hq_us_since(const struct timespec *t0)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	long long us = (long long)(t.tv_sec - t0->tv_sec) * 1000000LL + (t.tv_nsec - t0->tv_nsec) / 1000;
	return us < 0 ? 0u : (uint32_t)us;
}

int emu68_core1_park(void)
{
	if (g_hostq_parked) emu68_core1_release();      /* a park never left unreleased: it would also leak the mapping */
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { emu68_log("hostq: /dev/mem open failed (%s) -- no park", strerror(errno)); return 0; }
	volatile uint8_t *w = emu68_map_phys(fd, EMU68_HOSTQ_REQ_PA, HQ_SPAN);
	if (!w) { close(fd); return 0; }
	if (g_hostq_gen == 0) {
		const uint16_t a = (uint16_t)emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_ACK_PA));
		const uint16_t d = (uint16_t)emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_DONE_PA));
		g_hostq_gen = (uint16_t)(a > d ? a : d);
	}
	g_hostq_gen = (uint16_t)(g_hostq_gen + 1u);
	if (g_hostq_gen == 0) g_hostq_gen = 1;          /* 0 is never a generation */
	const uint32_t gen = g_hostq_gen;
	const uint32_t ack_want = (EMU68_HOSTQ_ACK_MAGIC << 16) | gen;
	*HQ_AT(w, EMU68_HOSTQ_REL_PA) = 0u;              /* no release word left from an old generation */
	__sync_synchronize();
	*HQ_AT(w, EMU68_HOSTQ_REQ_PA) = (EMU68_HOSTQ_REQ_MAGIC << 16) | gen;
	__sync_synchronize();
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	uint32_t seen = 0, us = 0;
	for (;;) {
		seen = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_ACK_PA));
		us = hq_us_since(&t0);
		if (seen == ack_want) break;
		if (us >= EMU68_QUIESCE_ACK_TIMEOUT_MS * 1000u) break;
		usleep(EMU68_QUIESCE_POLL_US);
	}
	if (seen == ack_want) {
		clock_gettime(CLOCK_MONOTONIC, &g_hostq_t_ack);
		g_hostq_ack_us = us;
		g_hostq_parked = 1;
		g_hostq_fd = fd;                            /* kept for emu68_core1_release() */
		g_hostq_w = w;
		return 1;                                   /* (logged by emu68_core1_release: no SD write while parked) */
	}
	const uint32_t rel = (EMU68_HOSTQ_REL_MAGIC << 16) | gen;
	const uint32_t done_want = (EMU68_HOSTQ_DONE_MAGIC << 16) | gen;
	*HQ_AT(w, EMU68_HOSTQ_REL_PA) = rel;
	__sync_synchronize();
	uint32_t late_ack = 0, late_done = 0;
	for (uint32_t ms = 0; ms < EMU68_QUIESCE_LATE_MS; ms++) {
		if (emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_ACK_PA)) == ack_want) late_ack = 1;
		if (emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_DONE_PA)) == done_want) { late_done = 1; break; }
		usleep(EMU68_QUIESCE_POLL_US);
	}
	emu68_unmap(w, EMU68_HOSTQ_REQ_PA, HQ_SPAN);
	close(fd);
	emu68_log("hostq gen %u: NOT parked -- no QACK within %u ms (it reads 0x%08x, wanted 0x%08x); cancelled with QREL%s%s",
	          gen, (unsigned)EMU68_QUIESCE_ACK_TIMEOUT_MS, seen, ack_want,
	          late_ack ? "; it parked LATE and was released by the cancel" : "",
	          late_done ? "; QDONE seen" : "; no QDONE (an older firmware has no park)");
	return 0;
}

void emu68_core1_release(void)
{
	if (!g_hostq_parked) return;
	g_hostq_parked = 0;
	const uint32_t park_us = hq_us_since(&g_hostq_t_ack);
	const int fd = g_hostq_fd;                      /* the park's own mapping: nothing here can fail before QREL */
	volatile uint8_t *w = g_hostq_w;
	g_hostq_fd = -1;
	g_hostq_w = 0;
	const uint32_t gen = g_hostq_gen;
	const uint32_t done_want = (EMU68_HOSTQ_DONE_MAGIC << 16) | gen;
	*HQ_AT(w, EMU68_HOSTQ_REL_PA) = (EMU68_HOSTQ_REL_MAGIC << 16) | gen;
	__sync_synchronize();
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	uint32_t done = 0, us = 0;
	for (;;) {
		done = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_DONE_PA));
		us = hq_us_since(&t0);
		if (done == done_want || us >= EMU68_QUIESCE_DONE_TIMEOUT_MS * 1000u) break;
		usleep(EMU68_QUIESCE_POLL_US);
	}
	const uint32_t len = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_LEN_PA));
	const uint32_t parks = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_PARKS_PA));
	const uint32_t cancels = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_CANCELS_PA));
	const uint32_t tmo = emu68_fw_word((volatile uint8_t *)HQ_AT(w, EMU68_HOSTQ_TIMEOUTS_PA));
	emu68_unmap(w, EMU68_HOSTQ_REQ_PA, HQ_SPAN);
	close(fd);
	if (done == done_want)
		emu68_log("hostq gen %u: parked, acked after %u us; released after %u.%03u ms (Main); QDONE after %u us; "
		          "firmware: park %u us, parks %u, cancels %u, self-releases %u",
		          gen, g_hostq_ack_us, park_us / 1000u, park_us % 1000u, us, len, parks, cancels, tmo);
	else
		emu68_log("hostq gen %u: parked, acked after %u us; released after %u.%03u ms (Main); NO QDONE within %u ms "
		          "(it reads 0x%08x, wanted 0x%08x); firmware: parks %u, cancels %u, self-releases %u",
		          gen, g_hostq_ack_us, park_us / 1000u, park_us % 1000u, (unsigned)EMU68_QUIESCE_DONE_TIMEOUT_MS,
		          done, done_want, parks, cancels, tmo);
}
#undef HQ_AT
#undef HQ_SPAN
#endif /* !BIGMIG_DE25 */

int emu68_live_readback(uint32_t *feat, uint32_t *flags, uint32_t *lcnt)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) return 0;
	volatile uint8_t *r = emu68_map_phys(fd, EMU68_LIVE_RB_PA, 24);
	int ok = 0;
	if (r) {
		if (emu68_fw_word(r) == EMU68_LIVE_RB_MAGIC) {
			if (feat) *feat = emu68_fw_word(r + 4) & EMU68_FEAT_LIVE_MASK;
			if (flags) *flags = emu68_fw_word(r + 8);
			if (lcnt)  *lcnt  = emu68_fw_word(r + EMU68_LIVE_RB_LCNT_OFF);
			ok = 1;
		}
		emu68_unmap(r, EMU68_LIVE_RB_PA, 24);
	}
	close(fd);
	return ok;
}

int emu68_a3d_readback(emu68_a3d_live_t *out)
{
	memset(out, 0, sizeof(*out));
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) return 0;
	volatile uint8_t *r = emu68_map_phys(fd, EMU68_A3D_STATS_PA, EMU68_A3D_WORDS * 4u);
	if (r) {
		if (emu68_fw_word(r) == EMU68_A3D_STATS_MAGIC) {
			for (uint32_t i = 0; i < EMU68_A3D_WORDS; i++)
				out->w[i] = emu68_fw_word(r + 4u * i);
			out->caps = out->w[1];
			out->wait_exact = (out->w[2] & 0xFFu) ? 1u : 0u;
			out->valid = 1;
		}
		emu68_unmap(r, EMU68_A3D_STATS_PA, EMU68_A3D_WORDS * 4u);
	}
	close(fd);
	return out->valid;
}

void emu68_set_jit_mode(int mode)
{
	static const char *name[EMU68_JITMODE_COUNT] = {
	                               "64MB (hard flush — every guest flush drops every unit; the OSD's Hard Flush)",
	                               "0KB (compat — translate every dispatch)",
	                               "64MB (verify — CRC every block, ignore the guest's announcement)",
	                               "64MB (chip speed — re-translate Chip RAM only)",
	                               "64MB (verify + chip speed — CRC every block AND brake Chip RAM)",
	                               "64MB (soft — verify once after a guest flush; the OSD's Normal (Default))" };
	if (mode < 0 || mode >= EMU68_JITMODE_COUNT) mode = 0;
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) { emu68_log("jit-mode: /dev/mem open failed (%s)", strerror(errno)); return; }
	volatile uint8_t *w = emu68_map_phys(fd, EMU68_JITCACHE_PA, 4);
	if (w) {
		*(volatile uint32_t *)w = EMU68_JITCACHE_MAGIC3 | ((uint32_t)mode & 7u);
		__sync_synchronize();
		emu68_unmap(w, EMU68_JITCACHE_PA, 4);
		emu68_log("jit-mode: %s", name[mode & 7]);
	}
	close(fd);
}

static inline uint32_t emu68_health_read_be(volatile uint8_t *w)
{
	return __builtin_bswap32(*(volatile uint32_t *)w);
}

static int emu68_wait_healthy(int attempt)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		emu68_log("health: /dev/mem open failed (%s) — launch NOT verifiable", strerror(errno));
		return -1;
	}
	volatile uint8_t *pin = emu68_map_phys(fd, EMU68_HEALTH_PA, 4);
	if (!pin) {
		emu68_log("health: health-word mmap failed — launch NOT verifiable");
		close(fd);
		return -1;
	}

	const uint32_t poll_us = 100000;               /* 100 ms cadence */
	uint32_t elapsed_ms = 0, deadline_ms = EMU68_HEALTH_TIMEOUT_MS;
	uint32_t pv = 0;
	int extended = 0, rc = -1;
	for (;;) {
		pv = emu68_health_read_be(pin);
		if ((pv & EMU68_HEALTH_RUN_MASK) == EMU68_HEALTH_RUN_BE) {
			g_launching = 0;
			emu68_log("launch-health OK on try %d after %u ms (pinned=0x%08x BE) "
			          "— the JIT is dispatching", attempt, elapsed_ms, pv);
			rc = 0;
			break;
		}
		if (elapsed_ms >= deadline_ms) {
			if (!extended && pv == EMU68_HEALTH_GATE_WAIT_BE) {
				extended = 1;
				deadline_ms = EMU68_HEALTH_GATE_TIMEOUT_MS;
				emu68_log("health: firmware still at the chipset-alive gate after %u ms — "
				          "extending the wait to %u ms", elapsed_ms, deadline_ms);
				continue;
			}
			emu68_log("try %d/%d NOT healthy after %u ms: pinned=0x%08x (BE; "
			          "0xB0070002 = stuck before the first block). To inspect: "
			          "devmem 0xC0000010; devmem 0xC1000000",
			          attempt, EMU68_START_MAX_TRIES, elapsed_ms, pv);
			break;
		}
		usleep(poll_us);
		elapsed_ms += poll_us / 1000;
	}
	emu68_unmap(pin, EMU68_HEALTH_PA, 4);
	close(fd);
	return rc;
}

static int emu68_start_attempt(const char *img_path, const char *kick_path, off_t kick_sz);

int emu68_wait_parked(unsigned timeout_ms)
{
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) return -1;
	volatile uint8_t *pin = emu68_map_phys(fd, EMU68_HEALTH_PA, 4);
	int rc = -1;
	for (unsigned t = 0; pin && t <= timeout_ms; t += 50) {
		if (emu68_health_read_be(pin) == EMU68_HEALTH_PARKED_BE) { rc = 0; break; }
		usleep(50000);
	}
	emu68_unmap(pin, EMU68_HEALTH_PA, 4);
	close(fd);
	return rc;
}

int emu68_restage_kick(const char *kick_path)
{
	if (!kick_path) kick_path = EMU68_DEFAULT_KICK_PATH;
	struct stat st;
	if (stat(kick_path, &st) != 0 ||
	    (st.st_size != 256 * 1024 && st.st_size != 512 * 1024 && st.st_size != 1024 * 1024)) {
		emu68_log("restage: '%s' missing or bad size — keeping the previous ROM", kick_path);
		return -1;
	}
	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) return -1;

	{
		int want_ext = (st.st_size == 1024 * 1024);
		int have_ext = 0;
		volatile uint8_t *d = emu68_map_phys(fd, EMU68_EXTROM_DESC_PA, 16);
		if (d) {
			have_ext = (*(volatile uint32_t *)d == EMU68_EXTROM_DESC_MAGIC);
			emu68_unmap(d, EMU68_EXTROM_DESC_PA, 16);
		}
		if (want_ext != have_ext) {
			emu68_log("restage REFUSED: '%s' %s a 1 MB ext ROM but the running firmware %s one "
			          "— the $E00000 window is mapped at boot only.  Restart to switch.",
			          kick_path, want_ext ? "needs" : "does not need",
			          have_ext ? "has" : "has no");
			close(fd);
			return -1;
		}
	}
	int rc = -1;
	uint32_t k_off  = (st.st_size == 0x100000) ? 0x80000u : 0u;
	uint32_t k_span = (st.st_size == 0x100000) ? 0x80000u : 0u;
	g_staged_kick_path[0] = 0;              /* record invalid until the swap completes */
	if (emu68_zero_phys(fd, EMU68_ROM_SECTION_PA,
	                    EMU68_KICK_STAGE_PA - EMU68_ROM_SECTION_PA) == 0 &&
	    emu68_load_file_to_phys(fd, kick_path, EMU68_KICK_STAGE_PA, EMU68_KICK_MAX_SIZE,
	                            k_off, k_span) == 0 &&
	    (st.st_size != 0x100000 ||
	     emu68_load_file_to_phys(fd, kick_path, EMU68_EXTROM_STAGE_PA, EMU68_EXTROM_MAX_SIZE,
	                             0, EMU68_EXTROM_MAX_SIZE) == 0) &&
	    (st.st_size != 0x40000 ||
	     emu68_load_file_to_phys(fd, kick_path, EMU68_KICK_STAGE_PA + 0x40000,
	                             EMU68_KICK_MAX_SIZE - 0x40000, 0, 0) == 0)) {
		snprintf(g_staged_kick_path, sizeof g_staged_kick_path, "%s", kick_path);
		g_staged_kick_size  = st.st_size;
		g_staged_kick_mtime = st.st_mtime;
		emu68_log("restage: '%s' staged WARM at 0x%08x (m68k $F80000)",
		          kick_path, EMU68_KICK_STAGE_PA);
		rc = 0;
	} else {
		emu68_log("restage FAILED for '%s' — DDR ROM may be inconsistent; a full restart should follow", kick_path);
	}
	close(fd);
	return rc;
}

static int g_reload_budget = 2;

static emu68_chipset_reset_fn g_chipset_reset = NULL;

void emu68_set_chipset_reset_hook(emu68_chipset_reset_fn fn)
{
	g_chipset_reset = fn;
	emu68_log("chipset-reset hook %s", fn ? "INSTALLED (staging will run with the chipset held)"
	                                      : "cleared (legacy: staging runs with the chipset live)");
}

/* ---- (1) emu68_load_and_start: the full boot sequence ---- */

void emu68_wash_ddr(int full)
{
	static const struct { uint32_t pa, len; const char *what; } QUICK[3] = {
		{ EMU68_WASH1_PA, EMU68_WASH1_LEN, "image+staging" },
		{ EMU68_WASH2_PA, EMU68_WASH2_LEN, "fastram-window" },
		{ EMU68_WASH3_PA, EMU68_WASH3_LEN, "ROM+JIT-pool" },
	};
	struct timespec ts0, ts1;
	clock_gettime(CLOCK_MONOTONIC, &ts0);
	int sfd = open("/dev/mem", O_RDWR | O_SYNC);
	if (sfd < 0) { emu68_log("wash: /dev/mem open failed: %s", strerror(errno)); return; }
	uint32_t total = 0;
	if (full) {
		/* v3: the WHOLE 384 MB carveout, in 64 MB mmap windows (32-bit VM friendly). */
		const uint32_t W = 64u << 20;
		for (uint32_t off = 0; off < EMU68_WASH_FULL_LEN; off += W) {
			uint32_t n = (EMU68_WASH_FULL_LEN - off < W) ? (EMU68_WASH_FULL_LEN - off) : W;
			volatile uint8_t *m = emu68_map_phys(sfd, EMU68_WASH_FULL_PA + off, n);
			if (!m) { emu68_log("wash: map FAILED at +0x%08x", off); continue; }
			memset((void *)m, 0, n);
			emu68_unmap(m, EMU68_WASH_FULL_PA + off, n);
			total += n;
		}
	} else {
		for (int i = 0; i < 3; i++) {
			volatile uint8_t *m = emu68_map_phys(sfd, QUICK[i].pa, QUICK[i].len);
			if (!m) { emu68_log("wash: map FAILED for %s (0x%08x)", QUICK[i].what, QUICK[i].pa); continue; }
			memset((void *)m, 0, QUICK[i].len);
			emu68_unmap(m, QUICK[i].pa, QUICK[i].len);
			total += QUICK[i].len;
		}
	}
	__sync_synchronize();
	close(sfd);
	clock_gettime(CLOCK_MONOTONIC, &ts1);
	emu68_log("DDR wash: %u MB zeroed in %ld ms (%s)", total >> 20,
	          (ts1.tv_sec - ts0.tv_sec) * 1000L + (ts1.tv_nsec - ts0.tv_nsec) / 1000000L,
	          full ? "FULL carveout" : "quick set");
}

int emu68_load_and_start(const char *img_path, const char *kick_path)
{
	if (!img_path)  img_path  = EMU68_DEFAULT_IMG_PATH;
	if (!kick_path) kick_path = EMU68_DEFAULT_KICK_PATH;

	/* PERSISTENT LOG: truncate + first line of THIS attempt (fsync'd per line). */
	emu68_log_begin("=== Emu68-A9 start attempt === img='%s' kick='%s'", img_path, kick_path);
	emu68_log_flush_next_attempt();

	if (!emu68_hw_precondition("emu68_load_and_start")) {
		const char *why = NULL;
		const char *msg = bigmig_boot_diagnose(&why);
		emu68_log("[boot-diag] %s", why ? why : "?");
		emu68_popup_fail("%s", msg);
		return -1;
	}

	struct stat st;
	if (stat(img_path, &st) != 0) {
		emu68_log("PRE-CHECK FAIL: Emu68.img missing: '%s' (%s)", img_path, strerror(errno));
		emu68_popup_fail("Emu68: Emu68.img missing at\n%s", img_path);
		return -1;
	}
	if (st.st_size <= 0 || st.st_size > (off_t)EMU68_IMG_MAX_SIZE) {
		emu68_log("PRE-CHECK FAIL: Emu68.img size %lld invalid (max %u): '%s'",
		          (long long)st.st_size, EMU68_IMG_MAX_SIZE, img_path);
		emu68_popup_fail("Emu68: Emu68.img bad size (%lld bytes)", (long long)st.st_size);
		return -1;
	}
	emu68_log("pre-check: Emu68.img OK ('%s', %lld bytes)", img_path, (long long)st.st_size);
	if (stat(kick_path, &st) != 0) {
		emu68_log("PRE-CHECK FAIL: kick.rom missing: '%s' (%s)", kick_path, strerror(errno));
		emu68_popup_fail("Emu68: kick.rom missing at\n%s", kick_path);
		return -1;
	}
	if (st.st_size != 256 * 1024 && st.st_size != 512 * 1024 && st.st_size != 1024 * 1024) {
		emu68_log("PRE-CHECK FAIL: kick.rom size %lld invalid (need 262144, 524288 or 1048576): '%s'",
		          (long long)st.st_size, kick_path);
		emu68_popup_fail("Emu68: kick.rom bad size (%lld bytes,\nneed 256K, 512K or 1M)",
		                 (long long)st.st_size);
		return -1;
	}
	emu68_log("pre-check: kick.rom OK ('%s', %lld bytes)", kick_path, (long long)st.st_size);
	off_t kick_sz = st.st_size;   /* 0x40000, 0x80000 or 0x100000 - drives the staging below */
	time_t kick_mtime = st.st_mtime;
	g_staged_kick_path[0] = 0;

	emu68_smoke_check();
	emu68_stop();
	g_launching = 1;
	emu68_wash_ddr(1);

	for (int attempt = 1; attempt <= EMU68_START_MAX_TRIES; attempt++) {
		if (attempt > 1) {
			emu68_wash_ddr(0);
			emu68_log("launch retry %d/%d: quiescing core #1 and re-staging",
			          attempt, EMU68_START_MAX_TRIES);
			char note[64];
			snprintf(note, sizeof note, "Emu68: launch retry %d/%d...", attempt, EMU68_START_MAX_TRIES);
			Info(note, 2000);
			usleep(EMU68_RETRY_SETTLE_US);
		}
		if (emu68_start_attempt(img_path, kick_path, kick_sz) < 0) {
			if (g_chipset_reset) {
				g_chipset_reset(0);
				emu68_log("attempt failed before the release point — chipset un-held");
			}
			return -1;   /* hard file/HPS/seam failure - already logged + popped up; not retryable */
		}
		if (emu68_wait_healthy(attempt) == 0) {
			if (attempt == 1)
				emu68_popup_ok("Emu68-A9 started (core #1)");
			else
				emu68_popup_ok("Emu68-A9 started (core #1, try %d/%d)", attempt, EMU68_START_MAX_TRIES);
			g_emu68_started = 1;
			g_reload_budget = 2;
			snprintf(g_staged_kick_path, sizeof g_staged_kick_path, "%s", kick_path);
			g_staged_kick_size  = kick_sz;
			g_staged_kick_mtime = kick_mtime;
			return 0;
		}
	}

	emu68_stop();
	if (g_chipset_reset) g_chipset_reset(0);
	g_launching = 0;
	emu68_log("start FAILED: launch health never confirmed in %d tries — core #1 held in reset",
	          EMU68_START_MAX_TRIES);

	emu68_popup_fail("Emu68: released but NOT healthy\nafter %d tries - see emu68_boot.log",
	                 EMU68_START_MAX_TRIES);
	return -1;
}

static int emu68_start_attempt(const char *img_path, const char *kick_path, off_t kick_sz)
{
	emu68_stop();

	if (g_chipset_reset) g_chipset_reset(1);

	int fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		emu68_log("/dev/mem open failed (%s) — run as root", strerror(errno));
		emu68_popup_fail("Emu68: /dev/mem open failed (%s)", strerror(errno));
		return -1;
	}

	/* (a) un-gate the h2f bridge BEFORE any 0xC0000000 access. */
	if (emu68_ungate_h2f(fd) < 0) {
		emu68_log("aborting start: h2f un-gate failed (HPS reg mmap)");
		emu68_popup_fail("Emu68: h2f bridge un-gate FAILED\n(HPS reg mmap)");
		close(fd);
		return -1;
	}

	if (emu68_smoke_check() < 0) {
		emu68_log("aborting start: seam smoke-check failed.");
		emu68_popup_fail("Emu68: seam smoke-check FAILED\n(h2f dead — wrong core loaded?)");
		close(fd);
		return -1;
	}

	/* (c).21: check/enable the PL310 L2 prefetch knobs (log-only on failure). */
	emu68_pl310_prefetch_check(fd);

	int fd_copy = open("/dev/mem", O_RDWR);
	if (fd_copy < 0) {
		emu68_log("non-O_SYNC /dev/mem open failed (%s) — falling back to O_SYNC copies",
		          strerror(errno));
		fd_copy = fd;
	}

	{
		struct stat ist;
		g_img_pa  = EMU68_IMG_LOAD_PA;
		g_img_len = (stat(img_path, &ist) == 0 && ist.st_size > 0) ? (uint32_t)ist.st_size : 0;
	}
	if (emu68_load_file_to_phys(fd_copy, img_path, EMU68_IMG_LOAD_PA, EMU68_IMG_MAX_SIZE, 0, 0) < 0) {
		emu68_popup_fail("Emu68: Emu68.img load FAILED\n(%s)", img_path);
		if (fd_copy != fd) close(fd_copy);
		close(fd);
		return -1;
	}

	if (emu68_zero_phys(fd_copy, EMU68_ROM_SECTION_PA, EMU68_KICK_STAGE_PA - EMU68_ROM_SECTION_PA) < 0)
		emu68_log("WARNING: $F00000-$F7FFFF DDR zero-fill failed — diag-space reads stay nondeterministic");
	else
		emu68_log("$F00000-$F7FFFF (unstaged ROM half, DDR 0x%08x) zero-filled", EMU68_ROM_SECTION_PA);

	uint32_t kick_off  = (kick_sz == 0x100000) ? 0x80000u : 0u;
	uint32_t kick_span = (kick_sz == 0x100000) ? 0x80000u : 0u;
	if (emu68_load_file_to_phys(fd_copy, kick_path, EMU68_KICK_STAGE_PA, EMU68_KICK_MAX_SIZE,
	                            kick_off, kick_span) < 0) {
		emu68_popup_fail("Emu68: kick.rom load FAILED\n(%s)", kick_path);
		if (fd_copy != fd) close(fd_copy);
		close(fd);
		return -1;
	}

	if (kick_sz == 0x40000) {
		if (emu68_load_file_to_phys(fd_copy, kick_path, EMU68_KICK_STAGE_PA + 0x40000,
		                            EMU68_KICK_MAX_SIZE - 0x40000, 0, 0) < 0) {
			emu68_popup_fail("Emu68: 256K kick $FC0000 mirror\nstage FAILED (%s)", kick_path);
			if (fd_copy != fd) close(fd_copy);
			close(fd);
			return -1;
		}
		emu68_log("256KB Kickstart mirrored at m68k $FC0000 (DDR 0x%08x) — reset PC $FC00D2 covered",
		          EMU68_KICK_STAGE_PA + 0x40000);
	}

	{
		int want_ext = (kick_sz == 0x100000);
		if (want_ext &&
		    emu68_load_file_to_phys(fd_copy, kick_path, EMU68_EXTROM_STAGE_PA,
		                            EMU68_EXTROM_MAX_SIZE, 0, EMU68_EXTROM_MAX_SIZE) < 0) {
			emu68_popup_fail("Emu68: ext-ROM half stage FAILED\n(%s)", kick_path);
			if (fd_copy != fd) close(fd_copy);
			close(fd);
			return -1;
		}
		volatile uint8_t *d = emu68_map_phys(fd, EMU68_EXTROM_DESC_PA, 16);
		if (!d) {
			emu68_log("PRE-CHECK FAIL: ext-ROM descriptor page 0x%08x not mappable",
			          EMU68_EXTROM_DESC_PA);
			emu68_popup_fail("Emu68: ext-ROM descriptor\npage not mappable");
			if (fd_copy != fd) close(fd_copy);
			close(fd);
			return -1;
		}
		volatile uint32_t *w = (volatile uint32_t *)d;
		w[0] = 0u;                       /* invalidate FIRST, so no reader sees stale fields */
		__sync_synchronize();
		w[1] = want_ext ? EMU68_EXTROM_STAGE_PA  : 0u;
		w[2] = want_ext ? EMU68_EXTROM_MAX_SIZE  : 0u;
		w[3] = want_ext ? EMU68_EXTROM_M68K_BASE : 0u;
		__sync_synchronize();
		w[0] = want_ext ? EMU68_EXTROM_DESC_MAGIC : 0u;   /* publish magic LAST */
		__sync_synchronize();
		emu68_unmap(d, EMU68_EXTROM_DESC_PA, 16);
		if (want_ext)
			emu68_log("ext ROM staged at 0x%08x (m68k $E00000, %u bytes) — descriptor published",
			          EMU68_EXTROM_STAGE_PA, EMU68_EXTROM_MAX_SIZE);
		else
			emu68_log("ext-ROM descriptor CLEARED (kick is %lld bytes, not 1 MB)",
			          (long long)kick_sz);
	}

	emu68_publish_features(fd);
	g_feats_at_reset = g_feats;
	g_feats2_at_reset = g_feats2;
	g_reset_arm_extra = 0;
	g_live_unacked = 0;
	if (fd_copy != fd) close(fd_copy);

	if (emu68_zero_phys(fd, EMU68_HEALTH_PA, 4) < 0)
		emu68_log("WARNING: health-word zero failed — the health poll may misread stale values");
#ifndef BIGMIG_DE25
	if (emu68_zero_phys(fd, EMU68_BMAP_PA, 4) < 0)
		emu68_log("WARNING: board-map zero failed — the Share / bigmigHD may read an earlier launch's board map");
#endif

	volatile uint8_t *sys = emu68_map_phys(fd, EMU68_SYSMGR_BASE, EMU68_PAGE);
	volatile uint8_t *rst = emu68_map_phys(fd, EMU68_RSTMGR_BASE, EMU68_PAGE);
	if (!sys || !rst) {
		emu68_log("release ABORTED: SysMgr/RstMgr mmap failed — core #1 NOT released");
		emu68_popup_fail("Emu68: HPS reg mmap FAILED\n(core #1 NOT released)");
		emu68_unmap(sys, EMU68_SYSMGR_BASE, EMU68_PAGE);
		emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
		close(fd);
		return -1;
	}

	uint32_t mod = rd32(rst, EMU68_RSTMGR_MPUMODRST);
	wr32(rst, EMU68_RSTMGR_MPUMODRST, mod | EMU68_MPUMODRST_CPU1);   /* CPU1 into reset */
	__sync_synchronize();

	/* (d) SysMgr cpu1-start-addr = the CPU#1 entry PA. */
	wr32(sys, EMU68_SYSMGR_CPU1START, EMU68_IMG_LOAD_PA);
	__sync_synchronize();
	emu68_log("sysmgr[0xC4] = 0x%08x; releasing core #1...", EMU68_IMG_LOAD_PA);

	{
		static const uint32_t tramp[4] = {
			0xE59F0004u,                                   /* ldr r0,[pc,#4]  */
			0xE5900000u,                                   /* ldr r0,[r0]     */
			0xE12FFF10u,                                   /* bx  r0          */
			EMU68_SYSMGR_BASE + EMU68_SYSMGR_CPU1START,    /* 0xFFD080C4      */
		};
		int tfd = open("/dev/mem", O_RDWR);
		int vfd = open("/dev/mem", O_RDWR | O_SYNC);
		volatile uint8_t *vp = (vfd >= 0) ? emu68_map_phys(vfd, 0x0u, sizeof(tramp)) : NULL;
		int installed = 0;
		if (tfd < 0) {
			emu68_log("trampoline: /dev/mem open FAILED (%s) — CPU1 will NOT start", strerror(errno));
		} else {
			for (int pass = 1; pass <= 8 && !installed; pass++) {
				if (pwrite(tfd, tramp, sizeof(tramp), 0) != (ssize_t)sizeof(tramp)) {
					emu68_log("trampoline pwrite(phys 0) FAILED: %s", strerror(errno));
					break;
				}
				void *evict = malloc(8u * 1024 * 1024);
				if (evict) { (void)pread(tfd, evict, 8u * 1024 * 1024, 0x00100000); free(evict); }
				__sync_synchronize();
				if (vp) {
					installed = (memcmp((const void *)vp, tramp, sizeof(tramp)) == 0);
					if (!installed)
						emu68_log("trampoline pass %d: DRAM readback mismatch — re-writing", pass);
				} else {
					installed = 1;   /* no verify alias available - keep the legacy behavior */
				}
			}
			fsync(tfd);
			close(tfd);
			__sync_synchronize();
		}
		if (vp)       emu68_unmap(vp, 0x0u, sizeof(tramp));
		if (vfd >= 0) close(vfd);
		if (installed)
			emu68_log("CPU1 warm-reset trampoline installed at phys 0x0 -> sysmgr[0xC4]%s",
			          vp ? " (DRAM-verified)" : "");
		else
			emu68_log("trampoline install NOT verified after 8 passes — core #1 may not start");
	}

	{
		uint32_t first = 0;
		uint8_t  exp = 0, got = 0;
		long bad = emu68_verify_staged(img_path, EMU68_IMG_LOAD_PA, &first, &exp, &got, 0, 0);
		if (bad > 0) {
			emu68_log("PRE-RELEASE VERIFY FAILED: the staged image differs from '%s' in %ld "
			          "byte(s), first at +0x%x (file %02x, DRAM %02x) — something wrote into "
			          "the image AFTER it was staged.  NOT releasing core #1.",
			          img_path, bad, first, exp, got);
			emu68_popup_fail("Emu68: staged image was CORRUPTED\nafter staging (+0x%x) - not starting", first);
			emu68_unmap(sys, EMU68_SYSMGR_BASE, EMU68_PAGE);
			emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
			close(fd);
			return -1;
		}
		if (bad < 0)
			emu68_log("pre-release verify UNAVAILABLE (file/mapping) — releasing on the "
			          "staging verify alone");
		else
			emu68_log("pre-release verify: the staged image is intact at the moment of release");
	}

	if (g_chipset_reset) {
		g_chipset_reset(0);
		emu68_log("chipset released (staging + pre-release verify ran with it held)");
	}

	/* (e) release CPU1 out of reset. */
	mod = rd32(rst, EMU68_RSTMGR_MPUMODRST);
	wr32(rst, EMU68_RSTMGR_MPUMODRST, mod & ~EMU68_MPUMODRST_CPU1);
	__sync_synchronize();
	emu68_log("SUCCESS: core #1 released to Emu68-A9 at 0x%08x (mpumodrst=0x%08x) — "
	          "verifying launch health",
	          EMU68_IMG_LOAD_PA, rd32(rst, EMU68_RSTMGR_MPUMODRST));

	emu68_unmap(sys, EMU68_SYSMGR_BASE, EMU68_PAGE);
	emu68_unmap(rst, EMU68_RSTMGR_BASE, EMU68_PAGE);
	close(fd);
	return 0;
}
