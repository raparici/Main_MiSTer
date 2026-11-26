/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: one HDMI mode switch per RTG / native video change. */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <math.h>

#include "../../video.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "bigmig.h"

static int s_loaded, s_hold = 1, s_skipsame = 1, s_vsync = 1;
static int s_pending;                     /* a change seen once, waiting for the next poll to agree */
static uint32_t s_sig[12];
static int s_have_applied;                /* the descriptor of the last mode programmed */
static uint32_t s_applied[12];
static int s_have_last;                   /* s_last_items holds a mode this Main programmed */
static unsigned s_nsets;
static uint32_t s_last_items[32];
static double s_last_fpix;

static void load(void)
{
	if (s_loaded) return;
	s_loaded = 1;
	char b[256];
	int fd = open("/media/fat/config/bigmig-video-sync.txt", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	ssize_t n = read(fd, b, sizeof(b) - 1); close(fd);
	if (n <= 0) return;
	b[n] = 0;
	const char *k[3] = { "hold=", "skipsame=", "vsync=" }; int *v[3] = { &s_hold, &s_skipsame, &s_vsync };
	for (int i = 0; i < 3; i++) { const char *p = strstr(b, k[i]); if (p && (p[strlen(k[i])] == '0' || p[strlen(k[i])] == '1')) *v[i] = p[strlen(k[i])] - '0'; }
	printf("[bmvsync] settings from the file: hold=%d skipsame=%d vsync=%d\n", s_hold, s_skipsame, s_vsync);
}

static void sig_of(const VideoInfo *vi, uint32_t *s)
{
	s[0] = vi->width; s[1] = vi->height; s[2] = vi->interlaced; s[3] = vi->fb_en; s[4] = vi->fb_fmt; s[5] = vi->fb_width;
	s[6] = vi->fb_height; s[7] = vi->arx; s[8] = vi->ary; s[9] = vi->rotated;
	s[10] = vi->vtime >> 6;                /* the frame time, coarse: a few-ppm jitter must not look like a change */
	s[11] = vi->pixrep;
}

bool bigmig_vsync_hold(const VideoInfo *vi)
{
	load();
	if (!s_hold) return false;
	uint32_t s[12]; sig_of(vi, s);
	if (s_have_applied && !memcmp(s, s_applied, sizeof(s))) { s_pending = 0; return false; }   /* nothing new (a forced re-read) */
	if (s_have_applied && !s_applied[3] && s[3])                                         /* INTO RTG: at once */
	{
		s_pending = 0; memcpy(s_applied, s, sizeof(s));
		printf("[bmvsync] hold: into RTG (%ux%u) -- programmed at once\n", vi->fb_width, vi->fb_height);
		return false;
	}
	if (s_pending && !memcmp(s, s_sig, sizeof(s)))                                       /* two polls agree: go */
	{
		s_pending = 0; memcpy(s_applied, s, sizeof(s)); s_have_applied = 1;
		return false;
	}
	memcpy(s_sig, s, sizeof(s));
	s_pending = 1;
	printf("[bmvsync] hold: %ux%u fb %u %ux%u -- waiting for the next poll to agree\n", vi->width, vi->height, vi->fb_en, vi->fb_width, vi->fb_height);
	return true;
}

bool bigmig_vsync_pending(void) { return s_pending != 0; }

bool bigmig_vsync_should_set(const uint32_t *items, double fpix)
{
	load();
	if (s_skipsame && s_have_last && !memcmp(items, s_last_items, sizeof(s_last_items)) &&
	    fabs(fpix - s_last_fpix) <= 0.0005 * (s_last_fpix > 0 ? s_last_fpix : 1.0))
	{
		printf("[bmvsync] skipsame: the same mode (%u x %u, Fpix %.4f) -- not programmed again\n", items[1], items[5], fpix);
		return false;
	}
	memcpy(s_last_items, items, sizeof(s_last_items));
	s_last_fpix = fpix;
	s_have_last = 1;
	s_nsets++;
	return true;
}

/* called right before UIO_SET_VIDEO: wait for the HDMI output's vsync, only when it is known to run */
void bigmig_vsync_wait(void)
{
	load();
	if (!s_vsync || s_nsets < 2) return;   /* the first set after a core load: no HDMI timing of ours runs yet */
	spi_uio_cmd(UIO_WAIT_VSYNC);
}
