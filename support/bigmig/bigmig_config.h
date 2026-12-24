/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the machine configuration format and its API. */

#ifndef __BIGMIG_CONFIG_H__
#define __BIGMIG_CONFIG_H__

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
#define BIGMIG_CFG_VERSION 15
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
#else
	unsigned char     a3d_flip_vsync;
	unsigned char     guest_mmu;
#endif
#ifdef BIGMIG_DE25
	unsigned char     tail_pad[2];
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

#ifndef BIGMIG_DE25
#define BIGMIG_EXTCFG_TURBO_BLIT 0x01000000u
static inline int bigmig_turbo_blit_on(unsigned int ext_cfg) { return !(ext_cfg & BIGMIG_EXTCFG_TURBO_BLIT); }
#endif

#endif
