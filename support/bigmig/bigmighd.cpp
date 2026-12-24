/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: bigmigHD.device, the Main side: a service thread that moves the guest's disk blocks. */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>       /* HDF write-back: the reopen without O_SYNC (open, dup3) */
#include <semaphore.h>   /* HDF write-back: the flusher thread's wake */

#include "../../shmem.h"
#include "bigmig_idle.h"
#include "bigmig_wake.h"
#include "bigmig_wake_rt.h"
#include "../../ide.h"
#include "../../file_io.h"
#include "../../user_io.h"
#include "bigmig_config.h"
#include "bigmighd.h"
#include "../../ide_cdrom.h"
#include "bigmig_container.h"
#ifndef BIGMIG_DE25
#include "bigmig_bmap.h"
#endif

#ifdef BIGMIG_DE25
#include <fcntl.h>
#include <sys/mman.h>
#include "../../de25/include/bigmig_de25.h"
#include "de25/bm25_affinity.h"
#include "de25/bm25_doorbell.h"
#define HDFBOX_DDR_BASE   ((uint32_t)BM25_HDFBOX_PA)
#define HDFBOX_SIZE       ((uint32_t)BM25_HDFBOX_SIZE)
#define HDFBOX_MAGIC      BM25_HDFBOX_MAGIC
#define FASTRAM_Z2_PHYS   ((uint32_t)BM25_FAST_Z3B_PA)    /* the SECOND Z3 card's backing (see above) */
#define FASTRAM_Z2_SIZE   ((uint32_t)BM25_FAST_Z3B_SIZE)
#define FASTRAM_Z3_PHYS   ((uint32_t)BM25_FAST_Z3_PA)
#define FASTRAM_Z3_SIZE   ((uint32_t)BM25_FAST_Z3_SIZE)
#define ZZ9000_VRAM_PHYS        ((uint32_t)BM25_ZZ9000_VRAM_PA)     /* board offset 0 (contract 1.3) */
#define ZZ9000_BACKING_BYTES    ((uint32_t)BM25_ZZ9000_VRAM_SIZE)   /* 64 MB, every byte real        */
#define ZZ9000_REGPAGE_BYTES    0x00010000u   /* the register page at board offset 0: not memory   */
#define ZZ9000_VRAM_DMA_PHYS    (ZZ9000_VRAM_PHYS + ZZ9000_REGPAGE_BYTES)
#define ZZ9000_VRAM_DMA_END     (ZZ9000_VRAM_PHYS + ZZ9000_BACKING_BYTES)
#define ZZ9000_VRAM_DMA_SIZE    (ZZ9000_VRAM_DMA_END - ZZ9000_VRAM_DMA_PHYS)

/* The module takes one opener at a time, and the one calling us is the loader, right before it
 * launches Emu68 with the device open (emu68_loader_de25.cpp): it lends us its descriptor.  The
 * mappings outlive it. */
static int s_amp_fd = -1;

static void *de25_map(uint32_t pa, uint32_t len)
{
	if (s_amp_fd < 0) return NULL;
	void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, s_amp_fd, (off_t)pa);
	return m == MAP_FAILED ? NULL : m;
}
#define shmem_map(pa, len) de25_map((pa), (len))

static void bigmighd_doorbell_de25(int amp_fd);   /* defined beside the waiter it registers */

void bigmighd_start_de25(int amp_fd)
{
	s_amp_fd = amp_fd;
	bigmighd_start();
	s_amp_fd = -1;
	bigmighd_doorbell_de25(amp_fd);
}
#else
/* Must match Emu68-A9 src/pistorm/amiga_memmap.h - the firmware owns these addresses. */
#define HDFBOX_DDR_BASE   0x27FF2000u
#define HDFBOX_SIZE       0x1000u
#define HDFBOX_MAGIC      0x424D4844u   /* 'BMHD' */

#define FASTRAM_Z2_PHYS   0x28800000u
#define FASTRAM_Z2_SIZE   0x00800000u   /* 8 MB   */
#define FASTRAM_Z3_PHYS   0x2A000000u
#define FASTRAM_Z3_SIZE   0x10000000u   /* 256 MB */

#define ZZ9000_VRAM_PHYS        0x23800000u   /* Emu68-A9 zz9000_board.c ZZ9000_VRAM_PHYS     */
#define ZZ9000_BACKING_BYTES    0x04000000u   /* Emu68-A9 zz9000_board.c ZZ9000_BACKING_BYTES */
#define ZZ9000_REGPAGE_BYTES    0x00010000u   /* the register page at board offset 0: not memory */
#define ZZ9000_VRAM_DMA_PHYS    (ZZ9000_VRAM_PHYS + ZZ9000_REGPAGE_BYTES)
#define ZZ9000_VRAM_DMA_END     (ZZ9000_VRAM_PHYS + ZZ9000_BACKING_BYTES)
#define ZZ9000_VRAM_DMA_SIZE    (ZZ9000_VRAM_DMA_END - ZZ9000_VRAM_DMA_PHYS)
#endif

/* hb_Command */
#define HDFCMD_IDENTIFY   0
#define HDFCMD_READ       1
#define HDFCMD_WRITE      2
#define HDFCMD_FLUSH      3
#define HDFCMD_TRACE      5
#define HDFCMD_EJECT      6

/* hb_Status */
#define HDFERR_OK         0
#define HDFERR_NOUNIT     1
#define HDFERR_RANGE      2
#define HDFERR_IO         3
#define HDFERR_READONLY   4
#define HDFERR_BADBUFFER  5
#define HDFERR_PROTOCOL   6

#define HDFUF_READONLY    (1u << 0)
#define HDFUF_CDROM       (1u << 1)
#define HDF_MAX_UNITS     4
#define CD_MAX_UNITS      4
#define CD_UNIT_BASE      HDF_MAX_UNITS
#define BIGMIG_CD_BLOCK   2048u
#define CDBOX_MAGIC       0x424D4344u /* 'BMCD' - the appended CD extension is live */

struct hdf_mbox {
	uint32_t magic;
	uint32_t seq_req;       /* firmware bumps this to submit                     */
	uint32_t seq_done;
	uint32_t command;
	uint32_t unit;
	uint32_t block;
	uint32_t count;
	uint32_t buffer_phys;   /* physical DDR address inside the guest's Fast RAM  */
	uint32_t status;
	uint32_t actual;
	uint32_t unit_blocks[HDF_MAX_UNITS];
	uint32_t unit_flags[HDF_MAX_UNITS];
	uint32_t ext_magic;
	uint32_t cd_blocks[CD_MAX_UNITS];   /* blocks of the disc IN the drive, 0 = empty tray */
	uint32_t cd_flags[CD_MAX_UNITS];    /* HDFUF_READONLY|HDFUF_CDROM while a disc is in   */
	uint32_t cd_change[CD_MAX_UNITS];   /* +1 on every insert / eject / replace            */
	uint32_t trace_idx;                 /* +0x5C */
	uint32_t trace[8];                  /* +0x60: (code << 16) | value */
};

static inline uint32_t be32(uint32_t v) { return __builtin_bswap32(v); }

static volatile struct hdf_mbox *s_box = NULL;
static uint8_t  *s_z2 = NULL;
static uint8_t  *s_z3 = NULL;
static uint8_t  *s_vram = NULL;
static pthread_t s_thread;
static volatile int s_quit = 0;
static volatile int s_running = 0;
static volatile int s_busy = 0;
static volatile unsigned s_served = 0;
static volatile unsigned s_errors = 0;

unsigned bigmighd_served(void) { return s_served; }
unsigned bigmighd_errors(void) { return s_errors; }

static void *guest_ptr(uint32_t phys, uint32_t len)
{
	uint32_t end = phys + len;
	if (end < phys) return NULL;                    /* wrapped */

	if (s_z3 && phys >= FASTRAM_Z3_PHYS && end <= FASTRAM_Z3_PHYS + FASTRAM_Z3_SIZE)
		return s_z3 + (phys - FASTRAM_Z3_PHYS);

	if (s_z2 && phys >= FASTRAM_Z2_PHYS && end <= FASTRAM_Z2_PHYS + FASTRAM_Z2_SIZE)
		return s_z2 + (phys - FASTRAM_Z2_PHYS);

	if (s_vram && phys >= ZZ9000_VRAM_DMA_PHYS && end <= ZZ9000_VRAM_DMA_END)
		return s_vram + (phys - ZZ9000_VRAM_DMA_PHYS);

	return NULL;
}

#ifndef BIGMIG_DE25
static const volatile uint32_t *s_bmap_blk = NULL;
static struct bigmig_bmap s_map;
static int s_map_ok = 0;
static int hd_buf_allowed(uint32_t phys, uint32_t len)
{
	if (!s_bmap_blk || bigmig_bmap_word(s_bmap_blk, 0) != BIGMIG_BMAP_MAGIC) return 1;   /* no map: as before */
	if (!s_map_ok || bigmig_bmap_word(s_bmap_blk, 1) != s_map.gen) s_map_ok = bigmig_bmap_read(s_bmap_blk, &s_map);
	if (!s_map_ok || !s_map.on) return 1;
	if (phys >= ZZ9000_VRAM_DMA_PHYS && (uint64_t)phys + len <= ZZ9000_VRAM_DMA_END) return 1;
	return bigmig_bmap_class(&s_map, phys, len) != BIGMIG_BMAP_NONE;
}
#endif

static char     s_cd_id[CD_MAX_UNITS][1100];
static uint32_t s_cd_change[CD_MAX_UNITS];

/* The data track of a CD slot, or NULL if this slot is not a mounted CD. */
static track_t *cd_track(drive_t *d)
{
	if (!d || !d->cd || !d->present) return NULL;
	if (d->data_num >= d->track_cnt) return NULL;
	return &d->track[d->data_num];
}

static drive_t *unit_drive(uint32_t unit)
{
	if (unit >= HDF_MAX_UNITS) return NULL;

	if (!(bigmig_config.ide_cfg & 1)) return NULL;

	drive_t *d = &ide_inst[unit >> 1].drive[unit & 1];

	if (!d->present || !d->f || !d->f->opened()) return NULL;
	return d;
}

static struct { uint32_t base_lba, win_blocks; } s_win[HDF_MAX_UNITS];
static int      s_auto_owner[HDF_MAX_UNITS] = { -1, -1, -1, -1 };   /* slot whose container fed this unit, or -1 */
static fileTYPE s_auto_file[HDF_MAX_UNITS];                          /* the auto-mounted units' own descriptors  */

#define HDF_WB_SUFFIX   ".unsafe.hdf"
#define HDF_WB_IDLE_MS  1000   /* quiet this long after the last write => fdatasync */
#define HDF_WB_CAP_MS   2000   /* never dirty longer than this, writes or not */
#define HDF_WB_TICK_MS  100    /* the flusher's tick while some unit is dirty              */
#define HDF_WB_QUIESCE_MS 5000 /* the longest a teardown waits for the flusher's lock */

static volatile int s_wb_unit[HDF_MAX_UNITS];   /* 1 = this unit's descriptor is write-back (*.unsafe.hdf) */
static volatile int s_wb_nothread = 0;           /* the flusher would not start: every image stays O_SYNC   */
static uint64_t s_wb_since[HDF_MAX_UNITS];       /* mono ns of the first write not yet synced; 0 = clean */
static uint64_t s_wb_last[HDF_MAX_UNITS];        /* mono ns of the last write                              */
static pthread_mutex_t s_wb_mx;                  /* the descriptors' lifetime vs. an fdatasync on them     */
static pthread_once_t  s_wb_once = PTHREAD_ONCE_INIT;
static sem_t     s_wb_sem;                       /* posted on a clean -> dirty edge and on stop            */
static pthread_t s_wb_thread;
static volatile int s_wb_running = 0;
static volatile int s_wb_quit = 0;
static volatile unsigned s_wb_syncs = 0, s_wb_fails = 0;

static void wb_init_once(void)
{
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&s_wb_mx, &a);
	pthread_mutexattr_destroy(&a);
	sem_init(&s_wb_sem, 0, 0);
}
static void wb_init(void) { pthread_once(&s_wb_once, wb_init_once); }

/* The opt-in: a file name ending in ".unsafe.hdf", any case.  The flusher must be running. */
static int wb_unsafe_name(const char *path)
{
	if (!path || s_wb_nothread) return 0;
	size_t n = strlen(path), k = sizeof(HDF_WB_SUFFIX) - 1;
	return n > k && strcasecmp(path + n - k, HDF_WB_SUFFIX) == 0;
}

static inline int wb_due(uint64_t now, uint64_t since, uint64_t last)
{
	if (!since) return 0;
	if (now > last  && now - last  >= (uint64_t)HDF_WB_IDLE_MS * 1000000ull) return 1;
	if (now > since && now - since >= (uint64_t)HDF_WB_CAP_MS  * 1000000ull) return 1;
	return 0;
}

/* Called by do_transfer() after a write that moved at least one block into the file. */
static void wb_mark(uint32_t u)
{
	if (u >= HDF_MAX_UNITS || !s_wb_unit[u]) return;   /* an O_SYNC unit is on the card already */
	uint64_t now = bigmig_mono_ns(), zero = 0;
	__atomic_store_n(&s_wb_last[u], now, __ATOMIC_SEQ_CST);
	if (__atomic_compare_exchange_n(&s_wb_since[u], &zero, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
	    && s_wb_running)
		sem_post(&s_wb_sem);                     /* the clean -> dirty edge: at most once per sync */
}

static int wb_sync(uint32_t u, int force, int wait_ms = -1)
{
	if (u >= HDF_MAX_UNITS) return 0;
	wb_init();
	if (wait_ms < 0) pthread_mutex_lock(&s_wb_mx);
	else
	{
		struct timespec dl;
		clock_gettime(CLOCK_REALTIME, &dl);
		dl.tv_sec  += wait_ms / 1000;
		dl.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
		if (dl.tv_nsec >= 1000000000L) { dl.tv_sec++; dl.tv_nsec -= 1000000000L; }
		if (pthread_mutex_timedlock(&s_wb_mx, &dl) != 0) return -2;
	}
	uint64_t since = __atomic_exchange_n(&s_wb_since[u], 0, __ATOMIC_SEQ_CST);
	int r = 0;
	if (since || force)
	{
		drive_t *d = &ide_inst[u >> 1].drive[u & 1];
		if (d->present && !d->cd && d->f && d->f->filp && (d->f->mode & O_RDWR))
		{
			if (fdatasync(fileno(d->f->filp)) == 0) s_wb_syncs++;
			else
			{
				r = -1;
				s_wb_fails++;
				printf("[bigmigHD] unit %u: fdatasync failed (%s)\n", u, strerror(errno));
			}
		}
	}
	pthread_mutex_unlock(&s_wb_mx);
	return r;
}

/* for bigmighd_quiesce(): every dirty unit, each lock wait bounded by wait_ms */
static void wb_sync_all(int wait_ms)
{
	for (uint32_t u = 0; u < HDF_MAX_UNITS; u++)
		if (wb_sync(u, 0, wait_ms) == -2)
			printf("[bigmigHD] unit %u: not synced at teardown -- the flusher has held the card for %d ms\n", u, wait_ms);
}

static void wb_drop_osync(int u, fileTYPE *f, const char *path)
{
	s_wb_unit[u] = 0;
	if (!f || !f->filp || !(f->mode & O_RDWR) || (f->mode & O_SYNC) != O_SYNC || !wb_unsafe_name(path)) return;
	int fd = fileno(f->filp);
	char p[48];
	snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
	int nfd = open(p, O_RDWR | O_CLOEXEC);
	if (nfd < 0 || dup3(nfd, fd, O_CLOEXEC) < 0)
	{
		printf("[bigmigHD] unit %d: cannot re-open without O_SYNC (%s) -- this slot stays synchronous\n",
		       u, strerror(errno));
		if (nfd >= 0) close(nfd);
		return;
	}
	close(nfd);
	f->mode &= ~O_SYNC;
	s_wb_unit[u] = 1;
	printf("[bigmigHD] unit %d: " HDF_WB_SUFFIX " -> write-back (synced on CMD_UPDATE, after 1 s idle, at most 2 s dirty, "
	       "at eject/reset/core load; a power cut can cost the last writes)\n", u);
}

struct wb_hold
{
	wb_hold()  { wb_init(); pthread_mutex_lock(&s_wb_mx); }
	~wb_hold() { pthread_mutex_unlock(&s_wb_mx); }
};

static void *wb_thread(void *)
{
	while (!s_wb_quit)
	{
		int dirty = 0;
		for (uint32_t u = 0; u < HDF_MAX_UNITS; u++)
			if (__atomic_load_n(&s_wb_since[u], __ATOMIC_SEQ_CST)) dirty = 1;
		if (!dirty) { sem_wait(&s_wb_sem); continue; }   /* all clean: no wakeups at all */

		struct timespec ts = { 0, (long)HDF_WB_TICK_MS * 1000000L };
		nanosleep(&ts, NULL);
		uint64_t now = bigmig_mono_ns();
		for (uint32_t u = 0; u < HDF_MAX_UNITS; u++)
			if (wb_due(now, __atomic_load_n(&s_wb_since[u], __ATOMIC_SEQ_CST),
			                __atomic_load_n(&s_wb_last[u], __ATOMIC_SEQ_CST)))
				wb_sync(u, 0);
	}
	s_wb_running = 0;
	return NULL;
}

static void wb_start(void)
{
	if (s_wb_running) return;
	wb_init();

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
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
	pthread_attr_setschedparam(&attr, &sp);

	s_wb_quit = 0;
	s_wb_running = 1;
	if (pthread_create(&s_wb_thread, &attr, wb_thread, NULL) != 0)
	{
		printf("[bigmigHD] write-back thread would not start (%s) -- " HDF_WB_SUFFIX " images stay O_SYNC\n", strerror(errno));
		s_wb_running = 0;
		s_wb_nothread = 1;
	}
	else pthread_detach(s_wb_thread);
	pthread_attr_destroy(&attr);
}

static void release_children(int owner)
{
	for (int u = 0; u < HDF_MAX_UNITS; u++)
	{
		if (s_auto_owner[u] != owner) continue;
		printf("[bigmigHD] unit %d: released (slot %d's container is going away)\n", u, owner);
		ide_img_set(u, 0, 0);                    /* closes s_auto_file[u]: it is the drive's f */
		s_wb_unit[u] = 0;
		s_win[u].base_lba = 0;
		s_win[u].win_blocks = 0;
		s_auto_owner[u] = -1;
	}
}

static int free_unit(void)
{
	for (int u = 0; u < HDF_MAX_UNITS; u++)
	{
		drive_t *d = &ide_inst[u >> 1].drive[u & 1];
		if (bigmig_config.hardfile[u].cfg == 0 && !d->present && s_auto_owner[u] < 0) return u;
	}
	return -1;
}

static int auto_open(int u, int owner, const char *path, int rw, const struct bigmig_window *w)
{
	const int wb = rw && wb_unsafe_name(path);
	s_wb_unit[u] = 0;
	if (!FileOpenEx(&s_auto_file[u], path, rw ? (O_RDWR | (wb ? 0 : O_SYNC)) : O_RDONLY))
	{
		printf("[bigmigHD] unit %d: cannot open %s again for entry %d of slot %d's container\n", u, path, w->entry, owner);
		return 0;
	}
	ide_img_set(u, &s_auto_file[u], 0);
	s_wb_unit[u] = wb;
	s_win[u].base_lba = w->base_lba;
	s_win[u].win_blocks = w->win_blocks;
	s_auto_owner[u] = owner;
	printf("[bigmigHD] unit %d: auto-mounted entry %d of slot %d's container: file LBA %u, %u blocks (%u MB)%s\n",
	       u, w->entry, owner, w->base_lba, w->win_blocks, w->win_blocks / 2048, rw ? "" : " read-only");
	return 1;
}

int bigmighd_open(int unit, const char *path)
{
	if (unit < 0 || unit >= HDF_MAX_UNITS) return ide_open(unit, path);

	for (int u = 0; u < HDF_MAX_UNITS; u++)
		if (u == unit || s_auto_owner[u] == unit) wb_sync((uint32_t)u, 0);
	wb_hold hold;

	if (!path || !path[0])
	{
		if (s_auto_owner[unit] >= 0)
		{
			printf("[bigmigHD] unit %d: kept: auto-mounted from slot %d's container\n", unit, s_auto_owner[unit]);
			return 1;
		}
	}
	else if (s_auto_owner[unit] >= 0)
	{
		printf("[bigmigHD] unit %d: the user's file replaces the window auto-mounted from slot %d\n", unit, s_auto_owner[unit]);
		s_auto_owner[unit] = -1;
	}

	release_children(unit);                      /* re-open or eject: this slot's container goes away first */

	s_wb_unit[unit] = 0;                         /* HDF write-back: set again below, for a *.unsafe.hdf only */
	int r = ide_open(unit, path);
	s_win[unit].base_lba = 0;
	s_win[unit].win_blocks = 0;

	drive_t *d = &ide_inst[unit >> 1].drive[unit & 1];
	if (!d->present || d->cd || !d->f || !d->f->opened()) return r;
	wb_drop_osync(unit, d->f, path);             /* HDF write-back: ide.cpp opened it O_SYNC; *.unsafe.hdf only */

	struct bigmig_window w[BIGMIG_MAX_WINDOWS];
	int n = bigmig_probe_container(fileno(d->f->filp), (uint64_t)d->f->size, unit, w, BIGMIG_MAX_WINDOWS);
	if (n <= 0) return r;

	s_win[unit].base_lba = w[0].base_lba;
	s_win[unit].win_blocks = w[0].win_blocks;
	if (d->offset)
	{
		printf("[bigmigHD] unit %d:   virtual RDB (offset %u) dropped: the window holds a real one\n",
		       unit, d->offset);
		d->offset = 0;
	}

	for (int i = 1; i < n; i++)
	{
		int u = free_unit();
		if (u < 0)
		{
			printf("[bigmigHD] unit %d:   entry %d (file LBA %u, %u blocks) NOT mounted: no free drive slot (a slot is free when its Disk row shows \"* no disk *\")\n",
			       unit, w[i].entry, w[i].base_lba, w[i].win_blocks);
			continue;
		}
		auto_open(u, unit, d->f->path, (d->f->mode & O_RDWR) != 0, &w[i]);
	}
	return r;
}

static struct {
	bool     valid;
	char     name[sizeof(((fileTYPE *)0)->name)];
	uint32_t sectors, flags, base_lba, offset;
} s_pub[HDF_MAX_UNITS];

static void do_identify(void)
{
	for (uint32_t u = 0; u < HDF_MAX_UNITS; u++)
	{
		drive_t *d = unit_drive(u);
		if (!d)
		{
			s_box->unit_blocks[u] = 0;
			s_box->unit_flags[u]  = 0;
			s_pub[u].valid = false;
			continue;
		}

		if (d->cd)
		{
			s_box->unit_blocks[u] = 0;
			s_box->unit_flags[u]  = 0;
			s_pub[u].valid = false;
			continue;
		}

		uint32_t sectors = (uint32_t)bigmig_unit_blocks((uint64_t)d->f->size, s_win[u].win_blocks) + d->offset;

		uint32_t flags = (d->f->mode & O_RDWR) ? 0u : HDFUF_READONLY;
		s_box->unit_blocks[u] = be32(sectors);
		s_box->unit_flags[u]  = be32(flags);

		if (s_pub[u].valid && s_pub[u].sectors == sectors && s_pub[u].flags == flags &&
		    s_pub[u].base_lba == s_win[u].base_lba && s_pub[u].offset == d->offset &&
		    !strcmp(s_pub[u].name, d->f->name))
			continue;
		s_pub[u].valid    = true;
		s_pub[u].sectors  = sectors;
		s_pub[u].flags    = flags;
		s_pub[u].base_lba = s_win[u].base_lba;
		s_pub[u].offset   = d->offset;
		snprintf(s_pub[u].name, sizeof(s_pub[u].name), "%s", d->f->name);

		char win[48] = "";
		if (s_win[u].win_blocks)
			snprintf(win, sizeof(win), " [MBR container: window @ file LBA %u]", s_win[u].base_lba);
		printf("[bigmigHD] unit %u: %s, %u sectors (%u MB)%s%s%s\n", u, d->f->name,
		       sectors, sectors / 2048, (d->f->mode & O_RDWR) ? "" : " read-only",
		       d->offset ? " [partition image: virtual RDB]" : "", win);
	}

	for (int i = 0; i < CD_MAX_UNITS; i++)
	{
		drive_t *d = unit_drive(i);
		track_t *t = cd_track(d);

		char id[1100];
		if (t) snprintf(id, sizeof(id), "%s|%u|%u", d->f->name, t->start, t->length);
		else   id[0] = 0;

		if (strcmp(id, s_cd_id[i]))
		{
			snprintf(s_cd_id[i], sizeof(s_cd_id[i]), "%s", id);
			s_cd_change[i]++;
			printf("[bigmigHD] CD drive %d: %s\n", CD_UNIT_BASE + i,
			       t ? d->f->name : "tray empty");
			if (t)
				printf("[bigmigHD]   %u blocks of %u (%u MB), track %u @ LBA %u, %u-byte frames\n",
				       t->length, BIGMIG_CD_BLOCK,
				       (unsigned)(((uint64_t)t->length * BIGMIG_CD_BLOCK) >> 20),
				       t->number, t->start, t->sectorSize);
		}

		s_box->cd_blocks[i] = be32(t ? t->length : 0u);
		s_box->cd_flags[i]  = be32(t ? (HDFUF_READONLY | HDFUF_CDROM) : 0u);
		s_box->cd_change[i] = be32(s_cd_change[i]);
	}
	s_box->ext_magic = be32(CDBOX_MAGIC);

	s_box->status = be32(HDFERR_OK);
}

static void do_cd_transfer(uint32_t command, drive_t *d, track_t *t, uint32_t block,
                           uint32_t count, uint32_t buffer_phys)
{
	if (command == HDFCMD_WRITE) { s_box->status = be32(HDFERR_READONLY); return; }

	if ((uint64_t)block + count > t->length)
		{ s_box->status = be32(HDFERR_RANGE); return; }

	size_t len = (size_t)count * BIGMIG_CD_BLOCK;
	uint8_t *dst = (uint8_t *)guest_ptr(buffer_phys, (uint32_t)len);
#ifndef BIGMIG_DE25
	if (dst && !hd_buf_allowed(buffer_phys, (uint32_t)len)) dst = NULL;
#endif
	if (!dst) { s_box->status = be32(HDFERR_BADBUFFER); return; }

	static uint8_t frame[2352];
	uint32_t served = 0;
	for (; served < count; served++)
	{
		if (cdrom_read_raw_sector(d, t->start + block + served, frame) < 0) break;
		memcpy(dst + (size_t)served * BIGMIG_CD_BLOCK, frame + 16, BIGMIG_CD_BLOCK);
	}

	s_box->actual = be32(served);
	if (served != count)
	{
		s_errors++;
		printf("[bigmigHD] CD read block %u+%u: short (%u served)\n", block, count, served);
		s_box->status = be32(HDFERR_IO);
		return;
	}
	s_box->status = be32(HDFERR_OK);
}

static void do_transfer(uint32_t command, uint32_t unit, uint32_t block,
                        uint32_t count, uint32_t buffer_phys)
{
	drive_t *d = unit_drive(unit);
	if (!d) { s_box->status = be32(HDFERR_NOUNIT); return; }

	uint32_t voff = d->offset;
	uint32_t base = s_win[unit].base_lba;
	uint64_t total = bigmig_unit_blocks((uint64_t)d->f->size, s_win[unit].win_blocks) + voff;
	if ((uint64_t)block + count > total) { s_box->status = be32(HDFERR_RANGE); return; }

	size_t len = (size_t)count << 9;
	uint8_t *dst = (uint8_t *)guest_ptr(buffer_phys, (uint32_t)len);
#ifndef BIGMIG_DE25
	if (dst && !hd_buf_allowed(buffer_phys, (uint32_t)len)) dst = NULL;
#endif
	if (!dst) { s_box->status = be32(HDFERR_BADBUFFER); return; }

	if (command == HDFCMD_WRITE && !(d->f->mode & O_RDWR)) { s_box->status = be32(HDFERR_READONLY); return; }

	int fd = fileno(d->f->filp);
	uint32_t served = 0;   /* blocks handled so far */

	/* (a) the synthetic first-cylinder region [0, voff) - only for a partition image. */
	while (served < count && (block + served) < voff)
	{
		uint8_t *p = dst + ((size_t)served << 9);
		if (command == HDFCMD_READ)
			ide_fake_rdb_block(d, block + served, p);   /* RDSK@0, PART@1, zero else */
		served++;
	}

	/* (b) the real data region [voff, total) -> file block (guest LBA - voff + base). */
	if (served < count)
	{
		off_t off = (off_t)bigmig_unit_file_off(block + served, voff, base);
		size_t rem = (size_t)(count - served) << 9;
		uint8_t *p = dst + ((size_t)served << 9);
		ssize_t done = 0;
		while ((size_t)done < rem)
		{
			ssize_t n = (command == HDFCMD_READ)
			              ? pread(fd, p + done, rem - done, off + done)
			              : pwrite(fd, p + done, rem - done, off + done);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			done += n;
		}
		served += (uint32_t)(done >> 9);
		if (command == HDFCMD_WRITE && done > 0) wb_mark(unit);   /* HDF write-back */
		if ((size_t)done != rem)
		{
			s_errors++;
			printf("[bigmigHD] unit %u %s block %u+%u: short transfer at file off %lld (%s)\n",
			       unit, command == HDFCMD_READ ? "read" : "write", block, count,
			       (long long)off, strerror(errno));
			s_box->actual = be32(served);
			s_box->status = be32(HDFERR_IO);
			return;
		}
	}

	s_box->actual = be32(served);
	s_box->status = be32(HDFERR_OK);
}

/* Returns the command it served (S1a: the caller decides from it whether the hot window is re-armed). */
static uint32_t serve_one(void)
{
	uint32_t command = be32(s_box->command);
	uint32_t unit    = be32(s_box->unit);
	uint32_t block   = be32(s_box->block);
	uint32_t count   = be32(s_box->count);
	uint32_t buffer  = be32(s_box->buffer_phys);

	s_box->actual = 0;

	switch (command)
	{
	case HDFCMD_IDENTIFY:
		do_identify();
		break;

	case HDFCMD_READ:
	case HDFCMD_WRITE:
	{
		if (unit >= CD_UNIT_BASE)
		{
			drive_t *d = unit_drive(unit - CD_UNIT_BASE);
			track_t *t = cd_track(d);
			if (!t) { s_box->status = be32(HDFERR_NOUNIT); break; }   /* empty tray */
			do_cd_transfer(command, d, t, block, count, buffer);
		}
		else do_transfer(command, unit, block, count, buffer);
		break;
	}

	case HDFCMD_EJECT:
	{
		uint32_t drv = unit - CD_UNIT_BASE;
		if (unit < CD_UNIT_BASE || drv >= CD_MAX_UNITS) { s_box->status = be32(HDFERR_NOUNIT); break; }

		{
			drive_t *d = unit_drive(drv);
			if (!cd_track(d)) { s_box->status = be32(HDFERR_NOUNIT); break; }
		}

		printf("[bigmigHD] CD drive %u: eject asked for by the guest\n", unit);
		bigmig_config.hardfile[drv].filename[0] = 0;
		bigmig_config.hardfile[drv].cfg = 0;
		bigmighd_open(drv, "");
		s_box->status = be32(HDFERR_OK);
		break;
	}

	case HDFCMD_TRACE:
	{
		uint32_t idx = be32(s_box->trace_idx) & 7u;
		s_box->trace[idx] = be32(((block & 0xffffu) << 16) | (count & 0xffffu));
		s_box->trace_idx  = be32((idx + 1u) & 7u);
		s_box->status = be32(HDFERR_OK);
		break;
	}

	case HDFCMD_FLUSH:
	{
		if (unit >= CD_UNIT_BASE)   /* nothing to flush on a read-only medium */
			{ s_box->status = be32(HDFERR_OK); break; }
		drive_t *d = unit_drive(unit);
		if (!d) { s_box->status = be32(HDFERR_NOUNIT); break; }
		s_box->status = be32(wb_sync(unit, 1) == 0 ? HDFERR_OK : HDFERR_IO);
		break;
	}

	default:
		s_box->status = be32(HDFERR_PROTOCOL);
		break;
	}

	s_served++;
	return command;
}

static volatile int  s_open_req[HDF_MAX_UNITS];
static char          s_open_path[HDF_MAX_UNITS][1024];
static volatile uint32_t s_open_gen = 0;
static struct bigmig_waiter s_wake_hd;

#ifdef BIGMIG_DE25
static void bigmighd_doorbell_de25(int amp_fd)
{
	if (!s_running) return;   /* no thread: nothing to wake */
	/* The thread makes the eventfd itself, moments after it starts: wait for it (bm25_doorbell.h). */
	bm25_doorbell_register(amp_fd, BM25_SPI_DB_HD, bm25_doorbell_wait_fd(&s_wake_hd.rfd, 2000), "bigmigHD");
}
#endif
void bigmighd_request_open(int slot, const char *path)
{
	if (slot < 0 || slot >= HDF_MAX_UNITS) return;
	snprintf(s_open_path[slot], sizeof(s_open_path[slot]), "%s", path ? path : "");
	__sync_synchronize();
	s_open_req[slot] = 1;
	__atomic_add_fetch(&s_open_gen, 1u, __ATOMIC_SEQ_CST);
	bigmig_wake_kick_now(&s_wake_hd);

	if (!s_running)
	{
		s_open_req[slot] = 0;
		bigmighd_open(slot, s_open_path[slot]);
	}
}

static char s_cd_volume[CD_MAX_UNITS][33];

static void cd_read_volume_name(int drv, char *out, size_t outsz)
{
	out[0] = 0;
	drive_t *d = unit_drive(drv);
	track_t *t = cd_track(d);
	if (!t) return;

	static uint8_t frame[2352];
	if (cdrom_read_raw_sector(d, t->start + 16, frame) < 0) return;
	const uint8_t *u = frame + 16;                       /* 2048 user bytes  */
	if (u[0] != 1 || memcmp(u + 1, "CD001", 5)) return;  /* not a PVD        */

	/* Volume Identifier: 32 bytes at offset 40, space padded. */
	size_t n = 32;
	while (n && u[40 + n - 1] == ' ') n--;
	if (n >= outsz) n = outsz - 1;
	memcpy(out, u + 40, n);
	out[n] = 0;
}

/* Which other drive already holds a disc of this name, or -1. */
static int cd_volume_clash(int drv, const char *name)
{
	if (!name || !name[0]) return -1;
	for (int i = 0; i < CD_MAX_UNITS; i++)
		if (i != drv && !strcasecmp(s_cd_volume[i], name)) return i;
	return -1;
}

/* Set when a request was refused, so the OSD can say why. */
volatile int  bigmighd_reject_slot = -1;
char          bigmighd_reject_msg[96];

static void serve_open_requests(void)
{
	for (int i = 0; i < HDF_MAX_UNITS; i++)
	{
		if (!s_open_req[i]) continue;
		s_open_req[i] = 0;
		__sync_synchronize();
		printf("[bigmigHD] slot %d: %s (from the OSD, done on the service thread)\n",
		       i, s_open_path[i][0] ? s_open_path[i] : "ejected");

		{
			struct timespec t0, t1;
			clock_gettime(CLOCK_MONOTONIC, &t0);
			bigmighd_open(i, s_open_path[i]);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			uint32_t ms = (uint32_t)((t1.tv_sec - t0.tv_sec) * 1000 +
			                         (t1.tv_nsec - t0.tv_nsec) / 1000000);
			uint32_t idx = be32(s_box->trace_idx) & 7u;
			s_box->trace[idx] = be32((0x0Cu << 16) | (ms & 0xffffu));   /* code 12 = open ms */
			s_box->trace_idx  = be32((idx + 1u) & 7u);
			printf("[bigmigHD]   open took %u ms\n", ms);
		}

		if (i < CD_MAX_UNITS)
		{
			char vol[33];
			cd_read_volume_name(i, vol, sizeof(vol));
			int clash = cd_volume_clash(i, vol);
			if (clash >= 0)
			{
				printf("[bigmigHD] slot %d refused: \"%s\" is already in CD drive %d\n",
				       i, vol, CD_UNIT_BASE + clash);
				bigmighd_open(i, "");                  /* take it straight back out   */
				bigmig_config.hardfile[i].filename[0] = 0;
				bigmig_config.hardfile[i].cfg = 0;
				s_cd_volume[i][0] = 0;
				snprintf(bigmighd_reject_msg, sizeof(bigmighd_reject_msg),
				         "\"%s\" is already in CD%d", vol, clash);
				bigmighd_reject_slot = i;
			}
			else snprintf(s_cd_volume[i], sizeof(s_cd_volume[i]), "%s", vol);
		}
	}
}

static void *service_thread(void *)
{
	uint32_t last_seq = be32(s_box->seq_req);

	s_box->seq_done = be32(last_seq);
	s_box->magic    = be32(HDFBOX_MAGIC);

	uint64_t last_ns = bigmig_mono_ns();    /* when this thread last served a request (the idle window) */
	while (!s_quit)
	{
		uint32_t open_gen = __atomic_load_n(&s_open_gen, __ATOMIC_SEQ_CST);
		serve_open_requests();

		uint32_t seq = be32(s_box->seq_req);

		if (seq != last_seq)
		{
			s_busy = 1;
			uint32_t cmd = serve_one();
			s_busy = 0;
			last_seq = seq;
			__sync_synchronize();
			s_box->seq_done = be32(seq);
			if (!BW_LD(bigmig_wake.rearm_rw) || bigmig_wake_cmd_rearms(cmd))
				last_ns = bigmig_mono_ns();
			continue;                       /* stay hot: transfers arrive in bursts */
		}

		uint64_t now = bigmig_mono_ns();
		bigmig_wake_refresh(now);

		if (BW_LD(bigmig_wake.kick) && s_wake_hd.rfd >= 0 &&
		    now - last_ns >= (uint64_t)BW_LD(bigmig_wake.park_ms) * 1000000ull)
		{
			bigmig_waiter_seen(&s_wake_hd, 0, be32(last_seq));
			bigmig_waiter_seen(&s_wake_hd, 1, open_gen);
			bigmig_waiter_park(&s_wake_hd, BW_LD(bigmig_wake.safety_ms));
			continue;
		}

		s_wake_hd.sleeps++;
#ifdef BIGMIG_DE25
		if (BW_LD(bigmig_wake.hotwait) && s_wake_hd.rfd >= 0)
		{
			bigmig_waiter_seen(&s_wake_hd, 0, be32(last_seq));
			bigmig_waiter_seen(&s_wake_hd, 1, open_gen);
			bigmig_waiter_hotwait(&s_wake_hd, bigmig_idle_sleep_ns(bigmig_mono_ns() - last_ns));
			continue;
		}
#endif
		struct timespec ts = { 0, (long)bigmig_idle_sleep_ns(bigmig_mono_ns() - last_ns) };
		nanosleep(&ts, NULL);
	}

	s_running = 0;
	return NULL;
}

void bigmighd_reset(void)
{
	if (!s_box) return;

	s_box->seq_done = s_box->seq_req;
	s_served = 0;
	s_errors = 0;
	for (uint32_t u = 0; u < HDF_MAX_UNITS; u++) s_pub[u].valid = false;
}

void bigmighd_start(void)
{
	if (s_running) return;

	s_box = (volatile struct hdf_mbox *)shmem_map(HDFBOX_DDR_BASE, HDFBOX_SIZE);
	if (!s_box) { printf("[bigmigHD] cannot map the mailbox at %08x — service not started\n", HDFBOX_DDR_BASE); return; }

	s_z2 = (uint8_t *)shmem_map(FASTRAM_Z2_PHYS, FASTRAM_Z2_SIZE);
	s_z3 = (uint8_t *)shmem_map(FASTRAM_Z3_PHYS, FASTRAM_Z3_SIZE);
	if (!s_z3) { printf("[bigmigHD] cannot map the guest's Z3 Fast RAM — service not started\n"); return; }
#ifdef BIGMIG_DE25
#else
#endif
	s_vram = (uint8_t *)shmem_map(ZZ9000_VRAM_DMA_PHYS, ZZ9000_VRAM_DMA_SIZE);
	if (!s_vram) printf("[bigmigHD] cannot map the ZZ9000 VRAM -- VRAM buffers will be refused (the driver bounces them)\n");
#ifndef BIGMIG_DE25
	{
		uint8_t *pg = (uint8_t *)shmem_map(BIGMIG_BMAP_PAGE_PA, 0x1000u);
		s_bmap_blk = pg ? (const volatile uint32_t *)(pg + BIGMIG_BMAP_PAGE_OFF) : NULL;
	}
#endif
#ifdef BIGMIG_DE25
	else printf("[bigmigHD] ZZ9000 VRAM %08x-%08x mapped: transfers to and from VRAM are served directly\n",
	            ZZ9000_VRAM_DMA_PHYS, ZZ9000_VRAM_DMA_END - 1u);
#endif

	bigmig_wake_load();
	{
		int efd = bigmig_wake_eventfd();
		bigmig_waiter_init(&s_wake_hd, efd, efd);
		bigmig_waiter_watch(&s_wake_hd, 0, &s_box->seq_req, 0xFFFFFFFFu);
		bigmig_waiter_watch(&s_wake_hd, 1, &s_open_gen, 0xFFFFFFFFu);
		bigmig_wake_register(&s_wake_hd, "bigmighd");
	}

	/* HDF write-back: the flusher first, so it is there before the first write can be served. */
	wb_start();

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
	sp.sched_priority = 39;
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
	pthread_attr_setschedparam(&attr, &sp);

	s_quit = 0;
	s_running = 1;

	if (pthread_create(&s_thread, &attr, service_thread, NULL) != 0)
	{
		printf("[bigmigHD] SCHED_FIFO(39) refused (%s) — retrying at default priority;\n"
		       "           expect worse latency than the design assumes\n", strerror(errno));
		pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
		pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
		memset(&sp, 0, sizeof(sp));
		pthread_attr_setschedparam(&attr, &sp);

		if (pthread_create(&s_thread, &attr, service_thread, NULL) != 0)
		{
			printf("[bigmigHD] service thread would not start (%s)\n", strerror(errno));
			s_running = 0;
			pthread_attr_destroy(&attr);
			return;
		}
	}
	else
	{
#ifdef BIGMIG_DE25
		printf("[bigmigHD] service thread up: SCHED_FIFO(39), mailbox %08x\n", HDFBOX_DDR_BASE);
#else
		printf("[bigmigHD] service thread up: SCHED_FIFO(39), core #0\n");
#endif
	}

	pthread_attr_destroy(&attr);
}

int bigmighd_quiesce(unsigned timeout_ms)
{
	if (!s_running || !s_box) { wb_sync_all(HDF_WB_QUIESCE_MS); return 1; }

	for (unsigned waited = 0; waited < timeout_ms * 10; waited++)
	{
		if (!s_busy && s_box->seq_req == s_box->seq_done) { wb_sync_all(HDF_WB_QUIESCE_MS); return 1; }
		bigmig_waiter_kick_if_pending(&s_wake_hd);

		struct timespec ts = { 0, 100000 };
		nanosleep(&ts, NULL);
	}

	wb_sync_all(HDF_WB_QUIESCE_MS);
	printf("[bigmigHD] still busy after %u ms — continuing anyway;\n"
	       "           a transfer may be cut short; every write acknowledged before it\n"
	       "           has been fdatasync'ed to the card\n", timeout_ms);
	return 0;
}

void bigmighd_stop(void)
{
	if (!s_running) return;

	bigmighd_quiesce(500);
	s_quit = 1;
	bigmig_wake_kick_now(&s_wake_hd);
	s_wb_quit = 1;                          /* HDF write-back: quiesce() above already synced every unit */
	if (s_wb_running) sem_post(&s_wb_sem);

	struct timespec ts;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 1;

	if (pthread_timedjoin_np(s_thread, NULL, &ts) != 0)
		printf("[bigmigHD] service thread did not exit in 1 s — abandoning it\n");

	s_running = 0;
}

int bigmig_hdd_present(int unit)
{
	if (unit < 0 || unit > 3) return 0;
	return bigmig_config.hardfile[unit].cfg != 0;
}
