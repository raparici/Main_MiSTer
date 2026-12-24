/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the machine's umbrella header, the one header the framework includes for it. */

#ifndef __BIGMIG_H__
#define __BIGMIG_H__

#include "bigmighd.h"
#include "bigmighd_cd.h"
#include "bigmig_share.h"
#include "bigmig_wake_rt.h"
#include "bigmig_zznet.h"
#include "bigmig_uaesnd.h"
#include "bigmig_hostspeed.h"
#include "bigmig_osd.h"
#include "bigmig_menu.h"
#include "bigmig_update.h"
#include "bigmig_update_auto.h"   /* Check Updates at core start: _start / _tick / _seen */
#include "bigmig_config.h"
#include "bigmig_boot.h"
#include "bigmig_fpga.h"
#include "emu68_loader.h"
#include "emu68_amp.h"
#include "bigmig_config.h"
#include "bigmig_boot.h"
#include "bigmig_fpga.h"
#include "emu68_loader.h"
#include "emu68_amp.h"

#include "../../user_io.h"

char is_bigmig();
#ifdef BIGMIG_DE25
/* DE25 (Ruben Aparicio (@raparici)): forget is_bigmig()'s verdict; user_io_read_core_name()
   calls it beside upstream's own resets, so the latch follows the core name it was taken from. */
#endif
#ifdef BIGMIG_DE25
void bigmig_name_forget(void);
#endif

#define tk_mark(what)   do { } while (0)
#define tk_watchdog(on) do { } while (0)

const char *bigmig_video_type_label(int rtg);   /* "RTG" / "OCS-A2000" / "ECS" / "AGA"   */

struct VideoInfo;
bool bigmig_vsync_hold(const VideoInfo *vi);
bool bigmig_vsync_pending(void);                        /* a held change waits for the next poll                */
bool bigmig_vsync_should_set(const uint32_t *items, double fpix);
void bigmig_vsync_wait(void);                           /* UIO_WAIT_VSYNC before UIO_SET_VIDEO (guarded)        */
const char *bigmig_video_mode_tag(int rtg);     /* short form for the OSD title: 3 chars  */
#ifdef BIGMIG_DE25
int de25_scaler_fb_active(void);
int emu68_de25_host_temp_mc(void);
int emu68_de25_jit_live(void);
int emu68_de25_jit_cache_live(int *guest);
int emu68_de25_jit_caps(void);
#endif

void InfoQueued(const char *message, int timeout = 2000);

#ifdef BIGMIG_DE25
void bigmig_io_init(void);     /* user_io: init starts, before anything resets the core */
#endif
void bigmig_core_init(void);   /* user_io: the core has just been loaded */
void bigmig_poll(void);        /* user_io: the per-round machine poll     */
void bigmig_rtc_reset(void);
void bigmig_send_keycode(unsigned short key, int press);   /* user_io: BigMig's Amiga key path */

int  amiga_get_adjust(void);
void amiga_set_adjust(char n);
void amiga_adjust_vsize(char force);

#endif
