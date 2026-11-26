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

static int sh_stmode(const char *abs)
{
	struct stat64 st;
	return (abs[0] && stat64(abs, &st) >= 0) ? (int)st.st_mode : 0;
}
static int sh_is_dir(const char *abs)  { return (sh_stmode(abs) & S_IFDIR) != 0; }   /* = PathIsDir(abs, 0)  */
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

	int fd = open(abs, mode | O_CLOEXEC, 0777);
	if (fd < 0)
	{
		share_note_open_fail(abs, errno, rtype);
		return 0;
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

static uint32_t add_lock(uint16_t mode, const char* path)
{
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

	strcpy(str, basepath);
	if (key)
	{
		auto it = locks.find(key);
		if (it != locks.end()) strcpy(str, it->second.path.c_str());
	}

	if (strlen(name))
	{
		strcat(str, "/");
		strcat(str, name);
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

				// collapse the component
				strcpy(cur, next);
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
	if (str[0])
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

static int process_request(void *reqres_buffer)
{
	static char buf[1024];
	GenericRequestResponse *reqres = ( GenericRequestResponse *)reqres_buffer;

	int rtype = SWAP_INT(reqres->type);
	int ret = ERROR_ACTION_NOT_KNOWN;

	int sz = SWAP_INT(reqres->sz);
	((uint8_t*)reqres_buffer)[sz] = 0;

	int sz_res = sizeof(GenericRequestResponse);

	dbg_print("request type: %d, struct size: %d\n", rtype, sz);
	dbg_hexdump(reqres_buffer, sz, 0);

	if (!baselen)
	{
		if (strlen(cfg.shared_folder))
		{
			if(cfg.shared_folder[0] == '/') strcpy(basepath, cfg.shared_folder);
			else
			{
				strcpy(basepath, HomeDir());
				strcat(basepath, "/");
				strcat(basepath, cfg.shared_folder);
			}
		}
		else
		{
			strcpy(basepath, HomeDir());
			strcat(basepath, "/shared");
		}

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
	}

	// no base path => force fail
	if (!baselen) rtype = ACTION_NIL;

	switch (rtype)
	{
		case ACTION_MISTER_HELLO:
		{
			ret = share_doorbell_ready() ? 0 : ERROR_ACTION_NOT_KNOWN;
			sz_res = sizeof(GenericRequestResponse);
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
			if (!(m & S_IFREG) && !(m & S_IFDIR))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			uint32_t key = add_lock(req->mode, str);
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
					strcpy(fn, p ? p + 1 : name);
				}

				locks[key].dir_items.clear();
				if (sh_is_dir(name))
				{
					DIR *d = opendir(name);
					if (!d)
					{
						printf("Couldn't open dir: %s\n", name);
						ret = ERROR_OBJECT_WRONG_TYPE;
						break;
					}

					struct dirent64 *de;
					while ((de = readdir64(d)))
					{
						if (!strcmp(de->d_name, "..") || !strcmp(de->d_name, ".")) continue;
						locks[key].dir_items.push_back(*de);
					}
					closedir(d);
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

				strcat(name, "/");
				strcat(name, locks[key].dir_items[listed].d_name);
				memcpy(fn, locks[key].dir_items[listed].d_name, sizeof(fn));
				ret = 0;
			}

			dbg_print("    name: %s\n", name);
			dbg_print("    fn: %s\n", fn);

			struct stat64 est;
			int have_st = (name[0] && stat64(name, &est) >= 0);
			int emode = have_st ? (int)est.st_mode : 0;
			int type = 0;
			if (emode & S_IFREG) type = ST_FILE;
			else if (emode & S_IFDIR) type = ST_USERDIR;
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

			uint32_t key = get_fp();
			open_file_handles[key] = {};

			int mode = O_RDWR;

			if (rtype == MODE_NEWFILE) mode = O_RDWR | O_CREAT | O_TRUNC;
			if (rtype == MODE_READWRITE) mode = O_RDWR | O_CREAT;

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

			DISKLED_ON;
			uint32_t length = SWAP_INT(req->length);
			if (length > 0x1000) length = 0x1000;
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

			char *name = find_path(SWAP_INT(req->key), req->name + 1);
			if (name[0])
			{
				if (has_locks(name))
				{
					ret = ERROR_OBJECT_IN_USE;
					break;
				}

				DISKLED_ON;
				int m = sh_stmode(name);
				if (m & S_IFDIR)
				{
					ret = !rmdir(name) ? 0 : ERROR_DIRECTORY_NOT_EMPTY;
					share_count_delete(ret, errno);
					break;
				}

				if (m & S_IFREG)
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

			strncpy(buf, req->name, req->name_len);
			buf[req->name_len] = 0;

			uint32_t key = SWAP_INT(req->key);
			char *cp1 = find_path(key, buf);
			if (!cp1[0])
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			int m1 = sh_stmode(cp1);
			if (!(m1 & S_IFREG) && !(m1 & S_IFDIR))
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
			if ((m2 & S_IFREG) || (m2 & S_IFDIR))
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

			DISKLED_ON;
			char *name = find_path(SWAP_INT(req->key), req->name + 1);
			if (!sh_mkdir(name))
			{
				ret = ERROR_OBJECT_NOT_FOUND;
				break;
			}

			uint32_t key = add_lock(SHARED_LOCK, name);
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
			ret = 0;
		}
		break;

		case ACTION_SET_COMMENT:
		{
			dbg_print("> ACTION_SET_COMMENT unimplemented\n");
			ret = 0;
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
	void *gp = db_guest_ptr(phys, length);
	auto it = open_file_handles.find(fp_key);
	if (gp && it != open_file_handles.end())
	{
		DISKLED_ON;
		if (command == SHARE_DB_READ)  actual = (uint32_t)FileReadAdv (&it->second, gp, (int)length);
		else if (command == SHARE_DB_WRITE) actual = (uint32_t)FileWriteAdv(&it->second, gp, (int)length);
		status = 0;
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
	next_fp = 1;
	next_key = 1;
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
