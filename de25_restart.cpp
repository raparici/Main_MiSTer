/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* DE25-Nano: a restarted Main learns what it was restarted for (the core, its XML). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "de25_restart.h"

/* The args file, version 1 -- five lines, the last one a terminator so that a torn file
 * cannot pass for a complete one:
 *     de25-restart-args v1
 *     core=<content of the current-core file when the args were recorded>
 *     path=<what upstream hands to app_restart(): "menu.rbf", or the full path of the pick>
 *     xml=<the .mra/.mgl, or empty>
 *     end
 * `core=` is a staleness stamp, not a request: the args describe the core that was in the
 * fabric when they were written. If the current-core file says something else by the time
 * they are read, somebody else has loaded a core since (de25-load-core by hand) and the
 * args are ignored -- so Main is correct even next to a loader that does not remove the
 * file. (The loader's interactive mode does remove it; that is hygiene, not a dependency.) */
#define ARGS_HEADER   "de25-restart-args v1"
#define ARGS_TRAILER  "end"
#define ARGS_FILE_MAX 4096
#define CORE_NAME_MAX 96   /* = char core[96] in fpga_load_rbf() */

/* Whole file into buf. Returns the byte count (0..max); -1 = cannot be opened (absent);
 * -2 = read error, or the file is longer than max. Never NUL-terminates. */
int de25_file_read(const char *file, void *buf, int max)
{
	int fd = open(file, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;

	int len = 0;
	while (len < max)
	{
		ssize_t r = read(fd, (char*)buf + len, max - len);
		if (r < 0)
		{
			if (errno == EINTR) continue;
			close(fd);
			return -2;
		}
		if (!r) break;
		len += (int)r;
	}

	if (len == max)
	{
		char probe;
		ssize_t r;
		do r = read(fd, &probe, 1); while (r < 0 && errno == EINTR);
		if (r != 0) len = -2;
	}

	close(fd);
	return len;
}

/* temp name + rename: a reader sees the old file or the new one, never a mixture.
 * No fsync, deliberately: these files must NOT outlive the boot (de25_restart.h), so the
 * only consistency that matters is the one the page cache already gives within a boot. */
int de25_file_write_atomic(const char *file, const void *data, int len)
{
	char tmp[256];
	int n = snprintf(tmp, sizeof(tmp), "%s.tmp", file);
	if (n <= 0 || n >= (int)sizeof(tmp)) return 0;

	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return 0;

	int done = 0;
	while (done < len)
	{
		ssize_t w = write(fd, (const char*)data + done, len - done);
		if (w < 0)
		{
			if (errno == EINTR) continue;
			break;
		}
		done += (int)w;
	}

	int ok = (done == len);
	if (close(fd)) ok = 0;
	if (ok && rename(tmp, file)) ok = 0;
	if (!ok) unlink(tmp);
	return ok;
}

/* A value that can live on one line of the args file: no control characters (so no
 * newline can split it), and it fits the buffers of user_io.cpp. Bytes >= 0x80 pass:
 * file names are UTF-8. */
static int value_ok(const char *s)
{
	int len = 0;
	for (; *s; s++, len++)
	{
		unsigned char c = (unsigned char)*s;
		if (c < 0x20 || c == 0x7F) return 0;
	}
	return len < DE25_RESTART_STR_MAX;
}

int de25_current_core_read(char *name, int size)
{
	char buf[256];
	name[0] = 0;

	int len = de25_file_read(DE25_CURRENT_CORE_FILE, buf, sizeof(buf) - 1);
	if (len <= 0) return 0;
	if (memchr(buf, 0, len)) return 0;
	buf[len] = 0;

	/* first line, blanks trimmed at both ends (the loader writes it with `basename`) */
	char *p = buf;
	while (*p == ' ' || *p == '\t') p++;
	p[strcspn(p, "\r\n")] = 0;
	int n = (int)strlen(p);
	while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\t')) p[--n] = 0;

	if (!n || n >= CORE_NAME_MAX || n >= size) return 0;
	if (!value_ok(p) || strchr(p, '/')) return 0;

	memcpy(name, p, n + 1);
	return 1;
}

void de25_restart_args_clear(void)
{
	unlink(DE25_RESTART_ARGS_FILE);
}

int de25_restart_args_write(const char *path, const char *xml)
{
	if (!xml) xml = "";
	if (!path || !path[0] || !value_ok(path) || !value_ok(xml))
	{
		fprintf(stderr, "DE25 restart: these restart args cannot be recorded (empty, too long or a control character) -- %s removed\n", DE25_RESTART_ARGS_FILE);
		de25_restart_args_clear();
		return 0;
	}

	char core[CORE_NAME_MAX];
	de25_current_core_read(core, sizeof(core));

	char buf[ARGS_FILE_MAX];
	int len = snprintf(buf, sizeof(buf), ARGS_HEADER "\ncore=%s\npath=%s\nxml=%s\n" ARGS_TRAILER "\n", core, path, xml);
	if (len <= 0 || len >= (int)sizeof(buf))
	{
		de25_restart_args_clear();
		return 0;
	}

	/* Every write here lands on the SD card: an unchanged file is left alone. */
	char old[ARGS_FILE_MAX];
	if (de25_file_read(DE25_RESTART_ARGS_FILE, old, sizeof(old)) == len && !memcmp(old, buf, len))
	{
		fprintf(stderr, "DE25 restart: restart args unchanged (core=%s path=%s xml=%s)\n", core, path, xml);
		return 1;
	}

	if (!de25_file_write_atomic(DE25_RESTART_ARGS_FILE, buf, len))
	{
		fprintf(stderr, "DE25 restart: cannot write %s (%s) -- removed; the next Main will synthesise its path\n", DE25_RESTART_ARGS_FILE, strerror(errno));
		de25_restart_args_clear();
		return 0;
	}

	fprintf(stderr, "DE25 restart: recorded restart args (core=%s path=%s xml=%s)\n", core, path, xml);
	return 1;
}

/* NULL = well formed (core/path/xml filled in), else the reason it is not. Destroys buf. */
static const char *args_parse(char *buf, int len, char *core, char *path, char *xml)
{
	if (len == -2) return "oversized or unreadable";
	if (len == 0) return "empty";
	if (memchr(buf, 0, len)) return "NUL byte";
	if (buf[len - 1] != '\n') return "torn: no final newline";

	char *line[5];
	int n = 0;
	for (char *p = buf; p < buf + len; )
	{
		char *nl = (char*)memchr(p, '\n', buf + len - p); /* found: the last byte is '\n' */
		*nl = 0;
		if (n == 5) return "data after the end marker";
		line[n++] = p;
		p = nl + 1;
	}

	if (n != 5) return "torn: lines missing";
	if (strcmp(line[0], ARGS_HEADER)) return "unknown header";
	if (strncmp(line[1], "core=", 5)) return "no core= line";
	if (strncmp(line[2], "path=", 5)) return "no path= line";
	if (strncmp(line[3], "xml=", 4)) return "no xml= line";
	if (strcmp(line[4], ARGS_TRAILER)) return "torn: no end marker";

	const char *vcore = line[1] + 5, *vpath = line[2] + 5, *vxml = line[3] + 4;
	if (!value_ok(vcore) || strlen(vcore) >= CORE_NAME_MAX) return "bad core= value";
	if (!vpath[0] || !value_ok(vpath)) return "bad path= value";
	if (!value_ok(vxml)) return "bad xml= value";

	strcpy(core, vcore);
	strcpy(path, vpath);
	strcpy(xml, vxml);
	return NULL;
}

int de25_restart_args_read(char *path, char *xml)
{
	path[0] = 0;
	xml[0] = 0;

	char buf[ARGS_FILE_MAX];
	int len = de25_file_read(DE25_RESTART_ARGS_FILE, buf, sizeof(buf));
	if (len == -1) return 0; /* absent: the normal case at boot and after a hand-made load */

	char core[CORE_NAME_MAX], p[DE25_RESTART_STR_MAX], x[DE25_RESTART_STR_MAX];
	const char *why = args_parse(buf, len, core, p, x);
	if (why)
	{
		fprintf(stderr, "DE25 restart: %s is not usable (%s) -- treated as absent\n", DE25_RESTART_ARGS_FILE, why);
		return 0;
	}

	char now[CORE_NAME_MAX];
	de25_current_core_read(now, sizeof(now));
	if (strcmp(now, core))
	{
		fprintf(stderr, "DE25 restart: %s is stale (recorded for core '%s', %s says '%s') -- treated as absent\n",
			DE25_RESTART_ARGS_FILE, core, DE25_CURRENT_CORE_FILE, now);
		return 0;
	}

	strcpy(path, p);
	strcpy(xml, x);
	return 1;
}

int de25_restart_synth_path(const char *rootdir, const char *core, char *path, int size)
{
	path[0] = 0;
	if (!core || !core[0]) return 0;

	int n = !strcmp(core, "menu")
		? snprintf(path, size, "menu.rbf")
		: snprintf(path, size, "%s/%s.rbf", rootdir ? rootdir : "", core);

	if (n <= 0 || n >= size)
	{
		path[0] = 0;
		return 0;
	}
	return 1;
}

static void synthesise(const char *rootdir, de25_restart_args *out)
{
	char core[CORE_NAME_MAX];
	out->xml[0] = 0;

	if (de25_current_core_read(core, sizeof(core)) && de25_restart_synth_path(rootdir, core, out->path, sizeof(out->path)))
	{
		out->source = DE25_RESTART_FROM_CURRENT_CORE;
		return;
	}

	snprintf(out->path, sizeof(out->path), "%s", DE25_RESTART_UNKNOWN_PATH);
	out->source = DE25_RESTART_FROM_UNKNOWN_CORE;
}

void de25_restart_resolve(int argc, char *argv[], const char *rootdir, de25_restart_args *out)
{
	memset(out, 0, sizeof(*out));

	if (argc > 1)
	{
		snprintf(out->path, sizeof(out->path), "%s", argv[1]);
		if (argc > 2) snprintf(out->xml, sizeof(out->xml), "%s", argv[2]);
		out->source = DE25_RESTART_FROM_ARGV;
		return;
	}

	if (de25_restart_args_read(out->path, out->xml))
	{
		out->source = DE25_RESTART_FROM_FILE;
		return;
	}

	if (!access(DE25_MAIN_STARTED_FILE, F_OK))
	{
		synthesise(rootdir, out);
		return;
	}

	out->source = DE25_RESTART_COLD_START; /* path "", xml "" */
}

int de25_main_started_mark(void)
{
	if (!access(DE25_MAIN_STARTED_FILE, F_OK)) return 1; /* once per boot: never rewritten */

	int fd = open(DE25_MAIN_STARTED_FILE, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
	int err = errno;
	if (fd >= 0)
	{
		char s[32];
		int n = snprintf(s, sizeof(s), "%d\n", (int)getpid());
		ssize_t w = write(fd, s, n); /* the content is a courtesy; the file's existence is the marker */
		(void)w;
		close(fd);
	}

	if (!access(DE25_MAIN_STARTED_FILE, F_OK)) return 1;
	if (fd < 0) errno = err; /* the caller reports why */
	return 0;
}

int de25_load_dryrun(int *odd)
{
	const char *v = getenv("DE25_LOAD_DRYRUN");
	if (odd) *odd = 0;
	if (!v || !v[0] || !strcmp(v, "0")) return 0;
	if (odd && strcmp(v, "1")) *odd = 1;
	return 1;
}

const char *de25_restart_source_name(int source)
{
	switch (source)
	{
	case DE25_RESTART_FROM_ARGV:         return "argv";
	case DE25_RESTART_FROM_FILE:         return "restart-args file";
	case DE25_RESTART_FROM_CURRENT_CORE: return "synthesised from the current core";
	case DE25_RESTART_FROM_UNKNOWN_CORE: return "placeholder (current core unknown)";
	case DE25_RESTART_COLD_START:        return "cold start";
	}
	return "?";
}

void de25_restart_begin(int argc, char *argv[], const char *rootdir, de25_restart_args *out)
{
	de25_restart_resolve(argc, argv, rootdir, out);

	int marked = de25_main_started_mark();
	if (out->source == DE25_RESTART_COLD_START && !marked)
	{
		fprintf(stderr, "DE25 restart: *** cannot create %s (%s): the next Main could not tell it is not the first one. Cold start REFUSED -- bootcore will not fire in this boot. ***\n",
			DE25_MAIN_STARTED_FILE, strerror(errno));
		synthesise(rootdir, out);
		out->degraded = 1;
	}

	if (out->source == DE25_RESTART_COLD_START)
	{
		fprintf(stderr, "DE25 restart: first Main of this Linux boot (there was no %s) -- empty core path, as upstream's cold start\n", DE25_MAIN_STARTED_FILE);
		return;
	}

	if (out->source != DE25_RESTART_FROM_ARGV)
	{
		/* upstream's own two lines (main.cpp), so that a log reads the same as upstream's */
		printf("Core path: %s\n", out->path);
		if (out->xml[0]) printf("XML path: %s\n", out->xml);
	}
	fprintf(stderr, "DE25 restart: core path source = %s\n", de25_restart_source_name(out->source));
}
