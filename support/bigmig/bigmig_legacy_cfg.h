/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the frozen layouts of the older configuration files, read once to migrate them. */

#ifndef __BIGMIG_LEGACY_CFG_H__
#define __BIGMIG_LEGACY_CFG_H__

#include <stdint.h>

typedef struct { unsigned char lores, hires; }   bigmig_lg_filterTYPE;
typedef struct { unsigned char speed, drives; }  bigmig_lg_floppyTYPE;
typedef struct { unsigned char cfg, reserved; char filename[1024]; } bigmig_lg_hardfileTYPE;

typedef struct
{
	char                   id[8];            /* "MNMGCFG0" */
	unsigned short         version;
	unsigned short         ext_cfg2;
	char                   kickstart[992];
	char                   label[32];
	unsigned short         ext_cfg;
	unsigned char          memory;
	unsigned char          chipset;
	bigmig_lg_floppyTYPE   floppy;
	unsigned char          disable_ar3;
	unsigned char          ide_cfg;
	unsigned char          scanlines;
	unsigned char          audio;
	bigmig_lg_hardfileTYPE hardfile[4];
	unsigned char          cpu;
	unsigned char          autofire;
	char                   info[64];
	bigmig_lg_hardfileTYPE cd32_drive;       /* dropped: BigMig has no CD32 */
	bigmig_lg_hardfileTYPE cdtv_drive;       /* dropped: BigMig has no CDTV */
	uint8_t                a2065_mode;       /* dropped: BigMig has no A2065 */
	uint8_t                a2065_pad;
	/* ── the BigMig tail, as it was appended ── */
	char                   floppy_path[4][1024];
	unsigned char          jit_cache_off;
	unsigned char          fpu_off;
	unsigned char          ommx_on;
	unsigned char          zznet_on;
	unsigned char          cpu_model;
	unsigned char          rtg_off;
	unsigned char          ahi_off;
	unsigned char          jitstats_off;
	unsigned char          dcache_off;
	unsigned char          chip_compat;
	unsigned char          jit_depth;
	unsigned char          cfg_reserved1;
} bigmig_legacy_cfgTYPE;

#define BIGMIG_LG_SIZE_CURRENT    11378  /* the last legacy layout: WITH a2065_mode + pad     */
#define BIGMIG_LG_SIZE_NOA2065    11376  /* what every card had before the 20260912 merge     */
#define BIGMIG_LG_SIZE_WITHDCACHE 11374
#define BIGMIG_LG_SIZE_WITHZZNET  11370  /* + zznet_on/cpu_model, before the board switches   */
#define BIGMIG_LG_SIZE_WITHFEAT   11368  /* + fpu_off/ommx_on, before zznet_on                */
#define BIGMIG_LG_SIZE_NOFEAT     11366  /* jit_cache_off + one pad, before fpu_off (08-08..17)*/
#define BIGMIG_LG_SIZE_PREMERGE_NOJIT 9312
#define BIGMIG_LG_SIZE_PREMERGE_ODD   9313
#define BIGMIG_LG_SIZE_PREMERGE_FULL  9314
#define BIGMIG_LG_SIZE_STOCK_NOA2065  7268
#define BIGMIG_LG_SIZE_STOCK          7270
/* Two ancient stock sizes upstream's own loader still accepts. */
#define BIGMIG_LG_SIZE_NOFLOPPY       5216
#define BIGMIG_LG_SIZE_ANCIENT        5152

#endif
