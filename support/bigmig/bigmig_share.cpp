/*
    Main_MiSTer support/minimig/minimig_share.cpp: Alexey Melnikov (Sorgelig) and the MiSTer contributors
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the MiSTerFileSystem host share (SHARE:) server, served from core #1's request mailbox. */

#include <inttypes.h>
#include "bigmig_idle.h"
#include "bigmig_wake.h"
#include "bigmig_wake_rt.h"
#include <stdio.h>
#ifdef BIGMIG_DE25
#include <stdarg.h>   /* the trace's printf */
#endif
#include <string.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>        /* realpath */
#include <limits.h>        /* PATH_MAX */
#include <sys/syscall.h>   /* openat2 through syscall -- bullseye's glibc 2.31 has no wrapper */
#if __has_include(<linux/openat2.h>)
#include <linux/openat2.h>
#endif
#if !defined(SYS_openat2) && defined(__NR_openat2)
#define SYS_openat2 __NR_openat2   /* glibc 2.31 (bullseye, the DE10 Main's) predates openat2; its kernel headers know it */
#endif

#include <map>
#include <string>
#include <vector>

#include "../../hardware.h"
#include "../../file_io.h"
#include "../../user_io.h"
#include "../../spi.h"
#include "../../cfg.h"
#include "../../shmem.h"
#include "../minimig/miminig_fs_messages.h"
#ifndef BIGMIG_DE25
#include "bigmig_bmap.h"
#include "bigmig_share_record.h"
int  bigmig_osd_idle(void);                          /* bigmig_update_auto.h */
void InfoQueued(const char *message, int timeout);   /* bigmig.h */
#endif

#define SHMEM_ADDR      0x27FF4000
#define SHMEM_SIZE      0x2000
static uint8_t *shmem = 0;
#ifdef BIGMIG_DE25

#include <sys/mman.h>
#include <stdlib.h>   /* atoi: the zc= setting */
#include "../../de25/include/bigmig_de25.h"
#include "de25/bm25_affinity.h"
#include "de25/bm25_doorbell.h"
#undef SHMEM_ADDR
#undef SHMEM_SIZE
#define SHMEM_ADDR      ((uint32_t)BM25_SHARE_PA)
#define SHMEM_SIZE      ((uint32_t)BM25_SHARE_SIZE)
static uint8_t *s_de25_win = 0;
#define SHARE_DB_MBOX_OFF   0xC00u      /* = de25_sharedb.c SHDB_MBOX_OFF                       */
#define SHARE_DB_HEAD_OFF   0x300u      /* in the mailbox: a READ's head scratch, 128 bytes      */
#define SHARE_DB_TAIL_OFF   0x380u      /* in the mailbox: a READ's tail scratch, 64 bytes       */
#define SHARE_DB_HEAD_MAX   128u
#define SHARE_DB_TAIL_MAX   64u
#define SHARE_LEVER_FILE    "/media/fat/config/bigmig-share.txt"
static uint8_t *s_de25_z3 = 0, *s_de25_z3b = 0;
static volatile int s_de25_zc = 0;      /* the zero-copy setting (zc=), as read at the last launch */
static void *de25_share_map(uint32_t pa, uint32_t len)
{
	if (pa == SHMEM_ADDR && len == SHMEM_SIZE) return s_de25_win;
	if (s_de25_win && pa == SHMEM_ADDR + SHARE_DB_MBOX_OFF && len <= 0x1000u - SHARE_DB_MBOX_OFF)
		return s_de25_win + SHARE_DB_MBOX_OFF;
	if (pa == (uint32_t)BM25_FAST_Z3_PA && len == (uint32_t)BM25_FAST_Z3_SIZE) return s_de25_z3;
	if (pa == (uint32_t)BM25_FAST_Z3B_PA && len == (uint32_t)BM25_FAST_Z3B_SIZE) return s_de25_z3b;
	return NULL;
}
#define shmem_map(pa, len) de25_share_map((pa), (len))

#endif
#ifdef BIGMIG_DE25
static volatile int s_led_req = 0;
#undef DISKLED_ON
#define DISKLED_ON (s_led_req = 1)
#endif

#define REQUEST_FLG     0      // 4B
#define REQUEST_BUFFER  4      // ~512B
#define DATA_BUFFER     0x1000 // 4KB
#define SHARE_REQ_MIN   ((int)sizeof(GenericRequestResponse))
#define SHARE_REQ_MAX   0x7FC

// Must match device name in MountList and volume name from MiSTerFileSystem
#define DEVICE_NAME     "SHARE"
#define VOLUME_NAME     "MiSTer"

//#define DEBUG

#ifdef DEBUG
	#define dbg_print printf
	#define dbg_hexdump hexdump
#else
	#define dbg_print(x,...) void()
	#define dbg_hexdump(x,...) void()
#endif

static inline uint32_t share_swap_int(uint32_t a) { return __builtin_bswap32(a); }
#define SWAP_INT(a) share_swap_int((uint32_t)(a))

static char basepath[1024] = {};
static int baselen = 0;

static int s_basefd = -1;      /* O_PATH | O_DIRECTORY of basepath, opened with it */
static int s_openat2 = 1;      /* 0 once openat2 answered ENOSYS: the O_NOFOLLOW walk */
static int sh_openat_beneath(const char *abs, int flags, mode_t mode)
{
	if (s_basefd < 0 || !baselen || strncmp(abs, basepath, baselen) || (abs[baselen] && abs[baselen] != '/'))
	{
		errno = ENOENT;
		return -1;
	}
	const char *rel = abs + baselen;
	while (*rel == '/') rel++;
	if (!*rel) rel = ".";
	flags |= O_CLOEXEC | O_NOFOLLOW;
#if defined(SYS_openat2) && defined(RESOLVE_BENEATH)
	if (s_openat2)
	{
		struct open_how how;
		memset(&how, 0, sizeof(how));
		how.flags = (uint64_t)(unsigned)flags;
		how.mode = (flags & O_CREAT) ? mode : 0;
		how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
		int fd = (int)syscall(SYS_openat2, s_basefd, rel, &how, sizeof(how));
		if (fd >= 0 || errno != ENOSYS) return fd;
		s_openat2 = 0;
	}
#endif
	int d = fcntl(s_basefd, F_DUPFD_CLOEXEC, 0);
	if (d < 0) return -1;
	for (;;)
	{
		const char *slash = strchr(rel, '/');
		size_t l = slash ? (size_t)(slash - rel) : strlen(rel);
		char comp[256];
		if (l >= sizeof(comp) || (l == 2 && rel[0] == '.' && rel[1] == '.'))
		{
			close(d);
			errno = l >= sizeof(comp) ? ENAMETOOLONG : EXDEV;
			return -1;
		}
		memcpy(comp, rel, l);
		comp[l] = 0;
		if (!slash)
		{
			int fd = openat(d, comp, flags, mode);
			int e = errno;
			close(d);
			errno = e;
			return fd;
		}
		if (l)
		{
			int nd = openat(d, comp, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			int e = errno;
			close(d);
			if (nd < 0) { errno = e; return -1; }
			d = nd;
		}
		rel = slash + 1;
	}
}
static int sh_lstat64(const char *abs, struct stat64 *st)   /* = lstat64(), beneath the base */
{
	int fd = sh_openat_beneath(abs, O_PATH, 0);
	if (fd < 0) return -1;
	int r = fstat64(fd, st);
	close(fd);
	return r;
}
static int sh_stmode(const char *abs)
{
	struct stat64 st;
	return (abs[0] && sh_lstat64(abs, &st) >= 0) ? (int)st.st_mode : 0;
}
static int sh_is_dir(const char *abs)  { return S_ISDIR(sh_stmode(abs)); }   /* = PathIsDir(abs, 0) (S_ISDIR) */

static int s_share_rw = 1;
static int share_under(const char *path, const char *dir)   /* path == dir, or inside it (both canonical) */
{
	size_t l = strlen(dir);
	if (l == 1 && dir[0] == '/') return 1;
	return !strncmp(path, dir, l) && (path[l] == 0 || path[l] == '/');
}
#ifndef SHARE_FREE_RESERVE_PCT
#define SHARE_FREE_RESERVE_PCT  5
#endif
#ifndef SHARE_MAX_GAP
#define SHARE_MAX_GAP       (1ull << 20)
#endif
#ifndef SHARE_MAX_FILE
#define SHARE_MAX_FILE      0xFFFFFFFFull
#endif
static uint64_t s_share_reserve_pct = SHARE_FREE_RESERVE_PCT, s_share_max_gap = SHARE_MAX_GAP, s_share_max_file = SHARE_MAX_FILE;
static int share_write_check(fileTYPE *f, uint64_t len)   /* 0 = go, else the AmigaOS error */
{
	struct stat64 st;
	if (!f->filp || fstat64(fileno(f->filp), &st) < 0) return 0;   /* FileWriteAdv fails as before */
	__off64_t pos = ftello64(f->filp);
	if (pos < 0) return 0;
	uint64_t off = (uint64_t)pos, size = (uint64_t)st.st_size;
	if (off > size + s_share_max_gap) return ERROR_SEEK_ERROR;
	if (off + len > s_share_max_file) return ERROR_OBJECT_TOO_LARGE;
	if (off + len > size)
	{
		struct statvfs sv;
		if (!fstatvfs(fileno(f->filp), &sv))
		{
			uint64_t reserve = (uint64_t)sv.f_blocks * sv.f_frsize * s_share_reserve_pct / 100;
			if ((uint64_t)sv.f_bavail * sv.f_frsize < off + len - size + reserve) return ERROR_DISK_FULL;
		}
	}
	return 0;
}

static void share_root_policy(void)
{
	static const char *const sysdirs[] = { "/etc", "/usr", "/bin", "/sbin", "/lib", "/boot", "/dev", "/proc", "/sys",
	                                       "/root", "/var", "/run" };
	char r[PATH_MAX], sroot[PATH_MAX], tmp[PATH_MAX + 16];
	const char *why = 0;
	s_share_rw = 1;
	if (!realpath(basepath, r)) why = "cannot be resolved";
	else if (!strcmp(r, "/")) why = "is /";
	for (int pass = 0; !why && pass < 2; pass++)
	{
		const char *root = pass ? "/media/fat" : getRootDir();
		if (!realpath(root, sroot)) continue;
		if (share_under(sroot, r)) why = "contains the MiSTer's storage root";
		static const char *const sub[] = { "config", "linux" };
		for (unsigned i = 0; !why && i < sizeof(sub) / sizeof(sub[0]); i++)
		{
			snprintf(tmp, sizeof(tmp), "%s/%s", sroot, sub[i]);
			if (share_under(r, tmp)) why = "lies in the MiSTer's config/ or linux/";
			/* and where config/ or linux/ really are (a symlink): the base may not be, contain or lie in it */
			char real[PATH_MAX];
			if (!why && realpath(tmp, real) && (share_under(r, real) || share_under(real, r)))
				why = "is, contains or lies in the MiSTer's config/ or linux/ (resolved)";
		}
	}
	for (unsigned i = 0; !why && i < sizeof(sysdirs) / sizeof(sysdirs[0]); i++)
		if (share_under(r, sysdirs[i])) why = "lies in a Linux system directory";
	if (why)
	{
		s_share_rw = 0;
		printf("[share] the share base %s %s: served READ-ONLY\n", basepath, why);
	}
}
static int sh_mkdir(const char *abs)                                                 /* = FileCreatePath(abs) */
{
	if (!abs[0]) return 0;                  /* (FileCreatePath("") answered yes: /media/fat is a directory) */
	return sh_is_dir(abs) || !mkdir(abs, S_IRWXU | S_IRWXG | S_IRWXO);
}

/* the Share health block, see "the share health block" below */
static void share_note_open_fail(const char *abs, int err, int rtype);

static int sh_open(fileTYPE *file, const char *abs, int mode, int rtype)
{
	FileClose(file);
	file->mode = 0;
	file->type = 0;
	const char *p = strrchr(abs, '/');
	snprintf(file->name, sizeof(file->name), "%s", p ? p + 1 : abs);

	int fd = sh_openat_beneath(abs, mode | O_NONBLOCK, 0777);   /* beneath, no symlinks, no FIFO wait */
	if (fd < 0)
	{
		share_note_open_fail(abs, errno, rtype);
		return 0;
	}
	{
		struct stat64 st0;
		int fr = fstat64(fd, &st0);
		if (fr < 0 || !S_ISREG(st0.st_mode))   /* regular files only */
		{
			int e = fr < 0 ? errno : S_ISDIR(st0.st_mode) ? EISDIR : ENXIO;
			close(fd);
			share_note_open_fail(abs, e, rtype);
			return 0;
		}
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
	}
	const char *fmode = ((mode & O_ACCMODE) == O_RDONLY) ? "r" : ((mode & O_ACCMODE) == O_WRONLY) ? "w" : "w+";
	file->filp = fdopen(fd, fmode);
	if (!file->filp)
	{
		int e = errno;
		close(fd);
		share_note_open_fail(abs, e, rtype);
		return 0;
	}
	struct stat64 st;
	if (fstat64(fd, &st) < 0)
	{
		int e = errno;
		FileClose(file);
		share_note_open_fail(abs, e, rtype);
		return 0;
	}
	file->size = st.st_size;
	file->offset = 0;
	file->mode = mode;
	return 1;
}

struct lock
{
	uint16_t mode;
	std::string path;
	std::vector<dirent64> dir_items;
};

static std::map<uint32_t, lock> locks;
static uint32_t next_key = 1;

static uint32_t get_key()
{
	uint32_t key;

	do
	{
		key = next_key;
		if (next_key == INT32_MAX) next_key = 1; else next_key++;

	} while (locks.find(key) != locks.end());

	return key;
}

#ifndef SHARE_MAX_HANDLES
#define SHARE_MAX_HANDLES    256
#endif
#ifndef SHARE_MAX_LOCKS
#define SHARE_MAX_LOCKS      1024
#endif
#ifndef SHARE_MAX_DIR_ITEMS
#define SHARE_MAX_DIR_ITEMS  131072      /* x sizeof(dirent64) 280 B = ~36 MB at most */
#endif
static size_t s_share_max_handles = SHARE_MAX_HANDLES, s_share_max_locks = SHARE_MAX_LOCKS,
              s_share_max_dir_items = SHARE_MAX_DIR_ITEMS;

static uint32_t add_lock(uint16_t mode, const char* path)   /* 0 = refused (the cap) */
{
	if (locks.size() >= s_share_max_locks) return 0;
	uint32_t key = get_key();
	locks[key] = { mode, path, {} };

	dbg_print("+ add lock: %d, %s\n", key, path);
	return key;
}

static int has_locks(const char* path)
{
	int has = 0;
	for (const auto &pair : locks)
	{
		if (pair.second.path == path)
		{
			if (!has)
			{
				dbg_print("! path %s has locks:", path);
			}

			has = 1;
			dbg_print(" %d", pair.first);
		}
	}

	if (has)
	{
		dbg_print("\n");
	}
	return has;
}

static std::map<uint32_t, fileTYPE> open_file_handles;
static uint32_t next_fp = 1;

static uint32_t get_fp()
{
	uint32_t fp;

	do
	{
		fp = next_fp;
		if (next_fp == INT32_MAX) next_fp = 1; else next_fp++;

	} while (open_file_handles.find(fp) != open_file_handles.end());

	return fp;
}

static void share_note_open_fail(const char *abs, int err, int rtype)
{
	static unsigned n = 0;
	(void)rtype;
	n++;
	/* the console is the UART: the first ten, then one in a hundred */
	if (n <= 10 || (n % 100) == 0)
		printf("[share] open failed #%u (%s): %s\n", n, strerror(err), abs);
}
static void share_count_open_ok(void) {}
static void share_count_rw_unknown(void) {}
static void share_count_end(int known) { (void)known; }
static void share_count_delete(int ret, int err) { (void)ret; (void)err; }

#ifdef BIGMIG_DE25
static void fold_case(char *str)
{
	static int reported = 0;
	struct stat st;
	if (!lstat(str, &st)) return;

	char *cur = str + baselen;
	while (*cur == '/')
	{
		char *comp = cur + 1;
		char *next = strchr(comp, '/');
		if (next) *next = 0;

		if (*comp && lstat(str, &st))
		{
			bool found = false;
			size_t clen = strlen(comp);
			comp[-1] = 0;
			DIR *d = opendir(str);
			comp[-1] = '/';
			if (d)
			{
				struct dirent *de;
				while ((de = readdir(d)) != NULL)
				{
					if (strlen(de->d_name) == clen && !strcasecmp(de->d_name, comp))
					{
						if (reported < 100)
						{
							printf("share: case %s -> %s\n", comp, de->d_name);
							reported++;
						}
						memcpy(comp, de->d_name, clen);
						found = true;
						break;
					}
				}
				closedir(d);
			}

			if (!found)
			{
				if (next) *next = '/';
				return;
			}
		}

		if (!next) return;
		*next = '/';
		cur = next;
	}
}

#endif
static char* find_path(uint32_t key, const char *name)
{
	dbg_print("find_path(%d, %s)\n", key, name);

	static char str[1024] = {};
	const char* p = strchr(name, ':');
	if (p)
	{
		size_t root_len = p - name;

		// Don't use lock for relative path if the name contains our root
		if (root_len == 0 || !strncasecmp(name, DEVICE_NAME, root_len) || !strncasecmp(name, VOLUME_NAME, root_len))
			key = 0;

		name = p + 1;
	}

	const char *pre = basepath;
	if (key)
	{
		auto it = locks.find(key);
		if (it != locks.end()) pre = it->second.path.c_str();
		else
		{
			str[0] = 0;
			return str;
		}
	}

	int plen = strlen(name) ? snprintf(str, sizeof(str), "%s/%s", pre, name) : snprintf(str, sizeof(str), "%s", pre);
	if (plen < 0 || plen >= (int)sizeof(str))
	{
		str[0] = 0;
		return str;
	}

	dbg_print("Requested path: %s\n", str);

	if (strncmp(basepath, str, baselen))
	{
		dbg_print("Not belonging to shared folder\n");
		str[0] = 0;
	}
	else if (str[baselen] && str[baselen] != '/')
	{
		dbg_print("No / after root\n");
		str[0] = 0;
	}
	else if (str[baselen])
	{
		char *cur = str + baselen;
		while (*cur)
		{
			cur++;
			char *next = strchr(cur, '/');
			if (!next) next = cur + strlen(cur);
			int len = next - cur;

			if (len && (!strncmp(cur, ".", len) || !strncmp(cur, "..", len)))
			{
				dbg_print("Illegal path\n");
				str[0] = 0;
				break;
			}

			// end
			if (!*next) break;

			if (!len)
			{
				// / alone is used for parent
				cur -= 2;
				while (*cur != '/') cur--;

				if (cur < str + baselen)
				{
					dbg_print("Going above root\n");
					str[0] = 0;
					break;
				}

				/* collapse the component (memmove -- the two strings overlap; strcpy was undefined behaviour) */
				memmove(cur, next, strlen(next) + 1);
			}
			else
			{
				cur = next;
			}
		}
	}

	// remove trailing /
	int len = strlen(str);
	if (len && str[len-1] == '/') str[len-1] = 0;

	dbg_print("Converted path: %s\n", str);

#ifdef BIGMIG_DE25
	if (str[0]) fold_case(str);
#endif
	if (str[0] && str[baselen])
	{
		char *p = strrchr(str, '/');
		if (!p) str[0] = 0;
		else
		{
			*p = 0;
			if (!sh_is_dir(str)) str[0] = 0;
			else *p = '/';
		}
	}

	dbg_print("returned path: %s\n", str);
	return str;
}

static void fill_date(time_t time, int date[3])
{
	time_t days = time / 86400;
	time_t left = time - (days * 86400);
	time_t mins = left / 60;
	time_t secs = left - (mins * 60);
	time_t ticks = secs * 50;
	days -= 2922; // Days between 1970 - 01 - 01 and 1978 - 01 - 01
	if (days < 0) days = 0;

	date[0] = SWAP_INT(days);
	date[1] = SWAP_INT(mins);
	date[2] = SWAP_INT(ticks);
}

#define ACTION_MISTER_HELLO 0x4D534801   /* 'MSH' + 1, vendor-private, clear of DOS actions */
#define SHARE_CAP_DOORBELL  0x00000001u
static int share_doorbell_ready(void);
#ifndef BIGMIG_DE25
#define SHARE_HELLO_TAG      0x4D46u   /* 'MF': the key's high half when it carries a version */
#define SHARE_HELLO_SAFE     0x0106u   /* the first handler that knows the CPU RAM map AND says so: 1.6 */
#define SHARE_OLD_LOG  "Share: update the BigMig guest disk -- this handler is too old for the CPU RAM map"
#define SHARE_OLD_OSD  "Share: update the guest disk\nhandler too old for CPU RAM"
static const volatile uint32_t *s_bmap_blk = 0;   /* the board map in the fw's health page; 0 = not mapped (as no map) */
static struct bigmig_bmap s_map;                  /* the last valid map seen (at a HELLO or a doorbell) */
static int      s_map_ok = 0;                     /* s_map is valid */
static uint32_t s_hello_ver = 0;                  /* the version the last HELLO declared; 0 = none (1.1-1.5) */
static int      s_old_warned = 0;                 /* this HELLO's warning given */
static volatile int s_old_osd = 0;                /* an OSD line to post from the main loop */
static void share_map_refresh(void)               /* service thread, share_lock held */
{
	if (!s_bmap_blk || bigmig_bmap_word(s_bmap_blk, 0) != BIGMIG_BMAP_MAGIC) return;
	if (s_map_ok && bigmig_bmap_word(s_bmap_blk, 1) == s_map.gen) return;
	struct bigmig_bmap t;
	if (bigmig_bmap_read(s_bmap_blk, &t)) { s_map = t; s_map_ok = 1; }
}
static void share_old_handler_warn(void)
{
	if (s_old_warned) return;
	s_old_warned = 1;
	printf("[share] %s (the HELLO declared %s; doorbell buffers in the CPU-local RAM are refused, those chunks go "
	       "through the window)\n", SHARE_OLD_LOG, s_hello_ver ? "an older version" : "no version");
	s_old_osd = 1;
}
static pthread_mutex_t s_rec_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t s_rec_ver = 0;          /* the last HELLO's version (0 = none) */
static int      s_rec_map = -1;         /* its map: 1 = cpuram-low, 0 = z2-8m, -1 = the board map is not mapped */
static int      s_rec_pending = 0, s_rec_busy = 0;
static uint32_t s_rec_done_ver = 0;     /* what the thread last made sure of */
static int      s_rec_done_map = -1, s_rec_done = 0;
static void *share_record_thread(void *)
{
	static int      have_read = 0;
	static uint32_t have = 0;           /* the card record's version (0 = none) */
	static int      map_written = -1;
	for (;;)
	{
		pthread_mutex_lock(&s_rec_lock);
		if (!s_rec_pending) { s_rec_busy = 0; pthread_mutex_unlock(&s_rec_lock); return NULL; }
		uint32_t ver = s_rec_ver;
		int      map = s_rec_map;
		s_rec_pending = 0;
		pthread_mutex_unlock(&s_rec_lock);

		if (!have_read) { have = bigmig_rec_handler_read(BIGMIG_SHARE_RECORD_PATH); have_read = 1; }
		char text[32];
		int ok = 1;
		if (bigmig_rec_handler_text(have, ver, text, sizeof(text)))
		{
			if (bigmig_rec_write(BIGMIG_SHARE_RECORD_PATH, text))
			{
				have = ver;
				printf("[share] recorded Share handler %u.%u in %s (for the updater)\n",
				       (unsigned)(ver >> 8) & 0xFFu, (unsigned)ver & 0xFFu, BIGMIG_SHARE_RECORD_PATH);
			}
			else
			{
				ok = 0;
				printf("[share] could not record the Share handler in %s\n", BIGMIG_SHARE_RECORD_PATH);
			}
		}
		if (map >= 0 && map != map_written)
		{
			if (bigmig_rec_write(BIGMIG_FWMAP_PATH, map ? "map=cpuram-low\n" : "map=z2-8m\n")) map_written = map;
			else ok = 0;
		}
		pthread_mutex_lock(&s_rec_lock);
		s_rec_done_ver = ver; s_rec_done_map = map; s_rec_done = ok;   /* a failure is retried at the next HELLO */
		pthread_mutex_unlock(&s_rec_lock);
	}
}
static void share_record_note(uint32_t ver, int map)   /* service thread, share_lock held: no I/O */
{
	pthread_mutex_lock(&s_rec_lock);
	int start = 0;
	if (!(s_rec_done && s_rec_done_ver == ver && s_rec_done_map == map))
	{
		s_rec_ver = ver; s_rec_map = map; s_rec_pending = 1;
		if (!s_rec_busy) { s_rec_busy = 1; start = 1; }
	}
	pthread_mutex_unlock(&s_rec_lock);
	if (!start) return;
	pthread_attr_t a;
	struct sched_param sp;
	memset(&sp, 0, sizeof(sp));
	pthread_attr_init(&a);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&a, SCHED_OTHER);
	pthread_attr_setschedparam(&a, &sp);
	pthread_t t;
	if (pthread_create(&t, &a, share_record_thread, NULL) != 0)
	{
		pthread_mutex_lock(&s_rec_lock);
		s_rec_busy = 0;
		pthread_mutex_unlock(&s_rec_lock);
	}
	pthread_attr_destroy(&a);
}
/* The HELLO (process_request, share_lock held): the version, a fresh look at the map, the warning. */
static void share_hello_seen(uint32_t key)
{
	s_hello_ver  = (key >> 16) == SHARE_HELLO_TAG ? (key & 0xFFFFu) : 0u;
	s_old_warned = 0;
	s_map_ok     = bigmig_bmap_read(s_bmap_blk, &s_map);
	if (s_map_ok && s_map.on && s_hello_ver < SHARE_HELLO_SAFE) share_old_handler_warn();
	share_record_note(s_hello_ver, !s_bmap_blk ? -1 : (s_map_ok && s_map.on) ? 1 : 0);
}
#endif
#ifdef BIGMIG_DE25
#endif
#ifdef BIGMIG_DE25
#define s_trace ((FILE *)0)
/* the abandoned-doorbell undo (share_doorbell_once), on unless "undo=0" */
static volatile int s_undo = 1;
/* A NEW, complete window request is posted: the same test share_serve_once() makes before it serves one (the id moved
 * and the 0x5AA5 / id-77 shape holds -- the guest writes the 0xA55A half first, then the id). */
static int __attribute__((unused)) share_db_window_posted(const volatile uint8_t *win, uint32_t win_last)
{
	uint32_t req_id = *(const volatile uint32_t *)(win + REQUEST_FLG);
	if ((uint16_t)win_last == (uint16_t)req_id) return 0;
	return ((req_id >> 16) & 0xFFFF) == 0x5AA5 && ((req_id - 77) & 0xFF) == ((req_id >> 8) & 0xFF);
}
#define share_trace(...)        do { } while (0)
#define share_trace_write(...)  do { } while (0)
#endif

static uint32_t s_req[SHARE_REQ_MAX / 4 + 2];
static void share_copy_answer(volatile uint8_t *win, int sz_res)
{
	if (sz_res > (int)sizeof(s_req)) sz_res = sizeof(s_req);
	int i = 4;
	for (; i + 4 <= sz_res; i += 4) *(volatile uint32_t *)(win + i) = s_req[i / 4];
	for (; i < sz_res; i++) win[i] = ((const uint8_t *)s_req)[i];
}

static int process_request(void *win_req)
{
	static char buf[1024 + 1 + 256];   /* a lock path (< 1024) + '/' + a directory entry's name (<= 255) */
	memset(s_req, 0, sizeof(s_req));
	{
		const volatile uint32_t *w = (const volatile uint32_t *)win_req;
		uint32_t raw = w[0];
		int n = (int)SWAP_INT(raw);
		n = (n >= SHARE_REQ_MIN && n <= SHARE_REQ_MAX) ? (n + 3) / 4 : SHARE_REQ_MIN / 4;
		s_req[0] = raw;
		for (int i = 1; i < n; i++) s_req[i] = w[i];
	}
	void *reqres_buffer = s_req;
	GenericRequestResponse *reqres = ( GenericRequestResponse *)reqres_buffer;

	int rtype = SWAP_INT(reqres->type);
	int ret = ERROR_ACTION_NOT_KNOWN;

	int sz = SWAP_INT(reqres->sz);
	if (sz < SHARE_REQ_MIN || sz > SHARE_REQ_MAX) rtype = ACTION_NIL;   /* refused, nothing written at [sz] */
	else ((uint8_t*)reqres_buffer)[sz] = 0;

	int sz_res = sizeof(GenericRequestResponse);

	dbg_print("request type: %d, struct size: %d\n", rtype, sz);
	dbg_hexdump(reqres_buffer, sz, 0);

	if (!baselen)
	{
		int bl;
		if (strlen(cfg.shared_folder))
		{
			if(cfg.shared_folder[0] == '/') bl = snprintf(basepath, sizeof(basepath), "%s", cfg.shared_folder);
			else bl = snprintf(basepath, sizeof(basepath), "%s/%s", HomeDir(), cfg.shared_folder);
		}
		else
		{
			bl = snprintf(basepath, sizeof(basepath), "%s/shared", HomeDir());
		}
		if (bl < 0 || bl >= (int)sizeof(basepath)) basepath[0] = 0;

		if (basepath[0] && basepath[0] != '/')
		{
			char rel[1024];
			snprintf(rel, sizeof(rel), "%s", basepath);
			snprintf(basepath, sizeof(basepath), "%s/%s", getRootDir(), rel);
		}

		baselen = strlen(basepath);
		if (baselen && basepath[baselen - 1] == '/')
		{
			basepath[baselen - 1] = 0;
			baselen--;
		}

		if(baselen) sh_mkdir(basepath);
		/* the directory fd every share lookup resolves beneath (see sh_openat_beneath) */
		if (baselen) s_basefd = open(basepath, O_PATH | O_DIRECTORY | O_CLOEXEC);
		if (baselen) share_root_policy();
	}

	// no base path => force fail
	if (!baselen) rtype = ACTION_NIL;

	switch (rtype)
	{
		case ACTION_MISTER_HELLO:
		{
			ret = share_doorbell_ready() ? 0 : ERROR_ACTION_NOT_KNOWN;
			sz_res = sizeof(GenericRequestResponse);
#ifndef BIGMIG_DE25
			share_hello_seen((uint32_t)SWAP_INT(((FreeLockRequest *)reqres_buffer)->key));   /* version + map */
#endif
		}
		break;

		case ACTION_LOCATE_OBJECT:
		{
			dbg_print("> ACTION_LOCATE_OBJECT\n");
			LocateObjectRequest *req = (LocateObjectRequest*)reqres_buffer;
			LocateObjectResponse *res = (LocateObjectResponse*)reqres_buffer;
			sz_res = sizeof(LocateObjectResponse);

			char *str = find_path(SWAP_INT(req->key), req->name + 1);
			if (!str[0])
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			int m = sh_stmode(str);
			if (!S_ISREG(m) && !S_ISDIR(m))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			uint32_t key = add_lock(req->mode, str);
			if (!key)
			{
				ret = ERROR_NO_FREE_STORE;
				break;
			}
			res->key = SWAP_INT(key);
			ret = 0;
		}
		break;

		case ACTION_FREE_LOCK:
		{
			dbg_print("> ACTION_FREE_LOCK\n");
			FreeLockRequest *req = (FreeLockRequest*)reqres_buffer;

			uint32_t key = SWAP_INT(req->key);
			locks.erase(key);
			dbg_print("  lock: %d\n", key);

			ret = 0;
		}
		break;

		case ACTION_COPY_LOCK:
		{
			dbg_print("> ACTION_COPY_LOCK\n");
			CopyDirRequest *req = (CopyDirRequest*)reqres_buffer;
			CopyDirResponse *res = (CopyDirResponse*)reqres_buffer;
			sz_res = sizeof(CopyDirResponse);

			uint32_t key = SWAP_INT(req->key);
			if (locks.find(key) == locks.end())
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			uint32_t new_key = add_lock(locks[key].mode, locks[key].path.c_str());
			if (!new_key)
			{
				ret = ERROR_NO_FREE_STORE;
				break;
			}
			dbg_print("CopyDir: %s: %d -> %d\n", locks[new_key].path.c_str(), key, new_key);

			res->key = SWAP_INT(new_key);
			ret = 0;
		}
		break;

		case ACTION_PARENT:
		{
			dbg_print("> ACTION_PARENT\n");
			ParentRequest *req = (ParentRequest*)reqres_buffer;
			ParentResponse *res = (ParentResponse*)reqres_buffer;
			sz_res = sizeof(ParentResponse);

			uint32_t key = SWAP_INT(req->key);
			dbg_print("  current key: %d\n", key);

			if (locks.find(key) == locks.end())
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			ret = 0;
			res->key = 0;

			char *name = buf;
			strcpy(name, locks[key].path.c_str());
			dbg_print("  current path: %s\n", name);

			if (!strncasecmp(basepath, name, baselen)) name += baselen;

			if (strlen(name))
			{
				char* p = strrchr(name, '/');
				if (p)
				{
					*p = 0;
					uint32_t key = add_lock(SHARED_LOCK, buf);
					if (!key) ret = ERROR_NO_FREE_STORE;
					res->key = SWAP_INT(key);
					dbg_print("  parent path: %s\n", buf);
				}
			}
		}
		break;

		case ACTION_EXAMINE_NEXT:
		case ACTION_EXAMINE_OBJECT:
		{
			dbg_print("> ACTION_EXAMINE\n");
			ExamineObjectRequest *req = (ExamineObjectRequest*)reqres_buffer;
			ExamineObjectResponse *res = (ExamineObjectResponse*)reqres_buffer;
			sz_res = sizeof(ExamineObjectResponse);

			uint32_t key = SWAP_INT(req->key);
			dbg_print("  key: %d\n", key);

			if (key && locks.find(key) == locks.end())
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			char *name = buf;
			name[0] = 0;
			if (locks.find(key) != locks.end()) strcpy(name, locks[key].path.c_str());
			if (!strlen(name)) strcpy(name, basepath);

			int disk_key = 666;
			static char fn[256];
			if (rtype == ACTION_EXAMINE_OBJECT)
			{
				dbg_print("  examine first\n");

				if (!strlen(name + baselen)) strcpy(fn, "MiSTer");
				else
				{
					const char *p = strrchr(name, '/');
					snprintf(fn, sizeof(fn), "%s", p ? p + 1 : name);
				}

				locks[key].dir_items.clear();
				if (sh_is_dir(name))
				{
					int dfd = sh_openat_beneath(name, O_RDONLY | O_DIRECTORY, 0);
					DIR *d = dfd >= 0 ? fdopendir(dfd) : NULL;
					if (!d && dfd >= 0) close(dfd);
					if (!d)
					{
						printf("Couldn't open dir: %s\n", name);
						ret = ERROR_OBJECT_WRONG_TYPE;
						break;
					}

					size_t held = 0;   /* the entries every snapshot holds */
					for (const auto &pr : locks) held += pr.second.dir_items.size();
					int too_many = 0;
					struct dirent64 *de;
					while ((de = readdir64(d)))
					{
						if (held + locks[key].dir_items.size() >= s_share_max_dir_items) { too_many = 1; break; }
						if (!strcmp(de->d_name, "..") || !strcmp(de->d_name, ".")) continue;
						if (strlen(de->d_name) > 255) continue;
						/* symlinks, FIFOs, sockets and devices are not listed (no action may use them) */
						if (de->d_type == DT_LNK || de->d_type == DT_FIFO || de->d_type == DT_SOCK ||
						    de->d_type == DT_CHR || de->d_type == DT_BLK) continue;
						dirent64 ent;
						memset(&ent, 0, sizeof(ent));
						ent.d_ino = de->d_ino;
						ent.d_off = de->d_off;
						ent.d_reclen = de->d_reclen;
						ent.d_type = de->d_type;
						memcpy(ent.d_name, de->d_name, strlen(de->d_name) + 1);
						locks[key].dir_items.push_back(ent);
					}
					closedir(d);
					if (too_many)
					{
						locks[key].dir_items.clear();
						ret = ERROR_NO_FREE_STORE;
						break;
					}
				}
			}
			else
			{
				dbg_print("  examine next\n");

				disk_key = SWAP_INT(req->disk_key);

				uint32_t listed = disk_key - 666;
				disk_key++;

				if (listed >= locks[key].dir_items.size())
				{
					locks[key].dir_items.clear();
					ret = ERROR_NO_MORE_ENTRIES;
					break;
				}

				{
					size_t nl = strlen(name), dl = strlen(locks[key].dir_items[listed].d_name);
					if (nl + 1 + dl >= sizeof(buf))
					{
						ret = ERROR_OBJECT_NOT_FOUND;
						break;
					}
					name[nl] = '/';
					memcpy(name + nl + 1, locks[key].dir_items[listed].d_name, dl + 1);
				}
				memcpy(fn, locks[key].dir_items[listed].d_name, sizeof(fn));
				ret = 0;
			}

			dbg_print("    name: %s\n", name);
			dbg_print("    fn: %s\n", fn);

			struct stat64 est;
			int have_st = (name[0] && sh_lstat64(name, &est) >= 0);   /* beneath, no symlink followed */
			int emode = have_st ? (int)est.st_mode : 0;
			int type = 0;
			if (S_ISREG(emode)) type = ST_FILE;
			else if (S_ISDIR(emode)) type = ST_USERDIR;
			else
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			time_t time = 0;
			uint32_t size = 0;

			if (have_st)
			{
				time = est.st_mtime;
				if (type == ST_FILE)
				{
					if (est.st_size > UINT32_MAX) size = UINT32_MAX;
					else size = (uint32_t)est.st_size;
				}
			}

			res->disk_key = SWAP_INT(disk_key);
			res->entry_type = SWAP_INT(type);
			res->size = SWAP_INT(size);
			res->protection = 0;
			fill_date(time, res->date);

			res->file_name[0] = strlen(fn);
			strcpy(res->file_name + 1, fn);

			sz_res = sizeof(ExamineObjectResponse) + strlen(fn);
			ret = 0;
		}
		break;

		case ACTION_EXAMINE_FH:
		{
			dbg_print("> ACTION_EXAMINE_FH\n");
			ExamineFhRequest *req = (ExamineFhRequest*)reqres_buffer;
			ExamineFhResponse *res = (ExamineFhResponse*)reqres_buffer;
			sz_res = sizeof(ExamineFhResponse);

			uint32_t key = SWAP_INT(req->arg1);
			dbg_print("  key: %d\n", key);

			if (open_file_handles.find(key) == open_file_handles.end())
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			const char *fn = open_file_handles[key].name;
			int disk_key = 666;
			int type = 0;
			time_t time = 0;
			uint32_t size = 0;

			struct stat64 st;
			if (fstat64(fileno(open_file_handles[key].filp), &st) == 0)
			{
				time = st.st_mtime;
				if (st.st_mode & S_IFDIR) type = ST_USERDIR;
				else
				{
					type = ST_FILE;
					if (st.st_size > UINT32_MAX) size = UINT32_MAX;
					else size = (uint32_t)st.st_size;
				}
			}
			else
			{
				dbg_print("Couldn't stat %s: %d\n", fn, errno);
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			dbg_print("    fn: %s\n", fn);
			dbg_print("    size: %lld\n", open_file_handles[key].size);
			dbg_print("    type: %d\n", type);

			res->disk_key = SWAP_INT(disk_key);
			res->entry_type = SWAP_INT(type);
			res->size = SWAP_INT(size);
			res->protection = 0;
			fill_date(time, res->date);

			res->file_name[0] = strlen(fn);
			strcpy(res->file_name + 1, fn);

			sz_res = sizeof(ExamineFhResponse) + strlen(fn);
			ret = 0;
		}
		break;

		case ACTION_FINDINPUT:  // MODE_OLDFILE
		case ACTION_FINDOUTPUT: // MODE_NEWFILE
		case ACTION_FINDUPDATE: // MODE_READWRITE
		{
			dbg_print("> ACTION_FIND\n");
			FindXxxRequest *req = (FindXxxRequest*)reqres_buffer;
			FindXxxResponse *res = (FindXxxResponse*)reqres_buffer;
			sz_res = sizeof(FindXxxResponse);

			char *name = find_path(SWAP_INT(req->key), req->name + 1);

			if (!name[0])
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			if (sh_is_dir(name))
			{
				ret = ERROR_OBJECT_WRONG_TYPE;
				break;
			}

			if (!s_share_rw && rtype != ACTION_FINDINPUT)   /* a read-only base: no create, no truncate */
			{
				ret = ERROR_DISK_WRITE_PROTECTED;
				break;
			}

			if (open_file_handles.size() >= s_share_max_handles)
			{
				ret = ERROR_NO_FREE_STORE;
				break;
			}

			uint32_t key = get_fp();
			open_file_handles[key] = {};

			int mode = O_RDWR;

			if (rtype == MODE_NEWFILE) mode = O_RDWR | O_CREAT | O_TRUNC;
			if (rtype == MODE_READWRITE) mode = O_RDWR | O_CREAT;
			if (!s_share_rw) mode = O_RDONLY;   /* FINDINPUT on a read-only base */

			ret = sh_open(&open_file_handles[key], name, mode, rtype);
			if (!ret)
			{
				open_file_handles.erase(key);
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}
			share_count_open_ok();
#ifdef BIGMIG_DE25
			share_trace("O key %u type %d %s", key, rtype, name);
#endif

			res->arg1 = SWAP_INT(key);
			ret = 0;
		}
		break;

		case ACTION_READ:
		{
			dbg_print("> ACTION_READ\n");
			ReadRequest *req = (ReadRequest*)reqres_buffer;
			ReadResponse *res = (ReadResponse*)reqres_buffer;
			sz_res = sizeof(ReadResponse);

			uint32_t key = SWAP_INT(req->arg1);
			if (open_file_handles.find(key) == open_file_handles.end())
			{
				share_count_rw_unknown();
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			DISKLED_ON;
			uint32_t length = SWAP_INT(req->length);
			if (length > 0x1000) length = 0x1000;
			length = FileReadAdv(&open_file_handles[key], shmem + DATA_BUFFER, length);

			res->actual = SWAP_INT(length);
			ret = 0;
		}
		break;

		case ACTION_WRITE:
		{
			dbg_print("> ACTION_WRITE\n");
			WriteRequest *req = (WriteRequest*)reqres_buffer;
			WriteResponse *res = (WriteResponse*)reqres_buffer;
			sz_res = sizeof(WriteResponse);

			uint32_t key = SWAP_INT(req->arg1);
			if (open_file_handles.find(key) == open_file_handles.end())
			{
				share_count_rw_unknown();
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			if (!s_share_rw)
			{
				ret = ERROR_DISK_WRITE_PROTECTED;
				break;
			}

			DISKLED_ON;
			uint32_t length = SWAP_INT(req->length);
			if (length > 0x1000) length = 0x1000;
			{
				int we = share_write_check(&open_file_handles[key], length);
				if (we)
				{
					ret = we;
					break;
				}
			}
#ifdef BIGMIG_DE25
			share_trace_write("win", key, &open_file_handles[key], shmem + DATA_BUFFER, length, 0);
#endif
			length = FileWriteAdv(&open_file_handles[key], shmem + DATA_BUFFER, length);
#ifdef BIGMIG_DE25
			if (s_trace && (int)length <= 0) share_trace("WFAIL win key %u ret %d", key, (int)length);
#endif

			res->actual = SWAP_INT(length);
			ret = 0;
		}
		break;

		case ACTION_SEEK:
		{
			dbg_print("> ACTION_SEEK\n");
			SeekRequest *req = (SeekRequest*)reqres_buffer;
			SeekResponse *res = (SeekResponse*)reqres_buffer;
			sz_res = sizeof(SeekResponse);

			uint32_t key = SWAP_INT(req->arg1);
			if (open_file_handles.find(key) == open_file_handles.end())
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			int old_pos = open_file_handles[key].offset;

			int new_pos = SWAP_INT(req->new_pos);
			int mode = SWAP_INT(req->mode);

			int origin = SEEK_SET;
			if (mode == OFFSET_CURRENT) origin = SEEK_CUR;
			if (mode == OFFSET_END) origin = SEEK_END;

			ret = FileSeek(&open_file_handles[key], new_pos, origin);
#ifdef BIGMIG_DE25
			share_trace("S key %u mode %d pos %d old %d -> %lld ok %d", key, mode, new_pos, old_pos,
			            (long long)open_file_handles[key].offset, ret);
#endif

			dbg_print("  mode: %d\n", mode);
			dbg_print("  old_pos: %d\n", old_pos);
			dbg_print("  new_pos: %d\n", new_pos);

			if (!ret)
			{
				ret = ERROR_SEEK_ERROR;
				break;
			}

			res->old_pos = SWAP_INT(old_pos);
			ret = 0;
		}
		break;

		case ACTION_END:
		{
			dbg_print("> ACTION_END\n");
			EndRequest *req = (EndRequest*)reqres_buffer;
			uint32_t key = SWAP_INT(req->arg1);

			if (open_file_handles.find(key) != open_file_handles.end())
			{
#ifdef BIGMIG_DE25
				share_trace("E key %u off %lld size %lld", key, (long long)open_file_handles[key].offset,
				            (long long)open_file_handles[key].size);
#endif
				FileClose(&open_file_handles[key]);
				open_file_handles.erase(key);
				share_count_end(1);
			}
			else
				share_count_end(0);

			ret = 0;
		}
		break;

		case ACTION_DELETE_OBJECT:
		{
			dbg_print("> ACTION_DELETE_OBJECT\n");
			DeleteObjectRequest *req = (DeleteObjectRequest*)reqres_buffer;

			if (!s_share_rw)
			{
				ret = ERROR_DISK_WRITE_PROTECTED;
				break;
			}

			char *name = find_path(SWAP_INT(req->key), req->name + 1);
			if (name[0] && !name[baselen])   /* the share's own folder is not inside the share */
			{
				ret = ERROR_OBJECT_WRONG_TYPE;
				break;
			}
			if (name[0])
			{
				if (has_locks(name))
				{
					ret = ERROR_OBJECT_IN_USE;
					break;
				}

				DISKLED_ON;
				int m = sh_stmode(name);
				if (S_ISDIR(m))
				{
					ret = !rmdir(name) ? 0 : ERROR_DIRECTORY_NOT_EMPTY;
					share_count_delete(ret, errno);
					break;
				}

				if (S_ISREG(m))
				{
					ret = !unlink(name) ? 0 : ERROR_OBJECT_NOT_FOUND;
					share_count_delete(ret, errno);
					break;
				}
			}

			ret = ERROR_OBJECT_NOT_FOUND;
		}
		break;

		case ACTION_RENAME_OBJECT:
		{
			dbg_print("> ACTION_RENAME_OBJECT\n");
			RenameObjectRequest *req = (RenameObjectRequest*)reqres_buffer;
			if (!s_share_rw)
			{
				ret = ERROR_DISK_WRITE_PROTECTED;
				break;
			}

			strncpy(buf, req->name, req->name_len);
			buf[req->name_len] = 0;

			uint32_t key = SWAP_INT(req->key);
			char *cp1 = find_path(key, buf);
			if (!cp1[0])
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}
			if (!cp1[baselen])   /* the share's own folder is not inside the share */
			{
				ret = ERROR_OBJECT_WRONG_TYPE;
				break;
			}

			int m1 = sh_stmode(cp1);
			if (!S_ISREG(m1) && !S_ISDIR(m1))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			strcpy(buf, cp1);
			key = SWAP_INT(req->target_dir);
			char *cp2 = find_path(key, req->name + req->name_len);
			if (!cp2[0])
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			const char *fp2 = cp2;

			// Identical match; do nothing
			if (!strcmp(buf, fp2))
			{
				ret = 0;
				break;
			}

			int m2 = sh_stmode(cp2);
			if (m2)   /* anything there (a symlink too) is "exists" -- a rename never replaces */
			{
				ret = ERROR_OBJECT_EXISTS;
				break;
			}

			DISKLED_ON;
			if (rename(buf, fp2))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			ret = 0;
		}
		break;

		case ACTION_CREATE_DIR:
		{
			dbg_print("> ACTION_CREATE_DIR\n");
			CreateDirRequest *req = (CreateDirRequest*)reqres_buffer;
			CreateDirResponse *res = (CreateDirResponse*)reqres_buffer;
			sz_res = sizeof(CreateDirResponse);

			if (!s_share_rw)
			{
				ret = ERROR_DISK_WRITE_PROTECTED;
				break;
			}

			DISKLED_ON;
			char *name = find_path(SWAP_INT(req->key), req->name + 1);
			if (!sh_mkdir(name))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			uint32_t key = add_lock(SHARED_LOCK, name);
			if (!key)   /* (the directory is made; no lock to answer with) */
			{
				ret = ERROR_NO_FREE_STORE;
				break;
			}
			res->key = SWAP_INT(key);

			ret = 0;
		}
		break;

		case ACTION_DISK_INFO:
		case ACTION_INFO:
		{
			dbg_print("> ACTION_INFO\n");
			DiskInfoResponse *res = (DiskInfoResponse*)reqres_buffer;
			sz_res = sizeof(DiskInfoResponse);

			uint32_t total = 10;
			uint32_t used = 1;

			struct statvfs st;
			if (!statvfs(basepath, &st))
			{
				uint64_t sz    = st.f_bsize * st.f_blocks;
				uint64_t avail = st.f_bsize * st.f_bavail;

				total = sz / 512;
				used = (sz - avail) / 512;
			}

			res->total = SWAP_INT(total);
			res->used = SWAP_INT(used);
			ret = 0;
		}
		break;

		case ACTION_SET_PROTECT:
		{
			dbg_print("> ACTION_SET_PROTECT unimplemented\n");
			ret = s_share_rw ? 0 : ERROR_DISK_WRITE_PROTECTED;   /* (a no-op, but not on a read-only base) */
		}
		break;

		case ACTION_SET_COMMENT:
		{
			dbg_print("> ACTION_SET_COMMENT unimplemented\n");
			ret = s_share_rw ? 0 : ERROR_DISK_WRITE_PROTECTED;   /* (a no-op, but not on a read-only base) */
		}
		break;

		case ACTION_SAME_LOCK:
		{
			dbg_print("> ACTION_SAME_LOCK\n");
			SameLockRequest *req = (SameLockRequest*)reqres_buffer;

			uint32_t key1 = SWAP_INT(req->key1);
			uint32_t key2 = SWAP_INT(req->key2);

			if ((locks.find(key1) == locks.end()) || (locks.find(key2) == locks.end()))
			{
				ret = LOCK_DIFFERENT;
				break;
			}

			if (locks[key1].path == locks[key2].path)
			{
				ret = LOCK_SAME;
				break;
			}

			ret = LOCK_SAME_VOLUME;
		}
		break;
	}

	int success = ret ? 0 : 1;
	reqres->success = SWAP_INT(success);
	reqres->error_code = SWAP_INT(ret);

	share_copy_answer((volatile uint8_t *)win_req, sz_res);   /* the answer, once, from the copy */

	dbg_print("error: %d\n", ret);
	dbg_hexdump(shmem + REQUEST_BUFFER, sz_res, 0);
	dbg_print("\n");

	return sz_res;
}

static pthread_mutex_t share_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int    share_thread_active = 0;
static volatile int    share_thread_quit   = 0;
static pthread_t       share_thread;
static struct bigmig_waiter s_wake_share;   /* S1b: the parked thread's eventfd + the two request words */

static uint32_t share_serve_once(uint8_t *sh, uint32_t last)
{
	uint32_t req_id = *(uint32_t*)(sh + REQUEST_FLG);
	if ((uint16_t)last == (uint16_t)req_id) return last;

	dbg_print("new req: %08X\n", req_id);
	if (((req_id>>16) & 0xFFFF) == 0x5AA5 && ((req_id - 77) & 0xFF) == ((req_id >> 8) & 0xFF))
	{
#ifdef BIGMIG_DE25
#endif
#ifdef BIGMIG_DE25
		__sync_synchronize();
#endif
		pthread_mutex_lock(&share_lock);
		process_request(sh + REQUEST_BUFFER);
		__sync_synchronize();
		*(uint16_t*)(sh + REQUEST_FLG + 2) = (uint16_t)req_id;
		pthread_mutex_unlock(&share_lock);
	}
	return req_id;
}

void bigmig_share_poll()
{
#ifdef BIGMIG_DE25
	if (s_led_req)
	{
		s_led_req = 0;
		diskled_on();
	}

#endif
#ifndef BIGMIG_DE25
	if (s_old_osd && bigmig_osd_idle())
	{
		s_old_osd = 0;
		InfoQueued(SHARE_OLD_OSD, 8000);
	}
#endif
	if (share_thread_active) return;          /* the RT thread owns it - do not race */

	if (!shmem)
	{
		shmem = (uint8_t *)shmem_map(SHMEM_ADDR, SHMEM_SIZE);
		if (!shmem) shmem = (uint8_t *)-1;
	}
	else if(shmem != (uint8_t *)-1)
	{
		static uint32_t old_req_id = 0;
		old_req_id = share_serve_once(shmem, old_req_id);
	}
}

#ifdef BIGMIG_DE25
/* the zero-copy mailbox in the window's request page, the two Z3 cards (no Z2 card here; the DE10's Z2 names
 * hold the second Z3 card, as in bigmighd.cpp), the announcement 'FW64' (the edge split, see share_doorbell_once). */
#define SHARE_MBOX_ADDR   (SHMEM_ADDR + SHARE_DB_MBOX_OFF)
#define SHARE_MBOX_SIZE   (0x1000u - SHARE_DB_MBOX_OFF)
#define FASTRAM_Z2_PHYS   ((uint32_t)BM25_FAST_Z3B_PA)
#define FASTRAM_Z2_SIZE   ((uint32_t)BM25_FAST_Z3B_SIZE)
#define FASTRAM_Z3_PHYS   ((uint32_t)BM25_FAST_Z3_PA)
#define FASTRAM_Z3_SIZE   ((uint32_t)BM25_FAST_Z3_SIZE)
#else
#define SHARE_MBOX_ADDR   0x27FF3000u
#define SHARE_MBOX_SIZE   0x1000u
#ifndef SHARE_DB_MAX_LEN
#define SHARE_DB_MAX_LEN  0x100000u        /* 1 MiB (the handler's chunk is 256 KB) */
#endif
#define SHARE_MBOX_MAGIC  0x53484442u      /* 'SHDB' */
#define SHARE_DB_READ     1u
#define SHARE_DB_WRITE    2u
#define FASTRAM_Z2_PHYS   0x28800000u
#define FASTRAM_Z2_SIZE   0x00800000u
#define FASTRAM_Z3_PHYS   0x2A000000u
#define FASTRAM_Z3_SIZE   0x10000000u
#endif
#ifdef BIGMIG_DE25
#define SHARE_MBOX_MAGIC  0x53484442u      /* 'SHDB' */
#define SHARE_DB_READ     1u
#define SHARE_DB_WRITE    2u
#endif
#define ZZ9000_VRAM_PHYS        0x23800000u   /* Emu68-A9 zz9000_board.c ZZ9000_VRAM_PHYS     */
#define ZZ9000_BACKING_BYTES    0x04000000u   /* Emu68-A9 zz9000_board.c ZZ9000_BACKING_BYTES */
#define ZZ9000_REGPAGE_BYTES    0x00010000u   /* the register page at board offset 0: not memory */
#define ZZ9000_VRAM_DMA_PHYS    (ZZ9000_VRAM_PHYS + ZZ9000_REGPAGE_BYTES)
#define ZZ9000_VRAM_DMA_END     (ZZ9000_VRAM_PHYS + ZZ9000_BACKING_BYTES)
#define ZZ9000_VRAM_DMA_SIZE    (ZZ9000_VRAM_DMA_END - ZZ9000_VRAM_DMA_PHYS)

static volatile uint32_t *s_dbox = 0;
#ifdef BIGMIG_DE25
#define SHARE_DB_FW_CAP   0x46573634u      /* 'FW64': de25_sharedb.c, the edge split -- never the DE10's 'FWDB' */
static int share_doorbell_ready(void) { return s_de25_zc && s_dbox != 0 && SWAP_INT(s_dbox[10]) == SHARE_DB_FW_CAP; }
#else
#define SHARE_DB_FW_CAP   0x46574442u      /* 'FWDB' in mailbox word [10], native (big-endian) store */
static int share_doorbell_ready(void) { return s_dbox != 0 && SWAP_INT(s_dbox[10]) == SHARE_DB_FW_CAP; }
#endif
static uint8_t *s_z2 = 0, *s_z3 = 0;
static uint8_t *s_vram = 0;

static void *db_guest_ptr(uint32_t phys, uint32_t len)
{
	uint32_t end = phys + len;
	if (end < phys) return 0;
	if (s_z3 && phys >= FASTRAM_Z3_PHYS && end <= FASTRAM_Z3_PHYS + FASTRAM_Z3_SIZE) return s_z3 + (phys - FASTRAM_Z3_PHYS);
	if (s_z2 && phys >= FASTRAM_Z2_PHYS && end <= FASTRAM_Z2_PHYS + FASTRAM_Z2_SIZE) return s_z2 + (phys - FASTRAM_Z2_PHYS);
	if (s_vram && phys >= ZZ9000_VRAM_DMA_PHYS && end <= ZZ9000_VRAM_DMA_END) return s_vram + (phys - ZZ9000_VRAM_DMA_PHYS);
	return 0;
}
#ifndef BIGMIG_DE25
static int share_db_allowed(uint32_t phys, uint32_t len)
{
	share_map_refresh();
	if (!s_map_ok || !s_map.on) return 1;                         /* no board map, or the classic one */
	if (phys >= ZZ9000_VRAM_DMA_PHYS && (uint64_t)phys + len <= ZZ9000_VRAM_DMA_END) return 1;   /* VRAM, as before */
	int c = bigmig_bmap_class(&s_map, phys, len);
	if (c == BIGMIG_BMAP_RAM) return 1;
	if (c == BIGMIG_BMAP_LOW && s_hello_ver >= SHARE_HELLO_SAFE) return 1;
	if (s_hello_ver < SHARE_HELLO_SAFE) share_old_handler_warn();
	return 0;
}
#endif


/* Service one doorbell request if seq_req moved.  Big-endian mailbox (core#1 is BE ARM). */
#ifdef BIGMIG_DE25
static uint32_t share_doorbell_once(uint32_t last, const volatile uint8_t *win, uint32_t win_last)
#else
static uint32_t share_doorbell_once(uint32_t last)
#endif
{
#ifdef BIGMIG_DE25
	(void)win; (void)win_last;   /* the window's flag word and last served id (the abandoned-doorbell undo) */
#endif
	if (!s_dbox) return last;
#ifdef BIGMIG_DE25
	if (!s_de25_zc) return last;                   /* zero copy off = not even a look at the mailbox */
#endif
	uint32_t seq = SWAP_INT(s_dbox[1]);          /* seq_req */
	if (seq == last) return last;
#ifdef BIGMIG_DE25
	__sync_synchronize();
#endif

	uint32_t command = SWAP_INT(s_dbox[3]);
	uint32_t fp_key  = SWAP_INT(s_dbox[4]);
	uint32_t length  = SWAP_INT(s_dbox[6]);
	uint32_t phys    = SWAP_INT(s_dbox[7]);
	uint32_t status  = 6;                          /* ERROR-ish default */
	uint32_t actual  = 0;
#ifdef BIGMIG_DE25
	/* one ring = one served request; a seq that moved by more than one means rings this side never saw */
#endif
#ifdef BIGMIG_DE25
	if (s_trace && seq != last + 1u) share_trace("SEQSKIP last %08x seq %08x", last, seq);
#endif

	pthread_mutex_lock(&share_lock);
#ifdef BIGMIG_DE25
	/* a READ comes split at the A76's 64-byte lines (de25_sharedb.c): `head` bytes to the head scratch,
	 * then the interior straight into guest Fast RAM at `phys`, then `tail` bytes to the tail scratch -- one
	 * sequential read in three parts; the firmware copies the edges in with cached stores.  A WRITE has none. */
	uint32_t head = SWAP_INT(s_dbox[11]);
	uint32_t tail = SWAP_INT(s_dbox[12]);
	uint32_t mid  = length - head - tail;
	int split_ok  = head <= SHARE_DB_HEAD_MAX && tail <= SHARE_DB_TAIL_MAX && head + tail <= length &&
	                (command == SHARE_DB_READ || (head | tail) == 0);
	void *gp = !split_ok ? 0 : mid ? db_guest_ptr(phys, mid) : (void *)s_dbox;   /* an all-head READ: no interior */
	auto it = open_file_handles.find(fp_key);
	if (gp && it != open_file_handles.end())
	{
		DISKLED_ON;
		const __off64_t off0 = it->second.offset;   /* where this request started, for share_db_abandoned() */
		if (command == SHARE_DB_READ)
		{
			uint8_t *mbx = (uint8_t *)s_dbox;
			uint32_t got = 0;
			if (head) got = (uint32_t)FileReadAdv(&it->second, mbx + SHARE_DB_HEAD_OFF, (int)head);
			if (got == head && mid)
			{
				got += (uint32_t)FileReadAdv(&it->second, gp, (int)mid);
			}
			if (got == head + mid && tail) got += (uint32_t)FileReadAdv(&it->second, mbx + SHARE_DB_TAIL_OFF, (int)tail);
			actual = got;
			share_trace("R db key %u len %u head %u tail %u phys %08x off-after %lld got %u seq %08x", fp_key, length,
			            head, tail, phys, (long long)it->second.offset, got, seq);
		}
		else if (command == SHARE_DB_WRITE)
		{
			share_trace_write("db", fp_key, &it->second, (const volatile uint8_t *)gp, length, seq);
			actual = (uint32_t)FileWriteAdv(&it->second, gp, (int)length);
			if (s_trace && actual != length) share_trace("WFAIL db key %u ret %d", fp_key, (int)actual);
		}
		status = 0u;
		if (s_undo && win && share_db_window_posted(win, win_last))
		{
			FileSeek(&it->second, off0, SEEK_SET);
			share_trace("ABANDONED cmd %u key %u len %u: position back to %lld, status 6, seq %08x", command, fp_key,
			            length, (long long)off0, seq);
			printf("[share] doorbell %s of %u bytes completed after the guest gave up on it: position put back to "
			       "%lld so its window replay lands once\n", command == SHARE_DB_WRITE ? "write" : "read", length,
			       (long long)off0);
			status = 6;
			actual = 0;
		}
	}
#else
	void *gp = length <= SHARE_DB_MAX_LEN && share_db_allowed(phys, length) ? db_guest_ptr(phys, length) : 0;
	auto it = open_file_handles.find(fp_key);
	if (gp && it != open_file_handles.end())
	{
		DISKLED_ON;
		status = 0;
		if (command == SHARE_DB_READ)  actual = (uint32_t)FileReadAdv (&it->second, gp, (int)length);
		else if (command == SHARE_DB_WRITE && !s_share_rw) status = 6;   /* a read-only base */
		else if (command == SHARE_DB_WRITE && share_write_check(&it->second, length)) status = 6;
		else if (command == SHARE_DB_WRITE) actual = (uint32_t)FileWriteAdv(&it->second, gp, (int)length);
	}
#endif
	pthread_mutex_unlock(&share_lock);

	s_dbox[8] = SWAP_INT(status);
	s_dbox[9] = SWAP_INT(actual);
	__sync_synchronize();
	s_dbox[2] = SWAP_INT(seq);                     /* seq_done LAST - releases the guest */
	return seq;
}

static void *share_service_thread(void *)
{
	uint8_t *sh = (uint8_t *)shmem_map(SHMEM_ADDR, SHMEM_SIZE);
	if (!sh) { printf("[share] cannot map the window at %08X — RT service not started\n", SHMEM_ADDR); share_thread_active = 0; return NULL; }
	shmem = sh;                               /* so the poll path stays consistent if ever called */

	s_dbox = (volatile uint32_t *)shmem_map(SHARE_MBOX_ADDR, SHARE_MBOX_SIZE);
	s_z2   = (uint8_t *)shmem_map(FASTRAM_Z2_PHYS, FASTRAM_Z2_SIZE);
	s_z3   = (uint8_t *)shmem_map(FASTRAM_Z3_PHYS, FASTRAM_Z3_SIZE);
	s_vram = (uint8_t *)shmem_map(ZZ9000_VRAM_DMA_PHYS, ZZ9000_VRAM_DMA_SIZE);
#ifndef BIGMIG_DE25
	{
		uint8_t *pg = (uint8_t *)shmem_map(BIGMIG_BMAP_PAGE_PA, 0x1000u);
		s_bmap_blk = pg ? (const volatile uint32_t *)(pg + BIGMIG_BMAP_PAGE_OFF) : 0;
	}
#endif
	uint32_t db_last = 0;
	if (s_dbox) { s_dbox[0] = SWAP_INT(SHARE_MBOX_MAGIC); db_last = SWAP_INT(s_dbox[1]); s_dbox[2] = SWAP_INT(db_last); }

	uint32_t last = *(uint32_t*)(sh + REQUEST_FLG);
	uint64_t last_ns = bigmig_mono_ns();              /* when this thread last served something */

	{
		int efd = bigmig_wake_eventfd();
		bigmig_waiter_init(&s_wake_share, efd, efd);
		bigmig_waiter_watch(&s_wake_share, 0, (volatile const uint32_t *)(sh + REQUEST_FLG), 0x0000FFFFu);
		if (s_dbox) bigmig_waiter_watch(&s_wake_share, 1, &s_dbox[1], 0xFFFFFFFFu);
		bigmig_wake_register(&s_wake_share, "share");
	}
	while (!share_thread_quit)
	{
#ifdef BIGMIG_DE25
#endif
#ifdef BIGMIG_DE25
		uint32_t dnow = share_doorbell_once(db_last, sh, last);
#endif
		uint32_t now = share_serve_once(sh, last);
#ifndef BIGMIG_DE25
		uint32_t dnow = share_doorbell_once(db_last);
#endif
		int did = 0;
		if (now  != last)    { last = now;    did = 1; }
		if (dnow != db_last) { db_last = dnow; did = 1; }
		if (did) { last_ns = bigmig_mono_ns(); continue; }   /* stay hot: transfers arrive in bursts */
		if (BW_LD(bigmig_wake.kick) && s_wake_share.rfd >= 0 &&
		    bigmig_mono_ns() - last_ns >= (uint64_t)BW_LD(bigmig_wake.park_ms) * 1000000ull)
		{
			bigmig_waiter_seen(&s_wake_share, 0, last);
			bigmig_waiter_seen(&s_wake_share, 1, SWAP_INT(db_last));
			bigmig_waiter_park(&s_wake_share, BW_LD(bigmig_wake.safety_ms));
			continue;
		}
		s_wake_share.sleeps++;
		struct timespec ts = { 0, (long)bigmig_idle_sleep_ns(bigmig_mono_ns() - last_ns) };
		nanosleep(&ts, NULL);
	}
	share_thread_active = 0;
	return NULL;
}

void bigmig_share_start()
{
	if (share_thread_active) return;
	bigmig_wake_load();

	pthread_attr_t attr;
	pthread_attr_init(&attr);

#ifndef BIGMIG_DE25
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(0, &set);
	pthread_attr_setaffinity_np(&attr, sizeof(set), &set);
#else
	bm25_attr_a55(&attr);
#endif

	struct sched_param sp;
	memset(&sp, 0, sizeof(sp));
	sp.sched_priority = 38;
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
	pthread_attr_setschedparam(&attr, &sp);

	share_thread_quit = 0;
	share_thread_active = 1;

	if (pthread_create(&share_thread, &attr, share_service_thread, NULL) != 0)
	{
		printf("[share] SCHED_FIFO(38) refused (%s) — retrying at default priority\n", strerror(errno));
		pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
		pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
		memset(&sp, 0, sizeof(sp));
		pthread_attr_setschedparam(&attr, &sp);
		if (pthread_create(&share_thread, &attr, share_service_thread, NULL) != 0)
		{
			printf("[share] service thread would not start (%s)\n", strerror(errno));
			share_thread_active = 0;
			pthread_attr_destroy(&attr);
			return;
		}
	}
	pthread_attr_destroy(&attr);
	printf("[share] RT service thread up (SCHED_FIFO 38, the bigmig_idle.h backoff; S1 wake=%s)\n",
	       BW_LD(bigmig_wake.kick) ? "kick" : "poll");
}

void bigmig_share_reset()
{
	pthread_mutex_lock(&share_lock);
	open_file_handles.clear();
	locks.clear();
#ifndef BIGMIG_DE25
	s_hello_ver = 0;
	s_map_ok = 0;
	s_old_warned = 0;
#endif
	pthread_mutex_unlock(&share_lock);
}
#ifdef BIGMIG_DE25

/* DE25: map the window with the loader's descriptor once, before the guest starts (the loader takes it
 * back afterwards), then start the
 * DE10's service thread unchanged.  Idempotent: a relaunch finds the window mapped and the thread up. */
void bigmig_share_start_de25(int amp_fd)
{
	if (!s_de25_win)
	{
		void *m = mmap(NULL, SHMEM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)SHMEM_ADDR);
		if (m == MAP_FAILED)
		{
			printf("[share] DE25: cannot map the window at %08X (%s) -- no Share\n", SHMEM_ADDR, strerror(errno));
			return;
		}
		s_de25_win = (uint8_t *)m;
	}
	/* the zero-copy setting (zc=), read at every launch; the fast RAM cards mapped once (they outlive the descriptor); the
	 * firmware's announcement CLEARED before this launch's firmware runs -- it writes 'FW64' at its boot, so a
	 * swap to an image without the doorbell can never inherit the last one's "yes". */
	{
		int zc = 0, tr = 0;
		int undo = 1;                        /* the abandoned-doorbell undo */
		FILE *lf = fopen(SHARE_LEVER_FILE, "r");
		if (lf)
		{
			char line[64];
			while (fgets(line, sizeof(line), lf))
			{
				if (!strncmp(line, "zc=", 3)) zc = atoi(line + 3) ? 1 : 0;
				if (!strncmp(line, "trace=", 6)) tr = atoi(line + 6) ? 1 : 0;   /* the write trace */
				if (!strncmp(line, "undo=", 5)) undo = atoi(line + 5) ? 1 : 0;   /* the undo, on by default */
			}
			fclose(lf);
		}
		s_undo = undo;
		if (!undo) printf("[share] the abandoned-doorbell undo is OFF (undo=0)\n");
		/* a release Main: the trace= line is read (so the file's other settings keep working) and reported, never obeyed */
		if (tr)
			printf("[share] trace=1 named in bigmig-share.txt, IGNORED: this is a SHIP Main (built without BIGMIG_SHARE_DIAG)\n");
		if (!s_de25_z3)   /* always: the service thread takes its views once, at its start */
		{
			void *m3 = mmap(NULL, (uint32_t)BM25_FAST_Z3_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)BM25_FAST_Z3_PA);
			void *m3b = mmap(NULL, (uint32_t)BM25_FAST_Z3B_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, amp_fd, (off_t)BM25_FAST_Z3B_PA);
			if (m3 != MAP_FAILED) s_de25_z3 = (uint8_t *)m3;
			if (m3b != MAP_FAILED) s_de25_z3b = (uint8_t *)m3b;
		}
		if (s_de25_win) ((volatile uint32_t *)(s_de25_win + SHARE_DB_MBOX_OFF))[10] = 0;
		__sync_synchronize();
		s_de25_zc = zc && s_de25_z3;
		printf("[share] DE25 zero-copy doorbell: %s%s\n", s_de25_zc ? "ON" : "off",
		       zc && !s_de25_z3 ? " (zc=1, fast RAM NOT mapped)" : "");
	}
	bigmig_share_start();
	bm25_doorbell_register(amp_fd, BM25_SPI_DB_SHARE, bm25_doorbell_wait_fd(&s_wake_share.rfd, 2000), "share");
}
#endif
