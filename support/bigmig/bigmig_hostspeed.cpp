/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Host Speed, the HPS Cortex-A9 clock through the socfpga-cpufreq driver (Linux 5.15 and 6.18). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <sys/klog.h>
#include "bigmig_hostspeed.h"
#include "bigmig_config.h"
#include "emu68_amp.h"
#include "emu68_loader.h"

#define HS_DIR   "/sys/devices/system/cpu/cpu0/cpufreq"
#define HS_MAXF  HS_DIR "/scaling_max_freq"
#define HS_CURF  HS_DIR "/scaling_cur_freq"
#define HS_BOOST "/sys/devices/system/cpu/cpufreq/boost"
#define HS_HWF   HS_DIR "/cpuinfo_cur_freq"
#define HS_BOOT_KHZ           800000
#define HS_STEP_TIMEOUT_MS    2000
#define HS_CANCEL_TIMEOUT_MS  2000     /* the withdrawal needs the same kworker to run once more */
#define HS_POLL_MS            10       /* the sleep is what lets the SCHED_OTHER kworker run */
#define HS_KLOG_LINES         6        /* HS-3: the kernel's last lines about cpufreq / the clock */

#define HS_PENDING_FLAG  "/media/fat/config/BigMig.hsp_pending"

// index -> kHz.  Index 0 is the stock 800 MHz default ("as before this setting existed").
static const int   hs_khz[]   = { 800000, 1000000, 1200000 };
static const char *hs_label[] = { "800Mhz (Default)", "1000Mhz", "1200Mhz" };
#define HS_COUNT ((int)(sizeof(hs_khz) / sizeof(hs_khz[0])))

int bigmig_host_speed_count(void) { return HS_COUNT; }

const char *bigmig_host_speed_label(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	return hs_label[idx];
}

int bigmig_host_speed_khz(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	return hs_khz[idx];
}

int bigmig_host_speed_idx(void)
{
	int v = (int)bigmig_config.host_speed;
	if (v < 0 || v >= HS_COUNT) v = 0;
	return v;
}

static int hs_read_int(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int v = -1;
	if (fscanf(f, "%d", &v) != 1) v = -1;
	fclose(f);
	return v;
}

static int hs_write_sysfs(const char *path, const char *val)
{
	FILE *f = fopen(path, "w");
	if (!f) return 0;            // node absent -> best-effort, caller decides what to say
	fputs(val, f);
	int ok = (ferror(f) == 0);
	if (fclose(f) != 0) ok = 0;  // sysfs reports a rejected value at close(), not at write()
	return ok;
}

static int hs_policy_ready(void)
{
	struct stat st;
	if (!stat(HS_MAXF, &st)) return 1;

	static int tried = 0;
	if (tried) return 0;
	tried = 1;

	printf("[hostspeed] no %s — this kernel ships socfpga-cpufreq as a module and nothing\n"
	       "[hostspeed] loads it (stock 6.18 behaviour).  Loading it now.\n", HS_DIR);
	if (system("modprobe socfpga-cpufreq >/dev/null 2>&1") == -1)
		printf("[hostspeed] modprobe could not be spawned\n");

	for (int i = 0; i < 20; i++)          // <= 1 s, 50 ms apart
	{
		if (!stat(HS_MAXF, &st))
		{
			printf("[hostspeed] socfpga-cpufreq loaded; %s is live.\n", HS_DIR);
			return 1;
		}
		usleep(50000);
	}
	printf("[hostspeed] cpufreq still absent — Host Speed is unavailable on this kernel.\n");
	return 0;
}

static int hs_kernel_gates_seam_clock(void)
{
	static int cached = -1;
	if (cached >= 0) return cached;

	struct utsname u;
	cached = 0;
	if (!uname(&u))
	{
		int major = atoi(u.release);          // "5.15.1" -> 5, "6.18.38" -> 6
		cached = (major >= 6);
		printf("[hostspeed] kernel %s -> a frequency step %s the h2f bridge clocks\n",
		       u.release, cached ? "GATES" : "does not gate");
	}
	return cached;
}

static int hs_emu68_running(void)
{
	return emu68_is_started() || emu68_amp_active();
}

static int  hs_settled = 1;
static int  hs_live_hold_crumb = 0;
static int  hs_gated_live = 0;
/* What the last apply has to say, one line per '\n': for the launch log (6.x only). */
static char hs_note[2048];
static char hs_notice[64];

static const int hs_hw_rates[] = { 400000, 800000, 1000000, 1200000 };

static int hs_policy_present(void)
{
	struct stat st;
	return !stat(HS_MAXF, &st);
}

static long hs_now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}

/* The kernel's own tolerance (cpufreq_verify_current_freq: < 1 MHz is "the same frequency"). */
static int hs_same_rate(int a, int b)
{
	return a > 0 && b > 0 && abs(a - b) < 1000;
}

static int hs_table_rate(int khz)
{
	for (unsigned i = 0; i < sizeof(hs_hw_rates) / sizeof(hs_hw_rates[0]); i++)
		if (hs_same_rate(khz, hs_hw_rates[i])) return hs_hw_rates[i];
	return 0;
}

static void hs_note_add(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void hs_note_add(const char *fmt, ...)
{
	char line[320];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	printf("%s\n", line);
	size_t used = strlen(hs_note), len = strlen(line);
	if (used + len + 2 <= sizeof hs_note)
	{
		memcpy(hs_note + used, line, len);
		hs_note[used + len] = '\n';
		hs_note[used + len + 1] = 0;
	}
}

static int hs_wait_rate(int khz, int timeout_ms, int *waited_ms)
{
	const long t0 = hs_now_ms();
	for (;;)
	{
		const int max = hs_read_int(HS_MAXF);
		const int hw  = hs_read_int(HS_HWF);
		const long t  = hs_now_ms() - t0;
		*waited_ms = (int)t;
		if (max == khz && hs_same_rate(hw, khz)) return 1;
		if (t >= timeout_ms) return 0;
		usleep(HS_POLL_MS * 1000);
	}
}

static int hs_klog_copy(void)
{
	int size = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
	if (size <= 0)
	{
		hs_note_add("[hostspeed] (kernel log unreadable: %s)", strerror(errno));
		return 0;
	}
	if (size > (1 << 20)) size = 1 << 20;
	char *buf = (char *)malloc((size_t)size + 1);
	if (!buf) return 0;
	int n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, buf, size);
	buf[n > 0 ? n : 0] = 0;

	const char *ring[HS_KLOG_LINES];
	int count = 0, reboot = 0;
	for (char *p = buf; *p; )
	{
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		if (strstr(p, "MiSTer CPU") || strstr(p, "cpu frequency") ||
		    strstr(p, "socfpga-cpufreq") || strstr(p, "BOOST"))
		{
			ring[count % HS_KLOG_LINES] = p;
			count++;
			if (strstr(p, "reboot required")) reboot = 1;
		}
		if (!nl) break;
		p = nl + 1;
	}
	for (int i = count > HS_KLOG_LINES ? count - HS_KLOG_LINES : 0; i < count; i++)
	{
		const char *l = ring[i % HS_KLOG_LINES];
		if (l[0] == '<' && strchr(l, '>')) l = strchr(l, '>') + 1;   /* the "<level>" prefix */
		hs_note_add("[hostspeed] kernel: %s", l);
	}
	if (!count) hs_note_add("[hostspeed] kernel: (no cpufreq / MiSTer CPU line in its log)");
	free(buf);
	return reboot;
}

static int hs_apply_gated(int idx)
{
	const int want = hs_khz[idx];
	const int max0 = hs_read_int(HS_MAXF);
	const int hw0  = hs_read_int(HS_HWF);

	if (max0 == want && hs_same_rate(hw0, want))
	{
		hs_note_add("[hostspeed] Linux 6.x: %d kHz already in force (scaling_max_freq and "
		            "cpuinfo_cur_freq agree), no step", want);
		return want;
	}

	if (want > HS_BOOT_KHZ && hs_read_int(HS_BOOST) != 1 && !hs_write_sysfs(HS_BOOST, "1\n"))
		printf("[hostspeed] could not enable %s — 1000/1200 will be refused\n", HS_BOOST);
	char req[16];
	snprintf(req, sizeof req, "%d\n", want);
	if (!hs_write_sysfs(HS_MAXF, req))
		printf("[hostspeed] write of %d kHz to %s was refused\n", want, HS_MAXF);

	int waited = 0;
	if (hs_wait_rate(want, HS_STEP_TIMEOUT_MS, &waited))
	{
		hs_note_add("[hostspeed] Linux 6.x: %d kHz confirmed by the hardware (cpuinfo_cur_freq) "
		            "after %d ms, before core #1 is released (HS-1)", want, waited);
		return want;
	}

	/* NOT CONFIRMED: record the state and the kernel's words (HS-3), then withdraw. */
	const int max1 = hs_read_int(HS_MAXF);
	const int hw1  = hs_read_int(HS_HWF);
	hs_note_add("[hostspeed] Linux 6.x: %d kHz NOT confirmed in %d ms: scaling_max_freq %d, "
	            "cpuinfo_cur_freq %d (before the request: %d, %d)", want, waited, max1, hw1, max0, hw0);
	const int reboot = hs_klog_copy();

	const int h = hs_table_rate(hw1);
	if (h && !reboot)
	{
		char buf[16];
		snprintf(buf, sizeof buf, "%d\n", h);
		const int wrote = hs_write_sysfs(HS_MAXF, buf);
		int waited2 = 0;
		if (wrote && hs_wait_rate(h, HS_CANCEL_TIMEOUT_MS, &waited2))
		{
			hs_note_add("[hostspeed] Linux 6.x: request withdrawn: scaling_max_freq back to the %d "
			            "kHz the hardware runs, agreed after %d ms; core #1 may be released", h, waited2);
			snprintf(hs_notice, sizeof hs_notice, "Host Speed %dMhz not applied\n"
			         "by Linux 6: runs at %dMhz", want / 1000, h / 1000);
			return h;
		}
		hs_note_add("[hostspeed] Linux 6.x: the withdrawal to %d kHz %s", h,
		            wrote ? "was not confirmed either" : "was refused");
	}

	hs_settled = 0;
	const int lost = reboot || !h;
	hs_note_add("[hostspeed] Linux 6.x: the ARM clock is not settled (%s): %s (HS-1)",
	            reboot ? "the kernel says reboot required" :
	            !h     ? "the hardware is at no table rate" : "policy and hardware still disagree",
	            hs_gated_live ? "core #1 is released from its park" : "core #1 stays in reset");
	if (hs_gated_live)
		hs_note_add("[hostspeed] the anti-brick breadcrumb stays armed and the Reset row is armed: the Reset "
		            "applies %d kHz again, with core #1 held", want);
	else
		hs_note_add("[hostspeed] the anti-brick breadcrumb stays armed: the next start runs at 800 MHz "
		            "through its recovery path (whose 'crashed startup' line means this hold)");
	snprintf(hs_notice, sizeof hs_notice, "%s", lost
	         ? (hs_gated_live ? "Linux 6 lost the ARM clock:\nreboot"
	                          : "Linux 6 lost the ARM clock:\nreboot. Emu68 held in reset")
	         : (hs_gated_live ? "ARM clock not settled (Linux6)\nReset applies Host Speed"
	                          : "ARM clock not settled (Linux6)\nEmu68 held. Reset = 800Mhz"));
	return hw1 > 0 ? hw1 : 0;
}

int bigmig_host_speed_apply(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;

	hs_settled   = 1;
	hs_note[0]   = 0;
	hs_notice[0] = 0;
	const int gated = hs_kernel_gates_seam_clock();

	if (gated && hs_khz[idx] == HS_BOOT_KHZ && !hs_policy_present())
	{
		hs_note_add("[hostspeed] Linux 6.x: %d kHz is the boot rate; socfpga-cpufreq deliberately "
		            "NOT loaded (HS-2): with no cpufreq policy nothing can step the clock", HS_BOOT_KHZ);
		return HS_BOOT_KHZ;
	}

	if (!hs_policy_ready())
	{
		if (gated)
		{
			hs_note_add("[hostspeed] Linux 6.x: %d kHz NOT applied: no cpufreq policy (socfpga-cpufreq "
			            "could not be loaded); the clock stays at the boot rate", hs_khz[idx]);
			snprintf(hs_notice, sizeof hs_notice, "Host Speed %dMhz not applied\n"
			         "no cpufreq driver (Linux 6)", hs_khz[idx] / 1000);
		}
		return 0;
	}

	if (gated) return hs_apply_gated(idx);

	if (hs_read_int(HS_MAXF) == hs_khz[idx])
	{
		int cur = hs_read_int(HS_CURF);
		return cur > 0 ? cur : hs_khz[idx];
	}

	if (hs_read_int(HS_BOOST) != 1 && !hs_write_sysfs(HS_BOOST, "1\n"))
		printf("[hostspeed] could not enable %s — 1000/1200 may clamp back to 800\n", HS_BOOST);

	char buf[16];
	snprintf(buf, sizeof buf, "%d\n", hs_khz[idx]);
	if (!hs_write_sysfs(HS_MAXF, buf))
		printf("[hostspeed] write of %d kHz to %s was refused\n", hs_khz[idx], HS_MAXF);

	int max = hs_read_int(HS_MAXF);
	int cur = hs_read_int(HS_CURF);
	printf("[hostspeed] requested %d kHz -> scaling_max_freq %d, scaling_cur_freq %d\n",
	       hs_khz[idx], max, cur);
	return cur > 0 ? cur : 0;
}

#ifndef BIGMIG_DE25     /* the park is the DE10's (see bigmig_host_speed_set) */
#define HS_NOQUIESCE_FLAG "/media/fat/config/BigMig.hs_noquiesce"

static int hs_set_deferred(int idx, const char *why)
{
	printf("[hostspeed] %s saved but NOT applied now (%s): this kernel gates cfg_clk and\n"
	       "[hostspeed] h2f_user0_clk (our whole seam) across a VCO change, under a\n"
	       "[hostspeed] stop_machine() that does not stop core#1.  It takes effect at the\n"
	       "[hostspeed] next Reset, with the accelerator held.\n", hs_label[idx], why);
	return BIGMIG_HS_DEFERRED;
}

static int hs_set_live_gated(int idx)
{
	struct stat st;
	const int noquiesce = !stat(HS_NOQUIESCE_FLAG, &st);
	if (noquiesce) return hs_set_deferred(idx, HS_NOQUIESCE_FLAG " present");
	/* 1. */
	if (!hs_policy_ready()) return BIGMIG_HS_NO_DRIVER;
	int fd = open(HS_PENDING_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
	{
		printf("[hostspeed] ANTI-BRICK: cannot arm '%s' (%s)\n", HS_PENDING_FLAG, strerror(errno));
		return hs_set_deferred(idx, "no anti-brick breadcrumb");
	}
	char note[96];
	int  nlen = snprintf(note, sizeof note,
	                     "%d kHz (idx %d) - delete to clear the BigMig Host Speed boot guard\n", hs_khz[idx], idx);
	if (nlen > 0 && write(fd, note, (size_t)nlen) < 0)
		printf("[hostspeed] ANTI-BRICK: note write to '%s' failed (%s) -- the flag still exists\n",
		       HS_PENDING_FLAG, strerror(errno));
	fsync(fd);
	close(fd);
	sync();
	/* 2. */
	int parked = 0;
	if (!noquiesce)
	{
		parked = emu68_core1_park();
		if (!parked)
		{
			unlink(HS_PENDING_FLAG);
			sync();
			return hs_set_deferred(idx, "core #1 did not park");
		}
	}
	/* 3. (this apply's verdict and report start clean, as in bigmig_host_speed_apply) */
	hs_settled   = 1;
	hs_note[0]   = 0;
	hs_notice[0] = 0;
	const long step_t0 = hs_now_ms();
	hs_gated_live = 1;
	const int got = hs_apply_gated(idx);
	hs_gated_live = 0;
	const long step_ms = hs_now_ms() - step_t0;
	/* 4. / 5. */
	if (parked) emu68_core1_release();
	if (hs_settled)
	{
		unlink(HS_PENDING_FLAG);
		sync();
	}
	else
		hs_live_hold_crumb = 1;
	emu68_log("[hostspeed] live step on Linux 6.x, core #1 %s: %d kHz asked, %d kHz in force, %s, %ld ms",
	          parked ? "PARKED" : "NOT parked (BigMig.hs_noquiesce: the negative control)", hs_khz[idx], got,
	          !hs_settled ? "NOT SETTLED (hold: core #1 released, the breadcrumb and the Reset row armed; the Reset applies the choice)" :
	          got == hs_khz[idx] ? "confirmed" : "withdrawn", step_ms);
	for (char *p = hs_note; *p; )
	{
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		emu68_log("%s", p);
		if (!nl) break;
		p = nl + 1;
	}
	hs_note[0] = 0;
	if (hs_notice[0]) printf("[hostspeed] %s\n", hs_notice);
	return (hs_settled && got == hs_khz[idx]) ? BIGMIG_HS_APPLIED : BIGMIG_HS_DEFERRED;
}
#endif /* !BIGMIG_DE25 */

int bigmig_host_speed_set(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	bigmig_config.host_speed = (unsigned char)idx;

	if (hs_kernel_gates_seam_clock() && hs_emu68_running())
	{
		int cur_max = hs_read_int(HS_MAXF);
		if (cur_max == hs_khz[idx]) return BIGMIG_HS_APPLIED;   // nothing to change anyway
		if (hs_khz[idx] == HS_BOOT_KHZ && !hs_policy_present()) return BIGMIG_HS_APPLIED;
#ifndef BIGMIG_DE25
		return hs_set_live_gated(idx);
#else
		printf("[hostspeed] %s saved but NOT applied now: this kernel gates cfg_clk and\n"
		       "[hostspeed] h2f_user0_clk (our whole seam) across a VCO change, under a\n"
		       "[hostspeed] stop_machine() that does not stop core#1.  It takes effect at the\n"
		       "[hostspeed] next Reset, with the accelerator held.\n", hs_label[idx]);
		return BIGMIG_HS_DEFERRED;
#endif
	}

	if (!bigmig_host_speed_apply(idx)) return BIGMIG_HS_NO_DRIVER;
	return BIGMIG_HS_APPLIED;
}

static int hs_apply_before_launch(int idx)
{
	bigmig_host_speed_apply(idx);
	for (char *p = hs_note; *p; )
	{
		char *nl = strchr(p, '\n');
		if (nl) *nl = 0;
		if (hs_settled) emu68_log_next_attempt("%s", p);
		else            emu68_log("%s", p);
		if (!nl) break;
		p = nl + 1;
	}
	hs_note[0] = 0;
	return hs_settled;
}

int bigmig_host_speed_apply_saved(void)
{
	int idx = bigmig_host_speed_idx();

	if (idx == 0)
	{
		hs_live_hold_crumb = 0;
		unlink(HS_PENDING_FLAG);
		return hs_apply_before_launch(0);
	}

	struct stat st;
	const int live_hold = hs_live_hold_crumb;
	hs_live_hold_crumb = 0;
	if (!stat(HS_PENDING_FLAG, &st) && !live_hold)
	{
		printf("[hostspeed] ANTI-BRICK: '%s' survived from the previous boot -> the saved Host Speed\n"
		       "[hostspeed] (%s) crashed startup.  Forcing the safe 800 MHz default and clearing the flag.\n"
		       "[hostspeed] Change Host Speed in the OSD and Save to keep the default, or leave it to retry.\n",
		       HS_PENDING_FLAG, hs_label[idx]);
		unlink(HS_PENDING_FLAG);
		sync();
		return hs_apply_before_launch(0);
	}

	int fd = open(HS_PENDING_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
	{
		printf("[hostspeed] ANTI-BRICK: cannot arm '%s' (%s) -- forcing the safe 800 MHz default\n"
		       "[hostspeed] instead of an unrecoverable overclock.\n", HS_PENDING_FLAG, strerror(errno));
		return hs_apply_before_launch(0);
	}
	char note[96];
	int  nlen = snprintf(note, sizeof note,
	                     "%d kHz (idx %d) - delete to clear the BigMig Host Speed boot guard\n",
	                     bigmig_host_speed_khz(idx), idx);
	if (nlen > 0 && write(fd, note, (size_t)nlen) < 0)
		printf("[hostspeed] ANTI-BRICK: note write to '%s' failed (%s) -- the flag still exists, which is\n"
		       "[hostspeed] all the guard needs.\n", HS_PENDING_FLAG, strerror(errno));
	fsync(fd);          /* file contents to disk ... */
	close(fd);
	sync();             /* ... and the directory entry, before the clock step can hang the ARM */

	return hs_apply_before_launch(idx);
}

void bigmig_host_speed_boot_survived(void)
{
	if (!hs_settled)
	{
		printf("[hostspeed] ANTI-BRICK: core #1 was held (HS-1) -- '%s' is left armed on purpose.\n",
		       HS_PENDING_FLAG);
		return;
	}
	if (unlink(HS_PENDING_FLAG) == 0)
	{
		sync();
		printf("[hostspeed] ANTI-BRICK: boot survived the Host Speed step; cleared '%s'.\n",
		       HS_PENDING_FLAG);
	}
}

const char *bigmig_host_speed_notice(void)
{
	return hs_notice;
}
