/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: reads the firmware's board map, which tells the disk and share services where the guest's RAM boards are (DE10-Nano). */

#ifndef BIGMIG_DE25   /* DE10 only: the DE25 has no such block (its firmware, its contract) */
#ifndef BIGMIG_BMAP_H
#define BIGMIG_BMAP_H

#include <stdint.h>
#include <string.h>

#define BIGMIG_BMAP_PAGE_PA   0x287F2000u
#define BIGMIG_BMAP_PAGE_OFF  0x8C0u         /* fw amiga_memmap.h BMAP_OFFSET 0x28C0, within that page */
#define BIGMIG_BMAP_PA        (BIGMIG_BMAP_PAGE_PA + BIGMIG_BMAP_PAGE_OFF)
#define BIGMIG_BMAP_MAGIC     0x424D4150u    /* 'BMAP' */
#define BIGMIG_BMAP_MAX       10u            /* fw BMAP_MAX */
#define BIGMIG_BMAP_WORDS     (4u + 4u * BIGMIG_BMAP_MAX)
#define BIGMIG_BMAP_LAYOUT_B2 1u             /* word [2] & 0xFF */
#define BIGMIG_BMAP_ID_Z2RAM  0x6D730010u    /* fw cpuram_boards.c: the Zorro II RAM board, er_Manufacturer << 16 | er_Product */
#define BIGMIG_BMAP_ID_Z3RAM  0x139C0010u    /* the Zorro III RAM board */
#define BIGMIG_BMAP_ID_CPRA   0x43505241u    /* 'CPRA': the CPU-local RAM region, always the last row */

struct bigmig_bmap
{
	uint32_t gen;
	uint32_t on;                     /* 1 = a CPRA row: the CPU RAM map.  0 = the classic map (consumers: as before) */
	uint32_t z2_ddr, z2_bytes;       /* 0 bytes = no configured Z2 RAM row */
	uint32_t z3_ddr, z3_bytes;       /* 0 bytes = no configured Z3 RAM row */
	uint32_t low_ddr, low_bytes;     /* 0 bytes = the region is not mapped (its row's DDR is 0) */
};

static inline int bigmig_bmap_parse(const uint32_t *w, struct bigmig_bmap *m)
{
	memset(m, 0, sizeof(*m));
	if (w[0] != BIGMIG_BMAP_MAGIC || (w[2] & 0xFFu) != BIGMIG_BMAP_LAYOUT_B2 || w[3] == 0u || w[3] > BIGMIG_BMAP_MAX)
		return 0;
	m->gen = w[1];
	for (uint32_t i = 0; i < w[3]; i++)
	{
		const uint32_t *e = w + 4u + 4u * i;
		if (e[3] == BIGMIG_BMAP_ID_CPRA)
		{
			m->on = 1u;
			if (e[0] && e[2]) { m->low_ddr = e[2]; m->low_bytes = e[1]; }
		}
		else if (e[3] == BIGMIG_BMAP_ID_Z3RAM && e[0] && e[2] && !m->z3_bytes) { m->z3_ddr = e[2]; m->z3_bytes = e[1]; }
		else if (e[3] == BIGMIG_BMAP_ID_Z2RAM && e[0] && e[2] && !m->z2_bytes) { m->z2_ddr = e[2]; m->z2_bytes = e[1]; }
	}
	return 1;
}

#define BIGMIG_BMAP_NONE  0   /* in no RAM row */
#define BIGMIG_BMAP_RAM   1   /* wholly in the Z2 or the Z3 RAM row's backing */
#define BIGMIG_BMAP_LOW   2   /* wholly in the CPU-local region's backing */
static inline int bigmig_bmap_in(uint32_t a, uint32_t len, uint32_t base, uint32_t bytes)
{
	return bytes && a >= base && (uint64_t)a + len <= (uint64_t)base + bytes;
}
static inline int bigmig_bmap_class(const struct bigmig_bmap *m, uint32_t phys, uint32_t len)
{
	if (bigmig_bmap_in(phys, len, m->z3_ddr, m->z3_bytes) || bigmig_bmap_in(phys, len, m->z2_ddr, m->z2_bytes))
		return BIGMIG_BMAP_RAM;
	if (bigmig_bmap_in(phys, len, m->low_ddr, m->low_bytes)) return BIGMIG_BMAP_LOW;
	return BIGMIG_BMAP_NONE;
}

static inline uint32_t bigmig_bmap_word(const volatile uint32_t *blk, unsigned i)
{
	return __builtin_bswap32(blk[i]);
}

static inline int bigmig_bmap_read(const volatile uint32_t *blk, struct bigmig_bmap *m)
{
	uint32_t w[BIGMIG_BMAP_WORDS];
	memset(m, 0, sizeof(*m));
	if (!blk) return 0;
	for (int tries = 0; tries < 3; tries++)
	{
		if (bigmig_bmap_word(blk, 0) != BIGMIG_BMAP_MAGIC) return 0;
		uint32_t g = bigmig_bmap_word(blk, 1);
		__sync_synchronize();
		for (unsigned i = 0; i < BIGMIG_BMAP_WORDS; i++) w[i] = bigmig_bmap_word(blk, i);
		__sync_synchronize();
		if (bigmig_bmap_word(blk, 0) == BIGMIG_BMAP_MAGIC && bigmig_bmap_word(blk, 1) == g && w[1] == g)
			return bigmig_bmap_parse(w, m);
	}
	return 0;
}

#endif /* BIGMIG_BMAP_H */
#endif /* !BIGMIG_DE25 */
