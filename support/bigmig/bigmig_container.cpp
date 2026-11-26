/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: finds the Amiga RDB disks inside an MBR-partitioned image. */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>

#include "bigmig_container.h"

#define MBR_TABLE_OFF     0x1BE
#define MBR_SIG_OFF       0x1FE
#define MBR_TYPE_AMIGA    0x76    /* Amithlon / WinUAE / Emu68's "this is an Amiga disk" type */
#define MBR_TYPE_EXT_CHS  0x05    /* extended partition, the two spellings                    */
#define MBR_TYPE_EXT_LBA  0x0F
#define ENTRY_KIND_EBR    0xFF    /* internal: an EBR sector - a neighbour nothing may overlap */
#define GATE1_BLOCKS      16      /* RDB_LOCATION_LIMIT - and exactly what guess_geometry() scans */
#define SPEC_BLOCKS       16      /* where the RDB spec says an RDSK lives: the unit's first 16 */
#define ALIGN_BLOCKS      2048    /* 1 MiB: the boundary partitioning tools put things on      */
#define ALIGN_PROBES      64      /* ... probed at every 1 MiB boundary up to 64 MiB in        */
#define LINEAR_BLOCKS     4096    /* the last resort: the partition's first 2 MiB, every block */
#define SCAN_CHUNK_BLOCKS 128     /* 64 KiB per pread during the linear scan                   */
#define EBR_MAX_LINKS     32      /* an EBR chain longer than this is refused, not followed    */
#define MAX_ENTRIES       (4 + EBR_MAX_LINKS * 2)

struct mbr_entry {
	uint8_t  boot, type;
	uint32_t lba, len;      /* absolute file blocks (logical entries are made absolute)  */
	uint8_t  num;           /* 1-4 primary, 5+ logical, 0 for an EBR sector              */
	uint8_t  container;     /* 1: an extended-partition entry - a box, not a neighbour   */
};

static uint32_t rd_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t rd_le32(const uint8_t *p)
{
	return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

/* `n` bytes from file block `lba`.  Returns the bytes read (short only at EOF), -1 on error. */
static ssize_t read_blocks(int fd, uint64_t lba, void *buf, size_t n)
{
	size_t done = 0;
	while (done < n)
	{
		ssize_t r = pread(fd, (uint8_t *)buf + done, n - done, (off_t)((lba << 9) + done));
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) return -1;
		if (r == 0) break;
		done += (size_t)r;
	}
	return (ssize_t)done;
}

static int is_rdsk_magic(const uint8_t *blk)
{
	return blk[0] == 'R' && blk[1] == 'D' && blk[2] == 'S' && blk[3] == 'K';
}

static int has_rdsk_in_head(const uint8_t *head, uint64_t blocks)
{
	for (uint64_t i = 0; i < blocks; i++)
		if (is_rdsk_magic(head + i * 512)) return 1;
	return 0;
}

static int rdsk_checksum_valid(const uint8_t *blk)
{
	if (!is_rdsk_magic(blk)) return 0;
	uint32_t n = rd_be32(blk + 4);                 /* rdb_SummedLongs; 64 on every real disk */
	if (n < 3 || n > 128) return 0;
	uint32_t sum = 0;
	for (uint32_t i = 0; i < n; i++) sum += rd_be32(blk + 4 * i);
	if (sum != 0) return 0;
	return 1;
}

static int is_bare_filesystem(const uint8_t *blk)
{
	if ((!memcmp(blk, "DOS", 3) || !memcmp(blk, "PFS", 3) || !memcmp(blk, "PDS", 3) ||
	     !memcmp(blk, "SFS", 3)) && blk[3] < 0x20) return 1;
	if (!memcmp(blk, "muFS", 4)) return 1;
	return 0;
}

/* The first checksum-valid RDSK among `blocks` blocks of `buf`, or -1. */
static int64_t first_valid_rdsk(const uint8_t *buf, uint64_t blocks)
{
	for (uint64_t b = 0; b < blocks; b++)
		if (rdsk_checksum_valid(buf + b * 512)) return (int64_t)b;
	return -1;
}

static int64_t find_rdsk(int fd, uint64_t part_lba, uint64_t span, uint8_t *blk, const char **how)
{
	uint8_t buf[SCAN_CHUNK_BLOCKS * 512];
	int64_t hit;

	uint64_t n = span < SPEC_BLOCKS ? span : SPEC_BLOCKS;                          /* (a) */
	if (read_blocks(fd, part_lba, buf, (size_t)(n * 512)) == (ssize_t)(n * 512) &&
	    (hit = first_valid_rdsk(buf, n)) >= 0)
	{
		memcpy(blk, buf + hit * 512, 512);
		*how = "the spec's first 16 blocks";
		return hit;
	}

	for (uint64_t k = 1; k <= ALIGN_PROBES; k++)                                    /* (b) */
	{
		uint64_t off = k * ALIGN_BLOCKS;
		if (off >= span) break;
		n = span - off < SPEC_BLOCKS ? span - off : SPEC_BLOCKS;
		if (read_blocks(fd, part_lba + off, buf, (size_t)(n * 512)) != (ssize_t)(n * 512)) break;
		if ((hit = first_valid_rdsk(buf, n)) >= 0)
		{
			memcpy(blk, buf + hit * 512, 512);
			*how = "the 1 MiB-aligned probe";
			return (int64_t)off + hit;
		}
	}

	uint64_t lin = span < LINEAR_BLOCKS ? span : LINEAR_BLOCKS;                   /* (c) */
	for (uint64_t off = 0; off < lin; off += SCAN_CHUNK_BLOCKS)
	{
		n = lin - off < SCAN_CHUNK_BLOCKS ? lin - off : SCAN_CHUNK_BLOCKS;
		ssize_t got = read_blocks(fd, part_lba + off, buf, (size_t)(n * 512));
		if (got < 0) break;
		if ((hit = first_valid_rdsk(buf, (uint64_t)got / 512)) >= 0)
		{
			memcpy(blk, buf + hit * 512, 512);
			*how = "the linear scan of the first 2 MiB";
			return (int64_t)off + hit;
		}
	}
	return -1;
}

/* One MBR entry, made absolute.  `base` is what its LBA field is relative to. */
static void parse_entry(const uint8_t *p, uint64_t base, struct mbr_entry *e)
{
	e->boot = p[0];
	e->type = p[4];
	uint64_t lba = (uint64_t)rd_le32(p + 8) + base;
	e->lba = lba > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)lba;
	e->len = rd_le32(p + 12);
	e->num = 0;
	e->container = 0;
}

/* Gate 4 for one entry: the reason it is implausible, or NULL. */
static const char *implausible(const struct mbr_entry *e, uint64_t file_blocks)
{
	if (e->boot != 0x00 && e->boot != 0x80) return "boot flag";
	if (!e->lba || !e->len)                 return "zero start or length";
	if (e->lba >= file_blocks)              return "starts past EOF";
	return NULL;
}

static int walk_ebr_chain(int fd, uint64_t file_blocks, int unit, const struct mbr_entry *ext,
                          struct mbr_entry *e, int *n, int *next_num)
{
	uint8_t sec[512];
	int n0 = *n;
	uint64_t ebr_base = ext->lba;
	uint64_t ebr_end  = (uint64_t)ext->lba + ext->len;
	uint64_t cur = ebr_base;
	const char *why = NULL;

	for (int link = 0; link < EBR_MAX_LINKS && *n + 2 <= MAX_ENTRIES; link++)
	{
		if (read_blocks(fd, cur, sec, 512) != 512) { why = "EBR sector unreadable"; break; }
		if (sec[MBR_SIG_OFF] != 0x55 || sec[MBR_SIG_OFF + 1] != 0xAA) { why = "EBR without a signature"; break; }

		struct mbr_entry *ebr = &e[(*n)++];              /* the EBR sector itself: a neighbour */
		ebr->boot = 0; ebr->type = ENTRY_KIND_EBR; ebr->lba = (uint32_t)cur; ebr->len = 1;
		ebr->num = 0; ebr->container = 0;

		struct mbr_entry lg;
		parse_entry(sec + MBR_TABLE_OFF, cur, &lg);      /* logical: relative to THIS EBR    */
		if (lg.type)
		{
			const char *bad = implausible(&lg, file_blocks);
			if (!bad && ((uint64_t)lg.lba + lg.len > ebr_end)) bad = "runs past the extended partition";
			if (bad)
			{
				printf("[bigmigHD] unit %d: EBR link %d: logical entry (type 0x%02x) is implausible (%s): extended partition refused\n",
				       unit, link + 1, lg.type, bad);
				*n = n0;
				return 0;
			}
			lg.num = (uint8_t)(*next_num)++;
			e[(*n)++] = lg;
		}

		struct mbr_entry nx;
		parse_entry(sec + MBR_TABLE_OFF + 16, ebr_base, &nx);   /* next link: relative to the extended partition */
		if (!nx.type) return 1;                                   /* end of the chain */
		if (nx.type != MBR_TYPE_EXT_CHS && nx.type != MBR_TYPE_EXT_LBA) { why = "next-link type is not an extended entry"; break; }
		uint64_t next = (uint64_t)rd_le32(sec + MBR_TABLE_OFF + 16 + 8) + ebr_base;
		if (next <= cur)                                 { why = "next link points backwards"; break; }
		if (next >= ebr_end || next >= file_blocks)      { why = "next link points past the extended partition or EOF"; break; }
		cur = next;
	}

	printf("[bigmigHD] unit %d: EBR chain of entry %d refused (%s): its logical partitions are ignored\n",
	       unit, ext->num, why ? why : "longer than 32 links");
	*n = n0;
	return 0;
}

/* Which entry (index) overlaps [lo, hi), ignoring `self` and the extended containers; -1 if none. */
static int overlapping_entry(const struct mbr_entry *e, int n, int self, uint64_t lo, uint64_t hi)
{
	for (int j = 0; j < n; j++)
	{
		if (j == self || !e[j].type || e[j].container) continue;
		uint64_t s = e[j].lba, t = (uint64_t)e[j].lba + e[j].len;
		if (lo < t && s < hi) return j;
	}
	return -1;
}

static uint64_t window_bound(const uint8_t *rdb, uint64_t base, uint64_t mbr_win, uint64_t file_blocks,
                             const struct mbr_entry *e, int n, int self, int unit, char *bound, size_t bsz)
{
	uint64_t cyl = rd_be32(rdb + 64), sec = rd_be32(rdb + 68), heads = rd_be32(rdb + 72);
	uint64_t hicyl = rd_be32(rdb + 140), cylblocks = rd_be32(rdb + 144);
	uint64_t a = cyl * heads * sec;
	uint64_t b = (hicyl + 1) * cylblocks;
	if (a != b)
		printf("[bigmigHD] unit %d:   RDB geometry disagrees with itself: %llu x %llu x %llu = %llu blocks, (HiCyl %llu + 1) x %llu = %llu; taking the larger\n",
		       unit, (unsigned long long)cyl, (unsigned long long)heads, (unsigned long long)sec, (unsigned long long)a, (unsigned long long)hicyl, (unsigned long long)cylblocks, (unsigned long long)b);
	uint64_t rdb_win = a > b ? a : b;
	uint64_t room = file_blocks - base;

	if (rdb_win == 0)
	{
		snprintf(bound, bsz, "MBR entry (RDB declares no extent)");
		return mbr_win;
	}
	if (rdb_win > mbr_win)
	{
		int j = rdb_win <= room ? overlapping_entry(e, n, self, base + mbr_win, base + rdb_win) : -1;
		if (rdb_win <= room && j < 0)
		{
			printf("[bigmigHD] unit %d:   RDB declares %llu blocks, %llu past the MBR entry: window extended to the RDB extent\n",
			       unit, (unsigned long long)rdb_win, (unsigned long long)(rdb_win - mbr_win));
			snprintf(bound, bsz, "RDB extent (extends %llu blocks past the MBR entry)", (unsigned long long)(rdb_win - mbr_win));
			return rdb_win;
		}
		if (rdb_win > room)
			printf("[bigmigHD] unit %d:   WARNING: RDB declares %llu blocks but the file holds only %llu from the RDSK: the last %llu blocks are unreadable\n",
			       unit, (unsigned long long)rdb_win, (unsigned long long)room, (unsigned long long)(rdb_win - room));
		else
			printf("[bigmigHD] unit %d:   WARNING: RDB declares %llu blocks, %llu past the MBR entry, but entry %d starts at %u: the last %llu blocks are unreachable\n",
			       unit, (unsigned long long)rdb_win, (unsigned long long)(rdb_win - mbr_win), e[j].num, e[j].lba,
			       (unsigned long long)(rdb_win - mbr_win));
		snprintf(bound, bsz, "MBR entry (RDB declares %llu, %s)", (unsigned long long)rdb_win,
		         rdb_win > room ? "more than the file holds" : "blocked by a neighbour");
		return mbr_win;
	}
	if (rdb_win < mbr_win)
	{
		snprintf(bound, bsz, "MBR entry (RDB declares %llu, %llu spare)", (unsigned long long)rdb_win, (unsigned long long)(mbr_win - rdb_win));
		return mbr_win;
	}
	snprintf(bound, bsz, "MBR entry = RDB extent");
	return mbr_win;
}

int bigmig_probe_container(int fd, uint64_t file_bytes, int unit,
                           struct bigmig_window *out, int max_out)
{
	int found = 0;
	for (int i = 0; i < max_out; i++) { out[i].base_lba = 0; out[i].win_blocks = 0; out[i].entry = 0; }

	uint64_t file_blocks = file_bytes >> 9;
	if (file_blocks == 0) return 0;                /* shorter than one block: nothing to read */

	uint8_t head[GATE1_BLOCKS * 512];
	memset(head, 0, sizeof(head));
	uint64_t want = file_blocks < GATE1_BLOCKS ? file_blocks : GATE1_BLOCKS;
	if (read_blocks(fd, 0, head, (size_t)(want * 512)) != (ssize_t)(want * 512)) return 0;

	if (has_rdsk_in_head(head, want)) return 0;                 /* gate 1: a disk image      */
	if (is_bare_filesystem(head)) return 0;                     /* gate 2: a partition image */

	if (head[MBR_SIG_OFF] != 0x55 || head[MBR_SIG_OFF + 1] != 0xAA) return 0;

	struct mbr_entry e[MAX_ENTRIES];
	int n = 0, used = 0, amiga = 0, next_num = 5;
	for (int i = 0; i < 4; i++)
	{
		parse_entry(head + MBR_TABLE_OFF + 16 * i, 0, &e[n]);
		e[n].num = (uint8_t)(i + 1);
		if (!e[n].type) { n++; continue; }         /* type 0 = unused, whatever the rest says */
		used++;
		const char *bad = implausible(&e[n], file_blocks);
		if (bad)
		{
			printf("[bigmigHD] unit %d: MBR signature, but entry %d (type 0x%02x) is implausible (%s): left as a plain image\n",
			       unit, i + 1, e[n].type, bad);
			return 0;
		}
		if (e[n].type == MBR_TYPE_EXT_CHS || e[n].type == MBR_TYPE_EXT_LBA) e[n].container = 1;
		n++;
	}
	for (int i = 0; i < 4; i++)                    /* the extended partitions' logical entries */
		if (e[i].container)
		{
			int before = n;
			walk_ebr_chain(fd, file_blocks, unit, &e[i], e, &n, &next_num);
			for (int j = before; j < n; j++) if (e[j].type && e[j].type != ENTRY_KIND_EBR) used++;
		}
	for (int i = 0; i < n; i++) if (e[i].type == MBR_TYPE_AMIGA) amiga++;
	if (!amiga)
	{
		printf("[bigmigHD] unit %d: MBR container with %d partition(s) but no type-0x76 (Amiga) entry: left as a plain image\n",
		       unit, used);
		return 0;
	}

	for (int i = 0; i < n; i++)
	{
		if (e[i].type != MBR_TYPE_AMIGA) continue;

		uint64_t pend = (uint64_t)e[i].lba + e[i].len;               /* exclusive, 64-bit */
		uint64_t end  = pend < file_blocks ? pend : file_blocks;
		uint64_t span = end - e[i].lba;

		printf("[bigmigHD] unit %d: MBR container: entry %d%s type 0x76 @ LBA %u, %u blocks\n",
		       unit, e[i].num, e[i].num > 4 ? " (logical)" : "", e[i].lba, e[i].len);

		uint8_t rdb[512];
		const char *how = "";
		int64_t hit = find_rdsk(fd, e[i].lba, span, rdb, &how);
		if (hit < 0)
		{
			printf("[bigmigHD] unit %d:   no checksum-valid RDSK in its first 16 blocks, at any 1 MiB boundary up to 64 MiB, or in its first 2 MiB: left as a plain image\n",
			       unit);
			continue;
		}

		uint32_t bb = rd_be32(rdb + 16);                              /* rdb_BlockBytes */
		if (bb != 512)
		{
			printf("[bigmigHD] unit %d:   RDB block size %u on a 512-byte-sector unit: unsupported, left as a plain image\n",
			       unit, bb);
			continue;
		}

		uint64_t base = (uint64_t)e[i].lba + (uint64_t)hit;
		if (pend > file_blocks)
			printf("[bigmigHD] unit %d:   partition end %llu is past EOF (%llu blocks): window clamped\n",
			       unit, (unsigned long long)pend, (unsigned long long)file_blocks);
		uint64_t mbr_win = end - base;                                /* > 0: hit < span     */

		char bound[96];
		uint64_t win = window_bound(rdb, base, mbr_win, file_blocks, e, n, i, unit, bound, sizeof(bound));

		int j = overlapping_entry(e, n, i, base, base + win);
		if (j >= 0)
		{
			printf("[bigmigHD] unit %d:   refused: window [%llu, %llu) overlaps entry %d [%u, %llu): left as a plain image\n",
			       unit, (unsigned long long)base, (unsigned long long)(base + win), e[j].num,
			       e[j].lba, (unsigned long long)((uint64_t)e[j].lba + e[j].len));
			continue;
		}

		if (found >= max_out)
		{
			printf("[bigmigHD] unit %d:   entry %d: window not reported (more than %d windows in one container)\n",
			       unit, e[i].num, max_out);
			continue;
		}
		out[found].base_lba   = (uint32_t)base;                       /* < file_blocks <= 2^32 */
		out[found].win_blocks = (uint32_t)win;                        /* <= 2^32 - base        */
		out[found].entry      = e[i].num;
		printf("[bigmigHD] unit %d:   Amiga RDB at partition block %lld (found by %s) -> file LBA %u, window %u blocks (%u MB); bound: %s\n",
		       unit, (long long)hit, how, out[found].base_lba, out[found].win_blocks, out[found].win_blocks / 2048, bound);
		found++;
	}

	return found;
}
