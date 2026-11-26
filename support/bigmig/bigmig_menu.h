/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the OSD tables, help pages and row helpers. */

#ifndef __BIGMIG_MENU_H__
#define __BIGMIG_MENU_H__

#include "bigmig_config.h"

/* ---- the OSD tables BigMig's pages index ---- */
extern const char *config_emu68_mode_msg[];
extern const char *config_jit_mode_msg[BIGMIG_JITCACHE_CODE_COUNT];   /* indexed by the CODE; a missing/extra entry fails to compile */
extern const char *config_jit_depth_msg[];
extern const unsigned short config_jit_depth_val[];
extern const char *config_ipl_poll_msg[];
extern const unsigned short config_ipl_poll_val[];
extern const char *config_chip_slow_msg[];
extern const char *config_ccrd_msg[];
#define EMU68_MODE_COUNT 3
#define JIT_DEPTH_COUNT  13
#define IPL_POLL_COUNT   6
#define CHIP_SLOW_COUNT  9
#define CCR_SCAN_COUNT   8
extern const unsigned short config_ccrd_val[CCR_SCAN_COUNT];
extern const char *config_blt_pace_msg[];
extern const unsigned char config_blt_pace_code[];
unsigned bigmig_blt_pace_wire(unsigned char idx);
#define GUEST_REQ_COUNT 2
extern const char *config_guest_req_msg[GUEST_REQ_COUNT];
#define A3D_WAIT_COUNT 2
extern const char *config_a3d_wait_msg[];
int bigmig_a3d_present(void);
void bigmig_a3d_wait_value(char *buf, unsigned size);
#ifdef BIGMIG_DE25
extern const char *config_a3d_vsync_msg[];
void bigmig_a3d_vsync_value(char *buf, unsigned size);
#endif
#ifndef BIGMIG_DE25
#define GMMU_COUNT 2
extern const char *config_gmmu_msg[];
void bigmig_gmmu_value(char *buf, unsigned size);
#endif
#define LCNT_COUNT 4
extern const char *config_lcnt_msg[];
extern const unsigned char config_lcnt_val[];
unsigned bigmig_jit_depth_widx_of(unsigned depth);

typedef struct
{
	unsigned char depth_idx;   /* low nibble of bigmig_config.jit_depth  -> config_jit_depth_msg[] */
	unsigned char poll_idx;    /* high nibble of bigmig_config.jit_depth -> config_ipl_poll_msg[]  */
	unsigned char jit_cache;
	unsigned char chip_slow;
	unsigned char dbf_slow;    /* bigmig_config.dbf_slow: 0/1                                     */
	unsigned char ccr_idx;     /* bigmig_config.ccr_scan_idx -> config_ccrd_msg[] (0 = scan 20)    */
	unsigned char guest_req;
	unsigned char blt_pace;
	unsigned char inloop_off;
	unsigned char lcnt;        /* the LCNT VALUE, bigmig_lcnt_eff(bigmig_config.lcnt): 1..15, never 0 */
} bigmig_jit_preset_t;

#define JIT_PRESET_COUNT   4   /* MAX SPEED (Ignore), MAX SPEED AUTO (Accept), ECS LEGACY COMPAT, CUSTOM */
#define JIT_PRESET_CUSTOM  (JIT_PRESET_COUNT - 1)
extern const char *config_jit_preset_msg[];               /* JIT_PRESET_COUNT names, CUSTOM last */
extern const char *config_jit_preset_short_msg[];         /* JIT_PRESET_COUNT, parallel          */
typedef struct
{
	unsigned short depth;      /* a DEPTH VALUE (256, 14, ...) -> bigmig_jit_depth_widx_of()      */
	unsigned char  poll_idx, jit_cache, chip_slow, dbf_slow, ccr_idx, guest_req;
	unsigned char  blt_pace, inloop_off, lcnt, lcnt_lo, lcnt_hi;
} bigmig_jit_preset_spec_t;
extern const bigmig_jit_preset_spec_t config_jit_preset_spec[]; /* JIT_PRESET_CUSTOM rows        */
const bigmig_jit_preset_t *bigmig_jit_preset_row(int idx);      /* the spec row, index resolved   */
int  bigmig_jit_preset_lcnt_ok(int idx, unsigned lcnt);
int      bigmig_lcnt_offered(int preset, unsigned v);
unsigned bigmig_lcnt_next(unsigned cur, int preset);
int  bigmig_jit_preset_idx(void);
int  bigmig_jit_preset_idx_of(const bigmig_jit_preset_t *p);
void bigmig_jit_preset_apply(int idx);

typedef struct
{
	bigmig_jit_preset_t set;
	unsigned char eff_cache;
	unsigned char jitstats_off;
	unsigned char blitwait;          /* FEAT bit21, in force                                    */
	unsigned char cacr_policy;       /* FEAT bits 25-26, in force (a wire code)                 */
	unsigned char nocache_widx;      /* FEAT bits 27-30, in force (a WIRE index; not shown)     */
	unsigned char temp_depth_idx;    /* the depth in force while flags & TEMP_DEPTH             */
	unsigned char lcnt;
	unsigned      flags;
	int           valid;
} bigmig_jit_live_t;
void bigmig_jit_live(bigmig_jit_live_t *out);
void bigmig_jit_cfg_set(bigmig_jit_preset_t *s);
const char *bigmig_live_verdict(int ack);
void bigmig_jit_custom_capture(void);
int  bigmig_jit_custom_valid(void);
int  bigmig_jit_sel_disp(void);        /* the Preset row index to DISPLAY (selection or derived) */
void bigmig_jit_sel_set(int idx);      /* remember an explicit preset selection from the cycle */
const char *bigmig_jit_preset_short(int idx);       /* "(COMPAT L1)" etc., for the Emu68-A9 row suffix */
const char *bigmig_jit_preset_short_name(int idx);  /* "COMPAT L1" bare, for the Preset row's tagged form */
extern const unsigned char config_jit_depth_order[JIT_DEPTH_COUNT];
static inline int emu68_mode_idx(int m) { return (m >= 0 && m < EMU68_MODE_COUNT) ? m : 0; }

extern const char bigmig_helptext_drives[];
extern const char bigmig_helptext_system[];
extern const char bigmig_helptext_emu68[];
extern const char bigmig_helptext_jit[];
extern const char bigmig_helptext_3dgpu[];
#ifdef BIGMIG_DE25
extern const char bigmig_helptext_3dvsync[];
extern const char bigmig_helptext_3dx2[];     /* the 3Dx2 GPU page's own ticker, and its main-page row's (BigMig-DE25 3dx2) */
#endif

int bigmig_is_cd_image(const char *name);

#endif
