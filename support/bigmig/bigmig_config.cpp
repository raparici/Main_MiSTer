/*
    Main_MiSTer support/minimig/minimig_config.cpp: Alexey Melnikov (Sorgelig) and the MiSTer contributors
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the machine configuration in its own file format: load, save, migrate, apply, reset. */

#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <dirent.h>

#include "../../hardware.h"
#include "../../file_io.h"
#include "../../menu.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "../../input.h"
#include "../../cfg.h"
#include "../../ide.h"
#include "../minimig/minimig_fdd.h"      /* df[] + InsertFloppy: the ADF driver, used AS-IS */
#include "emu68_amp.h"
#include "emu68_loader.h"
#include "bigmig.h"
#include "bigmig_legacy_cfg.h"
#include "bigmig_menu.h"
#ifdef BIGMIG_DE25
#include "../../de25/de25_zerolag.h"   /* the Zero Lag row (OFF / Genlock) */
#endif

static_assert(sizeof(bigmig_legacy_cfgTYPE) == BIGMIG_LG_SIZE_CURRENT,
              "the frozen legacy layout must stay exactly what the cards hold");
static_assert(offsetof(bigmig_legacy_cfgTYPE, a2065_mode)  == 7268, "legacy a2065_mode offset");
static_assert(offsetof(bigmig_legacy_cfgTYPE, floppy_path) == 7270, "legacy floppy_path offset");
static_assert(offsetof(bigmig_legacy_cfgTYPE, cd32_drive)  == BIGMIG_LG_SIZE_NOFLOPPY,
              "the older layouts put floppy_path exactly where cd32_drive now starts");
static_assert(offsetof(bigmig_legacy_cfgTYPE, jit_cache_off) == 11366, "legacy tail base");
static_assert(offsetof(bigmig_legacy_cfgTYPE, jit_depth)     == 11376, "legacy tail end");
static_assert(BIGMIG_LG_SIZE_NOA2065 == BIGMIG_LG_SIZE_CURRENT - 2,
              "the pre-a2065 relocation is a 2-byte shift; it is computed, but pin it anyway");

static_assert(sizeof(bigmig_configTYPE) <= 65535, "len is uint16_t");
static_assert(offsetof(bigmig_configTYPE, id) == 0 &&
              offsetof(bigmig_configTYPE, kickstart) == 16,
              "the self-describing envelope is the first 16 bytes and never moves");
#ifdef BIGMIG_DE25
/* the DE25 has no tail_pad left: ppc_on is its last member */
static_assert(sizeof(bigmig_configTYPE) ==
              offsetof(bigmig_configTYPE, ppc_on) + sizeof(((bigmig_configTYPE *)0)->ppc_on),
              "bigmig_configTYPE must have NO anonymous trailing pad: an anonymous pad is what "
              "let upstream's a2065_mode insertion shift the whole BigMig tail in silence");
static_assert(sizeof(bigmig_configTYPE) == 9344, "BIGMIG-CONTRACT.md: sizeof stays 9344 on both targets");
#else
static_assert(sizeof(bigmig_configTYPE) ==
              offsetof(bigmig_configTYPE, tail_pad) + sizeof(((bigmig_configTYPE *)0)->tail_pad),
              "bigmig_configTYPE must have NO anonymous trailing pad: an anonymous pad is what "
              "let upstream's a2065_mode insertion shift the whole BigMig tail in silence");
#endif
static_assert(sizeof(BIGMIG_CFG_ID) - 1 == sizeof(((bigmig_configTYPE *)0)->id),
              "the magic must fill id[] exactly (no NUL written, none expected)");

const char *bigmig_memory_chip_msg[] = { "512K", "1M",   "1.5M", "2M" };
const char *bigmig_memory_slow_msg[] = { "none", "512K", "1M",   "1.5M" };
#ifdef BIGMIG_DE25
#else
#endif
#ifdef BIGMIG_DE25
const char *bigmig_memory_fast_msg[] = { "none", "2M", "4M", "8M", BIGMIG_FAST_TOTAL_MSG, BIGMIG_FAST_TOTAL_MSG, BIGMIG_FAST_TOTAL_MSG, BIGMIG_FAST_TOTAL_MSG };
#else
const char *bigmig_memory_fast_msg[] = { "none", "2M", "4M", "8M", "264M", "264M", "264M", "264M" };
#endif
const char *bigmig_chipset_msg[] = { "OCS-A2000", "OCS-A1000", "ECS", "---", "---", "---", "AGA", "---" };
static const char *bigmig_softcpu_msg[] = { "68000", "68010", "-----", "68020" };

const char* bigmig_cpu_name(unsigned char cpu)
{
#ifdef BIGMIG_DE25
	return (cpu & BIGMIG_CPU_EMU68) ? BIGMIG_EMU68_NAME : bigmig_softcpu_msg[cpu & 0x03];
#else
	return (cpu & BIGMIG_CPU_EMU68) ? "Emu68-A9" : bigmig_softcpu_msg[cpu & 0x03];
#endif
}

const char *bigmig_video_type_label(int rtg)
{
	return rtg ? "RTG" : bigmig_chipset_msg[(bigmig_config.chipset >> 2) & 7];
}

const char *bigmig_video_mode_tag(int rtg)
{
	if (rtg) return "RTG";
	if (bigmig_config.chipset & BIGMIG_CHIPSET_AGA) return "AGA";
	if (bigmig_config.chipset & BIGMIG_CHIPSET_ECS) return "ECS";
	return "OCS";
}

bigmig_configTYPE bigmig_config = { };
static unsigned char romkey[3072];

static void SendFileV2(fileTYPE* file, unsigned char* key, int keysize, int address, int size)
{
	static uint8_t buf[512];
	unsigned int keyidx = 0;
	printf("File size: %dkB\n", size >> 1);
	printf("[");
	if (keysize)
	{
		// read header
		FileReadAdv(file, buf, 0xb);
	}

	for (int i = 0; i<size; i++)
	{
		if (!(i & 31)) printf("*");
		FileReadAdv(file, buf, 512);

		if (keysize)
		{
			// decrypt ROM
			for (int j = 0; j<512; j++)
			{
				buf[j] ^= key[keyidx++];
				if ((int)keyidx >= keysize) keyidx -= keysize;
			}
		}
		EnableIO();
		unsigned int adr = address + i * 512;
		spi8(UIO_MM2_WR);
		spi8(adr & 0xff); adr = adr >> 8;
		spi8(adr & 0xff); adr = adr >> 8;
		spi8(adr & 0xff); adr = adr >> 8;
		spi8(adr & 0xff); adr = adr >> 8;
		for (int j = 0; j<512; j = j + 4)
		{
			spi8(buf[j + 0]);
			spi8(buf[j + 1]);
			spi8(buf[j + 2]);
			spi8(buf[j + 3]);
		}
		DisableIO();
	}

	printf("]\n");
}

static void WashChipRAM(void)
{
	unsigned int chip_bytes = (((unsigned int)bigmig_config.memory & 0x03) + 1) * 512 * 1024;
	printf("chip RAM wash: zeroing %u KB (SDRAM) via MM2\n", chip_bytes >> 10);
	emu68_log("chip RAM wash: zeroing %u KB via MM2", chip_bytes >> 10);
	static const unsigned int slow_tab[4] = { 0, 512*1024, 1024*1024, 1536*1024 };
	unsigned int slow_bytes = slow_tab[(bigmig_config.memory >> 2) & 0x03];
	for (unsigned int adr = 0; adr < chip_bytes + slow_bytes; adr += 512)
	{
		/* chip at $000000; slow (if configured) at $C00000 - both SDRAM-backed */
		unsigned int a = (adr < chip_bytes) ? adr : (0xC00000 + (adr - chip_bytes));
		EnableIO();
		spi8(UIO_MM2_WR);
		spi8(a & 0xff); a >>= 8;
		spi8(a & 0xff); a >>= 8;
		spi8(a & 0xff); a >>= 8;
		spi8(a & 0xff);
		for (int j = 0; j < 512; j += 4) { spi8(0); spi8(0); spi8(0); spi8(0); }
		DisableIO();
	}
}

const char* bigmig_get_extrom()
{
	const size_t cap = sizeof(bigmig_config.kickstart);
	size_t kicklen = strnlen(bigmig_config.kickstart, cap);
	if (kicklen + 1 >= cap) return "";
	return &bigmig_config.kickstart[kicklen + 1];
}

static void SendBufferV2(const uint8_t *buf, int address, int size_bytes)
{
	int sectors = size_bytes / 512;
	printf("Upload %dkB -> 0x%08x [", size_bytes >> 10, address);
	for (int i = 0; i < sectors; i++)
	{
		if (!(i & 31)) printf("*");
		EnableIO();
		unsigned int adr = address + i * 512;
		spi8(UIO_MM2_WR);
		spi8(adr & 0xff); adr >>= 8;
		spi8(adr & 0xff); adr >>= 8;
		spi8(adr & 0xff); adr >>= 8;
		spi8(adr & 0xff); adr >>= 8;
		const uint8_t *p = buf + i * 512;
		for (int j = 0; j < 512; j += 4)
		{
			spi8(p[j + 0]);
			spi8(p[j + 1]);
			spi8(p[j + 2]);
			spi8(p[j + 3]);
		}
		DisableIO();
	}
	printf("]\n");
}

static bool LoadRomSlot(const char *path, uint8_t *dst512k)
{
	fileTYPE file = {};
	if (!FileOpen(&file, path)) {
		printf("Ext-ROM open failed: %s\n", path);
		return false;
	}
	int sz = file.size;
	if (sz == 0x80000) {
		FileReadAdv(&file, dst512k, 0x80000);
	} else if (sz == 0x40000) {
		FileReadAdv(&file, dst512k, 0x40000);
		memcpy(dst512k + 0x40000, dst512k, 0x40000);
	} else {
		printf("Unsupported ROM size %d for slot upload\n", sz);
		FileClose(&file);
		return false;
	}
	FileClose(&file);
	return true;
}

static char UploadKickstartWithExtRom(const char *kick_path, const char *extrom_path)
{
	bigmig_BootPrint("Loading Kickstart + Ext.ROM:");
	bigmig_BootPrint(kick_path);
	bigmig_BootPrint(extrom_path);

	static uint8_t img[0x100000];
	memset(img, 0, sizeof(img));

	if (!LoadRomSlot(extrom_path, img)) return 0;
	if (!LoadRomSlot(kick_path,   img + 0x80000)) return 0;

	EnableIO();
	spi8(UIO_MM2_WR);
	for (int i = 0; i < 8; i++) spi8(0);
	for (int i = 0; i < 4; i++) spi8(1);
	DisableIO();

	SendBufferV2(img,           0xe00000, 0x80000);
	SendBufferV2(img + 0x80000, 0xf80000, 0x80000);
	return 1;
}

static char UploadKickstart(char *name)
{
	fileTYPE file = {};
	int keysize = 0;

	bigmig_BootPrint("Checking for Amiga Forever key file:");
	if (FileOpen(&file, user_io_make_filepath(HomeDir(), "ROM.KEY")) || FileOpen(&file, "ROM.KEY")) {
		keysize = file.size;
		if (file.size<sizeof(romkey))
		{
			FileReadAdv(&file, romkey, keysize);
			bigmig_BootPrint("Loaded Amiga Forever key file");
		}
		else
		{
			bigmig_BootPrint("Amiga Forever keyfile is too large!");
		}
		FileClose(&file);
	}
	bigmig_BootPrint("Loading file: ");
	bigmig_BootPrint(name);

	if (FileOpen(&file, name))
	{
		// discard from possible residents
		EnableIO();
		spi8(UIO_MM2_WR);
		for (int i = 0; i < 8; i++) spi8(0);
		for (int i = 0; i < 4; i++) spi8(1);
		DisableIO();

		if (file.size == 0x100000) {
			// 1MB Kickstart ROM
			bigmig_BootPrint("Uploading 1MB Kickstart ...");
			SendFileV2(&file, NULL, 0, 0xe00000, file.size >> 10);
			SendFileV2(&file, NULL, 0, 0xf80000, file.size >> 10);
			FileClose(&file);
			return(1);
		}
		else if ((file.size == 8203) && keysize) {
			// Cloanto encrypted A1000 boot ROM
			bigmig_BootPrint("Uploading encrypted A1000 boot ROM");
			SendFileV2(&file, romkey, keysize, 0xf80000, file.size >> 9);
			FileClose(&file);
			//clear tag (write 0 to $fc0000) to force bootrom to load Kickstart from disk
			//and not use one which was already there.
			spi_uio_cmd32_cont(UIO_MM2_WR, 0xfc0000);
			spi8(0x00);spi8(0x00);
			DisableIO();
			return(1);
		  }
		else if (file.size == 0x2000) {
			// 8KB A1000 boot ROM
			bigmig_BootPrint("Uploading A1000 boot ROM");
			SendFileV2(&file, NULL, 0, 0xf80000, file.size >> 9);
			FileClose(&file);
			spi_uio_cmd32_cont(UIO_MM2_WR, 0xfc0000);
			spi8(0x00);spi8(0x00);
			DisableIO();
			return(1);
		  }
		else if (file.size == 0x80000) {
			// 512KB Kickstart ROM
			bigmig_BootPrint("Uploading 512KB Kickstart ...");
			SendFileV2(&file, NULL, 0, 0xf80000, file.size >> 9);
			FileClose(&file);
			FileOpen(&file, name);
			SendFileV2(&file, NULL, 0, 0xe00000, file.size >> 9);
			FileClose(&file);
			return(1);
		}
		else if ((file.size == 0x8000b) && keysize) {
			// 512KB Kickstart ROM
			bigmig_BootPrint("Uploading 512 KB Kickstart (Probably Amiga Forever encrypted...)");
			SendFileV2(&file, romkey, keysize, 0xf80000, file.size >> 9);
			FileClose(&file);
			FileOpen(&file, name);
			SendFileV2(&file, romkey, keysize, 0xe00000, file.size >> 9);
			FileClose(&file);
			return(1);
		}
		else if (file.size == 0x40000) {
			// 256KB Kickstart ROM
			bigmig_BootPrint("Uploading 256 KB Kickstart...");
			SendFileV2(&file, NULL, 0, 0xf80000, file.size >> 9);
			FileClose(&file);
			FileOpen(&file, name); // TODO will this work
			SendFileV2(&file, NULL, 0, 0xfc0000, file.size >> 9);
			FileClose(&file);
			return(1);
		}
		else if ((file.size == 0x4000b) && keysize) {
			// 256KB Kickstart ROM
			bigmig_BootPrint("Uploading 256 KB Kickstart (Probably Amiga Forever encrypted...");
			SendFileV2(&file, romkey, keysize, 0xf80000, file.size >> 9);
			FileClose(&file);
			FileOpen(&file, name); // TODO will this work
			SendFileV2(&file, romkey, keysize, 0xfc0000, file.size >> 9);
			FileClose(&file);
			return(1);
		}
		else {
			bigmig_BootPrint("Unsupported ROM file size!");
		}
		FileClose(&file);
	}
	else {
		printf("No \"%s\" file!\n", name);
	}
	return(0);
}

static char UploadActionReplay()
{
	fileTYPE file = {};
	if(FileOpen(&file, user_io_make_filepath(HomeDir(), "HRTMON.ROM")) || FileOpen(&file, "HRTMON.ROM"))
	{
		int adr, data;
		puts("Uploading HRTmon ROM... ");
		SendFileV2(&file, NULL, 0, 0xa10000, (file.size + 511) >> 9);
		// HRTmon config
		adr = 0xa10000 + 20;
		spi_uio_cmd32_cont(UIO_MM2_WR, adr);
		data = 0x00800000; // mon_size, 4 bytes
		spi8((data >> 24) & 0xff); spi8((data >> 16) & 0xff);
		spi8((data >> 8) & 0xff); spi8((data >> 0) & 0xff);
		data = 0x00; // col0h, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0x5a; // col0l, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0x0f; // col1h, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // col1l, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // right, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0x00; // keyboard, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // key, 1 byte
		spi8((data >> 0) & 0xff);
		data = (bigmig_config.ide_cfg & 1) ? 0xff : 0; // ide, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // a1200, 1 byte
		spi8((data >> 0) & 0xff);
		data = bigmig_config.chipset&BIGMIG_CHIPSET_AGA ? 0xff : 0; // aga, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // insert, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0x0f; // delay, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // lview, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0x00; // cd32, 1 byte
		spi8((data >> 0) & 0xff);
		data = bigmig_config.chipset&BIGMIG_CHIPSET_NTSC ? 1 : 0; // screenmode, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0xff; // novbr, 1 byte
		spi8((data >> 0) & 0xff);
		data = 0; // entered, 1 byte
		spi8((data >> 0) & 0xff);
		data = 1; // hexmode, 1 byte
		spi8((data >> 0) & 0xff);
		DisableIO();
		adr = 0xa10000 + 68;
		spi_uio_cmd32_cont(UIO_MM2_WR, adr);
		data = ((bigmig_config.memory & 0x3) + 1) * 512 * 1024; // maxchip, 4 bytes TODO is this correct?
		spi8((data >> 24) & 0xff); spi8((data >> 16) & 0xff);
		spi8((data >> 8) & 0xff); spi8((data >> 0) & 0xff);
		DisableIO();

		FileClose(&file);
		return(1);
	}
	else {
		puts("\nhrtmon.rom not found!\n");
		return(0);
	}
	return(0);
}

static char* GetConfigurationName(int num, int chk)
{
	static char name[128];
	if (num) sprintf(name, CONFIG_DIR "/%s%d.cfg", user_io_get_core_name(), num);
	else sprintf(name, CONFIG_DIR "/%s.cfg", user_io_get_core_name());

	if (chk && !S_ISREG(getFileType(name))) return 0;
	return name+strlen(CONFIG_DIR)+1;
}

int bigmig_cfg_legacy_floppy = 0;

#ifdef BIGMIG_DE25
#else
#endif
static void bigmig_cfg_migrate(bigmig_configTYPE *c)
{
	if (c->version < 7)
		c->cacr_policy = c->cacr_policy ? BIGMIG_GUEST_REQ_ACCEPT : BIGMIG_GUEST_REQ_UNSET;
	if (c->version < 11)
		c->lcnt = 0;
	if (c->version < 12)
		c->dtree_on = 0;
	if (c->version < 13)
		c->a3d_wait_exact = 0;
	if (c->version < 14)
		c->ommx_on = 1;
#ifdef BIGMIG_DE25
	if (c->version < 15)
		c->a3d_flip_vsync = 0;
	if (c->version < 17)
		c->ppc_on = 0;
#else
	if (c->version < 16)
		c->guest_mmu = 0;
#endif
}

#ifdef BIGMIG_DE25
#else
#endif
static void bigmig_cfg_normalise(bigmig_configTYPE *c)
{
	c->jitstats_off      = 0;
	c->cacr_policy       = bigmig_guest_req_store(bigmig_guest_req_accept(c->cacr_policy));
	c->nocache_depth_idx = 0;
	c->blitwait          = 0;
	c->lcnt              = bigmig_lcnt_canon(c->lcnt);
	c->jit_cache_off     = bigmig_jitcache_canon(c->jit_cache_off);
	c->blt_pace          = bigmig_blt_pace_canon(c->blt_pace);
	c->inloop_off        = (c->inloop_off == 1u) ? 1u : 0u;
	c->dtree_on          = (c->dtree_on == 1u) ? 1u : 0u;
	c->scanlines         = bigmig_scanlines_canon(c->scanlines);
	c->a3d_wait_exact    = (c->a3d_wait_exact == 1u) ? 1u : 0u;
	c->zznet_on          = bigmig_zznet_mode_canon(c->zznet_on);
#ifdef BIGMIG_DE25
	c->a3d_flip_vsync    = (c->a3d_flip_vsync == 1u) ? 1u : 0u;
	c->guest_mmu         = 0;                                     /* reserved on the DE25 */
	c->ppc_on            = (c->ppc_on == 1u) ? 1u : 0u;           /* anything but an explicit 1 -> 0 */
#else
	c->guest_mmu         = (c->guest_mmu == 1u) ? 1u : 0u;
#endif
}

#ifdef BIGMIG_DE25
#else
#endif
void bigmig_feats_publish(void)
{
	bigmig_cfg_normalise(&bigmig_config);
	emu68_set_features(bigmig_config.fpu_off, bigmig_config.ommx_on, bigmig_config.cpu_model,
	                   bigmig_config.rtg_off, bigmig_config.ahi_off,
	                   0  ,
	                   bigmig_config.chip_compat,
	                   bigmig_config.jit_depth,
	                   bigmig_config.dbf_slow, bigmig_config.chip_slow,
	                   bigmig_config.ccr_scan_idx,
	                   bigmig_guest_req_accept(bigmig_config.cacr_policy) ? EMU68_CACR_VERIFY_DEPTH
	                                                                      : EMU68_CACR_IGNORE,
	                   (int)bigmig_jit_depth_widx_of(BIGMIG_GUEST_REQ_NOCACHE_DEPTH),
	                   0  ,
	                   (int)bigmig_lcnt_eff(bigmig_config.lcnt),
	                   bigmig_config.fp_resident_off,
	                   (int)bigmig_blt_pace_wire(bigmig_config.blt_pace),
	                   bigmig_config.inloop_off,
	                   bigmig_config.dtree_on,
#ifdef BIGMIG_DE25
	                   bigmig_config.a3d_wait_exact,
	                   bigmig_config.a3d_flip_vsync,
	                   bigmig_config.ppc_on);
#else
	                   bigmig_config.a3d_wait_exact,
	                   bigmig_config.guest_mmu);
#endif
}

int bigmig_cfg_save(int num)
{
	memcpy(bigmig_config.id, BIGMIG_CFG_ID, sizeof(bigmig_config.id));
	bigmig_config.version      = BIGMIG_CFG_VERSION;
	bigmig_config.len          = (uint16_t)sizeof(bigmig_configTYPE);
	bigmig_config.env_reserved = 0;
#ifndef BIGMIG_DE25
	memset(bigmig_config.tail_pad, 0, sizeof(bigmig_config.tail_pad));
#endif
	/* (cfg v17): the DE25 has no tail_pad; its reserved byte (guest_mmu) is zeroed by the normaliser below */
	bigmig_cfg_normalise(&bigmig_config);

	return FileSaveConfig(GetConfigurationName(num, 0), &bigmig_config, sizeof(bigmig_config));
}

void bigmig_cfg_mount_floppies(void)
{
	for (int i = 0; i < 4 && i <= bigmig_config.floppy.drives; i++)
	{
		const char *p = bigmig_config.floppy_path[i];
		if (!p[0])
		{
			if (df[i].status & DSK_INSERTED)
			{
				printf("[DF%d-CFG] config has no disk — ejecting\n", i);
				df[i].status = 0;
				FileClose(&df[i].file);
				df[i].name[0] = 0;
			}
			continue;
		}
		printf("[DF%d-CFG] inserting %s\n", i, p);
		InsertFloppy(&df[i], (char *)p);
		printf("[DF%d-CFG] status=%d tracks=%d\n", i, df[i].status, df[i].tracks);
	}
}


/* Which legacy sizes carry the BigMig tail at its pre-a2065 (two bytes low) offset. */
static int lg_is_pre_a2065(int size)
{
	return size == BIGMIG_LG_SIZE_NOA2065   || size == BIGMIG_LG_SIZE_WITHDCACHE
	    || size == BIGMIG_LG_SIZE_WITHZZNET || size == BIGMIG_LG_SIZE_WITHFEAT
	    || size == BIGMIG_LG_SIZE_NOFEAT;
}

/* Which legacy sizes put floppy_path[] right after info[64] (before upstream's CD slots). */
static int lg_is_premerge(int size)
{
	return size == BIGMIG_LG_SIZE_PREMERGE_NOJIT || size == BIGMIG_LG_SIZE_PREMERGE_ODD
	    || size == BIGMIG_LG_SIZE_PREMERGE_FULL;
}

/* Every legacy size this reader accepts, BigMig's own and a genuine official Main's alike. */
static int lg_size_accepted(int size)
{
	return size == BIGMIG_LG_SIZE_CURRENT || lg_is_pre_a2065(size) || lg_is_premerge(size)
	    || size == BIGMIG_LG_SIZE_STOCK   || size == BIGMIG_LG_SIZE_STOCK_NOA2065
	    || size == BIGMIG_LG_SIZE_NOFLOPPY || size == BIGMIG_LG_SIZE_ANCIENT;
}

static void lg_relocate_pre_a2065(bigmig_legacy_cfgTYPE *c, int size)
{
	char *b = (char *)c;
	const size_t oldtail = offsetof(bigmig_legacy_cfgTYPE, a2065_mode);   /* old floppy_path base */
	const size_t shift   = offsetof(bigmig_legacy_cfgTYPE, floppy_path) - oldtail;   /* 2 */
	memmove(b + oldtail + shift, b + oldtail, (size_t)size - oldtail);
	c->a2065_mode = 0;
	c->a2065_pad  = 0;
}

static unsigned char lg_migrate_cpu(unsigned char cpu)
{
	if ((cpu & (BIGMIG_CPU_EMU68_LEGACY | 0x03)) == BIGMIG_CPU_EMU68_LEGACY)
		cpu = (unsigned char)((cpu & ~BIGMIG_CPU_EMU68_LEGACY) | BIGMIG_CPU_EMU68);
	return cpu;
}

static int lg_adopt(bigmig_legacy_cfgTYPE *lg, int size, bigmig_configTYPE *out)
{
	static const char legacy_id[] = "MNMGCFG0";
	if (!lg_size_accepted(size)) return 0;
	if (strncmp(lg->id, legacy_id, sizeof(lg->id)) != 0) return 0;
	if (lg->floppy.drives > 4) return 0;      /* the sanity check upstream's loader uses */

	if (lg_is_pre_a2065(size)) lg_relocate_pre_a2065(lg, size);

	if (size < BIGMIG_LG_SIZE_NOA2065)    { lg->chip_compat = 0; lg->jit_depth = 0; }
	if (size < BIGMIG_LG_SIZE_WITHDCACHE) { lg->rtg_off = 0; lg->ahi_off = 0;
	                                        lg->jitstats_off = 0; lg->dcache_off = 0; }
	if (size < BIGMIG_LG_SIZE_WITHZZNET)  { lg->zznet_on = 0; lg->cpu_model = 0; }
	if (lg->cpu_model > 2) lg->cpu_model = 0;
	if (size < BIGMIG_LG_SIZE_WITHFEAT)   { lg->fpu_off = 0; lg->ommx_on = 0; }

	if (lg_is_premerge(size))
	{
		char *base = (char *)lg;
		size_t oldoff = offsetof(bigmig_legacy_cfgTYPE, cd32_drive);
		static char moved[sizeof(lg->floppy_path)];
		unsigned char jit = 0;
		memcpy(moved, base + oldoff, sizeof(moved));
		if (size != BIGMIG_LG_SIZE_PREMERGE_NOJIT)
			jit = *(unsigned char *)(base + oldoff + sizeof(moved));
		memcpy(lg->floppy_path, moved, sizeof(moved));
		lg->jit_cache_off = jit;
		printf("[bigmig-cfg] migrated pre-merge layout (size %d)\n", size);
	}

	if (size == BIGMIG_LG_SIZE_STOCK || size == BIGMIG_LG_SIZE_STOCK_NOA2065) lg->cpu &= 0x3f;

	/* the CPU byte: bit5 -> bit6, then upstream's own repair of the reserved type value 2 */
	lg->cpu = lg_migrate_cpu(lg->cpu);
	if ((lg->cpu & 0x03) == 0x02) lg->cpu |= 0x01;

	memset(out, 0, sizeof(*out));
	memcpy(out->id, BIGMIG_CFG_ID, sizeof(out->id));
	out->version = BIGMIG_CFG_VERSION;
	out->len     = (uint16_t)sizeof(bigmig_configTYPE);

	memcpy(out->kickstart, lg->kickstart, sizeof(out->kickstart));
	memcpy(out->label,     lg->label,     sizeof(out->label));
	memcpy(out->info,      lg->info,      sizeof(out->info));
	/* upstream split ext_cfg into two 16-bit halves; ours is one 32-bit word */
	out->ext_cfg      = ((uint32_t)lg->ext_cfg2 << 16) | (uint32_t)lg->ext_cfg;
#ifdef BIGMIG_DE25
	out->ext_cfg     &= ~BIGMIG_EXTCFG_ZEROLAG_MASK;   /* upstream's ext_cfg2 bits 9-10 are not a Zero Lag choice */
#endif
	out->memory       = lg->memory;
	out->chipset      = lg->chipset;
	out->floppy.speed = lg->floppy.speed;
	out->floppy.drives= lg->floppy.drives;
	out->ide_cfg      = lg->ide_cfg;
	out->scanlines    = lg->scanlines;
	out->audio        = lg->audio;
	out->cpu          = lg->cpu;
	out->autofire     = lg->autofire;
	for (int i = 0; i < 4; i++)
	{
		out->hardfile[i].cfg      = lg->hardfile[i].cfg;
		out->hardfile[i].reserved = 0;
		memcpy(out->hardfile[i].filename, lg->hardfile[i].filename,
		       sizeof(out->hardfile[i].filename));
		memcpy(out->floppy_path[i], lg->floppy_path[i], sizeof(out->floppy_path[i]));
	}
	out->jit_cache_off = lg->jit_cache_off;
	out->fpu_off       = lg->fpu_off;
	out->ommx_on       = lg->ommx_on;
	out->zznet_on      = lg->zznet_on;
	out->cpu_model     = lg->cpu_model;
	out->rtg_off       = lg->rtg_off;
	out->ahi_off       = lg->ahi_off;
	out->jitstats_off  = lg->jitstats_off;
	out->dcache_off    = lg->dcache_off;
	out->chip_compat   = lg->chip_compat;
	out->jit_depth     = lg->jit_depth;
	out->version = 0;
	bigmig_cfg_migrate(out);
	out->version = BIGMIG_CFG_VERSION;
	bigmig_cfg_normalise(out);
	return 1;
}

static int bigmig_cfg_read(const char *filename, bigmig_configTYPE *out, int *legacy_floppy)
{
	if (legacy_floppy) *legacy_floppy = 0;
	if (!filename) return 0;

	int size = FileLoadConfig(filename, 0, 0);
	if (size <= 0) return 0;

	/* ── the NEW format: identity comes from the magic, never from the size ── */
	static bigmig_configTYPE nf;
	memset(&nf, 0, sizeof(nf));
	if (size >= (int)offsetof(bigmig_configTYPE, kickstart)
	    && FileLoadConfig(filename, &nf, sizeof(nf))
	    && !memcmp(nf.id, BIGMIG_CFG_ID, sizeof(nf.id)))
	{
		if (nf.floppy.drives > 4) { printf("[bigmig-cfg] sanity check failed\n"); return 0; }
		if (nf.len && nf.len < (uint16_t)sizeof(nf))
		{
			printf("[bigmig-cfg] file declares len %u < sizeof %u — zeroing the tail it never "
			       "wrote\n", nf.len, (unsigned)sizeof(nf));
			memset((char *)&nf + nf.len, 0, sizeof(nf) - nf.len);
		}
		if (nf.cpu_model > 2) nf.cpu_model = 0;
		if (nf.version > BIGMIG_CFG_VERSION)
			printf("[bigmig-cfg] file version %u is newer than this Main's %u — reading the "
			       "fields we know\n", nf.version, BIGMIG_CFG_VERSION);
		if (nf.version < 7)
			printf("[bigmig-cfg] v%u file: cacr_policy %u -> Guest Req Accept (v7), jitstats_off %u, "
			       "blitwait %u, nocache_depth_idx %u -> reserved\n", nf.version,
			       nf.cacr_policy, nf.jitstats_off, nf.blitwait, nf.nocache_depth_idx);
		if (nf.version < 11)
			printf("[bigmig-cfg] v%u file: lcnt %u -> LCNT %u (Default) (fw 0.9.302, cfg v11)\n", nf.version, nf.lcnt,
			       (unsigned)BIGMIG_LCNT_DEFAULT);
		if (nf.version < 12)
			printf("[bigmig-cfg] v%u file: dtree_on %u -> Emu68 DevTree OFF (Default) (fw 0.9.303, cfg v12)\n",
			       nf.version, nf.dtree_on);
		if (nf.version < 14)
			printf("[bigmig-cfg] v%u file: ommx_on %u -> OMMX ON (Default since cfg v14; the file is not rewritten)\n",
			       nf.version, nf.ommx_on);
#ifdef BIGMIG_DE25
#endif
#ifdef BIGMIG_DE25
		if (nf.version < 15)
			printf("[bigmig-cfg] v%u file: 3D VSync absent -> Off (Default, cfg v15)\n", nf.version);
		/* a v<=16 file has no PPC byte (its tail_pad was 0 there): it loads as Off */
		if (nf.version < 17)
			printf("[bigmig-cfg] v%u file: PPC absent -> Off (Default, cfg v17)\n", nf.version);
#endif
		if (nf.version < 10)
			printf("[bigmig-cfg] v%u file: Blt Pace absent -> Tuned (Default), InnerLoop absent -> ON (Default) "
			       "(0.9.298, cfg v10)\n", nf.version);
		if (nf.version < 9)
			printf("[bigmig-cfg] v%u file: JIT Cache code %u -> %u (Normal (Default) is the soft flush)\n",
			       nf.version, nf.jit_cache_off, bigmig_jitcache_canon(nf.jit_cache_off));
		bigmig_cfg_migrate(&nf);
		bigmig_cfg_normalise(&nf);
		memcpy(out, &nf, sizeof(*out));
		out->len = (uint16_t)sizeof(bigmig_configTYPE);
		printf("[bigmig-cfg] loaded BigMig format v%u (%d bytes on disk)\n", nf.version, size);
		return 1;
	}

	/* ── a legacy blob: read it once, in the layout it was written in ── */
	static bigmig_legacy_cfgTYPE lg;
	memset(&lg, 0, sizeof(lg));
	if (!FileLoadConfig(filename, &lg, sizeof(lg)))
	{
		printf("[bigmig-cfg] cannot read %s\n", filename);
		return 0;
	}
	if (!lg_adopt(&lg, size, out))
	{
		printf("[bigmig-cfg] not a config we can read: %d bytes\n", size);
		return 0;
	}
	if (legacy_floppy)
		*legacy_floppy = !(size == BIGMIG_LG_SIZE_CURRENT || lg_is_pre_a2065(size)
		                   || lg_is_premerge(size));
	printf("[bigmig-cfg] MIGRATED a legacy %d-byte config; the next save writes BigMig format\n",
	       size);
	return 1;
}

/* Load a legacy blob for DISPLAY only (the Load-Config browser). */
const char* bigmig_get_cfg_info(int num, int label)
{
	char *filename = GetConfigurationName(num, 1);
	if (!filename) return "";

	static bigmig_configTYPE tmpconf;
	memset(&tmpconf, 0, sizeof(tmpconf));
	if (!bigmig_cfg_read(filename, &tmpconf, 0)) return "";

	if (label && !tmpconf.kickstart[sizeof(tmpconf.kickstart) - 1] && tmpconf.label[0])
		return tmpconf.label;

#ifdef BIGMIG_DE25
	if ((tmpconf.cpu & BIGMIG_CPU_EMU68) && (!strncmp(tmpconf.info, "020", 3) || !strncmp(tmpconf.info, "060", 3)))
		memcpy(tmpconf.info, "040", 3);
#else
	if ((tmpconf.cpu & BIGMIG_CPU_EMU68) && !strncmp(tmpconf.info, "020", 3) && tmpconf.cpu_model)
		memcpy(tmpconf.info, tmpconf.cpu_model == 2 ? "060" : "040", 3);
#endif

	return tmpconf.info;
}

inline int hdd_open(int unit)
{
	return bigmighd_open(unit, bigmig_config.hardfile[unit].filename);
}

static int force_reload_kickstart = 0;

static void bigmig_emu68_chipset_reset(int assert)
{
	spi_uio_cmd8(UIO_MM2_RST, assert ? (SPI_RST_USR | SPI_RST_CPU) : 0);
}

static void ApplyConfiguration(char reloadkickstart)
{
	if (force_reload_kickstart) reloadkickstart = 1;
	force_reload_kickstart = 0;

	bigmig_config.cpu = (unsigned char)((bigmig_config.cpu & ~3) | BIGMIG_CPU_EMU68);

	bigmig_config.memory = (unsigned char)((bigmig_config.memory & ~0x0F) | 0x03);

	int want_emu68 = (bigmig_config.cpu & BIGMIG_CPU_EMU68) != 0;
	if (want_emu68 && emu68_killswitch_engaged())
	{
		emu68_log("Emu68-A9 selected but hybrid_mode.txt=='0' (kill-switch) — NOT starting the accelerator; degrading to 68000.");
		Info("Emu68: kill-switch engaged\n(hybrid_mode.txt=0) - NO CPU will run", 8000);
		want_emu68 = 0;
	}
	unsigned char cpu_send = want_emu68 ? bigmig_config.cpu
	                                    : (unsigned char)(bigmig_config.cpu & ~BIGMIG_CPU_EMU68);
	if (!want_emu68 && (emu68_is_started() || emu68_amp_active()))
	{
		emu68_log("soft CPU selected — quiescing the Emu68-A9 accelerator before the core reset.");
		emu68_stop();
	}

	int warm_swap_pending = 0;
	if (want_emu68 && emu68_is_started() &&
	    (reloadkickstart ||
	     !emu68_staged_kick_matches(bigmig_config.kickstart[0] ? getFullPath(bigmig_config.kickstart) : NULL)))
	{
		emu68_log("kick reload/change under a running Emu68-A9 — arming the warm ROM swap.");
		warm_swap_pending = 1;
	}

	bigmig_ConfigCPU(cpu_send);

	if (!reloadkickstart)
	{
		bigmig_ConfigChipset();
		bigmig_ConfigFloppy(bigmig_config.floppy.drives, bigmig_config.floppy.speed);
	}

	printf("CPU clock     : %s\n", bigmig_config.chipset & 0x01 ? "turbo" : "normal");
	uint8_t memcfg = bigmig_config.memory;

	printf("Chip RAM size : %s\n", bigmig_memory_chip_msg[memcfg & 0x03]);
	printf("Slow RAM size : %s\n", bigmig_memory_slow_msg[memcfg >> 2 & 0x03]);
	printf("Fast RAM size : %s\n", bigmig_memory_fast_msg[((memcfg >> 4) & 0x03) | ((memcfg & 0x80) >> 5)]);

	printf("Floppy drives : %u\n", bigmig_config.floppy.drives + 1);
	printf("Floppy speed  : %s\n", bigmig_config.floppy.speed ? "fast" : "normal");

	printf("\n");

	printf("\nBigMig HDs Board: %s.\n", (bigmig_config.ide_cfg & 1) ? "enabled" : "disabled");
	if (bigmig_config.ide_cfg & 1)
	{
		for (int i = 0; i < 4; i++)
			printf("Disk %d is %s.\n", i,
				(bigmig_config.hardfile[i].cfg == 2) ? "CD" : bigmig_config.hardfile[i].cfg ? "HDD" : "disabled");
	}

	uint8_t hotswap[4] = {
		bigmig_config.hardfile[0].cfg == 2,
		bigmig_config.hardfile[1].cfg == 2,
		bigmig_config.hardfile[2].cfg == 2,
		bigmig_config.hardfile[3].cfg == 2
	};
	ide_reset(hotswap);

	rstval = SPI_CPU_HLT;
	spi_uio_cmd8(UIO_MM2_RST, rstval);
	spi_uio_cmd8(UIO_MM2_HDD, (bigmig_config.ide_cfg & 0x20) |
		(hdd_open(0) ? 2 : 0) |
		(hdd_open(1) ? 4 : 0) |
		(hdd_open(2) ? 8 : 0) |
		(hdd_open(3) ? 16 : 0));

	bigmig_ConfigMemory(memcfg);
	bigmig_ConfigCPU(cpu_send);

	bigmig_ConfigChipset();
	bigmig_ConfigFloppy(bigmig_config.floppy.drives, bigmig_config.floppy.speed);

	if (bigmig_config.memory & 0x40) UploadActionReplay();

	if (reloadkickstart)
	{
		printf("Reloading kickstart ...\n");
		rstval |= (SPI_RST_CPU | SPI_CPU_HLT);
		spi_uio_cmd8(UIO_MM2_RST, rstval);
		WashChipRAM();
		if (!UploadKickstart(bigmig_config.kickstart))
		{
			snprintf(bigmig_config.kickstart, sizeof(bigmig_config.kickstart) - 1, "%s/%s", HomeDir(), "KICK.ROM");
			if (!UploadKickstart(bigmig_config.kickstart))
			{
				strcpy(bigmig_config.kickstart, "KICK.ROM");
				if (!UploadKickstart(bigmig_config.kickstart))
				{
					bigmig_BootPrintEx("No Kickstart loaded. Press F12 for settings.");
					bigmig_BootPrintEx("** Halted! **");
					if (want_emu68)
					{
						emu68_log("Emu68-A9 start SKIPPED: no OSD Kickstart could be uploaded (ApplyConfiguration halted early).");
						Info("Emu68: start SKIPPED - no OSD\nKickstart found (halted)", 10000);
					}
					return;
				}
			}
		}
		rstval |= (SPI_RST_USR | SPI_RST_CPU);
		spi_uio_cmd8(UIO_MM2_RST, rstval);
	}
	else
	{
		printf("Resetting ...\n");
		rstval |= (SPI_RST_USR | SPI_RST_CPU);
		spi_uio_cmd8(UIO_MM2_RST, rstval);
	}

	tk_mark("ApplyCfg: reset asserted, at the warm-swap hook");
	if (want_emu68)
		bigmig_feats_publish();
	if (warm_swap_pending)
	{
		const char *kp = bigmig_config.kickstart[0] ? getFullPath(bigmig_config.kickstart) : NULL;
		if (emu68_wait_parked(800) == 0 && emu68_restage_kick(kp) == 0)
		{
			emu68_log("Kickstart swapped warm — the accelerator keeps running, no relaunch.");
			Info("Emu68: ROM swapped warm", 3000);
		}
		else
		{
			emu68_log("warm swap not possible — quiescing for a full restart.");
			emu68_stop();
		}
	}

	tk_mark("ApplyCfg: releasing chipset reset");
	rstval = 0;
	spi_uio_cmd8(UIO_MM2_RST, rstval);

	tk_mark("ApplyCfg: reset released, configuring video/audio");
	bigmig_ConfigVideo(bigmig_config.scanlines);
	bigmig_ConfigAudio(bigmig_config.audio);
	bigmig_ConfigAutofire(bigmig_config.autofire, 0xC);
	bigmig_set_extcfg(bigmig_get_extcfg() & ~1);

	tk_mark("ApplyCfg: at the Emu68 start block");
	if (want_emu68)
	{
		if (emu68_is_started())
		{
			emu68_log("Emu68-A9 already running — chipset-only reset, accelerator left alone.");
#ifdef BIGMIG_DE25
			Info(BIGMIG_EMU68_NAME " already running\n(chipset reset only)", 3000);
#else
			Info("Emu68-A9 already running\n(chipset reset only)", 3000);
#endif
		}
		else
		{
			const char *kick_path = NULL;
			if (bigmig_config.kickstart[0])
			{
				kick_path = getFullPath(bigmig_config.kickstart);
				emu68_log("trigger: staging the OSD-selected Kickstart for Emu68: '%s'", kick_path);
			}
			else
			{
				emu68_log("trigger: no OSD Kickstart configured — the loader falls back to its default kick path.");
			}
			const int hs_settled = bigmig_host_speed_apply_saved();

			emu68_set_chipset_reset_hook(bigmig_emu68_chipset_reset);

			if (!hs_settled)
			{
				emu68_log("accelerator NOT started: the ARM clock is not settled after the Host Speed step "
				          "(Linux 6.x, HS-1) -- core #1 stays in reset");
				Info(bigmig_host_speed_notice(), 10000);
			}
			else if (emu68_load_and_start(NULL, kick_path) < 0)
			{
				emu68_log("accelerator start FAILED — the hybrid core has NO CPU until "
				          "Emu68 boots. Select a soft CPU in the OSD or fix the setup.");
			}
			else
			{
				emu68_set_jit_mode(bigmig_jitcache_fw_mode(bigmig_config.jit_cache_off));
#ifndef BIGMIG_DE25
				if (bigmig_turbo_blit_on(bigmig_get_extcfg())) InfoQueued("Turbo Blitter ON", 4000);
#endif
			}

			bigmig_host_speed_boot_survived();
			if (hs_settled && bigmig_host_speed_notice()[0])
				InfoQueued(bigmig_host_speed_notice(), 8000);
		}
	}
}

static void bigmig_cfg_defaults(bigmig_configTYPE *c)
{
	memset(c, 0, sizeof(*c));
	memcpy(c->id, BIGMIG_CFG_ID, sizeof(c->id));
	c->version = BIGMIG_CFG_VERSION;
	c->len     = (uint16_t)sizeof(bigmig_configTYPE);
	snprintf(c->kickstart, sizeof(c->kickstart) - 1, "%s/%s",
	         HomeDir(), "KICK.ROM");
	c->memory        = 0x11;
	c->cpu           = BIGMIG_CPU_EMU68;   /* ApplyConfiguration forces it too */
	c->chipset       = 0;      /* upstream's default (OCS), as before */
	c->floppy.speed  = BIGMIG_FLOPPY2X;
	c->floppy.drives = 1;
	c->ide_cfg       = 0;
	c->ommx_on       = 1;
}

#ifdef BIGMIG_DE25
/* DE25 (Ruben Aparicio (@raparici)): the Zero Lag state machine (de25/de25_zerolag.cpp) writes the RAM cfg only
   through this hook, Off or a value the user confirmed, so a Save never stores an unconfirmed Genlock. */
static void bigmig_zerolag_persist(int value)
{
	bigmig_config.ext_cfg = (bigmig_config.ext_cfg & ~BIGMIG_EXTCFG_ZEROLAG_MASK) |
	                        (((unsigned int)value << BIGMIG_EXTCFG_ZEROLAG_SHIFT) & BIGMIG_EXTCFG_ZEROLAG_MASK);
}

static uint32_t bigmig_zerolag_now(void)
{
	return (uint32_t)GetTimer(0);
}

static void bigmig_zerolag_apply_loaded(void)
{
	static const de25_zl_hooks_t hooks = { bigmig_zerolag_now, bigmig_zerolag_persist, video_zerolag_reapply };
	de25_zl_bind(&hooks);
	de25_zl_set_core_caps(core_video_caps());   /* Genlock offered only if the core reports it (bit 2) */
	video_zerolag_ini_sync();
	de25_zl_load(bigmig_zerolag_stored(bigmig_config.ext_cfg));
}
#endif

int bigmig_cfg_load(int num, char reload_kick)
{
	int result = 0;
	tk_mark("cfg_load: ENTERED");
	tk_watchdog(1);

	const char *filename = GetConfigurationName(num, 1);

	static bigmig_configTYPE tmpconf;
	memset(&tmpconf, 0, sizeof(tmpconf));
	int legacy_floppy = 0;
	if (bigmig_cfg_read(filename, &tmpconf, &legacy_floppy))
	{
		bigmig_BootPrint("Opened configuration file\n");
		memcpy(&bigmig_config, &tmpconf, sizeof(bigmig_config));
		bigmig_cfg_legacy_floppy = legacy_floppy;
		result = 1;
	}
	else
	{
		bigmig_BootPrint("Can not open configuration file!\n");
		bigmig_BootPrint("Setting config defaults\n");
		bigmig_cfg_defaults(&bigmig_config);
		bigmig_cfg_legacy_floppy = 0;
		bigmig_BootPrintEx(">>> No config found. Using defaults. <<<");
	}
#ifdef BIGMIG_DE25
	bigmig_config.cpu_model = 1;
	bigmig_config.rtg_off = 0;
#endif

	for (int i = 0; i < 4; i++)
	{
		df[i].status = 0;
		FileClose(&df[i].file);
	}

	// print config to boot screen
	char cfg_str[256];
	sprintf(cfg_str, "CPU: %s, Chipset: %s, ChipRAM: %s, FastRAM: %s, SlowRAM: %s",
		bigmig_cpu_name(bigmig_config.cpu), bigmig_chipset_msg[(bigmig_config.chipset >> 2) & 7],
		bigmig_memory_chip_msg[(bigmig_config.memory >> 0) & 0x03],
		bigmig_memory_fast_msg[((bigmig_config.memory >> 4) & 0x03) | ((bigmig_config.memory & 0x80) >> 5)],
		bigmig_memory_slow_msg[(bigmig_config.memory >> 2) & 0x03]
	);
	bigmig_BootPrintEx(cfg_str);

	input_poll(0);
	if (is_key_pressed(59))
	{
		bigmig_BootPrintEx("Forcing NTSC video ...");
		bigmig_config.chipset |= BIGMIG_CHIPSET_NTSC;
	}
	else if (is_key_pressed(60))
	{
		bigmig_BootPrintEx("Forcing PAL video ...");
		bigmig_config.chipset &= ~BIGMIG_CHIPSET_NTSC;
	}

	for (int i = 0; i < 4; i++)
	{
		const char *n = bigmig_config.hardfile[i].filename;
		const char *e = n[0] ? strrchr(n, '.') : 0;
		int cd = e && (!strcasecmp(e, ".iso") || !strcasecmp(e, ".cue") || !strcasecmp(e, ".chd"));
		bigmig_config.hardfile[i].cfg = n[0] ? (cd ? 2 : 1) : 0;
	}

	tk_mark("cfg_load: items applied, about to stop Emu68");
	if (emu68_is_started() || emu68_amp_active())
	{
		emu68_log("cfg load: FULL Emu68-A9 reload (stop + relaunch)");
		emu68_stop();
	}
	tk_mark("cfg_load: emu68_stop done, entering ApplyConfiguration(1)");
	ApplyConfiguration(1);
	tk_mark("cfg_load: ApplyConfiguration RETURNED, mounting floppies");
#ifdef BIGMIG_DE25
	bigmig_zerolag_apply_loaded();   /* a stored Genlock asks for its confirmation at the next native mode set */
#endif
	/* Mount the config's own disks LAST - after this config's drive count is in effect. */
	bigmig_cfg_mount_floppies();
	tk_watchdog(0);
	tk_mark("cfg_load: floppies mounted, RETURNING");
	return result;
}

void bigmig_reset_released(uint16_t map)
{
	spi_uio_cmd16(UIO_BUT_SW, map);
	printf("sending keymap: %X (BigMig: before the reset)\n", map);
	bigmig_reset();
}

void bigmig_reset()
{
	bigmighd_quiesce(500);
	bigmighd_reset();

	if (emu68_is_started() || emu68_amp_active())
	{
		emu68_log("reset: FULL Emu68-A9 reload (stop + relaunch) — the chipset-only path does not restart the guest");
		emu68_stop();
	}
	ApplyConfiguration(1);
	bigmig_rtc_reset();   /* upstream dropped user_io_rtc_reset (minimig_rtc_reset is Minimig's private timer) */
	bigmig_share_reset();
}

void bigmig_set_kickstart(const char *name)
{
	uint len = strlen(name);
	if (len > (sizeof(bigmig_config.kickstart) - 1)) len = sizeof(bigmig_config.kickstart) - 1;
	memcpy(bigmig_config.kickstart, name, len);
	memset(bigmig_config.kickstart + len, 0, sizeof(bigmig_config.kickstart) - len);
	force_reload_kickstart = 1;
}

void bigmig_set_extrom(const char *name)
{
	int cap = sizeof(bigmig_config.kickstart);
	int kicklen = strnlen(bigmig_config.kickstart, cap) + 1;
	if (kicklen + 1 >= cap) return; // at least one additional byte for extrom is required (for NULL termination)
	int room = cap - kicklen;
	int nlen = strlen(name);
	if (nlen > room) nlen = room;
	memcpy(bigmig_config.kickstart + kicklen, name, nlen);
	room = cap - kicklen - nlen;
	if(room > 0) memset(bigmig_config.kickstart + kicklen + nlen, 0, room);
	bigmig_config.kickstart[cap - 1] = 0; // make sure NULL is at the end
	force_reload_kickstart = 1;
}

static char bigmig_adjust = 0;

typedef struct
{
	uint32_t mode;
	uint32_t hpos;
	uint32_t vpos;
	uint32_t reserved;
} bigmig_vmode_adjust_t;

static bigmig_vmode_adjust_t vmodes_adj[64] = {};

static const char* get_shared_vadjust_path()
{
	static char path[1024] = {};
	if (!strlen(path))
	{
		if (strlen(cfg.shared_folder))
		{
			if (cfg.shared_folder[0] == '/')
			{
				snprintf(path, sizeof(path), "%s/%s_vadjust.dat", cfg.shared_folder, user_io_get_core_name());
			}
			else
			{
				snprintf(path, sizeof(path), "%s/%s/%s_vadjust.dat", HomeDir(), cfg.shared_folder, user_io_get_core_name());
			}
		}
		else
		{
			snprintf(path, sizeof(path), "%s/shared/%s_vadjust.dat", HomeDir(), user_io_get_core_name());
		}
	}
	return path;
}

void bigmig_adjust_vsize(char force)
{
	static uint16_t nres = 0;
	spi_uio_cmd_cont(UIO_GET_VMODE);
	uint16_t res = spi_w(0);
	if ((res & 0x8000) && (nres != res || force))
	{
		nres = res;
		uint16_t scr_hsize = spi_w(0);
		uint16_t scr_vsize = spi_w(0);
		DisableIO();

		printf("\033[1;37mVMODE: resolution: %u x %u, mode: %u\033[0m\n", scr_hsize, scr_vsize, res & 255);

		static int loaded = 0;
		if (!loaded && FileExists(get_shared_vadjust_path(), 0))
		{
			FileLoad(get_shared_vadjust_path(), vmodes_adj, sizeof(vmodes_adj));
		}
		else if (!loaded)
		{
			static char name[256];
			snprintf(name, sizeof(name), "%s_vadjust.dat", user_io_get_core_name());
			FileLoadConfig(name, vmodes_adj, sizeof(vmodes_adj));
			loaded = 1;
		}

		uint32_t mode = scr_hsize | (scr_vsize << 12) | ((res & 0xFF) << 24);
		if (mode)
		{
			for (uint i = 0; i < sizeof(vmodes_adj) / sizeof(vmodes_adj[0]); i++)
			{
				if (vmodes_adj[i].mode == mode)
				{
					spi_uio_cmd_cont(UIO_SET_VPOS);
					spi_w(vmodes_adj[i].hpos >> 16);
					spi_w(vmodes_adj[i].hpos);
					spi_w(vmodes_adj[i].vpos >> 16);
					spi_w(vmodes_adj[i].vpos);
					printf("\033[1;37mVMODE: set positions: [%u-%u, %u-%u]\033[0m\n", vmodes_adj[i].hpos >> 16, (uint16_t)vmodes_adj[i].hpos, vmodes_adj[i].vpos >> 16, (uint16_t)vmodes_adj[i].vpos);
					DisableIO();
					return;
				}
			}
			printf("\033[1;37mVMODE: preset not found.\033[0m\n");
			spi_uio_cmd_cont(UIO_SET_VPOS); spi_w(0); spi_w(0); spi_w(0); spi_w(0);
			DisableIO();
		}
	}
	else
	{
		DisableIO();
	}
}

static void store_vsize()
{
	Info("Stored");
	bigmig_adjust = 0;

	spi_uio_cmd_cont(UIO_GET_VMODE);
	uint16_t res = spi_w(0);
	uint16_t scr_hsize = spi_w(0);
	uint16_t scr_vsize = spi_w(0);
	uint16_t scr_hbl_l = spi_w(0);
	uint16_t scr_hbl_r = spi_w(0);
	uint16_t scr_vbl_t = spi_w(0);
	uint16_t scr_vbl_b = spi_w(0);
	DisableIO();

	printf("\033[1;37mVMODE: store position: [%u-%u, %u-%u]\033[0m\n", scr_hbl_l, scr_hbl_r, scr_vbl_t, scr_vbl_b);

	uint32_t mode = scr_hsize | (scr_vsize << 12) | ((res & 0xFF) << 24);
	if (mode)
	{
		int applied = 0;
		int empty = -1;
		for (int i = 0; (uint)i < sizeof(vmodes_adj) / sizeof(vmodes_adj[0]); i++)
		{
			if (vmodes_adj[i].mode == mode)
			{
				vmodes_adj[i].hpos = (scr_hbl_l << 16) | scr_hbl_r;
				vmodes_adj[i].vpos = (scr_vbl_t << 16) | scr_vbl_b;
				applied = 1;
			}
			if (empty < 0 && !vmodes_adj[i].mode) empty = i;
		}

		if (!applied && empty >= 0)
		{
			vmodes_adj[empty].mode = mode;
			vmodes_adj[empty].hpos = (scr_hbl_l << 16) | scr_hbl_r;
			vmodes_adj[empty].vpos = (scr_vbl_t << 16) | scr_vbl_b;
			applied = 1;
		}

		if (applied)
		{
			static char name[256];
			snprintf(name, sizeof(name), "%s_vadjust.dat", user_io_get_core_name());
			FileSaveConfig(name, vmodes_adj, sizeof(vmodes_adj));
		}
	}
}

// 0 - disable
// 1 - enable
// 2 - cancel
void bigmig_set_adjust(char n)
{
	if (bigmig_adjust && !n) store_vsize();
	bigmig_adjust = (n == 1) ? 1 : 0;
	if (n == 2) bigmig_adjust_vsize(1);
}

char bigmig_get_adjust()
{
	return bigmig_adjust;
}

void bigmig_ConfigVideo(unsigned char scanlines)
{
	spi_uio_cmd16(UIO_MM2_VID, (((scanlines >> 6) & 0x03) << 10) | (((scanlines >> 4) & 0x03) << 8) | (scanlines & 0x07));
}

void bigmig_ConfigAudio(unsigned char audio)
{
	spi_uio_cmd8(UIO_MM2_AUD, audio);
}

void bigmig_ConfigMemory(unsigned char memory)
{
	spi_uio_cmd8(UIO_MM2_MEM, memory);
}

void bigmig_ConfigCPU(unsigned char cpu)
{
	if ((cpu & BIGMIG_CPU_EMU68) && emu68_killswitch_engaged())
	{
		printf("[emu68] kill-switch engaged — stripping the Emu68-A9 bit from the CPU config sent to the core.\n");
		cpu &= (unsigned char)~BIGMIG_CPU_EMU68;
	}
	if (cpu & BIGMIG_CPU_EMU68)
		cpu = (unsigned char)((cpu & ~0x10) | (bigmig_config.dcache_off ? 0x10 : 0x00));
	spi_uio_cmd8(UIO_MM2_CPU, cpu & 0x3f);
}

void bigmig_ConfigChipset(void)
{
	spi_uio_cmd8(UIO_MM2_CHIP, (bigmig_config.chipset & ~BIGMIG_CHIPSET_CDTV) & 0x3f);
}

void bigmig_ConfigFloppy(unsigned char drives, unsigned char speed)
{
	spi_uio_cmd8(UIO_MM2_FLP, ((drives & 0x03) << 2) | (speed & 0x03));
}

void bigmig_ConfigAutofire(unsigned char autofire, unsigned char mask)
{
	uint16_t param = mask;
	param = (param << 8) | autofire;
	spi_uio_cmd16(UIO_MM2_JOY, param);
}

void bigmig_set_extcfg(unsigned int ext_cfg)
{
	bigmig_config.ext_cfg = ext_cfg;
#ifndef BIGMIG_DE25
	ext_cfg ^= BIGMIG_EXTCFG_TURBO_BLIT;
#endif

	spi_uio_cmd_cont(UIO_SET_STATUS2);
	spi32_w(0);
#ifdef BIGMIG_DE25
	spi32_w(bigmig_extcfg_wire(ext_cfg));
#else
	spi32_w(ext_cfg);
#endif
	DisableIO();
}

unsigned int bigmig_get_extcfg()
{
	return bigmig_config.ext_cfg;
}
