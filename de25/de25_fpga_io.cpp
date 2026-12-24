/*
 * de25_fpga_io.cpp -- the DE25-Nano (Intel Agilex 5, aarch64 Linux) platform file of Main_MiSTer.
 * It is built INSTEAD of the root fpga_io.cpp (Makefile), which stays the Cyclone V one.
 *
 * Ruben Aparicio (@raparici), for Misterio-DE25. Written from a clean-room specification.
 * GPL-3.0, like the rest of Main_MiSTer.
 *
 * Credits:
 *  - Main_MiSTer (Alexey Melnikov and the MiSTer contributors): fpga_io.cpp. The gp_out / gp_in protocol, the
 *    SPI word transfers, the block functions, the core-id / buttons / LED / reset helpers and getappname()
 *    below are upstream's, over a new register accessor.
 *  - Retro25 (worstcasebc/Retro25, linux/main/de25/fpga_io.cpp, GPL-3.0-or-later): the shape of a DE25 core load
 *    through the kernel (stage the bitstream where a device-tree overlay's firmware-name resolves, set the
 *    firmware search path, re-create the configfs overlay directory, check "applied" / "operating"), the
 *    exec-in-place app_restart() under systemd, the guarded readlink() of getappname(), and the idea of keeping
 *    other threads off the bridge while the fabric is reprogrammed.
 *  - Ahmad (ahmadexp/MiSTer-DE25-Nano, GPL-3.0): patches 0004 ("use fpga-region configfs loader") and 0011
 *    ("keep DE25 core switch under systemd"), the same approach.
 *
 * What the board gives this file (spec section 1, from the BigMig-DE25 gateware de25_lw_regs.sv):
 *  - the lightweight HPS-to-FPGA bridge at physical 0x20000000; Main maps 0x20000 bytes of it through
 *    /dev/mem (a Device mapping: aligned 32-bit accesses only). In it, the mailbox block at +0x10100:
 *    +0 gp_out (read back as written; Main still keeps upstream's shadow), +4 gp_in (or the core magic
 *    {0x5CA623, type} while gp_out[31] = 0). Every access to the decoded page gets OKAY; an error response on
 *    this bridge would be an SError on the HPS. Unlike Retro25's bridge, a gp_out write is NOT held until the
 *    core took the value: only the acknowledged transfer fpga_spi() is known to be safe on every core.
 *  - core loading through configfs: /lib/firmware/de25-core.dtbo (target /fpga-region, firmware-name
 *    "de25-core.rbf"), the cores in /media/fat/cores/<name>.rbf. Main runs under mister.service
 *    (Type=simple, Restart=always): a Main that loads a core EXITS and systemd starts a fresh one, which
 *    initialises the core it finds in the fabric. de25_restart.h says how that Main learns what upstream
 *    would have put in its argv.
 *  - there is no FPGA-manager register block, no reset-manager warm/cold flag and no multiboot here.
 * A bridge access while the fabric is unconfigured or isolated can stall the whole SoC: nothing here polls the
 *    bridge beyond upstream's callers, and nothing touches it during a load.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <limits.h>
#include <dirent.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "fpga_io.h"
#include "file_io.h"
#include "input.h"
#include "osd.h"
#include "menu.h"
#include "shmem.h"
#include "offload.h"
#include "de25_restart.h"
#include "support/bigmig/emu68_loader.h"   // emu68_stop(): BigMig's JIT runs on an A76 and issues cycles into the fabric
#include "de25_fan.h"

/* ---- the lightweight bridge (spec 1.1) --------------------------------------------------------------- */

#define DE25_LW_BASE     0x20000000u   // physical base of the LW HPS-to-FPGA bridge
#define DE25_LW_SIZE     0x00020000u   // what Main maps (the decoded block page 0x10000 lies inside)
#define DE25_LW_GPO      0x00010100u   // mailbox gp_out
#define DE25_LW_GPI      0x00010104u   // mailbox gp_in

static volatile uint8_t *lw_base = 0;

/* 1 while the fabric is being replaced: the register accessors then leave the bridge alone, so a
   thread other than the loading one (the Share's disk LED, for one) cannot reach an isolated fabric. The
   gp_out shadow keeps being updated; gp_in reads "not initialised", as upstream reads an unconfigured FPGA. */
static volatile int lw_quiet = 0;

static inline volatile uint32_t *lw_reg(uint32_t offset)
{
	return (volatile uint32_t *)(lw_base + offset);
}

/* ---- the FPGA manager, the firmware loader and the core overlay (spec 1.4) -------------------------- */

#define DE25_CORE_DIR       "/media/fat/cores"
#define DE25_FW_DIR         "/lib/firmware"
#define DE25_FW_CORE        DE25_FW_DIR "/de25-core.rbf"     // where de25-core.dtbo's firmware-name resolves
#define DE25_FW_OVERLAY     DE25_FW_DIR "/de25-core.dtbo"
#define DE25_FW_PATH_PARAM  "/sys/module/firmware_class/parameters/path"
#define DE25_OVERLAYS       "/sys/kernel/config/device-tree/overlays"
#define DE25_OVERLAY_NAME   "core"
#define DE25_FPGA_STATE     "/sys/class/fpga_manager/fpga0/state"
#define DE25_LOAD_TIMEOUT_S 25

static void msleep(unsigned ms)
{
	struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
	while (nanosleep(&ts, &ts) && errno == EINTR) {}
}

/* The first line of a small text file, without its line end; "" when it cannot be read. */
static void read_line(const char *file, char *buf, int size)
{
	buf[0] = 0;
	FILE *fp = fopen(file, "r");
	if (!fp) return;
	if (fgets(buf, size, fp)) buf[strcspn(buf, "\r\n")] = 0;
	else buf[0] = 0;
	fclose(fp);
}

static int write_all(int fd, const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	while (len)
	{
		ssize_t n = write(fd, p, len);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

static int write_text(const char *file, const char *text)
{
	int fd = open(file, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	int res = write_all(fd, text, strlen(text));
	if (close(fd)) res = -1;
	return res;
}

/* Whole file into a heap buffer; NULL on any failure. */
static uint8_t *read_file(const char *file, size_t *size)
{
	int fd = open(file, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return NULL;
	struct stat st;
	uint8_t *buf = NULL;
	if (!fstat(fd, &st) && st.st_size > 0 && (buf = (uint8_t *)malloc((size_t)st.st_size)))
	{
		size_t got = 0;
		while (got < (size_t)st.st_size)
		{
			ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			got += (size_t)n;
		}
		if (got != (size_t)st.st_size) { free(buf); buf = NULL; }
		else *size = got;
	}
	close(fd);
	return buf;
}

/* Copy src over dst (truncated). 0 = done. */
static int copy_file(const char *src, const char *dst)
{
	size_t size = 0;
	uint8_t *data = read_file(src, &size);
	if (!data) { printf("DE25 load: cannot read %s (%s)\n", src, strerror(errno)); return -1; }
	int res = -1;
	int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0)
	{
		res = write_all(fd, data, size);
		if (close(fd)) res = -1;
	}
	if (res) printf("DE25 load: cannot write %s (%s)\n", dst, strerror(errno));
	free(data);
	return res;
}

/* Every overlay directory in configfs, removed. /usr/local/bin/de25-load-core does the same
   before each load, so an overlay left by any older loader -- whatever its name -- cannot keep a fabric
   region claimed. Errors are ignored: an absent or busy directory is reported by the apply that follows. */
static void remove_all_overlays()
{
	DIR *d = opendir(DE25_OVERLAYS);
	if (!d) return;
	struct dirent *de;
	while ((de = readdir(d)))
	{
		if (de->d_name[0] == '.') continue;
		char path[512];
		snprintf(path, sizeof(path), "%s/%s", DE25_OVERLAYS, de->d_name);
		rmdir(path);
	}
	closedir(d);
}

/* Apply a configfs overlay. 0 = applied, -1 = refused / error, -2 = timed out.
   The write of the overlay is what makes the kernel program the FPGA through the SDM, and a wedged SDM never
   returns from it. So the write is made by a child process; this process polls it against a deadline and keeps
   its own thread out of the blocking call. At the deadline the child is killed. */
static int apply_overlay(const char *dtbo_file, const char *name, int timeout_s)
{
	char dir[256], attr[300], status_file[300];
	snprintf(dir, sizeof(dir), "%s/%s", DE25_OVERLAYS, name);
	snprintf(attr, sizeof(attr), "%s/dtbo", dir);
	snprintf(status_file, sizeof(status_file), "%s/status", dir);

	size_t size = 0;
	uint8_t *dtbo = read_file(dtbo_file, &size);
	if (!dtbo)
	{
		printf("DE25 load: cannot read the overlay %s (%s)\n", dtbo_file, strerror(errno));
		return -1;
	}

	if (!access(dir, F_OK) && rmdir(dir)) printf("DE25 load: cannot remove %s (%s)\n", dir, strerror(errno));
	msleep(200);
	if (mkdir(dir, 0755) && errno != EEXIST)
	{
		printf("DE25 load: cannot create %s (%s)\n", dir, strerror(errno));
		free(dtbo);
		return -1;
	}

	fflush(stdout);
	fflush(stderr);
	pid_t child = fork();
	if (child < 0)
	{
		printf("DE25 load: fork failed (%s)\n", strerror(errno));
		free(dtbo);
		return -1;
	}

	if (!child)
	{
		/* only async-signal-safe calls in here: the parent has other threads */
		int fd = open(attr, O_WRONLY);
		if (fd < 0) _exit(2);
		int ok = !write_all(fd, dtbo, size);
		if (close(fd)) ok = 0;
		_exit(ok ? 0 : 1);
	}

	free(dtbo);

	int res = -2;
	int status = 0;
	for (int waited = 0; waited < timeout_s * 1000; waited += 100)
	{
		pid_t w = waitpid(child, &status, WNOHANG);
		if (w == child)
		{
			res = (WIFEXITED(status) && !WEXITSTATUS(status)) ? 0 : -1;
			break;
		}
		if (w < 0 && errno != EINTR)
		{
			res = -1;
			break;
		}
		msleep(100);
	}

	if (res == -2)
	{
		printf("DE25 load: the overlay write did not return in %d s -- killing it\n", timeout_s);
		kill(child, SIGKILL);
		int reaped = 0;
		for (int i = 0; i < 20 && !reaped; i++)
		{
			if (waitpid(child, &status, WNOHANG) == child) reaped = 1;
			else msleep(100);
		}
		if (!reaped) printf("DE25 load: the overlay writer (pid %d) is stuck in the kernel; left behind\n", (int)child);
		return -2;
	}

	if (res)
	{
		printf("DE25 load: the kernel refused the overlay (writer status 0x%X)\n", status);
		return -1;
	}

	char ostatus[64], state[64];
	read_line(status_file, ostatus, sizeof(ostatus));
	read_line(DE25_FPGA_STATE, state, sizeof(state));
	printf("DE25 load: overlay %s, fpga0 %s\n", ostatus[0] ? ostatus : "(no status)", state[0] ? state : "(no state)");
	if (strcmp(ostatus, "applied")) return -1;
	if (state[0] && strncmp(state, "operating", 9)) return -1;
	return 0;
}

/* The core name of a load request: the basename, cut at the first ".pr_part", else ".core",
   else ".rsu", else at the last '.' (bigmig.rbf -> bigmig). */
static void core_name_of(const char *name, char *core, size_t size)
{
	const char *base = strrchr(name, '/');
	base = base ? base + 1 : name;
	snprintf(core, size, "%s", base);

	static const char *marks[] = { ".pr_part", ".core", ".rsu" };
	for (unsigned i = 0; i < sizeof(marks) / sizeof(marks[0]); i++)
	{
		char *p = strstr(core, marks[i]);
		if (p) { *p = 0; return; }
	}
	char *dot = strrchr(core, '.');
	if (dot) *dot = 0;
}

int fpga_load_rbf(const char *name, const char *cfg, const char *xml)
{
	OsdDisable();                                                        // upstream's first statement
	if (!name) name = "menu.rbf";   // NULL = the menu core

	if (cfg && cfg[0])
		printf("fpga_load_rbf: a multiboot configuration (%s) is not supported on the DE25 -- ignored\n", cfg);

	printf("Loading RBF: %s\n", name);

	/* The path upstream ends fpga_load_rbf() with, app_restart(path, xml); here it travels to the
	   restart args of the next Main instead. These statements are upstream's. */
	static char path[1024];
	if (name[0] == '/') strcpy(path, name);
	else sprintf(path, "%s/%s", !strcasecmp(name, "menu.rbf") ? getStorageDir(0) : getRootDir(), name);
	const char *restart_path = !strcasecmp(name, "menu.rbf") ? "menu.rbf" : path;

	char core[256];
	core_name_of(name, core, sizeof(core));

	if (!strcmp(core, "menu") && access(DE25_CORE_DIR "/menu.rbf", R_OK))
	{
		char cur[256];
		read_line(DE25_CURRENT_CORE_FILE, cur, sizeof(cur));
		if (cur[0] && strcmp(cur, "menu"))
		{
			printf("fpga_load_rbf: no menu core on this card -- reloading the current core '%s'\n", cur);
			snprintf(core, sizeof(core), "%s", cur);
			restart_path = NULL;
		}
	}

	char src[512];
	snprintf(src, sizeof(src), "%s/%s.rbf", DE25_CORE_DIR, core);
	if (access(src, R_OK))                                               // no plain core, nothing else to try
	{
		printf("fpga_load_rbf: %s not found -- nothing loaded, Emu68 left running\n", src);
		char error[300];
		snprintf(error, sizeof(error), "%s\nNot Found", name);
		Info(error, 5000);
		return -1;
	}

	if (de25_load_dryrun(NULL))
	{
		fprintf(stderr, "fpga_load_rbf(DE25 plain): DRY RUN, would load %s -- fabric NOT touched; exiting for the Main restart a real load ends in\n", src);
		if (restart_path) de25_restart_args_write(restart_path, xml);
		sync();
		exit(0);
	}

	/* The plain core load, the only load path on this board. */
	printf("fpga_load_rbf: %s\n", src);
	fflush(stdout);
	if (copy_file(src, DE25_FW_CORE))                                    // 2: stage it where the overlay looks
	{
		Info("Core stage failed", 3000);
		return -1;
	}
	if (write_text(DE25_FW_PATH_PARAM, DE25_FW_DIR)) printf("fpga_load_rbf: cannot set the firmware search path (%s)\n", strerror(errno));
	sync();

	if (emu68_stop() < 0)
	{
		printf("fpga_load_rbf: Emu68 did NOT stop -- core load REFUSED (see /media/fat/emu68_boot.log)\n");
		Info("Emu68 did not stop:\nreboot to change core", 5000);
		return -1;
	}

	de25_fan_before_load();
	fpga_core_reset(1);                                                  // 4: hold the core across the swap
	lw_quiet = 1;                                                        // nothing touches the bridge from here
	remove_all_overlays();                                               // 5

	int rc = apply_overlay(DE25_FW_OVERLAY, DE25_OVERLAY_NAME, DE25_LOAD_TIMEOUT_S);   // 6
	if (rc == -1)
	{
		printf("fpga_load_rbf: overlay refused -- one retry in 500 ms\n");
		fflush(stdout);
		msleep(500);
		rc = apply_overlay(DE25_FW_OVERLAY, DE25_OVERLAY_NAME, DE25_LOAD_TIMEOUT_S);
	}

	if (rc)                                                              // 7
	{
		/* The fabric's state is unknown (unconfigured or still isolated): the core reset stays asserted and this
		   function makes no further bridge access. */
		printf("fpga_load_rbf: core load failed (overlay rc=%d)\n", rc);
		lw_quiet = 0;
		Info("Core load failed", 3000);
		return -1;
	}

	lw_quiet = 0;
	fpga_core_reset(0);                                                  // 8
	msleep(70);
	int id = fpga_core_id();
	if (id < 0)
	{
		printf("fpga_load_rbf: %s loaded but no handshake\n", core);
		Info("New core is in,\nbut does not answer", 3000);
		return -1;
	}

	printf("fpga_load_rbf: %s up (core 0x%02X) -- restarting Main for the core's full init\n", core, id);
	fflush(stdout);

	/* 9: the current-core file first, then the restart args: they carry that file's content as their
	   staleness stamp (de25_restart.h). */
	FILE *cf = fopen(DE25_CURRENT_CORE_FILE, "w");
	if (cf) { fprintf(cf, "%s\n", core); fclose(cf); }
	else printf("fpga_load_rbf: cannot write %s (%s)\n", DE25_CURRENT_CORE_FILE, strerror(errno));
	if (restart_path) de25_restart_args_write(restart_path, xml);

	Info("Loading core...", 1500);
	if (system("systemctl restart mister-fb.service")) printf("fpga_load_rbf: mister-fb restart failed\n");
	sync();
	msleep(150);
	exit(0);
}

/* ---- gp_out / gp_in, upstream's names --------------------------------------------------------------- */

/* Main never reads gp_out back from the bridge: what it last wrote is kept here. A store to the register that
   does not update it (fpga_gpo_writeN) is for the block loops, which put the remembered value back at the end. */
static uint32_t gp_out_last_written = 0;

static inline uint32_t fpga_gpo_read(void)
{
	return gp_out_last_written;
}

static inline void fpga_gpo_writeN(uint32_t value)
{
	*lw_reg(DE25_LW_GPO) = value;
}

static inline void fpga_gpo_write(uint32_t value)
{
	gp_out_last_written = value;
	if (!lw_quiet) fpga_gpo_writeN(value);
}

/* gp_in as a signed word: negative = the fabric does not answer (and while a load is in progress) */
static inline int fpga_gpi_read(void)
{
	if (lw_quiet) return (int)0x80000000u;
	return (int)*lw_reg(DE25_LW_GPI);
}

/* Word access to the mapped LW window only; outside it a write is ignored and a read returns 0. */
void fpga_core_write(uint32_t offset, uint32_t value)
{
	if (offset < DE25_LW_SIZE && !lw_quiet) *lw_reg(offset & ~3u) = value;
}

uint32_t fpga_core_read(uint32_t offset)
{
	if (offset < DE25_LW_SIZE && !lw_quiet) return *lw_reg(offset & ~3u);
	return 0;
}

int fpga_io_init()
{
	lw_base = (volatile uint8_t *)shmem_map(DE25_LW_BASE, DE25_LW_SIZE);
	if (!lw_base) return -1;

	fpga_gpo_write(0);
	return 0;
}

/* Upstream's, over the accessors above. */
int fpga_core_id()
{
	uint32_t gpo = (fpga_gpo_read() & 0x7FFFFFFF);
	fpga_gpo_write(gpo);
	uint32_t coretype = fpga_gpi_read();
	gpo |= 0x80000000;
	fpga_gpo_write(gpo);

	if ((coretype >> 8) != 0x5CA623) return -1;
	return coretype & 0xFF;
}

int fpga_get_fio_size()
{
	return (fpga_gpi_read() >> 16) & 1;
}

int fpga_get_io_version()
{
	return (fpga_gpi_read() >> 18) & 3;
}

void fpga_set_led(uint32_t on)
{
	uint32_t gpo = fpga_gpo_read();
	fpga_gpo_write(on ? gpo | 0x20000000 : gpo & ~0x20000000);
}

int fpga_get_buttons()
{
	fpga_gpo_write(fpga_gpo_read() | 0x80000000);
	int gpi = fpga_gpi_read();
	if (gpi < 0) gpi = 0; // FPGA is not in user mode. Ignore the data;
	return (gpi >> 29) & 3;
}

int fpga_get_io_type()
{
	fpga_gpo_write(fpga_gpo_read() | 0x80000000);
	return (fpga_gpi_read() >> 28) & 1;
}

int fpga_get_hdmi_int()
{
	return (fpga_gpi_read() >> 20) & 1;
}

/* Cold is ignored (no U-Boot reads upstream's warm/cold flag here). The next boot loads the card's
   default core (de25-core-load.service), or a BOOT-ONCE one. */
void reboot(int cold)
{
	emu68_stop();          // silent when no BigMig CPU was taken: the guest must not issue cycles into a core in reset
	fpga_core_reset(1);

	usleep(500000);

	sync();
	printf("reboot(%d): SoC reboot -- the next boot loads the card's default core (or a BOOT-ONCE one)\n", cold);
	fflush(stdout);
	sync();

	execl("/sbin/reboot", "reboot", (char *)NULL);

	/* still here: the reboot could not be asked for. Have systemd give us a fresh Main instead. */
	fprintf(stderr, "reboot: cannot run /sbin/reboot (%s) -- asking systemd for a Main restart\n", strerror(errno));
	if (system("setsid sh -c 'sleep 2; systemctl restart mister.service' >/dev/null 2>&1 < /dev/null &"))
		fprintf(stderr, "reboot: the Main restart could not be asked for either\n");
	while (1) sleep(1);
}

/* Upstream's, with Retro25's guards on the length and on a failed readlink(). */
char *getappname()
{
	static char dest[PATH_MAX];
	memset(dest, 0, sizeof(dest));

	char path[64];
	sprintf(path, "/proc/%d/exe", getpid());
	if (readlink(path, dest, PATH_MAX - 1) < 0) dest[0] = 0;

	return dest;
}

/* Upstream's prologue, then exec IN PLACE. Upstream double-forks here; under mister.service (Type=simple,
   KillMode=control-group) the cgroup -- the grandchild included -- is killed the moment the tracked PID exits,
   and Restart=always starts the default binary again. Same PID instead: argv carries path and xml exactly as
   upstream, and main() lets argv win over the recorded args (de25_restart.h). The one caller left on this port
   is `main=` in user_io_init(). */
void app_restart(const char *path, const char *xml, const char *exe)
{
	sync();
	emu68_stop();
	fpga_core_reset(1);

	input_switch(0);
	input_uinp_destroy();

	offload_stop();

	const char *appname = exe ? exe : getappname();
	printf("restarting to %s\n", appname);
	fflush(stdout);

	execl(appname, appname, path, xml, NULL);

	fprintf(stderr, "app_restart: cannot exec %s (%s) -- exiting for a Main restart, NOT rebooting\n", appname, strerror(errno));
	_exit(1);
}

void de25_main_restart(const char *path, const char *xml)
{
	sync();
	emu68_stop();
	fpga_core_reset(1);

	input_switch(0);
	input_uinp_destroy();

	offload_stop();

	if (path && path[0]) de25_restart_args_write(path, xml);
	else de25_restart_args_clear();

	fprintf(stderr, "de25_main_restart: exiting for a Main restart by systemd -- NO fabric load\n");
	sync();
	exit(0);
}

void fpga_core_reset(int reset)
{
	uint32_t gpo = fpga_gpo_read() & ~0xC0000000;
	fpga_gpo_write(reset ? gpo | 0x40000000 : gpo | 0x80000000);
}

/* There is no FPGA-manager register to ask; both forms answer "the core answers". */
int is_fpga_ready(int quick)
{
	(void)quick;
	return (fpga_gpi_read() >= 0);
}

#define SSPI_STROBE  (1<<17)
#define SSPI_ACK     SSPI_STROBE

void fpga_spi_en(uint32_t mask, uint32_t en)
{
	uint32_t gpo = fpga_gpo_read() | 0x80000000;
	fpga_gpo_write(en ? gpo | mask : gpo & ~mask);
}

void fpga_wait_to_reset()
{
	printf("FPGA is not ready. JTAG uploading?\n");
	printf("Waiting for FPGA to be ready...\n");

	fpga_core_reset(1);

	while (!is_fpga_ready(0))
	{
		sleep(1);
	}

	printf("FPGA is ready again -- exiting for a fresh Main (no reboot on the DE25)\n");
	fflush(stdout);
	sync();
	exit(0);
}

/* The acknowledged word transfer, upstream's. The one transfer known to be safe on every DE25 core. */
uint16_t fpga_spi(uint16_t word)
{
	uint32_t gpo = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE)) | word;

	fpga_gpo_write(gpo);
	fpga_gpo_write(gpo | SSPI_STROBE);

	int gpi;
	do
	{
		gpi = fpga_gpi_read();
		if (gpi < 0)
		{
			printf("GPI[31]==1. FPGA is uninitialized?\n");
			fpga_wait_to_reset();
			return 0;
		}
	} while (!(gpi & SSPI_ACK));

	fpga_gpo_write(gpo);

	do
	{
		gpi = fpga_gpi_read();
		if (gpi < 0)
		{
			printf("GPI[31]==1. FPGA is uninitialized?\n");
			fpga_wait_to_reset();
			return 0;
		}
	} while (gpi & SSPI_ACK);

	return (uint16_t)gpi;
}

uint16_t fpga_spi_fast(uint16_t word)
{
	uint32_t gpo = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE)) | word;
	fpga_gpo_write(gpo);
	fpga_gpo_write(gpo | SSPI_STROBE);
	fpga_gpo_write(gpo);
	return (uint16_t)fpga_gpi_read();
}

void fpga_spi_fast_block_write(const uint16_t *buf, uint32_t length)
{
	uint32_t gpoH = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));
	uint32_t gpo = gpoH;

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		gpo = gpoH | *buf++;
		fpga_gpo_writeN(gpo);
		fpga_gpo_writeN(gpo | SSPI_STROBE);
	}
	fpga_gpo_write(gpo);
}

void fpga_spi_fast_block_read(uint16_t *buf, uint32_t length)
{
	uint32_t gpo = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		fpga_gpo_writeN(gpo | SSPI_STROBE);
		fpga_gpo_writeN(gpo);
		*buf++ = (uint16_t)fpga_gpi_read();
	}
}

void fpga_spi_fast_block_write_8(const uint8_t *buf, uint32_t length)
{
	uint32_t gpoH = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));
	uint32_t gpo = gpoH;

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		gpo = gpoH | *buf++;
		fpga_gpo_writeN(gpo);
		fpga_gpo_writeN(gpo | SSPI_STROBE);
	}

	fpga_gpo_write(gpo);
}

void fpga_spi_fast_block_read_8(uint8_t *buf, uint32_t length)
{
	uint32_t gpo = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		fpga_gpo_writeN(gpo | SSPI_STROBE);
		fpga_gpo_writeN(gpo);
		*buf++ = (uint8_t)fpga_gpi_read();
	}
}

void fpga_spi_fast_block_write_be(const uint16_t *buf, uint32_t length)
{
	uint32_t gpoH = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));
	uint32_t gpo = gpoH;

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		uint16_t tmp = *buf++;
		tmp = (tmp << 8) | (tmp >> 8);
		gpo = gpoH | tmp;
		fpga_gpo_writeN(gpo);
		fpga_gpo_writeN(gpo | SSPI_STROBE);
	}
	fpga_gpo_write(gpo);
}

void fpga_spi_fast_block_read_be(uint16_t *buf, uint32_t length)
{
	uint32_t gpo = (fpga_gpo_read() & ~(0xFFFF | SSPI_STROBE));

	// should be optimized for speed by compiler automatically
	while (length--)
	{
		fpga_gpo_writeN(gpo | SSPI_STROBE);
		fpga_gpo_writeN(gpo);
		uint16_t tmp = (uint16_t)fpga_gpi_read();
		*buf++ = (tmp << 8) | (tmp >> 8);
	}
}
