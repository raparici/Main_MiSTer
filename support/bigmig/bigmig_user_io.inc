/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the user_io.cpp hooks (core identify, the keyboard and the per-frame services). */

static int is_bigmig_type = 0;
char is_bigmig()
{
#ifdef BIGMIG_DE25
	/* DE25 (Ruben Aparicio (@raparici)): the same early latch as
	   is_menu() (user_io.cpp).  orig_name is empty until user_io_read_core_name() fills it, and
	   any call before that -- an early OsdSetSize(), the cfg-name path -- would cache "not
	   BigMig" (2) for the life of the process.  Latch only once the name is known, and forget
	   the verdict whenever the name is re-read (bigmig_name_forget, below).  On the DE10 the
	   latch was never cleared; nothing there happened to ask before the name was read. */
#endif
#ifdef BIGMIG_DE25
	if (!is_bigmig_type && orig_name[0]) is_bigmig_type = strcasecmp(orig_name, "bigmig") ? 2 : 1;
#else
	if (!is_bigmig_type) is_bigmig_type = strcasecmp(orig_name, "bigmig") ? 2 : 1;
#endif
	return (is_bigmig_type == 1);
}
#ifdef BIGMIG_DE25
/* DE25: called by user_io_read_core_name() next to upstream's own `is_*_type = 0` resets --
   the latch is static to this file, which is included after that function. */
void bigmig_name_forget(void)
{
	is_bigmig_type = 0;
}
#endif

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
#ifdef BIGMIG_DE25
	bigmig_update_auto_tick();
#else
	bigmig_update_auto_tick();
#endif
#ifdef BIGMIG_DE25
	emu68_watch_poll();
	{
		static unsigned long board_timer;
		if (!board_timer || CheckTimer(board_timer))
		{
			board_timer = GetTimer(2000);
			emu68_de25_board_info_poll();
		}
	}
#endif
}
#ifdef BIGMIG_DE25

/* ── Main start ─────────────────────────────────────────────────────────────────────────── */
#endif
#ifdef BIGMIG_DE25
void bigmig_io_init(void)
{
	emu68_stop();
}
#endif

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
