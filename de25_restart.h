/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* DE25-Nano: the restart arguments and the dry-run switch (de25_restart.cpp). */

#ifndef DE25_RESTART_H
#define DE25_RESTART_H

/* Compile-time only, so that a test build can run in a sandbox directory.
 * Deliberately NOT an environment variable: a production Main must not be redirectable. */
#ifndef DE25_STATE_DIR
#define DE25_STATE_DIR "/tmp"
#endif

#define DE25_RESTART_ARGS_FILE  DE25_STATE_DIR "/de25-restart-args"
#define DE25_MAIN_STARTED_FILE  DE25_STATE_DIR "/de25-main-started"
/* Written by fpga_load_rbf_de25_plain() (fpga_io.cpp) and by /usr/local/bin/de25-load-core
 * (both modes): the name of the core in the fabric, as in cores/<name>.rbf. */
#define DE25_CURRENT_CORE_FILE  DE25_STATE_DIR "/de25-current-core"
/* shmem.cpp: upstream's cross-restart scratch page (altcfg, sdram_sz). */
#define DE25_SCRATCH_PAGE_FILE  DE25_STATE_DIR "/de25-scratch-page"

/* = sizeof(core_path) / sizeof(rbf_path) in user_io.cpp, where these strings end up. */
#define DE25_RESTART_STR_MAX 1024

/* What a non-first Main gets when even the current-core file is unusable. It must be
 * non-empty (an empty path is what lets bootcore fire) and must match no core: it has no
 * ".rbf", so bootcore.cpp's getcoreName() returns NULL and `lastcore` saves nothing. */
#define DE25_RESTART_UNKNOWN_PATH "de25-unknown-core"

enum
{
	DE25_RESTART_FROM_ARGV = 0,     /* 1. argv[1] given */
	DE25_RESTART_FROM_FILE,         /* 2. recorded by the Main that exited for this restart */
	DE25_RESTART_FROM_CURRENT_CORE, /* 3. not the first Main; path synthesised from the current core */
	DE25_RESTART_FROM_UNKNOWN_CORE, /* 3b. not the first Main; the current-core file is unusable too */
	DE25_RESTART_COLD_START         /* 4. first Main of this Linux boot: empty path */
};

struct de25_restart_args
{
	char path[DE25_RESTART_STR_MAX]; /* "" only for DE25_RESTART_COLD_START */
	char xml[DE25_RESTART_STR_MAX];  /* "" = none */
	int  source;                     /* DE25_RESTART_* */
	int  degraded;                   /* 1 = a cold start was NOT granted because the marker could not be written */
};

/* Record what upstream would hand to app_restart(). Returns 1 when the file now holds
 * exactly these args, 0 otherwise (in which case the file has been REMOVED, so that a
 * stale one can never be read back). An unchanged file is not rewritten (SD wear). */
int de25_restart_args_write(const char *path, const char *xml);

/* Read them back; never consumes. 1 = valid and still describing the core in the fabric,
 * 0 = absent / torn / malformed / oversized / stale. `path` and `xml` must each hold
 * DE25_RESTART_STR_MAX bytes. */
int de25_restart_args_read(char *path, char *xml);

void de25_restart_args_clear(void);

/* The name in the current-core file, validated; "" when absent or unusable. */
int de25_current_core_read(char *name, int size);

int de25_restart_synth_path(const char *rootdir, const char *core, char *path, int size);

/* The decision, with no side effect (reads only). */
void de25_restart_resolve(int argc, char *argv[], const char *rootdir, de25_restart_args *out);

/* 1 = the marker exists now (it is created once per boot, never rewritten), 0 = it could
 * not be created. */
int de25_main_started_mark(void);

/* What main() calls: resolve + mark + log. FAIL-SAFE: if this would be a cold start but the
 * marker cannot be written, the NEXT Main could not tell it is not the first one -- the
 * loop would be back -- so the cold start is refused and a path is synthesised instead
 * (out->degraded = 1): bootcore does not fire in that boot. */
void de25_restart_begin(int argc, char *argv[], const char *rootdir, de25_restart_args *out);

const char *de25_restart_source_name(int source);

int de25_load_dryrun(int *odd);

/* The two file primitives everything above is built on (shmem.cpp uses them too).
 * read:  whole file into buf; byte count (0..max), -1 = cannot be opened (absent),
 *        -2 = read error or longer than max. Never NUL-terminates.
 * write: temp name + rename, so a reader sees the old file or the new one; 1 = done. */
int de25_file_read(const char *file, void *buf, int max);
int de25_file_write_atomic(const char *file, const void *data, int len);

#endif
