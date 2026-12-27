/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: Host Speed, the Cortex-A76 pair's clock, through the BL31 SiP call. */

#ifndef BIGMIG_DE25
#error "bigmig_hostspeed_de25.cpp is the DE25 Host Speed: build with -DBIGMIG_DE25"
#endif

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#include "../bigmig.h"
#include "../../../de25/kmod/bigmig_amp.h"

int emu68_de25_cpuclk(unsigned mhz, unsigned flags, struct bigmig_amp_cpuclk *out);   /* emu68_loader_de25.cpp */

#define HS_PENDING_FLAG  "/media/fat/config/BigMig.hsp_pending"

static const unsigned hs_mhz[]   = { 1400, 1600, 1800, 1800 };
/* the DSU each row asks for (0 = BL31's default for that A76 clock) and the DSU it must read back */
static const unsigned hs_dsu_req[] = {    0,    0,    0, 1200 };
static const unsigned hs_dsu[]     = {  933,  800,  900, 1200 };
/* " Host Speed: " (13) + label must stay within the row's 29 glyphs (bigmig_menu.inc); "(Default)"
   fits only without the blank, the DE10's own trick for "800Mhz (Default)". */
static const char *hs_label[] = { "1400MHz(Default)", "1600MHz", "1800MHz", "1800MHz L3 1200" };
#define HS_COUNT ((int)(sizeof(hs_mhz) / sizeof(hs_mhz[0])))

static char hs_notice[64];

int bigmig_host_speed_count(void) { return HS_COUNT; }

const char *bigmig_host_speed_label(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	return hs_label[idx];
}

int bigmig_host_speed_khz(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	return (int)hs_mhz[idx] * 1000;
}

int bigmig_host_speed_idx(void)
{
	int v = (int)bigmig_config.host_speed;   /* clamped here, the one place a foreign value gets in */
	if (v < 0 || v >= HS_COUNT) v = 0;
	return v;
}

/* The verdict of the last failed apply, for the OSD (<= 63 chars, two lines <= 30). */
static void hs_set_notice(int idx, int err, const struct bigmig_amp_cpuclk *c)
{
	const char *why =
		err == -EOPNOTSUPP ? "no SiP call in BL31" :
		err == -ENOTTY     ? "bigmig_amp.ko too old" :
		err == -ENODEV     ? "no /dev/bigmig_amp" :
		err == -EBUSY      ? "Emu68 still running" :
		err == -EINVAL     ? "BL31 refused the plan" :
		                     "PLL did not lock";
	snprintf(hs_notice, sizeof hs_notice, "Host Speed %s not applied\n%s", hs_label[idx], why);
	(void)c;
}

/* Apply a step now.  Returns the read-back clock in kHz, 0 on failure (hs_notice says why). */
int bigmig_host_speed_apply(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	struct bigmig_amp_cpuclk c;
	int r = emu68_de25_cpuclk(hs_mhz[idx], BIGMIG_AMP_CPUCLK_DSU(hs_dsu_req[idx]), &c);
	printf("[hostspeed] requested %u MHz DSU %u -> %s, A76 %u MHz, DSU %u MHz, relock %u ticks\n",
	       hs_mhz[idx], hs_dsu[idx], r == 0 ? "OK" : strerror(-r), c.mhz_now, c.dsu_mhz, c.lock_ticks);
	if (r < 0) { hs_set_notice(idx, r, &c); return 0; }
	hs_notice[0] = 0;
	if (c.dsu_mhz != hs_dsu[idx])
	{
		/* xmas-clk: a BL31 before xmas1 ignores the DSU and plans the A76 clock's default one.  The A76
		   clock is what the row is for: settled, and the OSD says what the L3 got. */
		printf("[hostspeed] DSU reads %u MHz, not %u: this BL31 does not choose the DSU\n", c.dsu_mhz, hs_dsu[idx]);
		snprintf(hs_notice, sizeof hs_notice, "Host Speed %s\nDSU at %u MHz (old BL31)", hs_label[idx], c.dsu_mhz);
	}
	return (int)c.mhz_now * 1000;
}

int bigmig_host_speed_set(int idx)
{
	if (idx < 0 || idx >= HS_COUNT) idx = 0;
	/* The LOADED CONFIG, like every neighbour on the page: it reaches the card on "Save configuration". */
	bigmig_config.host_speed = (unsigned char)idx;

	/* Never under a live accelerator: the module would refuse it anyway (EBUSY), and the decided
	   design is "at the next Amiga Reset" -- ApplyConfiguration stops Emu68, applies, relaunches. */
	if (emu68_is_started()) return BIGMIG_HS_DEFERRED;

	struct bigmig_amp_cpuclk c;
	int r = emu68_de25_cpuclk(hs_mhz[idx], BIGMIG_AMP_CPUCLK_DSU(hs_dsu_req[idx]), &c);
	if (r == 0) { hs_notice[0] = 0; return BIGMIG_HS_APPLIED; }
	hs_set_notice(idx, r, &c);
	if (r == -EOPNOTSUPP || r == -ENOTTY || r == -ENODEV) return BIGMIG_HS_NO_DRIVER;
	return BIGMIG_HS_DEFERRED;   /* EBUSY while the core is still stopping, a refused plan: the Reset retries */
}

/* The one apply site: ApplyConfiguration, after emu68_stop().  1 = settled (launch), 0 = HOLD. */
int bigmig_host_speed_apply_saved(void)
{
	int idx = bigmig_host_speed_idx();
	struct stat st;

	if (!stat(HS_PENDING_FLAG, &st))
	{
		printf("[hostspeed] ANTI-BRICK: '%s' exists -- the last launch with %s did not survive; "
		       "forcing 1400 MHz for this launch and clearing the flag\n", HS_PENDING_FLAG, hs_label[idx]);
		unlink(HS_PENDING_FLAG);
		snprintf(hs_notice, sizeof hs_notice, "Host Speed %s skipped\nlast launch did not survive", hs_label[idx]);
		idx = 0;
	}

	struct bigmig_amp_cpuclk c;
	int r = emu68_de25_cpuclk(0, 0, &c);   /* query: what the clock manager holds now */
	/* xmas-clk: the DSU is part of the row (1800 and "1800 L3 1200" share the A76 clock) */
	if (r == 0 && c.mhz_now == hs_mhz[idx] && c.dsu_mhz == hs_dsu[idx])
	{
		if (idx == 0) unlink(HS_PENDING_FLAG);
		printf("[hostspeed] A76 already at %u MHz, DSU %u MHz: nothing to apply\n", c.mhz_now, c.dsu_mhz);
		return 1;
	}
	if (r == -EOPNOTSUPP || r == -ENOTTY || r == -ENODEV)
	{
		printf("[hostspeed] no clock control (%s): the A76s stay at BL31's boot plan, 1400 MHz (saved: %s)\n",
		       strerror(-r), hs_label[idx]);
		if (idx != 0) hs_set_notice(idx, r, &c);
		else hs_notice[0] = 0;
		return 1;
	}

	if (idx != 0)
	{
		int fd = open(HS_PENDING_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd >= 0)
		{
			dprintf(fd, "%s armed before applying %s (cleared by bigmig_host_speed_boot_survived)\n",
			        "BigMig host speed", hs_label[idx]);
			close(fd);
		}
		else
		{
			printf("[hostspeed] ANTI-BRICK: cannot create '%s' (%s) -- applying the rated 1400 instead "
			       "of an unguarded overclock\n", HS_PENDING_FLAG, strerror(errno));
			hs_set_notice(idx, -EIO, &c);
			idx = 0;
		}
	}

	int khz = bigmig_host_speed_apply(idx);
	if (khz == (int)hs_mhz[idx] * 1000) return 1;
	if (khz > 0)
	{
		/* BL31 answered OK but reads back another clock: it restored the previous plan after a
		   failed lock.  HOLD: Emu68 stays stopped, the OSD says so, the next Reset retries. */
		snprintf(hs_notice, sizeof hs_notice, "Host Speed %s not settled\nA76 reads %d MHz", hs_label[idx], khz / 1000);
	}
	return 0;
}

/* Reached once the box booted THROUGH the applied clock (the launch finished, with or without a
   guest): the breadcrumb has done its job.  Kept armed after a HOLD, which never gets here. */
void bigmig_host_speed_boot_survived(void)
{
	if (unlink(HS_PENDING_FLAG) == 0)
		printf("[hostspeed] boot survived the applied clock: '%s' cleared\n", HS_PENDING_FLAG);
}

const char *bigmig_host_speed_notice(void)
{
	return hs_notice;
}
