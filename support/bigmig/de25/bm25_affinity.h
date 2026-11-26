/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: thread placement on the two Cortex-A55 (the Cortex-A76 are the JIT's). */

#ifndef BM25_AFFINITY_H
#define BM25_AFFINITY_H

#include <pthread.h>
#include <sched.h>
#include <stdio.h>

#define BM25_MIDR_PART_A55  0xd05u

static inline int bm25_a55_mask(cpu_set_t *set)
{
	CPU_ZERO(set);
	int n = 0;
	FILE *f = fopen("/proc/cpuinfo", "r");
	if (f)
	{
		char line[256];
		int cpu = -1;
		unsigned part;
		while (fgets(line, sizeof line, f))
		{
			if (sscanf(line, "processor : %d", &cpu) == 1) continue;
			if (cpu >= 0 && sscanf(line, "CPU part : %x", &part) == 1 && part == BM25_MIDR_PART_A55)
			{
				CPU_SET(cpu, set);
				n++;
			}
		}
		fclose(f);
	}
	if (!n)
	{
		CPU_SET(0, set);
		CPU_SET(1, set);
		n = 2;
	}
	return n;
}

/* the calling thread (and what it forks or creates afterwards) */
static inline void bm25_self_a55(void)
{
	cpu_set_t set;
	bm25_a55_mask(&set);
	sched_setaffinity(0, sizeof set, &set);
}

/* a thread about to be created */
static inline void bm25_attr_a55(pthread_attr_t *attr)
{
	cpu_set_t set;
	bm25_a55_mask(&set);
	pthread_attr_setaffinity_np(attr, sizeof set, &set);
}

#endif
