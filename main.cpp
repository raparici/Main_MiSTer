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

#ifdef BIGMIG_VERSION_STR
const char *version = "$VER:" BIGMIG_VERSION_STR;
#else
const char *version = "$VER:" VDATE;
#endif

int main(int argc, char *argv[])
{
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

	offload_start();

	if (emu68_amp_active()) bigmighd_start();
	if (emu68_amp_active()) bigmig_share_start();

	fpga_io_init();
	bigmig_sidecar_reconcile();

	DISKLED_OFF;

	printf("\nMinimig by Dennis van Weeren");
	printf("\nARM Controller by Jakub Bednarski");
	printf("\nMiSTer code by Sorgelig\n\n");

	printf("Version %s\n\n", version + 5);

	if (argc > 1) printf("Core path: %s\n", argv[1]);
	if (argc > 2) printf("XML path: %s\n", argv[2]);

	if (!is_fpga_ready(1))
	{
		printf("\nGPI[31]==1. FPGA is uninitialized or incompatible core loaded.\n");
		printf("Quitting. Bye bye...\n");
		exit(0);
	}

	FindStorage();
	user_io_init((argc > 1) ? argv[1] : "",(argc > 2) ? argv[2] : NULL);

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
		HandleUI();
		OsdUpdate();
	}
#endif
	return 0;
}
