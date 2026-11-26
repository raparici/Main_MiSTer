/*
Copyright 2005, 2006, 2007 Dennis van Weeren
Copyright 2008, 2009 Jakub Bednarski
Copyright 2012 Till Harbaum

This file is part of Minimig

Minimig is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 3 of the License, or
(at your option) any later version.

Minimig is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <sched.h>
#include <sys/mman.h>
#include <inttypes.h>
#include <ctype.h>
#include <string.h>
#include "menu.h"
#include "user_io.h"
#include "input.h"
#include "frame_timer.h"
#include "fpga_io.h"
#include "scheduler.h"
#include "osd.h"
#include "offload.h"
#include "support/bigmig/bigmig.h"
#ifdef MISTER_DE25
#include "de25_restart.h"
#include "de25/de25_fan.h"
#endif
#ifdef BIGMIG_DE25
#include <sys/mman.h>
#include "support/bigmig/de25/bm25_affinity.h"
#endif

#ifdef BIGMIG_VERSION_STR
const char *version = "$VER:" BIGMIG_VERSION_STR;
#else
const char *version = "$VER:" VDATE;
#endif

int main(int argc, char *argv[])
{
#ifdef MISTER_DE25
	/* DE25 (Ruben Aparicio @raparici): stdout unbuffered. Under mister.service it is
	   appended to /tmp/mister.log, and a block-buffered stdout loses its last lines whenever Main is killed
	   or stalls -- the lines a restart or a stall is diagnosed from (de25_restart.cpp's "Core path:" line
	   among them). */
	setvbuf(stdout, NULL, _IONBF, 0);
#endif
#ifndef BIGMIG_DE25
	cpu_set_t set;
	CPU_ZERO(&set);
	if (emu68_amp_active())
	{
		CPU_SET(0, &set);
		sched_setaffinity(0, sizeof(set), &set);
		struct sched_param sp;
		sp.sched_priority = 48;
		if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
			printf("[amp] SCHED_FIFO refused (need root/CAP_SYS_NICE) — continuing SCHED_OTHER\n");
		{
			if (mlockall(MCL_CURRENT) != 0)
				printf("[amp] mlockall(MCL_CURRENT) failed (need root/CAP_IPC_LOCK) — RT loop may fault-stall\n");
			else
				printf("[amp] RT loop pages locked (mlockall MCL_CURRENT)\n");
		}
		printf("[amp] AMP-Hybrid: main loop -> core #0, SCHED_FIFO; core #1 reserved for Emu68-A9\n");
	}
	else
	{
		CPU_SET(1, &set);
		sched_setaffinity(0, sizeof(set), &set);
	}
#else
	bm25_self_a55();
	{
		struct sched_param sp;
		memset(&sp, 0, sizeof(sp));
		sp.sched_priority = 48;
		/* SCHED_RESET_ON_FORK: what this loop forks or pthread_creates without an explicit policy --
		   agetty, OSD scripts, the update checker, popen()'d tools -- starts SCHED_OTHER, never at 48
		   (the DE10 had to drop that by hand in each child; every service thread here is explicit). */
		if (sched_setscheduler(0, SCHED_FIFO | SCHED_RESET_ON_FORK, &sp) != 0)
			printf("[amp] SCHED_FIFO(48) refused (need root/CAP_SYS_NICE) -- continuing SCHED_OTHER\n");
		if (access("/media/fat/linux/no_mlock.txt", F_OK) != 0)
		{
			if (mlockall(MCL_CURRENT) != 0)
				printf("[amp] mlockall(MCL_CURRENT) failed -- the RT loop may stall on a page fault\n");
			else
				printf("[amp] RT loop pages locked (mlockall MCL_CURRENT)\n");
		}
		printf("[amp] DE25: main loop on the A55s (Linux schedules it), SCHED_FIFO 48; the A76s are not Linux's\n");
	}
#endif

	offload_start();

#ifndef BIGMIG_DE25
	if (emu68_amp_active()) bigmighd_start();
	if (emu68_amp_active()) bigmig_share_start();
#endif

	fpga_io_init();
#ifndef BIGMIG_DE25
	bigmig_sidecar_reconcile();
#endif

	DISKLED_OFF;

	printf("\nMinimig by Dennis van Weeren");
	printf("\nARM Controller by Jakub Bednarski");
	printf("\nMiSTer code by Sorgelig\n\n");

	printf("Version %s\n\n", version + 5);
#ifdef MISTER_DE25

	{
		int odd = 0;
		if (de25_load_dryrun(&odd))
		{
			printf("****************************************************************\n");
			printf("*** DE25_LOAD_DRYRUN is ON: core loads are SIMULATED.        ***\n");
			printf("*** No core will be loaded from the OSD or by bootcore.      ***\n");
			printf("*** TEST MODE -- remove the variable from the unit to leave. ***\n");
			printf("****************************************************************\n");
			if (odd) printf("*** (its value is not the documented \"1\": '%s' -- anything but unset, empty or 0 turns it ON)\n", getenv("DE25_LOAD_DRYRUN"));
		}
	}
#endif

	if (argc > 1) printf("Core path: %s\n", argv[1]);
	if (argc > 2) printf("XML path: %s\n", argv[2]);

	if (!is_fpga_ready(1))
	{
		printf("\nGPI[31]==1. FPGA is uninitialized or incompatible core loaded.\n");
		printf("Quitting. Bye bye...\n");
		exit(0);
	}

	FindStorage();
#ifdef MISTER_DE25

	static de25_restart_args restart;
	de25_restart_begin(argc, argv, getRootDir(), &restart);
	user_io_init(restart.path, restart.xml[0] ? restart.xml : NULL);
#else
	user_io_init((argc > 1) ? argv[1] : "",(argc > 2) ? argv[2] : NULL);
#endif
#ifdef MISTER_DE25
	de25_fan_init();
#endif

#ifdef USE_SCHEDULER
	scheduler_init();
	scheduler_run();
#else
	while (1)
	{
		if (!is_fpga_ready(1))
		{
			fpga_wait_to_reset();
		}

		user_io_poll();
		frame_timer();
		input_poll(0);
#ifdef MISTER_DE25
		de25_fan_poll();
#endif
		HandleUI();
		OsdUpdate();
	}
#endif
	return 0;
}
