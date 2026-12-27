/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the machine configuration format and its API. */

#ifndef __BIGMIG_CONFIG_H__
#define __BIGMIG_CONFIG_H__

#ifdef BIGMIG_DE25
#define BM_OSD_VAL(de10, de25) de25
#else
#define BM_OSD_VAL(de10, de25) de10
#endif

#include <stdint.h>
#include "../../file_io.h"
#include "../../ide.h"
#include "bigmig_zznet_mode.h"   /* zznet_on's values (the ZZ9000 Network modes) and their canon, for the normaliser */

#define BIGMIG_CHIPSET_TURBO   1
#define BIGMIG_CHIPSET_NTSC    2
#define BIGMIG_CHIPSET_A1000   4
#define BIGMIG_CHIPSET_ECS     8
#define BIGMIG_CHIPSET_AGA     16
#define BIGMIG_CHIPSET_CDTV    32   /* BigMig has no CDTV; cleared on the wire, see ConfigChipset */

#define BIGMIG_FLOPPY1X  0
#define BIGMIG_FLOPPY2X  1

#define BIGMIG_CPU_EMU68        0x40
#define BIGMIG_CPU_EMU68_LEGACY 0x20

#ifdef BIGMIG_DE25
#define BIGMIG_EMU68_NAME "Emu68-64"
#define BIGMIG_FAST_TOTAL_MSG "320M"

#endif
extern const char *bigmig_memory_chip_msg[];
extern const char *bigmig_memory_slow_msg[];
extern const char *bigmig_memory_fast_msg[];
extern const char *bigmig_chipset_msg[];
/* Display name for the cpu byte incl. the Emu68-A9 case. */
const char* bigmig_cpu_name(unsigned char cpu);

typedef struct
{
	unsigned char speed;
	unsigned char drives;
} bigmig_floppyTYPE;

typedef struct
{
	unsigned char cfg;          /* 0 = disabled, 1 = HDD, 2 = CD image */
	unsigned char reserved;
	char          filename[1024];
} bigmig_hardfileTYPE;

#define BIGMIG_CFG_ID       "BIGMIGC1"   /* 8 bytes, no NUL - deliberately NOT "MNMGCFG0" */
#ifdef BIGMIG_DE25
#define BIGMIG_CFG_VERSION 17   /* 17: ppc_on, the Emu68 page's " PPC" row (0 = OFF, the default), the last byte:
                                   the DE25 has no tail_pad left.  16 is the DE10's (guest_mmu), reserved here (forced 0); 15 is
                                   a3d_flip_vsync, the main page's " 3D VSync" row.  bigmig_cfg_migrate() zeroes each byte for
                                   every older file, and a DE10 Main reads a v17 file as "newer", reading the fields it knows. */
#else
#define BIGMIG_CFG_VERSION 16
#endif

typedef struct
{
	/* ---- envelope: 16 bytes, never moves ---- */
	char              id[8];        /* BIGMIG_CFG_ID */
	uint16_t          version;      /* BIGMIG_CFG_VERSION */
	uint16_t          len;          /* bytes written == sizeof(bigmig_configTYPE) at write time */
	uint32_t          env_reserved; /* 0; keeps the envelope 16 bytes and 4-aligned */

	char              kickstart[992];
	char              label[32];
	char              info[64];
	uint32_t          ext_cfg;      /* ONE 32-bit word (upstream splits it into two shorts) */
	unsigned char     memory;
	unsigned char     chipset;
	bigmig_floppyTYPE floppy;
	unsigned char     ide_cfg;
	unsigned char     scanlines;
	unsigned char     audio;
	unsigned char     cpu;
	unsigned char     autofire;
	bigmig_hardfileTYPE hardfile[4];
	char              floppy_path[4][1024];

	/* ---- the accelerator, one byte per OSD switch ---- */
	unsigned char     jit_cache_off;
	unsigned char     fpu_off;        /* 0 = the 68882 is present */
	unsigned char     ommx_on;
	unsigned char     zznet_on;
	unsigned char     cpu_model;      /* 0 = 68EC020, 1 = 68040, 2 = 68060+ */
	unsigned char     rtg_off;        /* 0 = the ZZ9000 RTG is present */
	unsigned char     ahi_off;        /* 0 = the bigmigAHI card is present */
	unsigned char     jitstats_off;
	unsigned char     dcache_off;
	unsigned char     chip_compat;    /* 0 = the fast C8 chip window; 1 = ~68000 cadence */
	unsigned char     jit_depth;      /* packed: low nibble = depth idx, high = IPL poll idx */
	unsigned char     host_speed;
	unsigned char     dbf_slow;
	unsigned char     chip_slow;
	unsigned char     ccr_scan_idx;
	unsigned char     cacr_policy;
	unsigned char     nocache_depth_idx;
	unsigned char     blitwait;
	unsigned char     lcnt;
	unsigned char     fp_resident_off;    /* 0 = FP math resident kept armed (as before); OSD "FPU Resident" */
	unsigned char     blt_pace;
	unsigned char     inloop_off;
	unsigned char     dtree_on;
	unsigned char     a3d_wait_exact;
#ifdef BIGMIG_DE25
	unsigned char     a3d_flip_vsync;
	unsigned char     guest_mmu;
	/* DE25 (Ruben Aparicio (@raparici)): the Emu68 page's " PPC" row: whether Emu68 runs its PowerPC on cpu3.
	   0 = OFF (Default), what every older file reads; 1 = ON.  Wire: feats2 bit 20 (EMU68_FEAT2_PPC), not live:
	   the bootarg bm25_cpu3=ppc at the next launch, so a change arms the Reset row; only an Emu68 image built with
	   BM25_PPC=1 honours it.  While it is on, the 3D engine shares cpu2 with the M68K and the M68K's JIT cache is
	   halved.  bigmig_cfg_normalise() maps anything but an explicit 1 to 0. */
	unsigned char     ppc_on;             /* v17: 0 = PPC OFF (Default), 1 = ON */
#else
	unsigned char     a3d_flip_vsync;
	unsigned char     guest_mmu;
#endif
#ifdef BIGMIG_DE25
	/* No tail_pad on the DE25: ppc_on is the last member, and the static_assert in bigmig_config.cpp checks it
	   instead.  The next field grows the struct (by 4). */
#else
	unsigned char     tail_pad[1];
#endif
} bigmig_configTYPE;

extern bigmig_configTYPE bigmig_config;

#define BIGMIG_GUEST_REQ_NOCACHE_DEPTH 2u
#define BIGMIG_GUEST_REQ_UNSET   0u
#define BIGMIG_GUEST_REQ_IGNORE  1u
#define BIGMIG_GUEST_REQ_ACCEPT  2u
static inline int bigmig_guest_req_accept(unsigned char cacr_policy_byte)
{
	return cacr_policy_byte != BIGMIG_GUEST_REQ_IGNORE;
}
static inline unsigned char bigmig_guest_req_store(int accept)
{
	return (unsigned char)(accept ? BIGMIG_GUEST_REQ_ACCEPT : BIGMIG_GUEST_REQ_IGNORE);
}

#define BIGMIG_JITCACHE_CODE_COUNT 7
#define BIGMIG_JITCACHE_HARD       6
static inline unsigned char bigmig_jitcache_canon(unsigned char code)
{
	/* no `& 7` first: a junk byte must land on Normal, not alias into 1 (No cache) or 6 (Hard) */
	return (code == 5u || code >= BIGMIG_JITCACHE_CODE_COUNT) ? 0u : code;
}
static inline int bigmig_jitcache_fw_mode(unsigned char code)
{
	code = bigmig_jitcache_canon(code);
	return code == 0u ? 5 : (code == BIGMIG_JITCACHE_HARD ? 0 : (int)code);
}

#define BIGMIG_LCNT_DEFAULT 8u
static inline unsigned char bigmig_lcnt_canon(unsigned char lcnt_byte)
{
	return lcnt_byte <= 15u ? lcnt_byte : 0u;
}
static inline unsigned bigmig_lcnt_eff(unsigned char lcnt_byte)
{
	const unsigned char v = bigmig_lcnt_canon(lcnt_byte);
	return v ? (unsigned)v : BIGMIG_LCNT_DEFAULT;
}
static inline unsigned char bigmig_lcnt_store(unsigned lcnt_value)
{
	return (unsigned char)((lcnt_value == BIGMIG_LCNT_DEFAULT || lcnt_value > 15u) ? 0u : lcnt_value);
}

#define BIGMIG_BLT_PACE_COUNT 13
static inline unsigned char bigmig_blt_pace_canon(unsigned char idx)
{
	return idx < BIGMIG_BLT_PACE_COUNT ? idx : 0u;      /* junk -> Tuned (Default), never Off */
}

static inline unsigned char bigmig_scanlines_canon(unsigned char s)
{
	return (unsigned char)(s & ~7u);
}

/* 1 when the loaded config predates floppy_path[] - only then may bigmig_df0.txt be consulted. */
extern int bigmig_cfg_legacy_floppy;

void bigmig_feats_publish(void);

int  bigmig_cfg_save(int num);
int  bigmig_cfg_load(int num, char reload_kick = 1);
const char* bigmig_get_cfg_info(int num, int label);
void bigmig_cfg_mount_floppies(void);

void bigmig_reset();
void bigmig_reset_released(uint16_t map);
void bigmig_set_kickstart(const char *name);
void bigmig_set_extrom(const char *name);
const char* bigmig_get_extrom();

void bigmig_set_adjust(char n);
char bigmig_get_adjust();
void bigmig_adjust_vsize(char force);

void bigmig_ConfigVideo(unsigned char scanlines);
void bigmig_ConfigAudio(unsigned char audio);
void bigmig_ConfigMemory(unsigned char memory);
void bigmig_ConfigCPU(unsigned char cpu);
void bigmig_ConfigChipset(void);
void bigmig_ConfigFloppy(unsigned char drives, unsigned char speed);
void bigmig_ConfigAutofire(unsigned char autofire, unsigned char mask);

void bigmig_set_extcfg(unsigned int ext_cfg);
unsigned int bigmig_get_extcfg();

#define BIGMIG_EXTCFG_TURBO_BLIT 0x01000000u
static inline int bigmig_turbo_blit_on(unsigned int ext_cfg) { return !(ext_cfg & BIGMIG_EXTCFG_TURBO_BLIT); }
#ifdef BIGMIG_DE25
#define BIGMIG_EXTCFG_TURBO_BLIT_OFF BIGMIG_EXTCFG_TURBO_BLIT
/* THE ONE MAPPING of the stored ext_cfg to the core's status[63:32]: bit 24 inverted (status[56] = 1 = Turbo = the
   config's OFF bit clear), every other bit as stored.  bigmig_set_extcfg() is its only caller, so the push at start
   (ApplyConfiguration) and every OSD toggle go through it. */
/* DE25 (Ruben Aparicio (@raparici)): ext_cfg bits 25-26 = the Audio & Video page's "Zero Lag" row, Main-only:
   0 Off (what every older or zeroed cfg holds), 3 Line Fit (shown "Genlock"), only on a core that reports it
   (UIO_SET_VIDEO answer bit 2), else it acts as Off and stays stored, as it does while MiSTer.ini decides by
   itself.  1 and 2 load as Off.  Only a confirmed value is stored.  Never on the wire: bigmig_extcfg_wire() clears
   them, and the row reaches the core only as UIO_SET_VIDEO word 0 bit 13, behind Main's confirmation. */
#define BIGMIG_EXTCFG_ZEROLAG_MASK  0x06000000u
#define BIGMIG_EXTCFG_ZEROLAG_SHIFT 25
static inline int bigmig_zerolag_stored(unsigned int ext_cfg)
{
	return (int)((ext_cfg & BIGMIG_EXTCFG_ZEROLAG_MASK) >> BIGMIG_EXTCFG_ZEROLAG_SHIFT);
}
static inline unsigned int bigmig_extcfg_wire(unsigned int ext_cfg)
{
	return (ext_cfg ^ BIGMIG_EXTCFG_TURBO_BLIT_OFF) & ~BIGMIG_EXTCFG_ZEROLAG_MASK;
}
#endif

#endif
