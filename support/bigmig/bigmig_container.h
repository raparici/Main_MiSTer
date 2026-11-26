/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: an MBR container with Amiga RDB disks inside, served as disk units. */

#ifndef BIGMIG_CONTAINER_H
#define BIGMIG_CONTAINER_H

#include <stdint.h>

/* One Amiga disk inside the container: the unit BigMig serves for it. */
struct bigmig_window {
	uint32_t base_lba;      /* file block that is the disk's block 0 (the RDSK block)       */
	uint32_t win_blocks;    /* blocks the unit serves - the MBR entry or the RDB's extent  */
	uint8_t  entry;         /* MBR entry number, for the console: 1-4 primary, 5+ logical  */
};

#define BIGMIG_MAX_WINDOWS 8

int bigmig_probe_container(int fd, uint64_t file_bytes, int unit,
                           struct bigmig_window *out, int max_out);

static inline uint64_t bigmig_unit_blocks(uint64_t file_bytes, uint32_t win_blocks)
{
	return win_blocks ? (uint64_t)win_blocks : (file_bytes >> 9);
}

static inline uint64_t bigmig_unit_file_off(uint32_t guest_lba, uint32_t voff, uint32_t base_lba)
{
	return ((uint64_t)guest_lba - voff + base_lba) << 9;
}

#endif
