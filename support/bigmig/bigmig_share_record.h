/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: keeps the Share handler version the guest declared, for the updater (DE10-Nano). */

#ifndef BIGMIG_DE25
#ifndef __BIGMIG_SHARE_RECORD_H__
#define __BIGMIG_SHARE_RECORD_H__

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <errno.h>
#include <sys/stat.h>

#define BIGMIG_SHARE_RECORD_PATH  "/media/fat/linux/bigmig/sharehandler"
#define BIGMIG_FWMAP_PATH         "/tmp/bigmig_fwmap"

static inline uint32_t bigmig_rec_handler_read(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	char line[64];
	uint32_t v = 0;
	while (fgets(line, sizeof(line), f))
	{
		unsigned maj = 0, min = 0;
		char tail = 0;
		if (sscanf(line, "handler=%u.%u%c", &maj, &min, &tail) >= 2 && maj < 256 && min < 256)
		{
			v = (maj << 8) | min;
			break;
		}
	}
	fclose(f);
	return v;
}

static inline int bigmig_rec_dir_leaf(const char *dir)
{
	struct stat st;
	if (stat(dir, &st) == 0) return S_ISDIR(st.st_mode) ? 1 : 0;
	if (mkdir(dir, 0755) != 0 && errno != EEXIST) return 0;
	char par[256];
	snprintf(par, sizeof(par), "%s", dir);
	char *slash = strrchr(par, '/');
	if (slash && slash != par) *slash = 0; else snprintf(par, sizeof(par), "/");
	int pfd = open(par, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (pfd >= 0) { fsync(pfd); close(pfd); }
	return stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

static inline int bigmig_rec_write(const char *path, const char *text)
{
	char tmp[256], dir[256];
	if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp)) return 0;
	snprintf(dir, sizeof(dir), "%s", path);
	char *slash = strrchr(dir, '/');
	if (!slash) return 0;
	if (slash == dir) slash[1] = 0; else *slash = 0;
	if (!bigmig_rec_dir_leaf(dir)) return 0;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return 0;
	size_t n = strlen(text);
	int ok = write(fd, text, n) == (ssize_t)n && fsync(fd) == 0;
	if (close(fd) != 0) ok = 0;
	if (!ok || rename(tmp, path) != 0)
	{
		unlink(tmp);
		return 0;
	}
	int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd >= 0) { fsync(dfd); close(dfd); }
	return 1;
}

static inline int bigmig_rec_handler_text(uint32_t have, uint32_t seen, char *buf, size_t size)
{
	if (seen == have) return 0;
	snprintf(buf, size, "handler=%u.%u\n", (unsigned)(seen >> 8) & 0xFFu, (unsigned)seen & 0xFFu);
	return 1;
}

#endif
#endif
