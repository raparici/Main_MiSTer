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

#define BIGMIG_KBD_FIFO_SIZE  16   // must be power of 2
static unsigned short bm_kbd_fifo[BIGMIG_KBD_FIFO_SIZE];
static unsigned char bm_kbd_fifo_r = 0, bm_kbd_fifo_w = 0;
static long bm_kbd_timer = 0;
static char bm_caps_lock_toggle = 0;

static void bm_kbd_fifo_send(uint32_t code)
{
	spi_uio_cmd8((code&OSD) ? UIO_KBD_OSD : UIO_KEYBOARD, code & 0xff);
	bm_kbd_timer = GetTimer(10);  // next key after 10ms earliest
}

static void bm_kbd_fifo_enqueue(unsigned short code)
{
	// if fifo full just drop the value. This should never happen
	if (((bm_kbd_fifo_w + 1)&(BIGMIG_KBD_FIFO_SIZE - 1)) == bm_kbd_fifo_r)
		return;

	// store in queue
	bm_kbd_fifo[bm_kbd_fifo_w] = code;
	bm_kbd_fifo_w = (bm_kbd_fifo_w + 1)&(BIGMIG_KBD_FIFO_SIZE - 1);
}

// send pending bytes if timer has run up
static void bm_kbd_fifo_poll()
{
	// timer enabled and runnig?
	if (bm_kbd_timer && !CheckTimer(bm_kbd_timer))
		return;

	bm_kbd_timer = 0;  // timer == 0 means timer is not running anymore

	if (bm_kbd_fifo_w == bm_kbd_fifo_r)
		return;

	bm_kbd_fifo_send(bm_kbd_fifo[bm_kbd_fifo_r]);
	bm_kbd_fifo_r = (bm_kbd_fifo_r + 1)&(BIGMIG_KBD_FIFO_SIZE - 1);
}

void bigmig_rtc_reset(void)
{
	rtc_timer = 0;
}

void bigmig_send_keycode(unsigned short key, int press)
{
	if (press > 1) return;

	uint32_t code = get_amiga_code(key);
	if (code == NONE) return;

	if (code & CAPS_TOGGLE)
	{
		if (press)
		{
			// send alternating make and break codes for caps lock
			if(bm_caps_lock_toggle) code |= 0x80;
			bm_caps_lock_toggle ^= HID_LED_CAPS_LOCK;
			user_io_set_kbd_led(HID_LED_CAPS_LOCK, bm_caps_lock_toggle);
		}
		else
		{
			return;
		}
	}
	else
	{
		// amiga has "break" marker in msb
		if (!press) code |= 0x80;
	}

	code &= 0xff;
	if (amiga_get_adjust())
	{
		if (code == 0x44)
		{
			amiga_set_adjust(0);
			res_timer = 0;
			return;
		}

		if (code == 0x45)
		{
			Info("Canceled");
			res_timer = 0;
			amiga_set_adjust(2);
			return;
		}
		code |= OSD;
	}

	// send immediately if possible
	if (CheckTimer(bm_kbd_timer) && (bm_kbd_fifo_w == bm_kbd_fifo_r))
	{
		bm_kbd_fifo_send(code);
	}
	else
	{
		bm_kbd_fifo_enqueue(code);
	}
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

	bm_kbd_fifo_poll();   /* BigMig's own FIFO (above) */

	if (!rtc_timer || CheckTimer(rtc_timer))
	{
		// Update once per minute should be enough
		rtc_timer = GetTimer(60000);
		user_io_send_rtc(1);   /* upstream renamed send_rtc */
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
