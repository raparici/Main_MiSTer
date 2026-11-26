/*
 * de25_devmem.h -- copies into / out of a /dev/mem mapping on the DE25-Nano (aarch64).
 *
 * Ruben Aparicio (@raparici). Part of the DE25 / Agilex 5 platform layer of Main_MiSTer (Misterio-DE25),
 * written from a clean-room specification.
 * GPL-3.0, like the rest of Main_MiSTer. The technique is Retro25's (worstcasebc/Retro25,
 * linux/main/de25/shmem.cpp, dev_copy_to / dev_copy_from, GPL-3.0-or-later); Ahmad's MiSTer-DE25-Nano patch
 * 0030 ("use safe access for DE25 reserved DDR") does the same.
 *
 * On this kernel a /dev/mem mapping of the lightweight bridge AND of a no-map DDR carveout is arm64 Device
 * memory. There an unaligned access, a DC ZVA (glibc's memset of zero) or the wide / unaligned loads and
 * stores of glibc's memcpy raise an alignment fault (SIGBUS). So: bytes up to an 8-byte boundary, aligned
 * 64-bit volatile accesses for the body, bytes for the tail. The other side is normal memory and may be
 * unaligned. File data goes through a heap buffer, never read() / write() straight into a mapping.
 * (The lightweight bridge's registers are 32-bit: they are never copied with these.)
 */

#ifndef DE25_DEVMEM_H
#define DE25_DEVMEM_H

#include <stdint.h>
#include <string.h>

static inline void de25_devmem_copy_to(volatile void *dst, const void *src, uint32_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	const uint8_t *s = (const uint8_t *)src;
	while (len && ((uintptr_t)d & 7)) { *d++ = *s++; len--; }
	volatile uint64_t *d64 = (volatile uint64_t *)d;
	while (len >= 8)
	{
		uint64_t v;
		memcpy(&v, s, 8);   // normal memory: any alignment
		*d64++ = v;
		s += 8;
		len -= 8;
	}
	d = (volatile uint8_t *)d64;
	while (len--) *d++ = *s++;
}

static inline void de25_devmem_copy_from(void *dst, const volatile void *src, uint32_t len)
{
	uint8_t *d = (uint8_t *)dst;
	const volatile uint8_t *s = (const volatile uint8_t *)src;
	while (len && ((uintptr_t)s & 7)) { *d++ = *s++; len--; }
	const volatile uint64_t *s64 = (const volatile uint64_t *)s;
	while (len >= 8)
	{
		uint64_t v = *s64++;
		memcpy(d, &v, 8);   // normal memory: any alignment
		d += 8;
		len -= 8;
	}
	s = (const volatile uint8_t *)s64;
	while (len--) *d++ = *s++;
}

/* One 32-bit register of a mapped register block (the lightweight bridge): word index, aligned access only. */
static inline uint32_t de25_reg_get(volatile const void *block, unsigned word)
{
	return ((volatile const uint32_t *)block)[word];
}

static inline void de25_reg_put(volatile void *block, unsigned word, uint32_t value)
{
	((volatile uint32_t *)block)[word] = value;
}

static inline void de25_devmem_fill(volatile void *dst, uint8_t value, uint32_t len)
{
	volatile uint8_t *d = (volatile uint8_t *)dst;
	while (len && ((uintptr_t)d & 7)) { *d++ = value; len--; }
	uint64_t v = 0x0101010101010101ull * value;
	volatile uint64_t *d64 = (volatile uint64_t *)d;
	while (len >= 8) { *d64++ = v; len -= 8; }
	d = (volatile uint8_t *)d64;
	while (len--) *d++ = value;
}

#endif
