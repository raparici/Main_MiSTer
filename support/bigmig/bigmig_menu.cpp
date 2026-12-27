/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD tables and help pages. */

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "bigmig_menu.h"
#include "bigmig_config.h"
#include "emu68_loader.h"

const char *config_emu68_mode_msg[] = { "68EC020", "68040", "68060+" };
const char *config_jit_mode_msg[] = { "Normal (Default)", "No cache", "Verify (NoCache)", "Chip speed",
                                      "Verify+chip", "Normal (Default)", "Hard Flush" };
const char *config_jit_depth_msg[] = { "256 (Default)", "128", "64", "32", "16", "8", "4", "2",
                                       "1 (slowest)",
                                       "12", "14", "15", "13" };
const unsigned short config_jit_depth_val[JIT_DEPTH_COUNT] = { 256, 128, 64, 32, 16, 8, 4, 2, 1, 12, 14, 15, 13 };
const unsigned char config_jit_depth_order[JIT_DEPTH_COUNT] = { 0, 1, 2, 3, 4, 11, 10, 12, 9, 5, 6, 7, 8 };   /* 256 ... 16, 15, 14, 13, 12, 8 ... 1 */
const char *config_ipl_poll_msg[] = { "32", "16", "8", "4", "2", "1" };
const unsigned short config_ipl_poll_val[6] = { 32, 16, 8, 4, 2, 1 };
const char *config_chip_slow_msg[] = { "OFF",
                                       "SC (SCS=1)", "SC (SCS=2)", "SC (SCS=3)", "SC (SCS=4)",
                                       "SC (SCS=5)", "SC (SCS=6)", "SC (SCS=7)", "SC (SCS=8)" };
const char *config_ccrd_msg[] = { "20 (Default)", BM_OSD_VAL("0 (off)", "0 (OFF)"), "1", "2", "4", "8", "12", "16" };
const unsigned short config_ccrd_val[CCR_SCAN_COUNT] = { 20, 0, 1, 2, 4, 8, 12, 16 };

const char *config_blt_pace_msg[] = { "Tuned (Default)", BM_OSD_VAL("Off", "OFF"), "0.5 us", "1 us", "1.5 us", "2 us",
                                      "3 us", "4 us", "6 us", "8 us", "12 us", "16 us", "24 us" };
const unsigned char config_blt_pace_code[] = { EMU68_BLTPACE_TUNED, EMU68_BLTPACE_OFF, 5, 10, 15, 20,
                                               30, 40, 60, 80, 120, 160, 240 };
static_assert(sizeof(config_blt_pace_msg) / sizeof(config_blt_pace_msg[0]) == BIGMIG_BLT_PACE_COUNT,
              "config_blt_pace_msg[] must have BIGMIG_BLT_PACE_COUNT entries");
static_assert(sizeof(config_blt_pace_code) == BIGMIG_BLT_PACE_COUNT,
              "config_blt_pace_code[] must parallel config_blt_pace_msg[]");
unsigned bigmig_blt_pace_wire(unsigned char idx)
{
	return config_blt_pace_code[bigmig_blt_pace_canon(idx)];
}

const char *config_guest_req_msg[] = { "Ignore", "Accept" };
const char *config_a3d_wait_msg[] = { "Auto", "Exact" };
static_assert(sizeof(config_a3d_wait_msg) / sizeof(config_a3d_wait_msg[0]) == A3D_WAIT_COUNT,
              "config_a3d_wait_msg[] must have A3D_WAIT_COUNT entries");

int bigmig_a3d_present(void)
{
	emu68_a3d_live_t a;
	return emu68_a3d_readback(&a) && (a.caps & EMU68_A3D_HCAP_UP) != 0u;
}
#ifdef BIGMIG_DE25
static int bigmig_a3d_working(const emu68_a3d_live_t *a)
{
	const uint32_t now = a->w[4], last = a->w[5];
	return now != 0u && last != 0u && (int32_t)(now - last) >= 0 && now - last <= 2000u;
}
#endif

void bigmig_a3d_wait_value(char *buf, unsigned size)
{
	emu68_a3d_live_t a;
	memset(&a, 0, sizeof(a));
#ifdef BIGMIG_DE25
	const unsigned want = bigmig_config.a3d_wait_exact ? 1u : 0u;
	const int live = bigmig_a3d_present() && emu68_a3d_readback(&a) && (a.wait_exact ? 1u : 0u) == want
	                 && bigmig_a3d_working(&a);
	snprintf(buf, size, "%s%s", config_a3d_wait_msg[want], live ? " (L)" : "");
#else
	const int live = bigmig_a3d_present() && emu68_a3d_readback(&a);
	const unsigned exact = live ? (a.wait_exact ? 1u : 0u) : (bigmig_config.a3d_wait_exact ? 1u : 0u);
	snprintf(buf, size, "%s%s", config_a3d_wait_msg[exact], live ? " (L)" : "");
#endif
#ifdef BIGMIG_DE25
}

const char *config_a3d_vsync_msg[] = { "OFF", "ON" };   /* DE25 only: ON / OFF in capitals */
void bigmig_a3d_vsync_value(char *buf, unsigned size)
{
	const unsigned want = bigmig_config.a3d_flip_vsync ? 1u : 0u;
	/* the DE25 rule of the 3D GPU Wait row: the SAVED value, "(L)" only while the engine runs exactly that mode -- the
	   firmware's BM25_H_A3D word [3] bit 3 (A' off), emu68_a3d_readback's w[3] -- AND is working now */
	emu68_a3d_live_t a;
	memset(&a, 0, sizeof(a));
	const int live = bigmig_a3d_present() && emu68_a3d_readback(&a) && ((a.w[3] & 8u) ? 1u : 0u) == want
	                 && bigmig_a3d_working(&a);
	snprintf(buf, size, "%s%s", config_a3d_vsync_msg[want], live ? " (L)" : "");
#endif
}
#ifndef BIGMIG_DE25
const char *config_gmmu_msg[] = { "OFF (Default)", "ON" };
static_assert(sizeof(config_gmmu_msg) / sizeof(config_gmmu_msg[0]) == GMMU_COUNT,
              "config_gmmu_msg[] must have GMMU_COUNT entries");
void bigmig_gmmu_value(char *buf, unsigned size)
{
	uint32_t flags = 0;
	const int live = emu68_live_readback(NULL, &flags, NULL) && (flags & EMU68_LIVE_RB_GMMU_ACTIVE) != 0u;
	if (live)
		snprintf(buf, size, "%s (L)", (flags & EMU68_LIVE_RB_GMMU_LEVER) ? "ON" : "OFF");
	else
		snprintf(buf, size, "%s", config_gmmu_msg[bigmig_config.guest_mmu == 1u ? 1 : 0]);
}
#endif
const char *config_lcnt_msg[] = { "8", "4", "2", "1" };
const unsigned char config_lcnt_val[] = { 8, 4, 2, 1 };
static_assert(sizeof(config_lcnt_msg) / sizeof(config_lcnt_msg[0]) == LCNT_COUNT,
              "config_lcnt_msg[] must have LCNT_COUNT entries");
static_assert(sizeof(config_lcnt_val) == LCNT_COUNT, "config_lcnt_val[] must parallel config_lcnt_msg[]");
unsigned bigmig_jit_depth_widx_of(unsigned depth)
{
	unsigned best = 0;
	for (unsigned i = 0; i < JIT_DEPTH_COUNT; i++)
	{
		if (config_jit_depth_val[i] == depth) return i;
		if (config_jit_depth_val[i] < config_jit_depth_val[best]) best = i;
	}
	return best;
}

const char *config_jit_preset_msg[]       = { "MAX SPEED", "MAX SPEED AUTO", "ECS LEGACY COMPAT", "CUSTOM" };
const char *config_jit_preset_short_msg[] = { "MAX SPEED", "MAX+AUTO",      "COMPAT L1",         "CUSTOM" };

const bigmig_jit_preset_spec_t config_jit_preset_spec[JIT_PRESET_CUSTOM] = {
	/*                        depth poll cache chip_slow dbf ccrd guest_req blt_pace inloop_off  lcnt, lcnt_lo, lcnt_hi */
	/* MAX SPEED (Ignore) */ {  256,   0,    0,       0,    0,   0,   0,       0,       0,      BIGMIG_LCNT_DEFAULT, BIGMIG_LCNT_DEFAULT, BIGMIG_LCNT_DEFAULT },
	/* MAX SPEED AUTO     */ {  256,   0,    0,       0,    0,   0,   1,       0,       0,      BIGMIG_LCNT_DEFAULT, BIGMIG_LCNT_DEFAULT, BIGMIG_LCNT_DEFAULT },
	/* ECS LEGACY COMPAT  */ {   14,   0,    2,       1,    1,   1,   0,       0,       0,      2, 1, 2 },
};

const bigmig_jit_preset_t *bigmig_jit_preset_row(int idx)
{
	static bigmig_jit_preset_t r;
	if (idx < 0 || idx >= JIT_PRESET_CUSTOM) return NULL;
	const bigmig_jit_preset_spec_t *s = &config_jit_preset_spec[idx];
	memset(&r, 0, sizeof(r));
	r.depth_idx = (unsigned char)bigmig_jit_depth_widx_of(s->depth);
	r.poll_idx  = s->poll_idx;
	r.jit_cache = s->jit_cache;
	r.chip_slow = s->chip_slow;
	r.dbf_slow  = s->dbf_slow;
	r.ccr_idx   = s->ccr_idx;
	r.guest_req = s->guest_req;
	r.blt_pace   = s->blt_pace;
	r.inloop_off = s->inloop_off;
	r.lcnt       = s->lcnt;         /* the value the preset ASSIGNS; the range it admits is read by _lcnt_ok() */
	return &r;
}

int bigmig_jit_preset_lcnt_ok(int idx, unsigned lcnt)
{
	if (idx < 0 || idx >= JIT_PRESET_CUSTOM) return 1;          /* CUSTOM admits every LCNT */
	const bigmig_jit_preset_spec_t *s = &config_jit_preset_spec[idx];
	return lcnt >= s->lcnt_lo && lcnt <= s->lcnt_hi;
}

static unsigned lcnt_admitted(int preset)
{
	unsigned n = 0;
	for (unsigned k = 0; k < LCNT_COUNT; k++)
		if (bigmig_jit_preset_lcnt_ok(preset, config_lcnt_val[k])) n++;
	return n;
}
int bigmig_lcnt_offered(int preset, unsigned v)
{
	unsigned k = 0;
	while (k < LCNT_COUNT && config_lcnt_val[k] != v) k++;
	if (k >= LCNT_COUNT) return 0;                               /* not one of the row's values */
	if (lcnt_admitted(preset) < 2u) return 1;                    /* no limit under this preset */
	return bigmig_jit_preset_lcnt_ok(preset, v);
}
unsigned bigmig_lcnt_next(unsigned cur, int preset)
{
	unsigned k = 0;
	while (k < LCNT_COUNT && config_lcnt_val[k] != cur) k++;
	if (k >= LCNT_COUNT) k = LCNT_COUNT - 1u;                    /* unknown -> the search starts at entry 0 */
	for (unsigned step = 1; step <= LCNT_COUNT; step++)
	{
		const unsigned j = (k + step) % LCNT_COUNT;
		if (bigmig_lcnt_offered(preset, config_lcnt_val[j])) return config_lcnt_val[j];
	}
	return cur;   /* nothing offered: cannot happen -- every preset admits its own value (the fence asserts it) */
}

int bigmig_jit_preset_idx_of(const bigmig_jit_preset_t *q)
{
	for (int i = 0; i < JIT_PRESET_CUSTOM; i++)
	{
		const bigmig_jit_preset_t *p = bigmig_jit_preset_row(i);
		if (p && q->depth_idx == p->depth_idx && q->poll_idx  == p->poll_idx
		 && q->jit_cache == p->jit_cache && q->chip_slow == p->chip_slow
		 && q->dbf_slow  == p->dbf_slow  && q->ccr_idx   == p->ccr_idx
		 && q->guest_req == p->guest_req
		 && q->blt_pace  == p->blt_pace  && q->inloop_off == p->inloop_off
		 && bigmig_jit_preset_lcnt_ok(i, q->lcnt))
			return i;
	}
	return JIT_PRESET_CUSTOM;
}

void bigmig_jit_cfg_set(bigmig_jit_preset_t *s)
{
	s->depth_idx = (unsigned char)(bigmig_config.jit_depth & 0x0Fu);
	s->poll_idx  = (unsigned char)((bigmig_config.jit_depth >> 4) & 0x0Fu);
	s->jit_cache = bigmig_jitcache_canon(bigmig_config.jit_cache_off);
	s->chip_slow = bigmig_config.chip_slow;
	s->dbf_slow  = bigmig_config.dbf_slow;
	s->ccr_idx   = bigmig_config.ccr_scan_idx;
	s->guest_req = (unsigned char)(bigmig_guest_req_accept(bigmig_config.cacr_policy) ? 1 : 0);
	s->blt_pace   = bigmig_blt_pace_canon(bigmig_config.blt_pace);
	s->inloop_off = (unsigned char)(bigmig_config.inloop_off == 1u ? 1 : 0);
	s->lcnt       = (unsigned char)bigmig_lcnt_eff(bigmig_config.lcnt);   /* the VALUE: unset -> the default */
}

void bigmig_jit_live(bigmig_jit_live_t *out)
{
	memset(out, 0, sizeof(*out));
	bigmig_jit_cfg_set(&out->set);
	out->eff_cache      = out->set.jit_cache;
	out->jitstats_off   = 0;
	out->blitwait       = bigmig_config.blitwait ? 1 : 0;
	out->cacr_policy    = (unsigned char)(bigmig_guest_req_accept(bigmig_config.cacr_policy)
	                                      ? EMU68_CACR_VERIFY_DEPTH : EMU68_CACR_IGNORE);
	out->nocache_widx   = (unsigned char)bigmig_jit_depth_widx_of(BIGMIG_GUEST_REQ_NOCACHE_DEPTH);
	out->temp_depth_idx = out->set.depth_idx;
	out->lcnt           = 0;
	uint32_t w = 0, f = 0, l = 0;
	if (!emu68_live_readback(&w, &f, &l)) return;
	out->valid = 1;
	out->flags = (unsigned)f;
	out->lcnt  = (unsigned char)(l & 0xFFu);
	if (out->lcnt) out->set.lcnt = out->lcnt;
	const unsigned char cfg_depth = out->set.depth_idx;
	out->set.depth_idx = (unsigned char)((w & EMU68_FEAT_JIT_DEPTH_MASK)  >> EMU68_FEAT_JIT_DEPTH_SHIFT);
	out->set.poll_idx  = (unsigned char)((w & EMU68_FEAT_IPL_POLL_MASK)   >> EMU68_FEAT_IPL_POLL_SHIFT);
	out->set.chip_slow = (unsigned char)((w & EMU68_FEAT_CHIP_SLOW_MASK)  >> EMU68_FEAT_CHIP_SLOW_SHIFT);
	out->set.dbf_slow  = (w & EMU68_FEAT_DBF_SLOWDOWN) ? 1 : 0;
	out->set.ccr_idx   = (unsigned char)((w & EMU68_FEAT_CCR_SCAN_MASK)   >> EMU68_FEAT_CCR_SCAN_SHIFT);
	out->jitstats_off  = (w & EMU68_FEAT_JITSTATS_OFF) ? 1 : 0;
	out->blitwait      = (w & EMU68_FEAT_BLITWAIT) ? 1 : 0;
	out->cacr_policy   = (unsigned char)((w & EMU68_FEAT_CACR_POLICY_MASK) >> EMU68_FEAT_CACR_POLICY_SHIFT);
	out->nocache_widx  = (unsigned char)((w & EMU68_FEAT_NOCACHE_DEPTH_MASK) >> EMU68_FEAT_NOCACHE_DEPTH_SHIFT);
	out->temp_depth_idx = out->set.depth_idx;
	if (f & EMU68_LIVE_RB_TEMP_DEPTH) out->set.depth_idx = cfg_depth;
	if ((f & EMU68_LIVE_RB_CACHE_OFF) && out->cacr_policy != EMU68_CACR_IGNORE)
		out->eff_cache = (out->cacr_policy == EMU68_CACR_LITERAL) ? 1 : 2;
}

int bigmig_jit_preset_idx(void)
{
	bigmig_jit_live_t lv;
	bigmig_jit_live(&lv);
	return bigmig_jit_preset_idx_of(&lv.set);
}

const char *bigmig_live_verdict(int ack)
{
#ifdef BIGMIG_DE25
	return ack == 1 ? "applied" : ack < 0 ? "after Reset" : "queued (no ack)";
#else
	return ack == 1 ? "applied" : "queued (no ack)";
#endif
}

static bigmig_jit_preset_t g_jit_custom;
static int g_jit_custom_valid = 0;
void bigmig_jit_custom_capture(void)
{
	/* the CONFIGURED set, deliberately - a guest override is not the user's custom set */
	bigmig_jit_cfg_set(&g_jit_custom);
	g_jit_custom_valid = 1;
}
int bigmig_jit_custom_valid(void) { return g_jit_custom_valid; }

static int g_jit_sel = -1;
void bigmig_jit_sel_set(int idx) { g_jit_sel = idx; }
int  bigmig_jit_sel_disp(void)
{
	int d = bigmig_jit_preset_idx();
	if (g_jit_sel == JIT_PRESET_CUSTOM && g_jit_custom_valid)
	{
		bigmig_jit_preset_t live;
		bigmig_jit_cfg_set(&live);
		if (memcmp(&live, &g_jit_custom, sizeof(live)) == 0) return JIT_PRESET_CUSTOM;
	}
	else if (g_jit_sel >= 0 && g_jit_sel < JIT_PRESET_CUSTOM && d == g_jit_sel)
		return g_jit_sel;
	return d;
}

void bigmig_jit_preset_apply(int idx)
{
	const bigmig_jit_preset_t *p;
	if (idx == JIT_PRESET_CUSTOM)
	{
		if (!g_jit_custom_valid) return;                /* nothing captured yet: nothing to restore */
		p = &g_jit_custom;
	}
	else
	{
		if (idx < 0 || idx >= JIT_PRESET_CUSTOM) return;
		p = bigmig_jit_preset_row(idx);
		if (!p) return;
	}
	bigmig_config.jit_depth     = (unsigned char)((p->poll_idx << 4) | p->depth_idx);
	bigmig_config.jit_cache_off = p->jit_cache;
	bigmig_config.chip_slow     = p->chip_slow;
	bigmig_config.dbf_slow      = p->dbf_slow;
	bigmig_config.ccr_scan_idx  = p->ccr_idx;
	bigmig_config.cacr_policy   = bigmig_guest_req_store(p->guest_req);
	bigmig_config.blt_pace      = p->blt_pace;
	bigmig_config.inloop_off    = p->inloop_off;
	bigmig_config.lcnt          = bigmig_lcnt_store(p->lcnt);
}

int bigmig_is_cd_image(const char *name)
{
	const char *ext = name ? strrchr(name, '.') : NULL;
	return ext && (!strcasecmp(ext, ".iso") || !strcasecmp(ext, ".cue") || !strcasecmp(ext, ".chd"));
}

/* the Drives page: what bigmigHD is and what a slot takes */
const char bigmig_helptext_drives[] =
	"                                Disks are served by bigmigHD.device, a Zorro III autoboot board: the guest finds it through autoconfig, so there is nothing to install and no startup-sequence to edit. Each of the four slots takes a hardfile - a Minimig-style complete disk image with its own RDB, or a UAE-style filesystem image with no partition table, which is given a virtual RDB so the guest sees a partitioned disk. Turning the board Off serves no disks at all.";

const char bigmig_helptext_system[] =
#ifdef BIGMIG_DE25
	"                                Chipset sets the Amiga presented; ChipRAM is fixed at 2M. Turbo Blitter: ON (Default) lets the blitter also use the bus slots the CPU leaves idle, up to about twice as fast on big blits; OFF is the stock AGA blitter, cycle for cycle; either applies at once. Software that times itself against the blitter or the beam can break with it ON: if a title shows corrupted graphics, turn it OFF. FastRAM is fixed at " BIGMIG_FAST_TOTAL_MSG ": the guest's Fast RAM is the firmware's, not the fabric's. The Zorro boards - OFF means ABSENT, not idle: the card leaves the autoconfig chain and costs nothing. The ZZ9000 RTG card is always present on the DE25. Network is that card's wired networking, and the only row that applies instantly, its bridge running on Linux. AHI/MHI is the 16-bit sound card together with MHI, the hardware MP3 decoding AmigaAMP and other MHI players use: OFF removes both. Paula is untouched either way, so switch the row off unless you need 16-bit AHI audio or MHI. Emu68 DevTree: devicetree.resource for Emu68Info; ON can hang PiStorm images whose Pi video driver assumes a Raspberry Pi, so boot them with it OFF. OFF is the default. All but Network take effect at the next Reset, and all are saved with the config slot.";
#else
	"                                Chipset and ChipRAM set the Amiga presented. Turbo Blitter: ON (Default) lets the blitter also use the bus slots the CPU leaves idle, up to about twice as fast on big blits; OFF is the stock AGA blitter, cycle for cycle. It applies at once. Some old demos and games that time themselves against the blitter or the beam break with it ON: switch it OFF for them. FastRAM is fixed at 264M: the guest's Fast RAM is the firmware's, not the fabric's. The Zorro boards - Off means ABSENT, not idle: the card leaves the autoconfig chain and costs nothing. RTG is graphics. Network is the SAME card's wired networking - switch the RTG off and the network goes with it - and it is the only row that applies instantly, its bridge running on the Linux core. AHI/MHI is the 16-bit sound card together with MHI, the hardware MP3 decoding AmigaAMP and other MHI players use: OFF removes both. MHI lives in the ZZ9000's window, so it needs RTG on as well. Paula is untouched either way, so switch the row off unless you need 16-bit AHI audio or MHI. Emu68 DevTree: devicetree.resource for Emu68Info; ON can hang PiStorm images whose Pi video driver assumes a Raspberry Pi, so boot them with it OFF. OFF is the default. All but Network take effect at the next Reset, and all are saved with the config slot.";
#endif

const char bigmig_helptext_emu68[] =
#ifdef BIGMIG_DE25
	"                                "
	"M68K Mode is which m68k the guest is told it has: on the DE25 the 68040 alone, the CPU upstream Emu68's AArch64 JIT presents - the DE10's 68EC020 and 68060+ come back if the DE25 firmware learns them. M68K Mode cannot be live - the guest latches its CPU identity at boot. "
	"PPC runs upstream Emu68's PowerPC on the second A76: WarpOS software finds powerpc.library built in, nothing to install. It needs an Emu68 built with PPC support; any other Emu68 ignores the row. OFF is the default. It applies at the next Reset. While it is ON, the 3D engine shares the M68K's core and the M68K's JIT cache is halved. "
	"Chip Speed is the chip-RAM read mirror: Fast (mirror), the default, serves the CPU's reads of chip RAM from a copy in the ARM's memory that the FPGA keeps current, about 6x an A600 in SysInfo; Compat reads through the FPGA again, about 2.3x - a medium speed, not the DE10's 68000-speed Compat - applied at the next Reset. Writes always go through the FPGA. For timing-fragile demos use Slow Chip on the JIT Settings page. "
	"Chip Cache is the FPGA cache for CPU reads of chip RAM: it has no effect while Chip Speed is Fast (mirror), whose reads never reach it; under Compat ON is faster. OFF is only for diagnosis. It applies live. 68882 is the 68040's own FPU, always ON. FPU ROM points AmigaOS's maths libraries at FPU instructions the JIT runs natively: ON is the default. Host Speed is the clock of the ARM core that runs the JIT: 1400 MHz is the default, 1600 and 1800 MHz are overclocks; 1800 MHz L3 1200 also raises the L3 cache clock to 1200 MHz. All apply at the next Reset. OMMX is our open SIMD extension; Apollo AMMX is a subset of it, so AMMX software runs unmodified. It is ON by default: multimedia players and the 3Dx2 libraries reach the firmware through it. OFF switches it off at the next Reset, for software that takes AMMX for a Vampire - the Coffin images, ApolloMap. JIT Settings gathers the JIT rows on their own page; it has its own help line. The Emu68 counters that jitstat and Emu68Info read are always on. "
	"PPC, FPU ROM, OMMX, Host Speed and Chip Speed wait for a Reset: touching one of them makes a Reset row appear at the end of the list. "
	"Everything is saved with the config slot.";
#else
	"                                Mode is which m68k the guest is told it has: 68EC020, 68040 or 68060+. The 68040 is the one the OS identifies end to end and the row marks as the default, though a new config still starts as a 68EC020. 68060+ presents a 68060 but keeps every instruction the real chip dropped; under it AmigaOS expects a 68060.library in LIBS:, as on a real 060 - MMULib's, for instance. Mac OS 8.1 under ShapeShifter needs 68040: under 68060+ it fails soon after reaching the Finder. Mode cannot be live - the guest latches its CPU identity at boot. Chip Speed is Fast (AGA, ~3.5x A600) or Compatible (~68000, ~1.4x) for timing-fragile OCS/ECS demos, applied at the next Reset. Chip Cache is the FPGA cache for CPU reads of chip RAM; ON is faster, OFF is only for diagnosis. It applies live. MMU lets the guest use the 68040/68060's own memory management unit. OFF is the default: the guest's MMU requests are ignored, as they always were. ON lets an OS that uses the MMU turn it on - MMU tools such as MuForce under AmigaOS, or Unix-like systems - and it costs nothing until the OS does. The firmware takes it live, but AmigaOS's MMU libraries look for the MMU only when they start, so the row arms the Reset row; (L) means the guest's MMU is on right now. 68882 is a double-precision FPU; under 68040 and 68060+ it is on-chip and always ON. FPU ROM points AmigaOS's maths libraries at FPU instructions the JIT runs natively: ON by default under 68040 and 68060+ (under 68060+ it also takes out the cache flushes MMULib's 68060.library wraps around four exec calls), always OFF under 68EC020, which has no FPU. Host Speed is the clock of the ARM cores that run both Linux and the JIT: 800 MHz is the default, and 1200 needs the board's active cooling. OMMX is our open SIMD extension; Apollo AMMX is a subset of it, so AMMX software runs unmodified. It is ON by default: multimedia players and the 3Dx2 libraries reach the firmware through it. OFF is only a workaround for programs that mistake it for a Vampire, e.g. Coffin's ApolloMap. JIT Settings gathers every JIT row on its own page, and every row there applies LIVE - the Info line says applied when the firmware confirms it: Preset, Guest Req, JIT Cache, JIT Depth, JIT Poll, the settings adopted from upstream Emu68 - Slow Chip, Slow DBF, CCRD scan, LCNT - and Blt Pace and InnerLoop. The Emu68 counters that jitstat and Emu68Info read are always on. Guest Req is whether the guest's own requests - a WHDLoad NOCACHE tooltype, EmuControl - are accepted or ignored. JIT Cache is Normal (Default) - the soft flush -, Hard Flush, or Verify (NoCache) for code that rewrites itself. JIT Depth is how many m68k instructions the JIT packs into one translated unit: 256 is the default and the fastest, lower values return to the dispatcher more often, which shortens the guest's interrupt latency for timing-fragile demos at some cost in speed - 32 is what the machine ran at before the big speed-up. JIT Poll is how many of those unit boundaries pass between checks for a pending interrupt, so the guest's worst-case interrupt latency is Depth times Poll: the row marks the default. Preset has MAX SPEED AUTO - full speed with guest requests accepted, what a new config runs, so choosing it on a fresh config changes nothing -, MAX SPEED - the same with guest requests ignored -, ECS LEGACY COMPAT - JIT Cache Verify, Depth 14, Slow Chip SCS=1, Slow DBF ON, CCRD scan 0, LCNT 2 and the guest ignored - and CUSTOM, your own settings, every JIT row included: the moment you leave CUSTOM for a preset they are remembered, and selecting CUSTOM again restores them exactly. Every preset also sets Blt Pace Tuned and InnerLoop ON, and the MAX SPEEDs LCNT 8. If something misbehaves only under a preset, back Slow Chip and Slow DBF out first. A value followed by (guest) is one the guest set itself, with EmuControl or a MOVEC. The JIT Settings page has its own help line. Only Mode, 68882, FPU ROM, OMMX, Chip Speed and MMU wait for a Reset: touching one of them makes a Reset row appear at the end of the list. Everything is saved with the config slot.";
#endif

const char bigmig_helptext_3dgpu[] =
#ifdef BIGMIG_DE25
	"                                3D GPU Wait is how BigMig's own 3D engine, the Warp3D engine the firmware runs on the ARM core, answers a program's W3D_WaitIdle and W3D_UnLockHardware. Auto is the default: the drawing stays queued and the picture's memory is protected instead, so a program that waits out of habit loses nothing, and one that then reads or writes its pixels - or a blit, a screen flip or a disk transfer into the picture - gets the picture finished first, detected live, with nothing to set per program. Exact finishes the frame at every wait, as before: use it if a title misbehaves under Auto. "
	"It applies at the next Reset and is saved with the config slot. (L) means Live: a 3D program is using the engine right now, in this mode; without (L) no 3D program is running, or the setting waits for the next Reset.";

const char bigmig_helptext_3dvsync[] =
	"                                3D VSync is whether a 3D program's screen flips wait for the vertical blank. Off is the default and the fastest: a program that draws into three screen buffers - BlitzQuake, Quake and their kind - flips at once and starts its next frame while the last one is still shown, so it can draw more frames a second than the screen shows. No frame is ever shown half-drawn, in either mode. On makes every flip wait for the "
	"vertical blank, as before: the game runs at most at the HDMI picture's 50 or 60 frames a second, steadier, and leaves the machine more time. "
	"It applies at the next Reset and is saved with the config slot. (L) means Live: a 3D program is using the engine right now, in this mode; without (L) no 3D program is running, or the setting waits for the next Reset.";

const char bigmig_helptext_3dx2[] =
	"                                3Dx2 GPU holds the settings of BigMig's own 3D engine: the Warp3D and MiniGL engine the firmware runs on the second ARM core, drawing on the GPU in the FPGA. 3D GPU Wait is how the engine answers a program's waits, and 3D VSync whether a 3D program's screen flips wait for the vertical blank. Both apply at the next Reset and are saved with the config slot.";
#else
	"                                3D GPU Wait is how BigMig's own 3D engine, the Warp3D engine the firmware runs on the ARM core, answers a program's W3D_WaitIdle and W3D_UnLockHardware. Auto is the default: the drawing stays queued and the picture's memory is protected instead, so a program that waits out of habit loses nothing, and one that then reads or writes its pixels - or a blit, a screen flip or a disk transfer into the picture - gets the picture finished first, detected live, with nothing to set per program. Exact finishes the frame at every wait, as before: use it if a title misbehaves under Auto. It applies live and is saved with the config slot. (L) means Live: the firmware's 3D engine is running and this is the mode it uses now; without (L) the setting is kept for a firmware that runs the engine.";
#endif

const char bigmig_helptext_jit[] =
#ifdef BIGMIG_DE25
	"                                JIT Settings - the JIT is upstream Emu68's. JIT Cache, JIT Depth, Slow Chip, Slow DBF, CCRD scan, Blt Pace, InnerLoop and LCNT apply live: the note says applied when the firmware confirms it; with a firmware that cannot, it says after Reset and a Reset row appears at the end of the list. Guest Req applies at the next Reset. Preset: MAX SPEED AUTO is full speed with guest requests accepted - what a new config runs; MAX SPEED is the same with guest requests ignored; ECS LEGACY COMPAT is depth 14, SC, DBF, CCRD 0 and the guest ignored; CUSTOM is your own set - remembered the moment you leave it for a preset and restored when you select it again, and a row changed by hand turns the Preset to CUSTOM. Guest Req is whether the guest's own requests are listened to: Accept means a title that turns its cache off - a WHDLoad NOCACHE tooltype, EmuControl NOCACHE, or WHDLoad's own default on a 68040, which marks the game's memory uncached in its MMU tables - has each translated unit checked against its source bytes at every dispatch while its cache is off, at a JIT Depth of at most 2 as on the DE10, and EmuControl's ICNT, LCNT, SC, DBF and CCRD apply until the next OSD change; Ignore means the OSD rules and the guest is not listened to. JIT Depth is how many m68k instructions one translated unit holds: 256 is fastest, lower returns to the dispatcher more often and shortens interrupt latency. Slow Chip brakes every n-th instruction executed from Chip RAM to 68000 pace, Slow DBF brakes the dbf busy loops old replayers use, CCRD scan is the flag optimiser's look-ahead and 0 disables it. LCNT is how many copies of a loop's body one translated unit holds: 8 (Default) is upstream's value. JIT Cache: Normal (Default) is upstream's soft flush (a guest cache flush marks the translated units and each is checked once), Hard Flush drops them all, Verify (NoCache) checks every unit against its source at every dispatch, upstream's NOCACHE without touching the guest's cache bits. Blt Pace holds the guest on a DMACONR read while the blitter is busy (Tuned holds nothing on the DE25), InnerLoop OFF makes a loop return to the dispatcher on every pass. JIT Poll is fixed at 1: the DE25 checks for interrupts at every unit. With an older firmware these rows read n/a. A value followed by (Guest) is one the guest set itself with EmuControl, or the depth in force while an accepted guest has its cache off, and JIT Cache then shows Verify (Guest). The Emu68 counters are always on.";
#else
	"                                JIT Settings - every row here applies LIVE: the Info line says applied when the firmware confirms it, or queued when it did not, and then the next Reset applies it. Preset: MAX SPEED AUTO is full speed with guest requests accepted - what a new config runs; MAX SPEED is the same with guest requests ignored; ECS LEGACY COMPAT is Verify, depth 14, SC, DBF, CCRD 0, guest ignored and LCNT 2; every preset also sets Blt Pace Tuned and InnerLoop ON, and the MAX SPEEDs LCNT 8; CUSTOM is your own set, every row here included - it is remembered the moment you leave it for a preset and restored when you select it again, and a row changed by hand turns the Preset to CUSTOM. Guest Req is whether the guest's own requests are listened to: Accept means a title that turns its cache off - a WHDLoad NOCACHE tooltype, EmuControl NOCACHE - runs Verify at depth 2 while its cache is off, and EmuControl's knobs apply; Ignore means the OSD rules and the guest is not listened to. JIT Cache: Normal (Default) is the soft flush, upstream Emu68's own default: a guest cache flush marks the translated units and each one is verified once at its next use, so unchanged code is never translated twice (ours has no unit limit); Hard Flush is the old normal flush, every guest cache flush drops every translated unit; Verify (NoCache) checks every unit's source bytes on every dispatch, catches self-modifying code the guest never announces, and is exactly what upstream Emu68 does on a WHDLoad NOCACHE. JIT Depth is how many m68k instructions one translated unit holds: 256 is fastest, lower returns to the dispatcher more often and shortens interrupt latency; 12 sits between 16 and 8. JIT Poll is how many unit exits pass between interrupt checks - worst-case latency is Depth times Poll. Slow Chip brakes every n-th instruction executed from Chip RAM to 68000 pace, Slow DBF brakes the dbf busy loops old replayers use, CCRD scan is the flag optimiser's look-ahead and 0 disables it. Blt Pace is how long a program that polls the blitter is held on each check while the blitter is busy, so the blitter gets the bus: Tuned (Default) is the pace tuned for BigTimeSensuality at 800 MHz, kept the same at every Host Speed; Off never holds; 0.5 to 24 us set it by hand. InnerLoop switches the in-unit loop back-edge: ON (Default) runs a tight loop inside its translated unit, OFF sends every pass back to the dispatcher as before firmware 0.9.295 - for testing, and a guest b104ctl can still change it until the next OSD change. LCNT is how many copies of such a loop's body one translated unit holds, so each pass runs that many iterations: 8 (Default) is upstream Emu68's value and the most copies, 4 and 2 hold fewer, 1 runs one iteration per pass as firmware 0.9.298 did; it also bounds how often a unit follows a backward branch into a loop, which is all it does with InnerLoop OFF; a guest lcntctl or EmuControl LCNT can change it until the next OSD change. Under ECS LEGACY COMPAT the row offers only 2, that preset's value, and 1, and both keep the preset: its Verify runs no back-edge, and larger values measured slower there. The Emu68 counters are always on. A value followed by (guest) is one the guest set itself, with EmuControl or a MOVEC; (nocache) on the Depth row is the depth in force while an accepted guest has its cache off. A Reset row appears at the end of the list only for a change the firmware did not take live.";
#endif

const char *bigmig_jit_preset_short_name(int idx)
{
	return (idx >= 0 && idx < JIT_PRESET_COUNT) ? config_jit_preset_short_msg[idx] : "?";
}
const char *bigmig_jit_preset_short(int idx)
{
	static char buf[16];
	snprintf(buf, sizeof(buf), "(%s)", bigmig_jit_preset_short_name(idx));
	return buf;
}
