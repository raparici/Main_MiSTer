/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the core-load lifecycle (core #1 stop, bridge reset) and the per-core kernel arguments sidecar. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <limits.h>

#include "../../fpga_io.h"
#include "../../fpga_manager.h"
#include "../../fpga_base_addr_ac5.h"
#include "../../file_io.h"
#include "../../menu.h"
#include "../../shmem.h"
#include "../../user_io.h"
#include "bigmig.h"

static void a2065_doorbell_clear(void)
{
	void *buf = shmem_map(0x1FF00000, 0x10000);
	if (!buf) return;
	memset((void *)buf, 0, 0x10000);
	shmem_unmap(buf, 0x10000);
}
#define SIDECAR_ATTEMPT_FILE "/media/fat/linux/.sidecar_attempt"

static int sidecar_path_for(const char *name, char *out, size_t len)
{
	if (!name || !*name) return 0;
	const char *root = getRootDir();
	size_t rl = strlen(root);
	const char *rel = name;
	if (!strncmp(rel, root, rl) && rel[rl] == '/') rel += rl + 1;
	size_t n = strlen(rel);
	if (n < 4 || n + 1 > len || strcasecmp(rel + n - 4, ".rbf")) return 0;
	strcpy(out, rel);
	strcpy(out + n - 4, ".txt");
	static char abs[1024];
	snprintf(abs, sizeof(abs), "%s/%s", root, out);
	struct stat st;
	return (stat(abs, &st) == 0 && st.st_size > 0 && st.st_size < 4096);
}

static int sidecar_read_v(const char *rel, char *out, size_t len)
{
	static char abs[1024];
	snprintf(abs, sizeof(abs), "%s/%s", getRootDir(), rel);
	FILE *f = fopen(abs, "r");
	if (!f) return 0;
	int ok = 0;
	char line[512];
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == 'v' && line[1] == '=')
		{
			line[strcspn(line, "\r\n")] = 0;
			snprintf(out, len, "%s", line + 2);
			ok = 1;
			break;
		}
	}
	fclose(f);
	return ok;
}

static int cmdline_has_token(const char *tok)
{
	static char cmdline[1024];
	static int loaded = 0;
	if (!loaded)
	{
		FILE *f = fopen("/proc/cmdline", "r");
		if (!f) return 0;
		size_t n = fread(cmdline, 1, sizeof(cmdline) - 1, f);
		cmdline[n] = 0;
		fclose(f);
		loaded = 1;
	}
	size_t tl = strlen(tok);
	for (const char *p = cmdline; (p = strstr(p, tok)); p += tl)
	{
		int at_start = (p == cmdline) || (p[-1] == ' ');
		int at_end = (p[tl] == 0) || (p[tl] == ' ') || (p[tl] == '\n');
		if (at_start && at_end) return 1;
	}
	return 0;
}

static int sidecar_satisfied(const char *vargs)
{
	static char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s", vargs);
	int all = 1;
	for (char *tok = strtok(tmp, " \t"); tok; tok = strtok(NULL, " \t"))
		if (*tok && !cmdline_has_token(tok)) { all = 0; break; }
	return all;
}

/* 1 when `tok` is a whole space-separated token of `s` (cmdline_has_token for any string). */
static int str_has_token(const char *s, const char *tok)
{
	size_t tl = strlen(tok);
	for (const char *p = s; (p = strstr(p, tok)); p += tl)
	{
		int at_start = (p == s) || (p[-1] == ' ') || (p[-1] == '\t');
		int at_end = (p[tl] == 0) || (p[tl] == ' ') || (p[tl] == '\t') || (p[tl] == '\n');
		if (at_start && at_end) return 1;
	}
	return 0;
}

static int rbf_on_sd(const char *name, char *sdrel, size_t len)
{
	static char abs[1024], real[PATH_MAX];
	if (!name || !*name) return 0;
	if (name[0] == '/') snprintf(abs, sizeof(abs), "%s", name);
	else snprintf(abs, sizeof(abs), "%s/%s", getRootDir(), name);
	if (!realpath(abs, real)) return 0;                          /* symlinks resolved too */
	static const char sd[] = "/media/fat";
	size_t sl = sizeof(sd) - 1;
	if (strncmp(real, sd, sl) || real[sl] != '/') return 0;
	struct stat fst, sst;
	if (stat(real, &fst) || stat(sd, &sst) || fst.st_dev != sst.st_dev) return 0;
	if (sdrel) snprintf(sdrel, len, "%s", real + sl + 1);
	return 1;
}

#define SIDECAR_SCRTEST_FMT "scrtest=if test -e mmc 0:$mmc_boot /linux/u-boot.txt;then load mmc 0:$mmc_boot $loadaddr /linux/u-boot.txt;env import -t $loadaddr;setenv v $v %s;fi\n"

static const char *sidecar_env_text(const char *vargs)
{
	static char text[1100], extra[512], tmp[512];
	snprintf(text, sizeof(text), "v=%s\n", vargs);
	if (!str_has_token(vargs, "sidecar=1")) return text;
	extra[0] = 0;
	snprintf(tmp, sizeof(tmp), "%s", vargs);
	for (char *tok = strtok(tmp, " \t"); tok; tok = strtok(NULL, " \t"))
	{
		if (!*tok || !strncmp(tok, "loglevel=", 9)) continue;
		size_t el = strlen(extra);
		snprintf(extra + el, sizeof(extra) - el, "%s%s", el ? " " : "", tok);
	}
	size_t tl = strlen(text);
	snprintf(text + tl, sizeof(text) - tl, SIDECAR_SCRTEST_FMT, extra);
	return text;
}

static int uboot_txt_drops_maxcpus(void)
{
	FILE *f = fopen("/media/fat/linux/u-boot.txt", "r");
	if (!f) return 0;
	char line[512];
	int drops = 0;
	while (fgets(line, sizeof(line), f))
	{
		if (line[0] == 'v' && line[1] == '=')
		{
			line[strcspn(line, "\r\n")] = 0;
			drops = !str_has_token(line + 2, "maxcpus=1");
		}
	}
	fclose(f);
	return drops;
}

static void sidecar_clear_attempt(void);

static const char *cmdline_raw(void)
{
	static char cl[1024];
	static int loaded = 0;
	if (!loaded)
	{
		FILE *f = fopen("/proc/cmdline", "r");
		if (f)
		{
			size_t n = fread(cl, 1, sizeof(cl) - 1, f);
			cl[n] = 0;
			cl[strcspn(cl, "\r\n")] = 0;
			fclose(f);
		}
		loaded = 1;
	}
	return cl;
}

static int sidecar_attempted(const char *vargs)
{
	char buf[1600] = {};
	FILE *f = fopen(SIDECAR_ATTEMPT_FILE, "r");
	if (!f) return 0;
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = 0;
	fclose(f);
	char *nl = strchr(buf, '\n');
	if (!nl) return 0;
	*nl = 0;
	char *world = nl + 1;
	world[strcspn(world, "\r\n")] = 0;
	if (strcmp(world, cmdline_raw()))
	{
		/* different world than the attempt's - the reboot took; marker is stale */
		sidecar_clear_attempt();
		return 0;
	}
	return !strcmp(buf, vargs);
}

static void sidecar_mark_attempt(const char *vargs)
{
	FILE *f = fopen(SIDECAR_ATTEMPT_FILE, "w");
	if (!f) return;
	fprintf(f, "%s\n%s\n", vargs, cmdline_raw());
	fclose(f);
	sync();
}

static void sidecar_clear_attempt(void)
{
	unlink(SIDECAR_ATTEMPT_FILE);
}

void bigmig_sidecar_reconcile(void)
{
	char buf[1600] = {};
	FILE *f = fopen(SIDECAR_ATTEMPT_FILE, "r");
	if (!f) return;
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = 0;
	fclose(f);
	char *nl = strchr(buf, '\n');
	if (nl) *nl = 0;

	int arrived = strcmp(buf, "REVERSE")
	              ? sidecar_satisfied(buf)          /* forward: the args are in force */
	              : !cmdline_has_token("sidecar=1");

	if (arrived)
	{
		printf("[sidecar] arrived in the requested world (%s) — retiring the attempt marker\n", buf);
		sidecar_clear_attempt();
	}
}

static int make_env_literal(const char *name, const char *text)
{
	void *buf = shmem_map(0x1FFFF000, 0x1000);
	if (!buf) return -1;

	volatile char *str = (volatile char *)buf;
	memset((void *)str, 0, 0xF00);

	*str++ = 0x21;
	*str++ = 0x43;
	*str++ = 0x65;
	*str++ = 0x87;
	const char pre[] = "core=\"";
	for (const char *p = pre; *p; p++) *str++ = *p;
	for (const char *p = name; *p; p++) *str++ = *p;
	*str++ = '"';
	*str++ = '\n';
	for (const char *p = text; *p; p++) *str++ = *p;
	shmem_unmap(buf, 0x1000);
	return 0;
}

const char *bigmig_boot_diagnose(const char **oneline)
{
	static char msg[400], line[1400], txt[40], sidecar[1024], v[512];
	const char *rbf = get_rbf_path();
	const char *why;

	if (rbf && *rbf && !rbf_on_sd(rbf, NULL, 0))
	{
		why = "the core is not on the SD card";
		snprintf(msg, sizeof(msg), "%s",
		         "BigMig can't start:\n"
		         "its core is not on the SD.\n"
		         "U-Boot loads BigMig from the\n"
		         "SD card only (not from USB\n"
		         "or a network share).\n"
		         "Copy BigMig .rbf + .txt to\n"
		         "the SD, e.g. _Computer/");
	}
	else if (!sidecar_path_for(rbf, sidecar, sizeof(sidecar)))
	{
		const char *base = (rbf && *rbf) ? strrchr(rbf, '/') : NULL;
		base = base ? base + 1 : ((rbf && *rbf) ? rbf : "BigMig.rbf");
		snprintf(txt, sizeof(txt), "%s", base);
		size_t n = strlen(txt);
		if (n > 4 && !strcasecmp(txt + n - 4, ".rbf")) strcpy(txt + n - 4, ".txt");
		if (strlen(txt) > 25) strcpy(txt + 22, "...");         /* "Put " + name <= 29 cols */
		why = "no .txt next to the .rbf";
		snprintf(msg, sizeof(msg),
		         "BigMig can't start:\n"
		         "its .txt is missing.\n"
		         "Put %s\n"
		         "next to the .rbf (same\n"
		         "folder, same name), then\n"
		         "load BigMig again.", txt);
	}
	else if (!sidecar_read_v(sidecar, v, sizeof(v)) || !str_has_token(v, "maxcpus=1"))
	{
		why = "the .txt has no v= line with maxcpus=1";
		snprintf(msg, sizeof(msg), "%s",
		         "BigMig can't start:\n"
		         "its .txt has no maxcpus=1.\n"
		         "Use the .txt from the BigMig\n"
		         "release, unchanged.");
	}
	else if (uboot_txt_drops_maxcpus())
	{
		why = "/linux/u-boot.txt sets v= without maxcpus=1";
		snprintf(msg, sizeof(msg), "%s",
		         "BigMig can't start:\n"
		         "/linux/u-boot.txt sets v=\n"
		         "and drops the maxcpus=1.\n"
		         "Remove the v= line from\n"
		         "u-boot.txt, or see README:\n"
		         "\"BigMig does not start\".");
	}
	else if (sidecar_attempted(v))
	{
		why = "the restart with the .txt did not take effect";
		snprintf(msg, sizeof(msg), "%s",
		         "BigMig can't start: the\n"
		         "restart with its .txt did\n"
		         "not take effect.\n"
		         "See the README, section\n"
		         "\"BigMig does not start\".");
	}
	else
	{
		why = "Linux kept both ARM cores (cause not identified)";
		snprintf(msg, sizeof(msg), "%s",
		         "BigMig can't start: Linux\n"
		         "started with both ARM cores\n"
		         "(maxcpus=1 was not applied).\n"
		         "Load BigMig from the OSD\n"
		         "core list, or see README:\n"
		         "\"BigMig does not start\".");
	}
	snprintf(line, sizeof(line), "%s (rbf=%s, cmdline=%s)", why, (rbf && *rbf) ? rbf : "?",
	         cmdline_raw());
	if (oneline) *oneline = line;
	return msg;
}

void bigmig_sidecar_ensure(const char *rbf)
{
	static char sidecar[1024], sidecar_v[512], vline[1100];
	if (!rbf || !*rbf) return;
	if (!sidecar_path_for(rbf, sidecar, sizeof(sidecar))) return;          /* no .txt */
	if (!sidecar_read_v(sidecar, sidecar_v, sizeof(sidecar_v))) return;    /* no v= line */

	if (sidecar_satisfied(sidecar_v))
	{
		sidecar_clear_attempt();
		return;                                                            /* already there */
	}
	if (sidecar_attempted(sidecar_v))
	{
		printf("[sidecar] %s: env-reboot for \"v=%s\" DID NOT TAKE — staying put\n",
		       sidecar, sidecar_v);
		return;                                                            /* never loop */
	}

	/* The env wants the core ROOT-RELATIVE, and sidecar[] is the root-relative .txt. */
	static char env_name[1024];
	snprintf(env_name, sizeof(env_name), "%s", sidecar);
	size_t n = strlen(env_name);
	if (n > 4) strcpy(env_name + n - 4, ".rbf");

	if (str_has_token(sidecar_v, "sidecar=1"))
	{
		static char sd_name[1024];
		if (!rbf_on_sd(rbf, sd_name, sizeof(sd_name)))
		{
			printf("[sidecar] %s: the core is not on the SD card — U-Boot cannot load it from "
			       "there; no env-reboot\n", rbf);
			return;
		}
		snprintf(env_name, sizeof(env_name), "%s", sd_name);
	}

	printf("[sidecar] %s: loaded by another Main without our environment — env-reboot into "
	       "\"v=%s\"\n", env_name, sidecar_v);
	snprintf(vline, sizeof(vline), "%s", sidecar_env_text(sidecar_v));
	sidecar_mark_attempt(sidecar_v);

	make_env_literal(env_name, vline);
	reboot(0);
}

void bigmig_fpga_blank_soak(void)
{
	if (!emu68_amp_active()) return;         /* stock use untouched */
	printf("blank reload: erase + 8 s blank soak...\n");
	fpga_mgr_ctrl_bits(FPGAMGRREGS_CTRL_NCE_MASK, 0);
	fpga_mgr_ctrl_bits(0, FPGAMGRREGS_CTRL_EN_MASK);
	fpga_mgr_ctrl_bits(0, FPGAMGRREGS_CTRL_NCONFIGPULL_MASK);
	for (int i = 0; i < 1000; i++) {
		if ((fpga_mgr_stat() & FPGAMGRREGS_STAT_MODE_MASK) == FPGAMGRREGS_MODE_RESETPHASE) break;
		usleep(1000);
	}
	sleep(8);                                /* the blank soak (device erased, in reset) */
	fpga_mgr_ctrl_bits(FPGAMGRREGS_CTRL_NCONFIGPULL_MASK, 0);
	for (int i = 0; i < 1000; i++) {
		if ((fpga_mgr_stat() & FPGAMGRREGS_STAT_MODE_MASK) == FPGAMGRREGS_MODE_CFGPHASE) break;
		usleep(1000);
	}
	fpga_mgr_ctrl_bits(FPGAMGRREGS_CTRL_EN_MASK, 0);
	usleep(100000);                          /* settle; program_init retakes from here */
}

void bigmig_fpga_before_load(const char *name, const char **cfgp)
{
	const char *cfg = cfgp ? *cfgp : NULL;
	bigmighd_quiesce(500);

	if (emu68_is_started() || emu68_amp_active())
	{
		if (emu68_stop() < 0)
		{
			printf("[emu68] WARNING: core #1 stop NOT verified before core reload — an "
			       "in-flight h2f transaction may wedge the L3 during FPGA reprogram.\n");
			Info("WARNING: Emu68 stop NOT verified!\nReload may hang - power-cycle if frozen.", 6000);
			usleep(EMU68_STOP_SETTLE_US);   /* best-effort settle anyway */
		}
		emu68_seam_forget();
	}
	a2065_doorbell_clear();

	static char sidecar[1024];
	static char sidecar_v[512];
	static char sd_name[1024];
	const char *cfg_literal = NULL;
	const char *env_override = NULL;           /* set when sd_name must be the $core */
	if (!cfg)
	{
		if (sidecar_path_for(name, sidecar, sizeof(sidecar))
		    && sidecar_read_v(sidecar, sidecar_v, sizeof(sidecar_v)))
		{
			if (sidecar_satisfied(sidecar_v))
			{
				sidecar_clear_attempt();
				printf("[sidecar] %s: environment already satisfied (v=%s) — direct load\n", sidecar, sidecar_v);
			}
			else if (sidecar_attempted(sidecar_v))
			{
				printf("[sidecar] %s: env-reboot for \"v=%s\" DID NOT TAKE — loading direct instead of boot-looping\n", sidecar, sidecar_v);
			}
			else if (str_has_token(sidecar_v, "sidecar=1") && !rbf_on_sd(name, sd_name, sizeof(sd_name)))
			{
				printf("[sidecar] %s: the core is not on the SD card — U-Boot cannot load it from there; direct load, no env-reboot\n", name);
			}
			else
			{
				printf("[sidecar] %s: cmdline lacks \"v=%s\" — official env-reboot into it\n", sidecar, sidecar_v);
				sidecar_mark_attempt(sidecar_v);
				cfg_literal = sidecar_env_text(sidecar_v);
				if (str_has_token(sidecar_v, "sidecar=1")) env_override = sd_name;
			}
		}
		else if (cmdline_has_token("sidecar=1"))
		{
			if (sidecar_attempted("REVERSE"))
			{
				printf("[sidecar] reverse env-reboot DID NOT TAKE — loading %s direct in the sidecar world\n", name);
				Info("Default-env reboot did not take!\nCheck u-boot support. Loading anyway.", 5000);
			}
			else
			{
				printf("[sidecar] %s has no sidecar but the cmdline is a sidecar world — env-reboot to default\n", name);
				sidecar_mark_attempt("REVERSE");
				cfg_literal = "v=loglevel=4\n";
			}
		}
		else
		{
			sidecar_clear_attempt();
		}
	}

	if (cfg && sidecar_read_v(cfg, sidecar_v, sizeof(sidecar_v)) && sidecar_satisfied(sidecar_v))
	{
		printf("[sidecar] cfg %s: environment already satisfied (v=%s) — skipping env-reboot\n", cfg, sidecar_v);
		sidecar_clear_attempt();
		cfg = NULL;
	}
	else if (cfg && sidecar_read_v(cfg, sidecar_v, sizeof(sidecar_v)) && str_has_token(sidecar_v, "sidecar=1"))
	{
		if (sidecar_attempted(sidecar_v))
			printf("[sidecar] cfg %s: env-reboot for \"v=%s\" DID NOT TAKE — loading direct\n", cfg, sidecar_v);
		else if (!rbf_on_sd(name, sd_name, sizeof(sd_name)))
			printf("[sidecar] cfg %s: the core is not on the SD card — U-Boot cannot load it from there; direct load\n", cfg);
		else
		{
			printf("[sidecar] cfg %s: env-reboot into \"v=%s\"\n", cfg, sidecar_v);
			sidecar_mark_attempt(sidecar_v);
			cfg_literal = sidecar_env_text(sidecar_v);
			env_override = sd_name;
		}
		cfg = NULL;
	}
	if (cfg_literal)
	{
		const char *env_name = env_override ? env_override : name;
		const char *root = getRootDir();
		size_t rl = strlen(root);
		if (!env_override && !strncmp(env_name, root, rl) && env_name[rl] == '/') env_name += rl + 1;
		fpga_core_reset(1);
		make_env_literal(env_name, cfg_literal);
		fpga_bridges(0);
		reboot(0);                   /* does not return */
	}

	if (cfgp) *cfgp = cfg;
}
