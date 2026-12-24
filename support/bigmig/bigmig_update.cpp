/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: Check Updates, the OSD side: runs the updater and reads its answer. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sched.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>

#include "bigmig_update.h"
#ifdef BIGMIG_DE25
#include "de25/bm25_affinity.h"
#endif

static struct bigmig_update_info g_info;
static pid_t g_pid = 0;

static void info_init(struct bigmig_update_info *in)
{
	memset(in, 0, sizeof(*in));
	in->status = BIGMIG_UPD_IDLE;
	strcpy(in->installed, "unknown");
	strcpy(in->latest, "unknown");
	strcpy(in->channel, "stable");
}
static void info_reset(void) { info_init(&g_info); }

static void info_error(struct bigmig_update_info *in, const char *reason)
{
	in->status = BIGMIG_UPD_ERROR;
	in->changes = 0;
#ifndef BIGMIG_DE25
	in->map_ask = 0;         /* an error never asks the memory-map question */
	in->map_min[0] = 0;
#endif
	snprintf(in->reason, sizeof(in->reason), "%s", reason ? reason : "unknown error");
}

const struct bigmig_update_info *bigmig_update_get(void)
{
	if (!g_info.installed[0]) info_reset();
	return &g_info;
}

void bigmig_update_set_error(const char *reason)
{
	if (!g_info.installed[0]) info_reset();
	info_error(&g_info, reason);
}

int bigmig_update_script_ok(void)
{
	struct stat st;
	if (stat(BIGMIG_UPDATE_SCRIPT, &st) != 0) return 0;
	if (!S_ISREG(st.st_mode)) return 0;
	return 1;
}

int bigmig_update_start_check(void)
{
	if (!g_info.installed[0]) info_reset();
	if (g_pid) return 1;                              /* already running */

	if (!bigmig_update_script_ok())
	{
		bigmig_update_set_error("updater script missing");
		return 0;
	}

	pid_t p = bigmig_update_spawn(BIGMIG_UPDATE_RESULT, BIGMIG_UPDATE_LOG, NULL);
	if (p < 0)
	{
		bigmig_update_set_error("cannot start the checker");
		return 0;
	}

	g_pid = p;
	g_info.status = BIGMIG_UPD_CHECKING;
	g_info.reason[0] = 0;
	g_info.changes = 0;
	return 1;
}

extern char **environ;
#ifndef BIGMIG_DE25
static const char s_boot[] =
	"s=$1; shift\n"
	"b=${BIGMIG_BASE_URL:-https://raw.githubusercontent.com/raparici/BigMig-Emu68A9/main/updates}\n"
	"if [ -z \"${BIGMIG_MANIFEST_FILE:-}\" ] && ! grep -q '^SELF_UPDATE=' \"$s\" && t=$(mktemp -d /tmp/bigmig_self.XXXXXX); then\n"
	"  [ -r /etc/ssl/certs/cacert.pem ] && export SSL_CERT_FILE=/etc/ssl/certs/cacert.pem\n"
	"  curl -fsSL --connect-timeout 10 --max-time 15 -o $t/j \"$b/updater.json\" &&\n"
	"  r=$(python3 -I -c 'import json,re,sys\n"
	"d=json.load(open(sys.argv[1]))\n"
	"h,u=str(d[\"sha256\"]).lower(),str(d[\"url\"])\n"
	"print(h,u) if re.match(r\"^[0-9a-f]{64}$\",h) and re.match(r\"^https://[!-~]+$\",u) else sys.exit(3)' $t/j) &&\n"
	"  curl -fsSL --connect-timeout 10 --max-time 30 -o $t/bigmig_update.sh \"${r#* }\" &&\n"
	"  echo \"${r%% *}  $t/bigmig_update.sh\" | sha256sum -c - && bash $t/bigmig_update.sh --self-install\n"
	"  rm -rf $t\n"
	"fi\n"
	"exec bash \"$s\" \"$@\"\n";
#define SPAWN_ARGV "bash", "-c", (char *)s_boot, "bigmig_update", (char *)BIGMIG_UPDATE_SCRIPT, "--check"
#else
#define SPAWN_ARGV "bash", (char *)BIGMIG_UPDATE_SCRIPT, "--check"
#endif
pid_t bigmig_update_spawn(const char *result, const char *log, const char *manifest_file)
{
	unlink(result);                                   /* never read a stale answer */

	int extra = strcmp(result, BIGMIG_UPDATE_RESULT) || (manifest_file && *manifest_file);
	enum { ENV_MAX = 160 };
	char *envp[ENV_MAX + 3];
	char env_res[300], env_man[300];
	if (extra)
	{
		int n = 0;
		for (char **e = environ; e && *e && n < ENV_MAX; e++)
			if (strncmp(*e, "BIGMIG_RESULT=", 14) && strncmp(*e, "BIGMIG_MANIFEST_FILE=", 21))
				envp[n++] = *e;
		snprintf(env_res, sizeof(env_res), "BIGMIG_RESULT=%s", result);
		envp[n++] = env_res;
		if (manifest_file && *manifest_file)
		{
			snprintf(env_man, sizeof(env_man), "BIGMIG_MANIFEST_FILE=%s", manifest_file);
			envp[n++] = env_man;
		}
		envp[n] = NULL;
	}

	pid_t p = fork();
	if (!p)
	{
		struct sched_param sp;
		memset(&sp, 0, sizeof(sp));
		sp.sched_priority = 0;
		sched_setscheduler(0, SCHED_OTHER, &sp);
		if (nice(10) == -1 && errno) { /* best effort; never fatal */ }

#ifndef BIGMIG_DE25
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(0, &set);
		sched_setaffinity(0, sizeof(set), &set);
#else
		bm25_self_a55();
#endif
		setsid();

		int fd = open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }

		if (extra)
		{
			const char *const argv[] = { SPAWN_ARGV, NULL };
			execve("/bin/bash", (char *const *)argv, envp);
		}
		else
			execl("/bin/bash", SPAWN_ARGV, (char *)NULL);
		_exit(127);                                   /* only reached if the exec failed */
	}
	return p;                                         /* < 0: fork() failed */
}

static void ascii_copy(char *dst, size_t size, const char *src)
{
	size_t o = 0;
	for (const unsigned char *p = (const unsigned char *)src; *p && o + 1 < size; p++)
	{
		if (*p >= 0x20 && *p < 0x7F) dst[o++] = (char)*p;
		else if (*p >= 0xC0)         dst[o++] = '-';     /* the lead byte of a multi-byte char */
		/* continuation bytes (0x80-0xBF) and control bytes: dropped */
	}
	dst[o] = 0;
}

static int parse_changes(const char *v)
{
	int c = 0;
	while (*v)
	{
		while (*v == ' ' || *v == ',') v++;
		int n = 0;
		while (v[n] && v[n] != ' ' && v[n] != ',') n++;
		if      (n == 3 && !strncmp(v, "set", 3))   c |= BIGMIG_UPD_CHANGE_SET;
		else if (n == 3 && !strncmp(v, "txt", 3))   c |= BIGMIG_UPD_CHANGE_TXT;
		else if (n == 5 && !strncmp(v, "guest", 5)) c |= BIGMIG_UPD_CHANGE_GUEST;
		v += n;
	}
	return c;
}

static void parse_result_into(const char *path, struct bigmig_update_info *out)
{
	FILE *f = fopen(path, "r");
	if (!f)
	{
		info_error(out, "checker wrote no answer");
		return;
	}

	char line[512];
	int  proto = 0, changes = 0;
#ifndef BIGMIG_DE25
	int  map_ask = 0;                     /* `map_gate=ask` (client 1.3.0+) */
	char map_min[sizeof(out->map_min)] = "";
#endif
	char status[24] = "";
	char installed[sizeof(out->installed)] = "", latest[sizeof(out->latest)] = "";
	char channel[sizeof(out->channel)] = "", reason[sizeof(out->reason)] = "";

	while (fgets(line, sizeof(line), f))
	{
		char *nl = strpbrk(line, "\r\n");
		if (nl) *nl = 0;
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		const char *k = line, *v = eq + 1;
		if      (!strcmp(k, "proto"))         proto = atoi(v);
		else if (!strcmp(k, "status"))        snprintf(status,    sizeof(status),    "%s", v);
		else if (!strcmp(k, "installed_tag")) ascii_copy(installed, sizeof(installed), v);
		else if (!strcmp(k, "latest_tag"))    ascii_copy(latest,    sizeof(latest),    v);
		else if (!strcmp(k, "channel"))       ascii_copy(channel,   sizeof(channel),   v);
		else if (!strcmp(k, "reason"))        ascii_copy(reason,    sizeof(reason),    v);
		else if (!strcmp(k, "changes"))       changes = parse_changes(v);
#ifndef BIGMIG_DE25
		else if (!strcmp(k, "map_gate"))      map_ask = !strcmp(v, "ask");
		else if (!strcmp(k, "map_min"))       ascii_copy(map_min, sizeof(map_min), v);
#endif
	}
	fclose(f);

	if (proto != BIGMIG_UPDATE_PROTO)
	{
		info_error(out, "updater script mismatch");
		return;
	}

	if (installed[0]) snprintf(out->installed, sizeof(out->installed), "%s", installed);
	if (latest[0])    snprintf(out->latest,    sizeof(out->latest),    "%s", latest);
	if (channel[0])   snprintf(out->channel,   sizeof(out->channel),   "%s", channel);
	snprintf(out->reason, sizeof(out->reason), "%s", reason);
	out->changes = changes;
#ifndef BIGMIG_DE25
	/* the question belongs to an update only (never to "current" or an error) */
	snprintf(out->map_min, sizeof(out->map_min), "%s", map_min);
	out->map_ask = map_ask;
#endif

	if      (!strcmp(status, "current")) out->status = BIGMIG_UPD_CURRENT;
	else if (!strcmp(status, "update"))  out->status = BIGMIG_UPD_AVAILABLE;
	else if (!strcmp(status, "repair"))  out->status = BIGMIG_UPD_REPAIR;
	else
	{
		out->status = BIGMIG_UPD_ERROR;
		if (!out->reason[0])
			snprintf(out->reason, sizeof(out->reason), "unknown answer '%s'", status);
	}
#ifndef BIGMIG_DE25
	if (out->status != BIGMIG_UPD_AVAILABLE && out->status != BIGMIG_UPD_REPAIR) out->map_ask = 0;
#endif
}

static void parse_result(void) { parse_result_into(BIGMIG_UPDATE_RESULT, &g_info); }

/* see bigmig_update.h: the core-start check reads its own result file through the same parser */
void bigmig_update_parse_file(const char *path, struct bigmig_update_info *out)
{
	info_init(out);
	parse_result_into(path, out);
}

int bigmig_update_poll(void)
{
	if (!g_pid) return 1;

	int st = 0;
	pid_t r = waitpid(g_pid, &st, WNOHANG);
	if (r == 0) return 0;                             /* still running */

	g_pid = 0;
	if (r < 0)
	{
		bigmig_update_set_error("lost track of the checker");
		return 1;
	}

	if (WIFSIGNALED(st))
	{
		bigmig_update_set_error("the checker was killed");
		return 1;
	}
	if (WIFEXITED(st) && WEXITSTATUS(st) == 127)
	{
		bigmig_update_set_error("bash not found");
		return 1;
	}
	parse_result();
	return 1;
}

void bigmig_update_abandon(void)
{
	if (!g_pid) return;
	kill(g_pid, SIGTERM);
	int st = 0;
	waitpid(g_pid, &st, WNOHANG);
	g_pid = 0;
}

int bigmig_update_wrap(const char *text, int width, char rows[][BIGMIG_UPDATE_WRAP_COLS + 1],
                       int maxrows)
{
	if (!text || maxrows < 1) return 0;
	if (width > BIGMIG_UPDATE_WRAP_COLS) width = BIGMIG_UPDATE_WRAP_COLS;
	if (width < 4) return 0;

	int n = 0;
	const char *p = text;
	for (;;)
	{
		while (*p == ' ' || *p == '\t') p++;            /* a row never starts with a blank */
		if (!*p) break;
		if (n == maxrows)
		{
			/* more text than rows: mark the last row, visibly, inside the width */
			char *last = rows[n - 1];
			size_t keep = strlen(last);
			if (keep > (size_t)(width - 3)) keep = (size_t)(width - 3);
			memcpy(last + keep, "...", 4);
			break;
		}
		/* the longest prefix that fits and ends where a word ends */
		int i = 0, take = 0;
		while (i < width && p[i])
		{
			i++;
			if (!p[i] || p[i] == ' ' || p[i] == '\t') take = i;
		}
		if (!take) take = i;                             /* one word wider than a row: break it */
		int len = take;
		while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
		memcpy(rows[n], p, (size_t)len);
		rows[n][len] = 0;
		n++;
		p += take;
	}
	return n;
}
