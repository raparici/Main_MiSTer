/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Check Updates at core start, in a background thread, reported on the OSD. */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <sys/types.h>
#include <sys/wait.h>

#include "bigmig_update_auto.h"
#include "bigmig.h"

static int setting_bool(const char *v, int dflt)
{
	if (!strcasecmp(v, "1") || !strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true"))   return 1;
	if (!strcasecmp(v, "0") || !strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false")) return 0;
	return dflt;    /* a typo keeps the default: the feature's default, not a guess */
}

void bigmig_autoupd_cfg_parse(const char *text, struct bigmig_autoupd_cfg *c)
{
	c->on = 1;
	c->delay_s = BIGMIG_AUTOUPD_DELAY_S;
	c->verbose = 0;
	c->manifest_file[0] = 0;
	if (!text) return;

	const char *p = text;
	while (*p)
	{
		char line[320];
		int n = 0;
		while (*p && *p != '\n')
		{
			if (n < (int)sizeof(line) - 1) line[n++] = *p;
			p++;
		}
		if (*p == '\n') p++;
		line[n] = 0;

		char *h = strchr(line, '#');
		if (h) *h = 0;
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		char *k = line, *v = eq + 1;
		while (*k && isspace((unsigned char)*k)) k++;
		for (char *e = k + strlen(k); e > k && isspace((unsigned char)e[-1]); ) *--e = 0;
		while (*v && isspace((unsigned char)*v)) v++;
		for (char *e = v + strlen(v); e > v && isspace((unsigned char)e[-1]); ) *--e = 0;

		if (!strcasecmp(k, "auto"))          c->on = setting_bool(v, c->on);
		else if (!strcasecmp(k, "verbose"))  c->verbose = setting_bool(v, c->verbose);
		else if (!strcasecmp(k, "delay"))
		{
			char *end;
			long d = strtol(v, &end, 10);
			if (end != v && !*end) c->delay_s = d < 0 ? 0 : d > 600 ? 600 : (int)d;
		}
		else if (!strcasecmp(k, "manifest_file"))
		{
			/* absolute paths only: a relative one would resolve against whatever the Main's cwd is */
			if (v[0] == '/') snprintf(c->manifest_file, sizeof(c->manifest_file), "%s", v);
			else c->manifest_file[0] = 0;
		}
	}
}

int bigmig_autoupd_transient(const char *reason)
{
	static const char *const again[] = {
		"cannot reach the update server",
		"clock not set",
		"the manifest came back empty",
		"timed out",
	};
	if (!reason) return 0;
	for (unsigned i = 0; i < sizeof(again) / sizeof(again[0]); i++)
		if (!strncmp(reason, again[i], strlen(again[i]))) return 1;
	return 0;
}

/* ── the wording (pure).  Each line <= 30 glyphs, the whole <= 63 bytes, plain ASCII. ──────── */
static int msg_fits(const char *m)
{
	int line = 0, total = 0;
	for (; *m; m++, total++)
	{
		if (*m == '\n') { line = 0; continue; }
		if (++line > BIGMIG_AUTOUPD_LINE_MAX) return 0;
	}
	return total <= BIGMIG_AUTOUPD_MSG_MAX;
}

static int tag_known(const char *t)
{
	return t && t[0] && strcmp(t, "unknown");
}

int bigmig_autoupd_new_release(const struct bigmig_update_info *u)
{
	if (!u || (u->status != BIGMIG_UPD_AVAILABLE && u->status != BIGMIG_UPD_REPAIR)) return 0;
	return tag_known(u->installed) && tag_known(u->latest) && strcmp(u->latest, u->installed) > 0;
}

int bigmig_autoupd_message(const struct bigmig_update_info *u, int verbose, char *out, int size)
{
	char m[256];
	m[0] = 0;
	if (!u || !out || size < 2) return 0;

	if (bigmig_autoupd_new_release(u))
	{
		snprintf(m, sizeof(m), "Update Available.\nRun Check Updates.");
	}
	else if (verbose && (u->status == BIGMIG_UPD_AVAILABLE || u->status == BIGMIG_UPD_REPAIR))
	{
		/* testing only: what the page would offer, which is not a new release */
		snprintf(m, sizeof(m), "No new release\n(%s)", u->status == BIGMIG_UPD_REPAIR ? "files differ" : "same release");
	}
	else if (verbose && u->status == BIGMIG_UPD_CURRENT)
	{
		snprintf(m, sizeof(m), "BigMig is up to date\n%s", u->installed);
		if (!msg_fits(m)) snprintf(m, sizeof(m), "BigMig is up to date");
	}
	else if (verbose)
	{
		const char *why = u->reason[0] ? u->reason : "unknown error";
		char r[BIGMIG_UPDATE_WRAP_ROWS][BIGMIG_UPDATE_WRAP_COLS + 1];
		if (strlen(why) <= BIGMIG_AUTOUPD_LINE_MAX)
			snprintf(m, sizeof(m), "Update check failed:\n%s", why);
		else if (bigmig_update_wrap(why, BIGMIG_UPDATE_WRAP_COLS, r, 1))
			snprintf(m, sizeof(m), "Update check failed:\n%s", r[0]);
		else
			snprintf(m, sizeof(m), "Update check failed");
	}

	if (!m[0] || !msg_fits(m)) return 0;
	snprintf(out, (size_t)size, "%s", m);
	return 1;
}

/* ── the thread ────────────────────────────────────────────────────────────────────────────── */
static char         g_msg[BIGMIG_AUTOUPD_MSG_MAX + 1];
static volatile int g_ready    = 0;   /* thread -> loop: g_msg is complete (release/acquire) */
static volatile int g_suppress = 0;
static int          g_started  = 0;   /* main thread only                                    */
static volatile int g_posted   = 0;   /* loop -> thread: InfoQueued() was called              */

static uint64_t mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

static void nap_ms(unsigned ms)
{
	struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {}
}

static int read_small(const char *path, char *buf, int size)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	int n = (int)fread(buf, 1, (size_t)size - 1, f);
	fclose(f);
	buf[n < 0 ? 0 : n] = 0;
	return n;
}

static void fail(struct bigmig_update_info *u, const char *reason)
{
	memset(u, 0, sizeof(*u));
	u->status = BIGMIG_UPD_ERROR;
	strcpy(u->installed, "unknown");
	strcpy(u->latest, "unknown");
	snprintf(u->reason, sizeof(u->reason), "%s", reason);
}

static int run_once(const struct bigmig_autoupd_cfg *c, struct bigmig_update_info *u)
{
	if (!bigmig_update_script_ok())
	{
		fail(u, "updater script missing");
		return -1;
	}
	pid_t pid = bigmig_update_spawn(BIGMIG_AUTOUPD_RESULT, BIGMIG_AUTOUPD_LOG,
	                                c->manifest_file[0] ? c->manifest_file : NULL);
	if (pid < 0)
	{
		fail(u, "cannot start the checker");
		return -1;
	}

	const uint64_t deadline = mono_ms() + BIGMIG_UPDATE_TIMEOUT_MS;
	int st = 0;
	for (;;)
	{
		pid_t r = waitpid(pid, &st, WNOHANG);
		if (r == pid) break;
		if (r < 0)
		{
			fail(u, "lost track of the checker");
			return -1;
		}
		if (mono_ms() > deadline)
		{
			kill(-pid, SIGTERM);
			kill(pid, SIGTERM);
			for (int i = 0; i < 20 && waitpid(pid, &st, WNOHANG) == 0; i++) nap_ms(100);
			if (waitpid(pid, &st, WNOHANG) == 0) { kill(-pid, SIGKILL); kill(pid, SIGKILL); waitpid(pid, &st, 0); }
			fail(u, "timed out");
			return 0;
		}
		nap_ms(250);
	}
	bigmig_update_parse_file(BIGMIG_AUTOUPD_RESULT, u);
	return 0;
}

static void *auto_thread(void *)
{
	struct bigmig_autoupd_cfg c;
	char text[2048];
	bigmig_autoupd_cfg_parse(read_small(BIGMIG_AUTOUPD_LEVER, text, sizeof(text)) >= 0 ? text : NULL, &c);
	if (!c.on)
	{
		printf("BigMig: update check at core start is OFF (%s)\n", BIGMIG_AUTOUPD_LEVER);
		return NULL;
	}
	printf("BigMig: update check at core start in %d s%s%s\n", c.delay_s,
	       c.manifest_file[0] ? ", local manifest " : "", c.manifest_file);
	nap_ms((unsigned)c.delay_s * 1000u);

	struct bigmig_update_info u;
	memset(&u, 0, sizeof(u));
	for (int t = 0; t < BIGMIG_AUTOUPD_TRIES; t++)
	{
		if (t) nap_ms(BIGMIG_AUTOUPD_RETRY_S * 1000u);   /* the network and NTP come up in the first ~minute */
		if (__atomic_load_n(&g_suppress, __ATOMIC_ACQUIRE)) return NULL;
		int rc = run_once(&c, &u);
		printf("BigMig: update check %d/%d: status %d, installed %s, latest %s, reason '%s'\n",
		       t + 1, BIGMIG_AUTOUPD_TRIES, u.status, u.installed, u.latest, u.reason);
		if (rc < 0) break;                                   /* nothing a retry would change */
		if (u.status != BIGMIG_UPD_ERROR || !bigmig_autoupd_transient(u.reason)) break;
	}

	char m[BIGMIG_AUTOUPD_MSG_MAX + 1];
	if (!bigmig_autoupd_message(&u, c.verbose, m, sizeof(m))) return NULL;   /* silent */
	memcpy(g_msg, m, sizeof(g_msg));
	__atomic_store_n(&g_ready, 1, __ATOMIC_RELEASE);

	while (!__atomic_load_n(&g_posted, __ATOMIC_ACQUIRE) && !__atomic_load_n(&g_suppress, __ATOMIC_ACQUIRE))
		nap_ms(250);
	if (!__atomic_load_n(&g_posted, __ATOMIC_ACQUIRE)) return NULL;
	FILE *f = fopen(BIGMIG_AUTOUPD_POSTED, "w");
	if (f)
	{
		fprintf(f, "uptime_ms=%llu\nmsg=%s\n", (unsigned long long)mono_ms(), g_msg);
		fclose(f);
	}
	return NULL;
}

void bigmig_update_auto_start(void)
{
	if (g_started) return;
	g_started = 1;

	pthread_attr_t attr;
	struct sched_param sp;
	pthread_t th;
	memset(&sp, 0, sizeof(sp));
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
	pthread_attr_setschedparam(&attr, &sp);
	int rc = pthread_create(&th, &attr, auto_thread, NULL);
	if (rc) printf("BigMig: update check at core start: no thread (%s)\n", strerror(rc));
	pthread_attr_destroy(&attr);
}

void bigmig_update_auto_tick(void)
{
	if (!__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) return;   /* the whole per-round cost */
	if (!bigmig_osd_idle()) return;                            /* a page is open: Info() would not draw */
	__atomic_store_n(&g_ready, 0, __ATOMIC_RELEASE);
	if (__atomic_load_n(&g_suppress, __ATOMIC_ACQUIRE)) return;
	InfoQueued(g_msg, BIGMIG_AUTOUPD_NOTICE_MS);
	__atomic_store_n(&g_posted, 1, __ATOMIC_RELEASE);
}

void bigmig_update_auto_seen(void)
{
	__atomic_store_n(&g_suppress, 1, __ATOMIC_RELEASE);
	__atomic_store_n(&g_ready, 0, __ATOMIC_RELEASE);
}
