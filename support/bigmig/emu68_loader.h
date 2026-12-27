/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the Emu68 loader, its memory map and its health page. */

#ifdef BIGMIG_DE25
#else
#endif
#ifndef EMU68_LOADER_H
#define EMU68_LOADER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
#ifndef BIGMIG_DE25   /* DE10 addresses: the whole map below, through EMU68_PL310_* */

#define EMU68_CARVEOUT_BASE      0x28000000u  /* top of the FPGA-reserved DDR carveout   */
#define EMU68_CARVEOUT_TOP       0x40000000u

#define EMU68_IMG_LOAD_PA        0x28000000u
#define EMU68_IMG_MAX_SIZE       0x00800000u  /* 8 MB cap: image must not reach FastRAM   */

#define EMU68_M68K_FASTRAM_PA    0x28800000u  /* == m68k $200000                          */

#define EMU68_ROM_SECTION_PA     0x3F700000u  /* == m68k $F00000 (1 MB ROM section)       */
#define EMU68_KICK_STAGE_PA      0x3F780000u  /* == m68k $F80000 Kickstart (512 KB)       */
#define EMU68_KICK_MAX_SIZE      0x00080000u  /* 512 KB                                   */

#define EMU68_EXTROM_STAGE_PA    0x3F600000u  /* == m68k $E00000 ext ROM (512 KB used)    */
#define EMU68_EXTROM_MAX_SIZE    0x00080000u  /* 512 KB                                   */
#define EMU68_EXTROM_M68K_BASE   0x00E00000u  /* where the guest sees it                  */
/* (the loader->firmware descriptor lives in the health page; defined with EMU68_HEALTH_PA) */

/* Emu68 kernel / TLSF pool / JIT code cache (8 MB, at the very top; top_of_ram = 0x40000000). */
#define EMU68_KERNEL_TOP_PA      0x3F800000u  /* 8 MB, reached at virt 0xFF800000+ shadow  */

#define EMU68_AXI_SEAM_BASE      0xC0000000u  /* MMU_DEVICE on the A9; == Qsys h2f slave 0 */
#define EMU68_SEAM_MAPLEN        0x02000000u  /* 32 MB span (arm_avalon + irq + regs)      */
#define EMU68_REG_STATUS_OFF     0x00000010u  /* xact-complete / DTACK poll (expect 0/idle)*/
#define EMU68_REG_OVL_OFF        0x00000014u  /* bit0 overlay; bit1 = seam soft-reset STROBE */
#define EMU68_REG_IPL_OFF        0x01000000u
#define EMU68_REG_VBR_OFF        0x01000008u

#define EMU68_SYSMGR_BASE        0xFFD08000u
#define EMU68_SYSMGR_CPU1START   0x000000C4u  /* -> 0xFFD080C4                             */

/* Reset Manager. */
#define EMU68_RSTMGR_BASE        0xFFD05000u
#define EMU68_RSTMGR_MPUMODRST   0x00000010u  /* -> 0xFFD05010                            */
#define EMU68_MPUMODRST_CPU1     0x00000002u  /* core-#1 reset bit                        */
#define EMU68_RSTMGR_BRGMODRST   0x0000001Cu  /* -> 0xFFD0501C (bridge module reset)      */
#define EMU68_BRGMODRST_HPS2FPGA 0x00000001u

/* L3 interconnect (NIC-301) remap - expose the h2f window to the MPU. */
#define EMU68_L3REGS_BASE        0xFF800000u
#define EMU68_L3_REMAP_OFF       0x00000000u
#define EMU68_L3_REMAP_ENABLE    0x00000019u  /* bit0 mpuzero, bit3 h2f, bit4 lwh2f       */

#define EMU68_PL310_BASE            0xFFFEF000u
#define EMU68_PL310_PREFETCH_CTRL   0x00000F60u  /* Prefetch Control Register            */
#define EMU68_PL310_PF_DBL_LINEFILL (1u << 30)   /* double linefill enable               */
#define EMU68_PL310_PF_INSTR        (1u << 29)   /* instruction prefetch enable          */
#define EMU68_PL310_PF_DATA         (1u << 28)   /* data prefetch enable                 */
#endif /* !BIGMIG_DE25 -- DE10 addresses */

/* Default asset paths (overridable at the call site). */
#define EMU68_DEFAULT_IMG_PATH   "/media/fat/linux/Emu68.img"

const char *emu68_default_kick_path(void);
#define EMU68_DEFAULT_KICK_PATH  emu68_default_kick_path()

#define EMU68_STOP_SETTLE_US     20000u

#ifndef BIGMIG_DE25   /* DE10 address; on the DE25 every page below is in the contract block */
#define EMU68_HEALTH_PA           0x287F0000u
#define EMU68_BMAP_PA             (EMU68_HEALTH_PA + 0x28C0u)
#endif

#define EMU68_EXTROM_DESC_PA      (EMU68_HEALTH_PA + 0x5000u)
#define EMU68_EXTROM_DESC_MAGIC   0x58524D31u  /* 'XRM1'; mismatch => firmware does NOTHING */

#define EMU68_FEAT_DESC_PA        (EMU68_HEALTH_PA + 0x5100u)
#define EMU68_FEAT_DESC_MAGIC     0x46545231u  /* 'FTR1' */
#define EMU68_FEAT_OMMX_DECODE    0x1u         /* bit0: decode the OMMX/AMMX SIMD blocks          */
#define EMU68_FEAT_FPU_OFF        0x4u         /* bit2: present a 68EC020 with NO 68882 (Line-F)  */
#define EMU68_FEAT_CPU040         0x8u
#define EMU68_FEAT_CPU060         0x8000u      /* bit15: present a 68060+ (fw CPUMODEL_68060)     */
#define EMU68_FEAT_RTG_OFF        0x10u        /* bit4: ZZ9000 RTG board absent (not idle: absent) */
#define EMU68_FEAT_AHI_OFF        0x20u        /* bit5: bigmigAHI card absent -> mixer disconnected */
#define EMU68_FEAT_JITSTATS_OFF   0x40u
#define EMU68_FEAT_CHIP_COMPAT    0x80u
#define EMU68_FEAT_JIT_DEPTH_SHIFT 8
#define EMU68_FEAT_JIT_DEPTH_MASK  0xF00u
#define EMU68_FEAT_IPL_POLL_SHIFT  12
#define EMU68_FEAT_IPL_POLL_MASK   0x7000u
#define EMU68_FEAT_DBF_SLOWDOWN    0x00010000u
#define EMU68_FEAT_CHIP_SLOW_SHIFT 17
#define EMU68_FEAT_CHIP_SLOW_MASK  0x001E0000u
#define EMU68_FEAT_BLITWAIT        0x00200000u
#define EMU68_FEAT_BLITWAIT_RSVD   EMU68_FEAT_BLITWAIT
#define EMU68_FEAT_CCR_SCAN_SHIFT  22
#define EMU68_FEAT_CCR_SCAN_MASK   0x01C00000u
#define EMU68_FEAT_CACR_POLICY_SHIFT   25
#define EMU68_FEAT_CACR_POLICY_MASK    0x06000000u
#define EMU68_FEAT_NOCACHE_DEPTH_SHIFT 27
#define EMU68_FEAT_NOCACHE_DEPTH_MASK  0x78000000u
#define EMU68_FEAT_FP_RESIDENT_OFF     0x80000000u
/* the four wire codes, named where the shift is */
#define EMU68_CACR_IGNORE        0
#define EMU68_CACR_VERIFY        1
#define EMU68_CACR_VERIFY_DEPTH  2
#define EMU68_CACR_LITERAL       3

#define EMU68_FEAT_LIVE_MASK  ( EMU68_FEAT_JITSTATS_OFF      \
                              | EMU68_FEAT_JIT_DEPTH_MASK    \
                              | EMU68_FEAT_IPL_POLL_MASK     \
                              | EMU68_FEAT_DBF_SLOWDOWN      \
                              | EMU68_FEAT_CHIP_SLOW_MASK    \
                              | EMU68_FEAT_BLITWAIT          \
                              | EMU68_FEAT_CCR_SCAN_MASK     \
                              | EMU68_FEAT_CACR_POLICY_MASK  \
                              | EMU68_FEAT_NOCACHE_DEPTH_MASK )

#define EMU68_LIVE_REQ_PA          (EMU68_HEALTH_PA + 0x5140u)
#define EMU68_LIVE_ACK_PA          (EMU68_HEALTH_PA + 0x5144u)
#define EMU68_LIVE_RB_PA           (EMU68_HEALTH_PA + 0x5180u)
#define EMU68_LIVE_REQ_MAGIC       0x4C56u        /* 'LV' in [31:16] of the request word  */
#define EMU68_LIVE_ACK_MAGIC       0x4C41u        /* 'LA' in [31:16] of the ack word      */
#define EMU68_LIVE_RB_MAGIC        0x4C565231u    /* 'LVR1', readback word [0]            */
#define EMU68_LIVE_RB_GUEST_OVERRIDE 0x1u         /* readback [2] bit0                    */
#define EMU68_LIVE_RB_CACHE_OFF      0x2u         /* readback [2] bit1                    */
#define EMU68_LIVE_RB_TEMP_DEPTH     0x4u         /* readback [2] bit2                    */
#ifndef BIGMIG_DE25
#define EMU68_LIVE_RB_GMMU_LEVER     0x8u
#define EMU68_LIVE_RB_GMMU_ACTIVE    0x10u
#endif
#define EMU68_LIVE_ACK_TIMEOUT_MS  200u           /* the bound on the wait for the echo   */
#define EMU68_LIVE_ACK_POLL_US     1000u          /* one ack read per millisecond         */

#ifndef BIGMIG_DE25
#define EMU68_HOSTQ_REQ_PA          (EMU68_HEALTH_PA + 0x5160u)
#define EMU68_HOSTQ_REL_PA          (EMU68_HEALTH_PA + 0x5164u)
#define EMU68_HOSTQ_ACK_PA          (EMU68_HEALTH_PA + 0x5D20u)
#define EMU68_HOSTQ_DONE_PA         (EMU68_HEALTH_PA + 0x5D24u)
#define EMU68_HOSTQ_LEN_PA          (EMU68_HEALTH_PA + 0x5D28u)
#define EMU68_HOSTQ_PARKS_PA        (EMU68_HEALTH_PA + 0x5D2Cu)
#define EMU68_HOSTQ_CANCELS_PA      (EMU68_HEALTH_PA + 0x5D30u)
#define EMU68_HOSTQ_TIMEOUTS_PA     (EMU68_HEALTH_PA + 0x5D34u)
#define EMU68_HOSTQ_REQ_MAGIC       0x5150u        /* 'QP' */
#define EMU68_HOSTQ_REL_MAGIC       0x5152u        /* 'QR' */
#define EMU68_HOSTQ_ACK_MAGIC       0x5141u        /* 'QA' */
#define EMU68_HOSTQ_DONE_MAGIC      0x5144u        /* 'QD' */
#define EMU68_QUIESCE_ACK_TIMEOUT_MS  200u         /* the bound on the wait for QACK (= EMU68_LIVE_ACK_TIMEOUT_MS) */
#define EMU68_QUIESCE_POLL_US         1000u        /* one read per millisecond                                     */
#define EMU68_QUIESCE_LATE_MS         20u          /* after a cancel: how long to look for a park that came late    */
#define EMU68_QUIESCE_DONE_TIMEOUT_MS 50u          /* after the release: how long to wait for QDONE (log only)      */
#endif

#ifdef BIGMIG_DE25
#else
#endif
#define EMU68_FEAT2_LCNT_SHIFT     0
#define EMU68_FEAT2_LCNT_MASK      0xFu
#define EMU68_FEAT2_NO_BACKEDGE    0x10u
#define EMU68_FEAT2_BLTPACE_SHIFT  8
#define EMU68_FEAT2_BLTPACE_MASK   0xFFu          /* the field's width (placed at the shift) */
#define EMU68_BLTPACE_TUNED        0u
#define EMU68_BLTPACE_OFF          255u           /* no wait */
#define EMU68_BLTPACE_UNIT_NS      100u           /* codes 1..254 are this many ns each */
#define EMU68_FEAT2_DTREE_ON       0x10000u
#define EMU68_FEAT2_A3D_WAIT_EXACT 0x20000u
#ifdef BIGMIG_DE25
#define EMU68_FEAT2_A3D_FLIP_VSYNC 0x40000u
#define EMU68_FEAT2_PPC            0x100000u
#endif
#ifndef BIGMIG_DE25
#define EMU68_FEAT2_GUEST_MMU      0x80000u
#define EMU68_FEAT2_LIVE_MASK      (EMU68_FEAT2_LCNT_MASK | EMU68_FEAT2_NO_BACKEDGE | (EMU68_FEAT2_BLTPACE_MASK << EMU68_FEAT2_BLTPACE_SHIFT) | EMU68_FEAT2_A3D_WAIT_EXACT | EMU68_FEAT2_GUEST_MMU)
#else
#define EMU68_FEAT2_LIVE_MASK      (EMU68_FEAT2_LCNT_MASK | EMU68_FEAT2_NO_BACKEDGE | (EMU68_FEAT2_BLTPACE_MASK << EMU68_FEAT2_BLTPACE_SHIFT) | EMU68_FEAT2_A3D_WAIT_EXACT)
#endif
#define EMU68_LIVE_RB_LCNT_OFF     20u            /* readback word [5]: the LCNT in force */
#ifdef BIGMIG_DE25
#else
#endif
void emu68_set_features(int fpu_off, int ommx_on, int cpu_model,
                        int rtg_off, int ahi_off, int jitstats_off, int chip_compat,
                        int jit_depth, int dbf_slow, int chip_slow, int ccr_scan_idx,
                        int cacr_policy, int nocache_depth_idx, int blitwait, int lcnt, int fp_resident_off,
#ifdef BIGMIG_DE25
                        int blt_pace_code, int inloop_off, int dtree_on, int a3d_wait_exact, int a3d_flip_vsync,
                        int ppc_on);
#else
                        int blt_pace_code, int inloop_off, int dtree_on, int a3d_wait_exact, int guest_mmu);
#endif
uint32_t emu68_feats_word(void);
uint32_t emu68_feats2_word(void);

int  emu68_live_apply(void);
int  emu68_live_readback(uint32_t *feat, uint32_t *flags, uint32_t *lcnt);
#ifndef BIGMIG_DE25
int  emu68_core1_park(void);
void emu68_core1_release(void);
#endif

#define EMU68_A3D_STATS_PA         (EMU68_HEALTH_PA + 0x52B0u)
#define EMU68_A3D_STATS_MAGIC      0x41334431u    /* 'A3D1' */
#define EMU68_A3D_HCAP_UP          0x1u           /* caps bit 0: the 3D engine is running */
#define EMU68_A3D_HCAP_ONCALL      0x2u           /* caps bit 1: ONCALL is decoded (OMMX on) */
#define EMU68_A3D_WORDS            16u
typedef struct
{
	int      valid;          /* the magic was there: a firmware with the 3D engine wrote the block        */
	uint32_t caps;           /* word [1]                                                                    */
	uint32_t wait_exact;     /* word [2] bits 0-7: the wait mode IN FORCE (1 = EXACT)                       */
	uint32_t w[EMU68_A3D_WORDS];   /* every word, for the page's counters                                  */
} emu68_a3d_live_t;
int  emu68_a3d_readback(emu68_a3d_live_t *out);

int  emu68_reset_pending(void);
void emu68_reset_arm(void);

#ifndef BIGMIG_DE25   /* DE10 addresses (the DE25 wash covers the contract's regions instead) */
#define EMU68_WASH1_PA            0x28000000u  /* image + staging + health (8 MB)   */
#define EMU68_WASH1_LEN           0x00800000u
#define EMU68_WASH2_PA            0x28800000u  /* m68k Fast RAM window (9 MB)       */
#define EMU68_WASH2_LEN           0x00900000u
#define EMU68_WASH3_PA            0x3F700000u  /* ROM staging + kernel/JIT pool (9 MB) */
#define EMU68_WASH3_LEN           0x00900000u

#define EMU68_WASH_FULL_PA        0x28000000u
#define EMU68_WASH_FULL_LEN       0x18000000u  /* 384 MB: the whole Emu68 carveout */
#endif /* !BIGMIG_DE25 */
#define EMU68_HEALTH_RUN_MASK     0xFFFF0000u
#define EMU68_HEALTH_RUN_BE       0xB0080000u  /* prefix: JIT dispatching        */
#define EMU68_HEALTH_GATE_WAIT_BE 0xB0070001u  /* fw parked on chipset-alive     */
#define EMU68_HEALTH_PARKED_BE    0xB0070003u
#define EMU68_START_MAX_TRIES     10
#define EMU68_HEALTH_TIMEOUT_MS      4000u     /* per-try wait for 0xB008xxxx    */
#define EMU68_HEALTH_GATE_TIMEOUT_MS 16000u    /* fw's gate self-releases ~15 s  */
#define EMU68_RETRY_SETTLE_US     500000u      /* quiesce pause between tries    */

int emu68_smoke_check(void);

void emu68_wash_ddr(int full);
int  emu68_launch_active(void);

typedef void (*emu68_chipset_reset_fn)(int assert);
void emu68_set_chipset_reset_hook(emu68_chipset_reset_fn fn);
int emu68_load_and_start(const char *img_path, const char *kick_path);

int emu68_stop(void);

int emu68_is_started(void);

int emu68_staged_kick_matches(const char *kick_path);

void emu68_seam_forget(void);

int emu68_wait_parked(unsigned timeout_ms);
int emu68_restage_kick(const char *kick_path);

#define EMU68_JITMODE_COUNT 6      /* 0 Default, 1 No cache, 2 Verify, 3, 4 (unreachable), 5 Soft */
void emu68_set_jit_mode(int mode);

void emu68_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void emu68_log_next_attempt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef BIGMIG_DE25
/* ---- DE25 only (Ruben Aparicio (@raparici)) ----------------------------------------------------
 * The DE10 kept its health poll private (static emu68_wait_healthy(attempt)); on the DE25 it is
 * part of the API so a caller (or a test) can re-poll a launch the loader already released.
 * Polls the contract's HEALTH word (big-endian) every 10 ms for at most timeout_ms, logging every
 * stage word it sees, the park beacon if HEALTH says parked, and the tail of Emu68's log ring.
 * Returns 0 = the JIT is dispatching (BM25_HS_DISPATCH), -1 = parked / stopped / timed out /
 * the window could not be mapped. Does NOT stop the core on failure; emu68_load_and_start does. */
int emu68_wait_healthy(unsigned timeout_ms);
void emu68_watch_poll(void);
void emu68_de25_board_info_poll(void);
#endif
#ifdef __cplusplus
}
#endif

#endif /* EMU68_LOADER_H */
