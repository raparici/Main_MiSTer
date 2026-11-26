/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: CD images as read-only bigmigHD units. */

#ifndef BIGMIGHD_CD_H
#define BIGMIGHD_CD_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BIGMIG_CD_BLOCK   2048u   /* the guest-visible sector size, always */

typedef struct bigmig_cd {
	int      fd;            /* open bin/iso, or -1                          */
	uint64_t track_off;     /* byte offset of the data track in the file    */
	uint32_t sector_bytes;  /* 2048 (cooked/iso) or 2352 (raw MODE1)        */
	uint32_t blocks;        /* data-track length in 2048-byte blocks        */
	char     desc[64];      /* "MODE1/2352 @150 frames" - for the log line  */
} bigmig_cd;

int bigmig_cd_open(const char *path, bigmig_cd *cd, const char **err_msg);

/* Read `count` 2048-byte blocks starting at `block` into dst.  Returns blocks served. */
uint32_t bigmig_cd_read(const bigmig_cd *cd, uint32_t block, uint32_t count, uint8_t *dst);

void bigmig_cd_close(bigmig_cd *cd);

#ifdef __cplusplus
}
#endif

#endif
