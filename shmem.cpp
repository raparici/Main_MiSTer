#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <ctype.h>
#include <termios.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>

#include "shmem.h"
#ifdef MISTER_DE25
/* DE25 / Agilex 5 platform layer (clean room), Ruben Aparicio (@raparici).
 * The page-aligned mapping and the Device-safe copies follow
 * Retro25's linux/main/de25/shmem.cpp (worstcasebc/Retro25, GPL-3.0-or-later).
 * The Makefile defines MISTER_DE25 (TARGET=de25). */

#endif
#ifdef MISTER_DE25
#include "de25_restart.h"
#include "de25/de25_devmem.h"

#define DE25_SCRATCH_ADDR 0x1FFFF000u
#define DE25_SCRATCH_SIZE 0x1000u
static uint8_t *scratch_page = 0;
static uint8_t scratch_saved[0x1000]; /* what the file holds; all zero = no file */
#endif

static int memfd = -1;

void *shmem_map(uint32_t address, uint32_t size)
{
#ifdef MISTER_DE25
	if (address >= DE25_SCRATCH_ADDR && (uint64_t)address + size <= (uint64_t)DE25_SCRATCH_ADDR + DE25_SCRATCH_SIZE)
	{
		if (address != DE25_SCRATCH_ADDR)
		{
			printf("Error: shmem_map(0x%X) inside the scratch page is not supported!\n", address);
			return 0;
		}
		if (!scratch_page)
		{
			void *page = mmap(0, DE25_SCRATCH_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (page == MAP_FAILED)
			{
				printf("Error: Unable to allocate the scratch page!\n");
				return 0;
			}
			scratch_page = (uint8_t *)page;
			if (de25_file_read(DE25_SCRATCH_PAGE_FILE, scratch_saved, sizeof(scratch_saved)) == (int)sizeof(scratch_saved))
				memcpy(scratch_page, scratch_saved, sizeof(scratch_saved));
			else
				memset(scratch_saved, 0, sizeof(scratch_saved));
		}
		return scratch_page;
	}
#endif
	if (memfd < 0)
	{
		memfd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
		if (memfd == -1)
		{
			printf("Error: Unable to open /dev/mem!\n");
			return 0;
		}
	}

#ifdef MISTER_DE25
	/* mmap() refuses an offset that is not page-aligned (Retro25 saw x86_share's 0x300CE004 fail with
	   EINVAL): map from the page start and return the address inside it; shmem_unmap() takes the lead off. */
	size_t pagesize = (size_t)sysconf(_SC_PAGESIZE);
	if (!pagesize) pagesize = 4096;
	uint32_t lead = address & (uint32_t)(pagesize - 1);
	uint8_t *res = (uint8_t *)mmap(0, (size_t)size + lead, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, (off_t)(address - lead));
	if (res == (uint8_t *)MAP_FAILED)
	{
		printf("Error: Unable to mmap (0x%X, %u): %s\n", address, size, strerror(errno));
		return 0;
	}

	return res + lead;
#else
	void *res = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, address);
	if (res == (void *)-1)
	{
		printf("Error: Unable to mmap (0x%X, %d)!\n", address, size);
		return 0;
	}

	return res;
#endif
}

int shmem_unmap(void* map, uint32_t size)
{
#ifdef MISTER_DE25
	if (map && map == scratch_page)   /* persistent scratch; never unmap */
	{
		if (memcmp(scratch_page, scratch_saved, sizeof(scratch_saved)))
		{
			if (de25_file_write_atomic(DE25_SCRATCH_PAGE_FILE, scratch_page, sizeof(scratch_saved)))
				memcpy(scratch_saved, scratch_page, sizeof(scratch_saved));
			else
				printf("Error: Unable to save the scratch page to %s!\n", DE25_SCRATCH_PAGE_FILE);
		}
		return 1;
	}

	size_t pagesize = (size_t)sysconf(_SC_PAGESIZE);
	if (!pagesize) pagesize = 4096;
	size_t lead = (uintptr_t)map & (pagesize - 1);
	map = (uint8_t *)map - lead;
	if (munmap(map, (size_t)size + lead) < 0)
	{
		printf("Error: Unable to unmap(%p, %u)!\n", map, size);
		return 0;
	}
#else
	if (munmap(map, size) < 0)
	{
		printf("Error: Unable to unmap(0x%X, %d)!\n", (uint32_t)map, size);
		return 0;
	}
#endif

	return 1;
}

int shmem_put(uint32_t address, uint32_t size, void *buf)
{
	void *shmem = shmem_map(address, size);
	if (shmem)
	{
#ifdef MISTER_DE25
		de25_devmem_copy_to(shmem, buf, size);   /* the mapping is Device memory */
#else
		memcpy(shmem, buf, size);
#endif
		shmem_unmap(shmem, size);
	}

	return shmem != 0;
}

int shmem_get(uint32_t address, uint32_t size, void *buf)
{
	void *shmem = shmem_map(address, size);
	if (shmem)
	{
#ifdef MISTER_DE25
		de25_devmem_copy_from(buf, shmem, size);
#else
		memcpy(buf, shmem, size);
#endif
		shmem_unmap(shmem, size);
	}

	return shmem != 0;
}
