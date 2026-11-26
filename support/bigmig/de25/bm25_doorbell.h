/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig on the DE25-Nano: a service thread's eventfd handed to bigmig_amp.ko as a doorbell. */

#ifndef BM25_DOORBELL_H
#define BM25_DOORBELL_H

#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include "../../../de25/kmod/bigmig_amp.h"

/* The service thread makes its own eventfd (bigmig_wake_eventfd(), inside the thread, right after it
 * starts) and the registration runs on Main's thread right after pthread_create: a race the first
 * board run lost for the Share (its waiter still read 0 = stdin, and the module said EINVAL) and won
 * for bigmigHD.  Wait for the thread's init: the field is 0 until then, -1 if eventfd() failed, else
 * the fd (never 0, stdin is open).  Returns the fd, or -1 after `ms` milliseconds. */
static inline int bm25_doorbell_wait_fd(volatile int *rfd, int ms)
{
	for (int i = 0; i <= ms; i += 5)
	{
		int v = __atomic_load_n(rfd, __ATOMIC_ACQUIRE);
		if (v != 0) return v;
		usleep(5000);
	}
	return -1;
}

/* 1 = the firmware's rings of `spi` now wake `efd`; 0 = not registered (logged; polling as before). */
static inline int bm25_doorbell_register(int amp_fd, unsigned spi, int efd, const char *who)
{
	struct bigmig_amp_doorbell d;
	if (amp_fd < 0) return 0;
	if (efd < 0)
	{
		printf("[%s] DE25 doorbell: SPI %u not registered (the thread has no eventfd) -- the thread polls as before\n", who, spi);
		return 0;
	}
	memset(&d, 0, sizeof d);
	d.spi = spi;
	d.eventfd = efd;
	if (ioctl(amp_fd, BIGMIG_AMP_DOORBELL, &d) < 0)
	{
		int e = errno;
		printf("[%s] DE25 doorbell: SPI %u not registered (%s)%s -- the thread polls as before\n",
		       who, spi, strerror(e), e == ENOTTY ? ": bigmig_amp.ko is API 1" : "");
		return 0;
	}
	printf("[%s] DE25 doorbell: SPI %u -> eventfd %d (the firmware's ring wakes the thread; the main loop's kick stays)\n",
	       who, spi, efd);
	return 1;
}

#endif /* BM25_DOORBELL_H */
