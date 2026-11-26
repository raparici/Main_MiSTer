/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: CD images (iso, bin/cue) as read-only bigmigHD units. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>

#include "bigmighd_cd.h"

/* MODE1 raw sector layout: 12 sync + 3 address + 1 mode, then 2048 user bytes. */
#define RAW_HDR   16u
#define FRAME_2352 2352u

static int open_ro(const char *path)
{
	return open(path, O_RDONLY);
}

static uint64_t file_size(int fd)
{
	struct stat st;
	if (fstat(fd, &st) != 0) return 0;
	return (uint64_t)st.st_size;
}

static const char *ext_of(const char *path)
{
	const char *dot = strrchr(path, '.');
	return dot ? dot + 1 : "";
}

/* .cue lines are tiny; a fixed buffer is fine.  Quoted or bare filenames both occur. */
static int cue_filename(const char *line, char *out, size_t outlen)
{
	const char *q = strchr(line, '"');
	if (q) {
		const char *e = strchr(q + 1, '"');
		if (!e || (size_t)(e - q - 1) >= outlen) return -1;
		memcpy(out, q + 1, (size_t)(e - q - 1));
		out[e - q - 1] = 0;
		return 0;
	}
	/* bare: FILE name.bin BINARY */
	if (sscanf(line, " FILE %255s", out) == 1) return 0;
	return -1;
}

/* mm:ss:ff -> frames (75 frames per second) */
static long msf_frames(const char *s)
{
	int m, sec, f;
	if (sscanf(s, "%d:%d:%d", &m, &sec, &f) != 3) return -1;
	if (sec < 0 || sec > 59 || f < 0 || f > 74 || m < 0) return -1;
	return ((long)m * 60 + sec) * 75 + f;
}

int bigmig_cd_open(const char *path, bigmig_cd *cd, const char **err_msg)
{
	static const char *E_OPEN   = "cannot open image";
	static const char *E_EMPTY  = "image is empty";
	static const char *E_CUE    = "cue: no FILE line before the data track";
	static const char *E_TRACK  = "cue: no MODE1 data track (MODE2/audio-only is out of scope v1)";
	static const char *E_FIRST  = "cue: the data track is not in the first FILE (out of scope v1)";
	static const char *E_INDEX  = "cue: data track has no INDEX 01";

	memset(cd, 0, sizeof(*cd));
	cd->fd = -1;

	const char *ext = ext_of(path);

	if (strcasecmp(ext, "cue") != 0) {
		/* .iso (or a bare cooked .bin): the data track IS the file. */
		int fd = open_ro(path);
		if (fd < 0) { *err_msg = E_OPEN; return -1; }
		uint64_t sz = file_size(fd);
		if (!sz) { close(fd); *err_msg = E_EMPTY; return -1; }
		cd->fd = fd;
		cd->track_off = 0;
		cd->sector_bytes = BIGMIG_CD_BLOCK;
		cd->blocks = (uint32_t)(sz / BIGMIG_CD_BLOCK);
		snprintf(cd->desc, sizeof(cd->desc), "iso/cooked, %u blocks", cd->blocks);
		return 0;
	}

	FILE *cue = fopen(path, "r");
	if (!cue) { *err_msg = E_OPEN; return -1; }

	char line[512];
	char binname[256] = "";
	int  file_index = 0;
	int  track_file = 0;         /* FILE entry the chosen data track lives in         */
	uint32_t secbytes = 0;       /* 2048 or 2352 once the data track is found         */
	long idx01 = -1;             /* INDEX 01 of the data track, in frames             */
	int  in_data_track = 0;

	while (fgets(line, sizeof(line), cue)) {
		/* uppercase copy for keyword matching; filenames read from the original */
		char up[512];
		size_t n = strlen(line);
		for (size_t i = 0; i <= n; i++) up[i] = (char)toupper((unsigned char)line[i]);

		if (strstr(up, "FILE ")) {
			file_index++;
			if (!in_data_track && cue_filename(line, binname, sizeof(binname)) != 0)
				binname[0] = 0;
			continue;
		}
		if (strstr(up, "TRACK ")) {
			if (in_data_track) break;
			if (strstr(up, "MODE1/2352")) { secbytes = FRAME_2352; in_data_track = 1; track_file = file_index; }
			else if (strstr(up, "MODE1/2048")) { secbytes = 2048; in_data_track = 1; track_file = file_index; }
			continue;
		}
		if (in_data_track && strstr(up, "INDEX 01")) {
			char *p = strstr(up, "INDEX 01") - up + line;   /* same offset in original */
			p += strlen("INDEX 01");
			while (*p == ' ' || *p == '\t') p++;
			idx01 = msf_frames(p);
			break;
		}
	}
	fclose(cue);

	if (!in_data_track)          { *err_msg = E_TRACK; return -1; }
	if (track_file != 1)         { *err_msg = E_FIRST; return -1; }
	if (!binname[0])             { *err_msg = E_CUE;   return -1; }
	if (idx01 < 0)               { *err_msg = E_INDEX; return -1; }

	/* the bin lives next to the cue */
	char binpath[1024];
	const char *slash = strrchr(path, '/');
	if (slash)
		snprintf(binpath, sizeof(binpath), "%.*s/%s", (int)(slash - path), path, binname);
	else
		snprintf(binpath, sizeof(binpath), "%s", binname);

	int fd = open_ro(binpath);
	if (fd < 0) { *err_msg = E_OPEN; return -1; }
	uint64_t sz = file_size(fd);

	cd->fd = fd;
	cd->sector_bytes = secbytes;
	cd->track_off = (uint64_t)idx01 * secbytes;
	if (sz <= cd->track_off) { close(fd); cd->fd = -1; *err_msg = E_EMPTY; return -1; }
	cd->blocks = (uint32_t)((sz - cd->track_off) / secbytes);
	snprintf(cd->desc, sizeof(cd->desc), "MODE1/%u @%ld frames, %u blocks",
	         secbytes, idx01, cd->blocks);
	return 0;
}

uint32_t bigmig_cd_read(const bigmig_cd *cd, uint32_t block, uint32_t count, uint8_t *dst)
{
	if (!cd || cd->fd < 0) return 0;
	if (block >= cd->blocks) return 0;
	if (block + count > cd->blocks) count = cd->blocks - block;

	if (cd->sector_bytes == BIGMIG_CD_BLOCK) {
		/* cooked: one contiguous read */
		size_t len = (size_t)count * BIGMIG_CD_BLOCK;
		off_t  off = (off_t)(cd->track_off + (uint64_t)block * BIGMIG_CD_BLOCK);
		size_t done = 0;
		while (done < len) {
			ssize_t n = pread(cd->fd, dst + done, len - done, off + (off_t)done);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			done += (size_t)n;
		}
		return (uint32_t)(done / BIGMIG_CD_BLOCK);
	}

	/* raw MODE1/2352: 2048 user bytes at +16 of each frame */
	for (uint32_t i = 0; i < count; i++) {
		off_t off = (off_t)(cd->track_off + (uint64_t)(block + i) * FRAME_2352 + RAW_HDR);
		size_t done = 0;
		while (done < BIGMIG_CD_BLOCK) {
			ssize_t n = pread(cd->fd, dst + (size_t)i * BIGMIG_CD_BLOCK + done,
			                  BIGMIG_CD_BLOCK - done, off + (off_t)done);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) return i;
			done += (size_t)n;
		}
	}
	return count;
}

void bigmig_cd_close(bigmig_cd *cd)
{
	if (cd && cd->fd >= 0) { close(cd->fd); cd->fd = -1; }
}
