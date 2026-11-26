/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the user_io.cpp hooks (core identify, the keyboard and the per-frame services). */

static int is_bigmig_type = 0;
char is_bigmig()
{
	if (!is_bigmig_type) is_bigmig_type = strcasecmp(orig_name, "bigmig") ? 2 : 1;
	return (is_bigmig_type == 1);
}

void bigmig_poll(void)
{
	//HDD & FDD query
	unsigned char  c1, c2;
	EnableFpga();
	uint16_t tmp = spi_w(0);
	c1 = (uint8_t)(tmp >> 8); // cmd request and drive number
	c2 = (uint8_t)tmp;      // track number
	spi_w(0);
	spi_w(0);
	DisableFpga();
	sysled_enable(0);
	HandleFDD(c1, c2);
	sysled_enable(1);

	uint16_t sd_req = ide_check();
	if (sd_req & 0x0100) ide_cdda_send_sector();
	UpdateDriveStatus();

	kbd_fifo_poll();

	if (!rtc_timer || CheckTimer(rtc_timer))
	{
		// Update once per minute should be enough
		rtc_timer = GetTimer(60000);
		send_rtc(1);
	}

	bigmig_wake_main_round();
	bigmig_share_poll();
	if (bigmig_config.zznet_on) bigmig_zznet_poll();
	bigmig_update_auto_tick();
}

/* ── core load ──────────────────────────────────────────────────────────────────────────── */
void bigmig_core_init(void)
{
	printf("Identified BigMig (Minimig-Emu68A9 hybrid) core");
	bigmig_BootInit();
	if (bigmig_config.zznet_on) bigmig_zznet_start();
	bigmig_uaesnd_start();
	bigmig_update_auto_start();
}

int  amiga_get_adjust(void)     { return is_bigmig() ? bigmig_get_adjust() : minimig_get_adjust(); }
void amiga_set_adjust(char n)   { if (is_bigmig()) bigmig_set_adjust(n); else minimig_set_adjust(n); }
void amiga_adjust_vsize(char f) { if (is_bigmig()) bigmig_adjust_vsize(f); else if (is_minimig()) minimig_adjust_vsize(f); }
