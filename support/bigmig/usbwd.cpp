/*
    Copyright © 2026 Ruben Aparicio (@raparici)
    SPDX-License-Identifier: GPL-3.0-or-later
*/

/* BigMig: the USB / input watchdog. */

#include "usbwd.h"
#include "usbwd_logic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <linux/usbdevice_fs.h>

#ifndef USBDEVFS_RESET
#define USBDEVFS_RESET _IO('U', 20)
#endif
#ifndef EVIOCSCLOCKID
#define EVIOCSCLOCKID _IOW('E', 0xa0, int)
#endif

// usbwd_logic.h restates these so it compiles on the host; they must be the kernel's.
static_assert(USBWD_EV_SYN == EV_SYN && USBWD_EV_KEY == EV_KEY && USBWD_EV_REL == EV_REL &&
              USBWD_EV_ABS == EV_ABS && USBWD_EV_MSC == EV_MSC, "usbwd_logic.h EV_* differ from linux/input.h");

#define USBWD_SLOTS          32          // >= input.cpp NUMDEV (30)
#define USBWD_HB_NODES       2
#define USBWD_LADDERS        4
#define USBWD_HB_DRAIN_MS    10u
#define USBWD_STALL_MS       250u        // an input_test() gap this long is logged
#define USBWD_FLOOD_PER_WIN  20000u      // events in one second from one node: logged
#define USBWD_AGE_LOG_MS     250u        // an event read this late is logged
#define USBWD_STATUS_EVERY_MS  60000u
#define USBWD_SUMMARY_EVERY_MS (10u * 60u * 1000u)
#define USBWD_KLOG_N         24          // key events kept per device for the flight recorder
#define USBWD_SAMPLES        31          // 2-s USB samples kept (60 s)
#define USBWD_SAMPLE_PORTS   10
#define USBWD_KLINES         24          // kernel USB log lines kept
#define USBWD_ALOG           16          // watchdog actions kept
#define USBWD_OSLOG          24          // OSD key slot events kept

int usbwd_src = -1;

static uint32_t usbwd_now = 0;          // ms, CLOCK_MONOTONIC, refreshed once per tick

static uint32_t usbwd_clock_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static int usbwd_kmsg = -1;
static pthread_mutex_t usbwd_log_mx = PTHREAD_MUTEX_INITIALIZER;
static usbwd_ratelimit usbwd_rl;

static void usbwd_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void usbwd_log(const char *fmt, ...)
{
	char msg[440];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);

	uint32_t sup = 0;
	pthread_mutex_lock(&usbwd_log_mx);
	int ok = usbwd_rl_allow(&usbwd_rl, usbwd_clock_ms(), 8, 5000, &sup);
	pthread_mutex_unlock(&usbwd_log_mx);
	if (!ok) return;

	char line[512];
	int n = sup ? snprintf(line, sizeof(line), "<5>[usbwd] (%u earlier lines suppressed) %s\n", sup, msg)
	            : snprintf(line, sizeof(line), "<5>[usbwd] %s\n", msg);
	if (n > (int)sizeof(line) - 1) n = sizeof(line) - 1;
	printf("%s", line + 3);
	if (usbwd_kmsg >= 0) { ssize_t w = write(usbwd_kmsg, line, n); (void)w; }
}

static int usbwd_read_str(const char *path, char *buf, size_t sz)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) { if (sz) buf[0] = 0; return -1; }
	ssize_t n = read(fd, buf, sz - 1);
	close(fd);
	if (n < 0) n = 0;
	buf[n] = 0;
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
	return (int)n;
}

static long usbwd_read_num(const char *path, int base, long dflt)
{
	char b[32];
	if (usbwd_read_str(path, b, sizeof(b)) <= 0) return dflt;
	return strtol(b, NULL, base);
}

static long usbwd_dev_num(const char *port, const char *attr, int base, long dflt)
{
	char p[160];
	snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/%s", port, attr);
	return usbwd_read_num(p, base, dflt);
}

static int usbwd_write_str(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return -errno;
	ssize_t n = write(fd, val, strlen(val));
	int e = errno;
	close(fd);
	return (n == (ssize_t)strlen(val)) ? 0 : -e;
}

static int usbwd_port_of(const char *full, char *port, size_t portsz, uint16_t *vid, uint16_t *pid, int *cls)
{
	char cur[600];
	if (!full || !*full) return 0;
	snprintf(cur, sizeof(cur), "%s", full);
	if (access(cur, F_OK) != 0) return 0;
	for (int guard = 0; guard < 24; guard++)
	{
		const char *base = strrchr(cur, '/');
		base = base ? base + 1 : cur;
		if (!strncmp(base, "usb", 3)) return 0;       // root hub: the device is not below a port
		char f[700];
		snprintf(f, sizeof(f), "%s/idVendor", cur);
		if (usbwd_port_syntax_ok(base) && access(f, F_OK) == 0)
		{
			snprintf(port, portsz, "%s", base);
			if (vid) *vid = (uint16_t)usbwd_read_num(f, 16, 0);
			snprintf(f, sizeof(f), "%s/idProduct", cur);
			if (pid) *pid = (uint16_t)usbwd_read_num(f, 16, 0);
			snprintf(f, sizeof(f), "%s/bDeviceClass", cur);
			if (cls) *cls = (int)usbwd_read_num(f, 16, -1);
			return 1;
		}
		char *slash = strrchr(cur, '/');
		if (!slash || slash == cur) break;
		*slash = 0;
		if (strlen(cur) <= 4) break;
	}
	return 0;
}

static int usbwd_find_tt_hub(const char *dev, char *hub, size_t hubsz)
{
	usbwd_anc a[8];
	int n = 0;
	char cur[32], par[32];
	snprintf(cur, sizeof(cur), "%s", dev);
	while (n < 8 && usbwd_port_parent(cur, par, sizeof(par)))
	{
		memset(&a[n], 0, sizeof(a[n]));
		snprintf(a[n].port, sizeof(a[n].port), "%s", par);
		a[n].cls = (int)usbwd_dev_num(par, "bDeviceClass", 16, -1);
		a[n].speed_mbps = (int)usbwd_dev_num(par, "speed", 10, 0);
		n++;
		snprintf(cur, sizeof(cur), "%s", par);
	}
	int k = usbwd_pick_tt_hub(a, n);
	if (k < 0) return 0;
	snprintf(hub, hubsz, "%s", a[k].port);
	return 1;
}

static int usbwd_collect_ifaces(const char *hub, usbwd_iface *ifs, int max)
{
	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) return 0;
	int n = 0;
	struct dirent *de;
	while ((de = readdir(d)))
	{
		if (!strchr(de->d_name, ':') || !usbwd_port_under(de->d_name, hub)) continue;
		if (n >= max) { n = -1; break; }
		memset(&ifs[n], 0, sizeof(ifs[n]));
		snprintf(ifs[n].name, sizeof(ifs[n].name), "%s", de->d_name);
		char lnk[160], tgt[300];
		snprintf(lnk, sizeof(lnk), "/sys/bus/usb/devices/%s/driver", de->d_name);
		ssize_t k = readlink(lnk, tgt, sizeof(tgt) - 1);
		if (k > 0)
		{
			tgt[k] = 0;
			const char *b = strrchr(tgt, '/');
			snprintf(ifs[n].driver, sizeof(ifs[n].driver), "%s", b ? b + 1 : tgt);
		}
		n++;
	}
	closedir(d);
	return n;
}

// v3: the guard, evaluated on the live sysfs.  `why` gets the reason when it refuses.
static int usbwd_kvm_check(const char *hub, char *why, size_t whysz)
{
	static usbwd_iface ifs[64];            // only the recovery thread calls this, one job at a time
	int cls = (int)usbwd_dev_num(hub, "bDeviceClass", 16, -1);
	int n = usbwd_collect_ifaces(hub, ifs, 64);
	int bad = -1;
	int g = (n < 0) ? USBWD_KVM_TOO_BIG : usbwd_kvm_guard(hub, cls, ifs, n, &bad);
	if (g != USBWD_KVM_OK)
	{
		if (bad >= 0) snprintf(why, whysz, "%s: %s (driver %s)", usbwd_kvm_guard_name(g), ifs[bad].name, ifs[bad].driver);
		else snprintf(why, whysz, "%s", usbwd_kvm_guard_name(g));
	}
	return g;
}

static int usbwd_port_is_input(const char *port)
{
	if (!usbwd_port_syntax_ok(port)) return 0;
	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) return 0;
	char pre[40];
	snprintf(pre, sizeof(pre), "%s:", port);
	int input = 0, foreign = 0;
	struct dirent *de;
	while ((de = readdir(d)))
	{
		if (strncmp(de->d_name, pre, strlen(pre))) continue;
		char lnk[160], tgt[300], drv[64] = "";
		snprintf(lnk, sizeof(lnk), "/sys/bus/usb/devices/%s/driver", de->d_name);
		ssize_t k = readlink(lnk, tgt, sizeof(tgt) - 1);
		if (k > 0)
		{
			tgt[k] = 0;
			const char *b = strrchr(tgt, '/');
			snprintf(drv, sizeof(drv), "%s", b ? b + 1 : tgt);
		}
		if (!usbwd_kvm_driver_ok(drv) || !strcmp(drv, "hub")) foreign = 1;
		if (usbwd_kvm_driver_is_input(drv)) input++;
	}
	closedir(d);
	return input > 0 && !foreign;
}

static int usbwd_port_from_devpath(const char *devpath, char *port, size_t sz)
{
	if (!devpath || !*devpath) return 0;
	for (int bus = 1; bus <= 8; bus++)
	{
		char p[96];
		snprintf(p, sizeof(p), "/sys/bus/usb/devices/%d-%s", bus, devpath);
		if (access(p, F_OK) == 0) { snprintf(port, sz, "%d-%s", bus, devpath); return 1; }
	}
	return 0;
}

struct usbwd_keyev { uint32_t t; uint16_t code; int8_t value; uint8_t osd; };

struct usbwd_dev {
	uint8_t  used, mouse, clock_mono, ndown, nrecent;
	uint8_t  is_kbd, used_in_session, stuck_fired;             // v3
	int      fd;
	char     devname[32];
	char     name[64];
	char     port[32];
	uint16_t vid, pid, bustype;
	uint32_t win_start, ev_win, ev_last, ev_peak, ev_total;
	uint32_t last_ev;
	uint32_t age_win, age_last, age_peak;
	uint32_t osd_total, osd_dropped;
	uint32_t flood_log, age_log;
	usbwd_chatter ch;
	uint16_t down[8];
	uint16_t recent[6];
	// v3: the flight recorder's view of this node
	usbwd_keytrack kt;
	uint16_t cnt_real[60], cnt_rep[60];
	uint32_t cnt_sec[60];
};

struct usbwd_hbnode {
	int      fd;
	char     devname[32];
	char     name[64];
	char     port[32];
	uint16_t vid, pid;
	uint32_t last_drain;
	usbwd_hb hb;
	uint32_t kprev;
	uint16_t kgap[60];
	uint32_t kgap_sec[60];
};

struct usbwd_ladder_slot {
	char     port[32];
	uint16_t vid, pid;
	char     name[64];
	usbwd_ladder l;
};

static usbwd_dev          D[USBWD_SLOTS];
static usbwd_hbnode       HB[USBWD_HB_NODES];
static usbwd_ladder_slot  LAD[USBWD_LADDERS];
static usbwd_osdkey       OSDKEY;

static uint32_t t_boot, t_last_tick, gap_max, gap_last_minute_max, stalls, stall_log, t_status, t_summary;
static uint32_t drain_caps, drain_cap_max, drain_cap_log;
static uint32_t reopens_req_by_error, reopen_last;
static int      osd_was_visible, reopen_req;

static std::atomic<int> usbwd_busy(0);

// ---- v3 state ----------------------------------------------------------------------------------
enum { TRIG_NONE = 0, TRIG_MANUAL, TRIG_CANARY, TRIG_KRESET, TRIG_KRESUBMIT, TRIG_KIRQ, TRIG_STUCK, TRIG_OSDPATH, TRIG_WIGGLE };
static const char *usbwd_trig_name(int t)
{
	static const char *n[] = { "none", "manual", "canary (streaming pad silent)", "kernel: repeated device resets",
	                           "kernel: can't resubmit intr, no bandwidth", "kernel: input irq status burst",
	                           "stuck key", "the OSD loses keyboard presses", "OSD keyboard silent while the mouse moves" };
	return (t >= 0 && t <= TRIG_WIGGLE) ? n[t] : "?";
}

struct usbwd_pending {
	uint8_t  active, automatic, device_only, held_logged;
	int      trigger;
	char     victim[32];     // the device that failed ("" = unknown)
	char     target[32];     // the hub to reset -- or the device itself when device_only
	uint16_t vid, pid;       // the victim's, for a device-only reset
	uint32_t since;
	char     why[200];
};
static usbwd_pending PEND;
static usbwd_kvm_rl  KVMRL;
static usbwd_kerr    KERR;
static usbwd_osdpath OSDPATH;
static usbwd_strace  STRACE;         // (5d) every write into the OSD key slot, and each press's outcome
static usbwd_lossdet LOSSD;          // (5d) keyboard presses lost -> reopen -> kvm, and the verdict
static uint32_t      cur_kt;         // kernel ms of the event being processed (0 = none)
static int           cur_kt_slot = -1;
static char          ld_victim[32];  // the USB port of the keyboard whose presses were lost last
static void usbwd_st_classes(int max, uint32_t cls[6], uint32_t *lost, uint32_t *delivered);
static int  usbwd_request_kvm(int trigger, const char *victim, int automatic, const char *why);
static usbwd_presence MOUSE;
static uint32_t kvm_actions, kvm_refusals, rl_log, our_until, osd_session_start;
static char     our_port[32];
static uint8_t  wiggle_fired;
static int      usbwd_kmsg_rd = -1;
static uint32_t kmsg_last_drain;
static uint32_t trig_last;
static char     last_kbd_port[32];     // the USB keyboard that produced the last real key event
static char     watch_port[32];        // after an action for a keyboard trigger: the keyboard to watch
static uint32_t watch_since;
static int      watch_trigger;

// the worker's last result, handed to the main thread (action log) under usbwd_log_mx
static char job_result[200];
static int  job_result_seq, job_result_seen;

#define usbwd_action_log(...) do { } while (0)

static usbwd_ladder_slot *usbwd_ladder_for(const char *port, uint16_t vid, uint16_t pid, const char *name)
{
	int freei = -1;
	for (int k = 0; k < USBWD_LADDERS; k++)
	{
		if (LAD[k].port[0] && !strcmp(LAD[k].port, port)) return &LAD[k];
		if (!LAD[k].port[0] && freei < 0) freei = k;
	}
	if (freei < 0) freei = 0;                          // 4 streaming devices at once: recycle
	memset(&LAD[freei], 0, sizeof(LAD[freei]));
	snprintf(LAD[freei].port, sizeof(LAD[freei].port), "%s", port);
	LAD[freei].vid = vid; LAD[freei].pid = pid;
	snprintf(LAD[freei].name, sizeof(LAD[freei].name), "%s", name);
	return &LAD[freei];
}

struct usbwd_job {
	int      act;
	int      automatic;
	uint16_t vid, pid;
	char     port[32];
	char     victim[32];     // v3, KVM only: the device that failed ("" = unknown)
	char     why[200];
};

static void usbwd_job_result(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void usbwd_job_result(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	pthread_mutex_lock(&usbwd_log_mx);
	vsnprintf(job_result, sizeof(job_result), fmt, ap);
	job_result_seq++;
	pthread_mutex_unlock(&usbwd_log_mx);
	va_end(ap);
}

static void usbwd_do_rebind(const usbwd_job *j)
{
	DIR *d = opendir("/sys/bus/usb/devices");
	if (!d) { usbwd_log("rebind %s: cannot list /sys/bus/usb/devices", j->port); return; }
	char pre[40];
	snprintf(pre, sizeof(pre), "%s:", j->port);
	int n = 0;
	struct dirent *de;
	while ((de = readdir(d)))
	{
		if (strncmp(de->d_name, pre, strlen(pre))) continue;
		char lnk[300], tgt[300];
		snprintf(lnk, sizeof(lnk), "/sys/bus/usb/devices/%s/driver", de->d_name);
		ssize_t k = readlink(lnk, tgt, sizeof(tgt) - 1);
		if (k <= 0) continue;
		tgt[k] = 0;
		const char *drv = strrchr(tgt, '/');
		if (!drv || strcmp(drv + 1, "usbhid")) continue;   // only the HID interfaces (a DS4 also
		                                                   // carries snd-usb-audio: leave it)
		int u = usbwd_write_str("/sys/bus/usb/drivers/usbhid/unbind", de->d_name);
		usleep(200000);
		int b = usbwd_write_str("/sys/bus/usb/drivers/usbhid/bind", de->d_name);
		usbwd_log("rebind %s: usbhid unbind=%s bind=%s", de->d_name,
			u ? strerror(-u) : "ok", b ? strerror(-b) : "ok");
		n++;
	}
	closedir(d);
	if (!n) usbwd_log("rebind %s: no usbhid interface found", j->port);
	usbwd_job_result("rebind %s: %d HID interface(s)", j->port, n);
}

static void usbwd_do_reset(const usbwd_job *j)
{
	long bus = usbwd_dev_num(j->port, "busnum", 10, -1);
	long dev = usbwd_dev_num(j->port, "devnum", 10, -1);
	if (bus < 0 || dev < 0) { usbwd_log("reset %s: no busnum/devnum", j->port); usbwd_job_result("reset %s: gone", j->port); return; }
	char node[48];
	snprintf(node, sizeof(node), "/dev/bus/usb/%03ld/%03ld", bus, dev);
	int fd = open(node, O_WRONLY | O_CLOEXEC);
	if (fd < 0) { usbwd_log("reset %s: open %s: %s", j->port, node, strerror(errno)); usbwd_job_result("reset %s: open failed", j->port); return; }
	int r = ioctl(fd, USBDEVFS_RESET, 0);
	int e = errno;
	close(fd);
	usbwd_log("reset %s: USBDEVFS_RESET %s -> %s", j->port, node, r < 0 ? strerror(e) : "ok");
	usbwd_job_result("reset %s: %s", j->port, r < 0 ? strerror(e) : "ok");
}

static void usbwd_do_reauth(const usbwd_job *j)
{
	char p[80];
	snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/authorized", j->port);
	int a = usbwd_write_str(p, "0");
	usleep(1000000);
	int b = usbwd_write_str(p, "1");
	usbwd_log("reauth %s: authorized 0=%s, 1=%s", j->port, a ? strerror(-a) : "ok", b ? strerror(-b) : "ok");
	usbwd_job_result("reauth %s: %s/%s", j->port, a ? strerror(-a) : "ok", b ? strerror(-b) : "ok");
}

static void usbwd_do_kvm(const usbwd_job *j)
{
	char why[160] = "";
	int g = usbwd_kvm_check(j->port, why, sizeof(why));
	if (g != USBWD_KVM_OK)
	{
		int vcls = j->victim[0] ? (int)usbwd_dev_num(j->victim, "bDeviceClass", 16, -1) : -1;
		if (j->victim[0] && vcls != 0x09 && usbwd_port_is_input(j->victim))
		{
			usbwd_log("kvm %s REFUSED: %s -- resetting only the failed device %s instead", j->port, why, j->victim);
			usbwd_job d = *j;
			snprintf(d.port, sizeof(d.port), "%s", j->victim);
			usbwd_do_reset(&d);
			usbwd_job_result("kvm %s REFUSED (%s); device %s reset instead", j->port, why, j->victim);
			return;
		}
		usbwd_log("kvm %s REFUSED: %s -- nothing done (a KVM switch would drop that too; do it by hand if intended)", j->port, why);
		usbwd_job_result("kvm %s REFUSED: %s", j->port, why);
		return;
	}
	long bus = usbwd_dev_num(j->port, "busnum", 10, -1);
	long dev = usbwd_dev_num(j->port, "devnum", 10, -1);
	int r = -1, e = ENODEV;
	char node[48] = "";
	if (bus >= 0 && dev >= 0)
	{
		snprintf(node, sizeof(node), "/dev/bus/usb/%03ld/%03ld", bus, dev);
		int fd = open(node, O_RDWR | O_CLOEXEC);
		if (fd >= 0)
		{
			r = ioctl(fd, USBDEVFS_RESET, 0);
			e = errno;
			close(fd);
		}
		else e = errno;
	}
	if (r == 0)
	{
		usbwd_log("kvm %s: USBDEVFS_RESET ok -- the hub and every device behind it are being re-enumerated "
			"(what switching the KVM does)", j->port);
		usbwd_job_result("kvm %s: hub reset ok", j->port);
		return;
	}
	char p[80];
	snprintf(p, sizeof(p), "/sys/bus/usb/devices/%s/authorized", j->port);
	int a = usbwd_write_str(p, "0");
	usleep(1000000);
	int b = usbwd_write_str(p, "1");
	usbwd_log("kvm %s: USBDEVFS_RESET %s failed (%s); authorized 0=%s, 1=%s instead (a logical unplug/replug of the hub)",
		j->port, node[0] ? node : "(no node)", strerror(e), a ? strerror(-a) : "ok", b ? strerror(-b) : "ok");
	usbwd_job_result("kvm %s: reset failed (%s), reauth %s/%s", j->port, strerror(e), a ? strerror(-a) : "ok", b ? strerror(-b) : "ok");
}

static void *usbwd_worker(void *arg)
{
	usbwd_job j = *(usbwd_job *)arg;
	free(arg);

	char dev[80], f[120];
	snprintf(dev, sizeof(dev), "/sys/bus/usb/devices/%s", j.port);
	if (access(dev, F_OK) != 0)
	{
		usbwd_log("%s %s: no such USB device (gone?) -- nothing done", usbwd_action_name(j.act), j.port);
		usbwd_job_result("%s %s: gone", usbwd_action_name(j.act), j.port);
		usbwd_busy = 0;
		return NULL;
	}
	snprintf(f, sizeof(f), "%s/bDeviceClass", dev);
	int cls = (int)usbwd_read_num(f, 16, -1);
	snprintf(f, sizeof(f), "%s/idVendor", dev);
	uint16_t v = (uint16_t)usbwd_read_num(f, 16, 0);
	snprintf(f, sizeof(f), "%s/idProduct", dev);
	uint16_t p = (uint16_t)usbwd_read_num(f, 16, 0);

	if (j.act != USBWD_ACT_KVM && j.automatic && !usbwd_auto_target_ok(j.port, cls, v, p, j.vid, j.pid))
	{
		usbwd_log("%s %s REFUSED: automatic recovery never touches a hub, a root hub or a device "
			"that is not %04x:%04x (found class %02x, %04x:%04x)", usbwd_action_name(j.act), j.port,
			j.vid, j.pid, cls & 0xff, v, p);
		usbwd_job_result("%s %s REFUSED (aim)", usbwd_action_name(j.act), j.port);
		usbwd_busy = 0;
		return NULL;
	}

	usbwd_log("%s %s (%04x:%04x%s) -- %s", usbwd_action_name(j.act), j.port, v, p,
		cls == 9 ? ", a HUB: every device behind it re-enumerates" : "", j.why);
	switch (j.act)
	{
	case USBWD_ACT_REBIND: usbwd_do_rebind(&j); break;
	case USBWD_ACT_RESET:  usbwd_do_reset(&j);  break;
	case USBWD_ACT_REAUTH: usbwd_do_reauth(&j); break;
	case USBWD_ACT_KVM:    usbwd_do_kvm(&j);    break;
	default: break;
	}
	usbwd_busy = 0;
	return NULL;
}

static int usbwd_spawn(int act, int automatic, const char *port, uint16_t vid, uint16_t pid, const char *why,
                       const char *victim = "")
{
	int expected = 0;
	if (!usbwd_busy.compare_exchange_strong(expected, 1)) return 0;
	usbwd_job *j = (usbwd_job *)calloc(1, sizeof(usbwd_job));
	if (!j) { usbwd_busy = 0; return 0; }
	j->act = act; j->automatic = automatic; j->vid = vid; j->pid = pid;
	snprintf(j->port, sizeof(j->port), "%s", port);
	snprintf(j->victim, sizeof(j->victim), "%s", victim ? victim : "");
	snprintf(j->why, sizeof(j->why), "%s", why);

	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
	struct sched_param sp;
	memset(&sp, 0, sizeof(sp));
	pthread_attr_setschedparam(&attr, &sp);
	pthread_t t;
	int e = pthread_create(&t, &attr, usbwd_worker, j);
	pthread_attr_destroy(&attr);
	if (e) { free(j); usbwd_busy = 0; usbwd_log("cannot start the recovery thread: %s", strerror(e)); return 0; }
	return 1;
}

#define usbwd_write_status(why)    do { } while (0)
#define usbwd_flight_dump(reason)  do { } while (0)
#define usbwd_flight_maybe(reason) do { } while (0)

void usbwd_init(void)
{
	static int done = 0;
	if (done) return;
	done = 1;
	memset(D, 0, sizeof(D));
	for (int k = 0; k < USBWD_HB_NODES; k++) { memset(&HB[k], 0, sizeof(HB[k])); HB[k].fd = -1; }
	usbwd_kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC | O_NONBLOCK);
	usbwd_kmsg_rd = open("/dev/kmsg", O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (usbwd_kmsg_rd >= 0) lseek(usbwd_kmsg_rd, 0, SEEK_END);
	t_boot = t_last_tick = t_status = t_summary = usbwd_now = usbwd_clock_ms();
	usbwd_log("input watchdog v3 armed: KVM action (reset of the keyboard's hub = what switching the USB KVM does) on "
		"a silent pad, kernel USB errors, a stuck key, the OSD losing keyboard presses (traced press by press: reopen, then "
		"kvm), or keyboard silent in the OSD while the mouse moves");
}

void usbwd_devices_closed(void)
{
	int any = 0;
	for (int i = 0; i < USBWD_SLOTS; i++) if (D[i].used && D[i].port[0]) any = 1;
	if (any) usbwd_flight_maybe("input devices closed (a hotplug -- e.g. the KVM switched -- or a reopen)");
	for (int i = 0; i < USBWD_SLOTS; i++) D[i].used = 0;
	for (int k = 0; k < USBWD_HB_NODES; k++)
	{
		if (HB[k].fd >= 0) close(HB[k].fd);
		HB[k].fd = -1;
	}
}

// v3: an evdev node with letter keys, space and enter is a keyboard
static int usbwd_is_keyboard_fd(int fd)
{
	unsigned char kb[(KEY_MAX + 7) / 8];
	memset(kb, 0, sizeof(kb));
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(kb)), kb) < 0) return 0;
#define USBWD_TB(k) (kb[(k) / 8] & (1 << ((k) % 8)))
	return USBWD_TB(KEY_A) && USBWD_TB(KEY_Z) && USBWD_TB(KEY_SPACE) && USBWD_TB(KEY_ENTER);
#undef USBWD_TB
}

void usbwd_device_opened(int slot, int fd, const char *devname, const char *name, const char *sysfs,
                         uint16_t vid, uint16_t pid, uint16_t bustype, int is_mouse)
{
	if (slot < 0 || slot >= USBWD_SLOTS || fd < 0) return;
	usbwd_dev *d = &D[slot];
	memset(d, 0, sizeof(*d));
	d->used = 1; d->fd = fd; d->mouse = is_mouse ? 1 : 0;
	d->vid = vid; d->pid = pid; d->bustype = bustype;
	snprintf(d->devname, sizeof(d->devname), "%s", devname ? devname : "");
	snprintf(d->name, sizeof(d->name), "%s", name ? name : "");
	d->win_start = usbwd_now;
	usbwd_chatter_reset(&d->ch, usbwd_now);
	usbwd_kt_reset(&d->kt, usbwd_now);
	if (sysfs && sysfs[0])
	{
		char full[600];
		snprintf(full, sizeof(full), "/sys%s", sysfs);
		usbwd_port_of(full, d->port, sizeof(d->port), NULL, NULL, NULL);
	}
	if (!is_mouse)
	{
		int clk = CLOCK_MONOTONIC;
		d->clock_mono = ioctl(fd, EVIOCSCLOCKID, &clk) == 0;
		d->is_kbd = (uint8_t)usbwd_is_keyboard_fd(fd);
	}
}

void usbwd_heartbeat_candidate(const char *devname, const char *name, uint16_t vid, uint16_t pid, uint16_t bustype)
{
	if (bustype != BUS_USB || !devname) return;
	int k;
	for (k = 0; k < USBWD_HB_NODES && HB[k].fd >= 0; k++) {}
	if (k >= USBWD_HB_NODES) return;
	const char *base = strrchr(devname, '/');
	base = base ? base + 1 : devname;
	char lnk[128], full[PATH_MAX];
	snprintf(lnk, sizeof(lnk), "/sys/class/input/%s/device", base);
	if (!realpath(lnk, full)) return;
	char port[32] = "";
	uint16_t uv = 0, up = 0;
	int cls = -1;
	if (!usbwd_port_of(full, port, sizeof(port), &uv, &up, &cls)) return;
	int fd = open(devname, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	int clk = CLOCK_MONOTONIC;                           // v3: comparable with the keyboard's stamps
	if (ioctl(fd, EVIOCSCLOCKID, &clk) < 0) { /* realtime stamps: gaps are still valid */ }
	usbwd_hbnode *h = &HB[k];
	memset(h, 0, sizeof(*h));
	h->fd = fd; h->vid = vid; h->pid = pid;
	snprintf(h->devname, sizeof(h->devname), "%s", devname);
	snprintf(h->name, sizeof(h->name), "%s", name ? name : "");
	snprintf(h->port, sizeof(h->port), "%s", port);
	h->last_drain = usbwd_now;
	usbwd_hb_reset(&h->hb, usbwd_now);
	usbwd_ladder_for(port, vid, pid, h->name);
}

static void usbwd_dev_account(usbwd_dev *d, uint32_t now)
{
	uint32_t n = usbwd_windows_ended(&d->win_start, now);
	if (!n) return;
	if (d->ev_win > d->ev_peak) d->ev_peak = d->ev_win;
	if (d->ev_win >= USBWD_FLOOD_PER_WIN && now - d->flood_log > 30000)
	{
		d->flood_log = now;
		usbwd_log("flood: %s (%s, port %s) sent %u events in one second", d->name, d->devname,
			d->port[0] ? d->port : "-", d->ev_win);
	}
	d->ev_last = (n == 1) ? d->ev_win : 0;
	d->age_last = d->age_win;
	d->ev_win = 0; d->age_win = 0;
}

// v3: per-second counts for the flight recorder
static void usbwd_count_sec(usbwd_dev *d, uint32_t now, int real)
{
	uint32_t s = now / 1000u;
	int ix = s % 60;
	if (d->cnt_sec[ix] != s) { d->cnt_sec[ix] = s; d->cnt_real[ix] = 0; d->cnt_rep[ix] = 0; }
	if (real) { if (d->cnt_real[ix] < 0xffff) d->cnt_real[ix]++; }
	else if (d->cnt_rep[ix] < 0xffff) d->cnt_rep[ix]++;
}

void usbwd_event(int slot, const struct input_event *ev)
{
	if (slot < 0 || slot >= USBWD_SLOTS || !D[slot].used) return;
	usbwd_dev *d = &D[slot];
	uint32_t now = usbwd_now;
	usbwd_dev_account(d, now);
	d->ev_win++; d->ev_total++; d->last_ev = now;
	cur_kt = 0; cur_kt_slot = slot;
	if (d->clock_mono && ev)
	{
		uint32_t evms = (uint32_t)((uint64_t)ev->input_event_sec * 1000u + (uint64_t)ev->input_event_usec / 1000u);
		cur_kt = evms ? evms : 1;
		int32_t age = (int32_t)(now - evms);
		if (age > 0)
		{
			if ((uint32_t)age > d->age_win) d->age_win = age;
			if ((uint32_t)age > d->age_peak) d->age_peak = age;
			if ((uint32_t)age >= USBWD_AGE_LOG_MS && now - d->age_log > 30000)
			{
				d->age_log = now;
				usbwd_log("late input: an event from %s (%s) waited %d ms in the kernel before the Main read it",
					d->name, d->devname, age);
			}
		}
	}
	if (!ev) return;

	int real = usbwd_kt_note(&d->kt, ev->type, ev->code, ev->value, now);
	if (ev->type != EV_SYN) usbwd_count_sec(d, now, real);
	if (ev->type == EV_REL) usbwd_presence_note(&MOUSE, now);   // an evdev mouse moving
	if (ev->type == EV_KEY && ev->value != 2)
	{
		if (d->is_kbd)
		{
			if (d->port[0]) snprintf(last_kbd_port, sizeof(last_kbd_port), "%s", d->port);
			if (osd_was_visible) d->used_in_session = 1;
		}
	}
}

void usbwd_mouse_packet(int slot)
{
	if (slot < 0 || slot >= USBWD_SLOTS || !D[slot].used) return;
	usbwd_dev *d = &D[slot];
	usbwd_dev_account(d, usbwd_now);
	d->ev_win++; d->ev_total++; d->last_ev = usbwd_now;
	usbwd_count_sec(d, usbwd_now, 1);
	d->kt.seen_real = 1; d->kt.last_real = usbwd_now;
	usbwd_presence_note(&MOUSE, usbwd_now);
}

static int usbwd_down_find(usbwd_dev *d, uint16_t code)
{
	for (int k = 0; k < d->ndown; k++) if (d->down[k] == code) return k;
	return -1;
}

static void usbwd_chatter_events(usbwd_dev *d, int ev)
{
	if (ev & USBWD_CH_QUARANTINE)
	{
		char codes[48] = "";
		for (int k = 0; k < d->nrecent; k++)
		{
			char c[8];
			snprintf(c, sizeof(c), "%s%u", k ? "," : "", d->recent[k]);
			strncat(codes, c, sizeof(codes) - strlen(codes) - 1);
		}
		usbwd_log("chatter: %s (%s, port %s) sent %u OSD key transitions in the last second (peak %u/s; recent key codes %s) "
			"-- the OSD has ONE key slot with a 20 ms debounce, so this starves every other device. "
			"Its OSD input is QUARANTINED until it is quiet for %u s; the core still receives it",
			d->name, d->devname, d->port[0] ? d->port : "-", d->ch.last_count, d->ch.peak, codes,
			USBWD_CHATTER_QUIET_WINDOWS);
		usbwd_write_status("chatter");
	}
	if (ev & USBWD_CH_RELEASE)
		usbwd_log("chatter: %s (%s) quiet again -- OSD quarantine lifted (%u OSD events dropped)", d->name, d->devname, d->osd_dropped);
}

int usbwd_osd_filter(uint16_t code, int value)
{
	int slot = usbwd_src;
	if (slot < 0 || slot >= USBWD_SLOTS || !D[slot].used) return 0;   // unattributed: never dropped
	usbwd_dev *d = &D[slot];
	int ev = usbwd_chatter_note(&d->ch, usbwd_now);
	d->osd_total++;
	if (d->nrecent < 6) d->recent[d->nrecent++] = code;
	else { memmove(d->recent, d->recent + 1, 5 * sizeof(uint16_t)); d->recent[5] = code; }
	if (ev) usbwd_chatter_events(d, ev);

	int k = usbwd_down_find(d, code);
	if (!d->ch.quarantined)
	{
		if (value && k < 0 && d->ndown < 8) d->down[d->ndown++] = code;
		if (!value && k >= 0) d->down[k] = d->down[--d->ndown];
		return 0;
	}
	// quarantined: deliver only the release of a press that got through before, so nothing sticks
	if (!value && k >= 0) { d->down[k] = d->down[--d->ndown]; return 0; }
	d->osd_dropped++;
	return 1;
}

void usbwd_error_revent(int slot, int revents)
{
	const char *nm = (slot >= 0 && slot < USBWD_SLOTS && D[slot].used) ? D[slot].name : "?";
	const char *dn = (slot >= 0 && slot < USBWD_SLOTS && D[slot].used) ? D[slot].devname : "?";
	usbwd_flight_maybe("an input device vanished (the KVM switched away, an unplug, or a reset)");
	usbwd_log("error revent 0x%x on %s (%s): the device is gone (evdev asserts POLLERR/POLLHUP only then) "
		"-- fd closed, devices re-probed", (unsigned)revents & 0xffff, nm, dn);
	if (slot >= 0 && slot < USBWD_SLOTS) D[slot].used = 0;
	if (usbwd_now - reopen_last >= 250) { reopen_req = 1; reopens_req_by_error++; }
}

void usbwd_drain_capped(int iterations)
{
	drain_caps++;
	if ((uint32_t)iterations > drain_cap_max) drain_cap_max = iterations;
	if (usbwd_now - drain_cap_log > 30000)
	{
		drain_cap_log = usbwd_now;
		usbwd_log("input drain capped at %d iterations (a device is flooding events; the UI got its turn "
			"instead of waiting for the flood to pause)", iterations);
	}
}

#define usbwd_oslog_push(kind, code, now) do { } while (0)

static void usbwd_ld_feed(usbwd_stjudge j, uint32_t now);

void usbwd_osdkey_set(uint32_t c)
{
	uint32_t now = usbwd_clock_ms();
	usbwd_osdkey_note_set(&OSDKEY, c, now);
	usbwd_oslog_push('S', c, now);
	int slot = usbwd_src;
	const usbwd_dev *d = (slot >= 0 && slot < USBWD_SLOTS && D[slot].used) ? &D[slot] : 0;
	const char *base = d ? strrchr(d->devname, '/') : 0;
	usbwd_stjudge j = usbwd_st_set(&STRACE, c, d ? (base ? base + 1 : d->devname) : "-", d ? d->port : "", d ? d->is_kbd : 0,
		(d && cur_kt_slot == slot) ? cur_kt : 0, now);
	usbwd_ld_feed(j, now);
}

// v3: a USB keyboard (on `port`, or any when NULL) produced a real event after `t`
static int usbwd_kbd_real_since(const char *port, uint32_t t)
{
	for (int i = 0; i < USBWD_SLOTS; i++)
	{
		const usbwd_dev *d = &D[i];
		if (!d->used || !d->is_kbd || !d->port[0] || (port && strcmp(d->port, port))) continue;
		if (d->kt.seen_real && (int32_t)(d->kt.last_real - t) > 0) return 1;
	}
	return 0;
}

void usbwd_osdkey_got(uint32_t c)
{
	uint32_t now = usbwd_clock_ms();
	usbwd_osdpath_delivered(&OSDPATH, now);       // v3: the menu consumed a key (any source)
	usbwd_stjudge j = usbwd_st_got(&STRACE, c, now);
	int kbd = j.judged && j.kbd;                  // ...and it was a keyboard's press
	usbwd_oslog_push(kbd ? 'K' : 'G', c, now);
	usbwd_ld_feed(j, now);
	// v3: after a stuck-key or silent-keyboard action, the first keyboard key the menu takes = fixed
	if (kbd && watch_port[0] && usbwd_kbd_real_since(watch_port, watch_since))
	{
		usbwd_log("after the action for '%s': the keyboard on %s reaches the menu again (%u s later) -- fixed by it",
			usbwd_trig_name(watch_trigger), watch_port, (now - watch_since) / 1000u);
		usbwd_action_log("keyboard %s reaches the menu again %u s after the action (%s)", watch_port, (now - watch_since) / 1000u,
			usbwd_trig_name(watch_trigger));
		watch_port[0] = 0;
	}
	if (!OSDKEY.pending || c != OSDKEY.pending) return;
	usbwd_osdkey_note_got(&OSDKEY, c, now);
}

static void usbwd_st_classes(int max, uint32_t cls[6], uint32_t *lost, uint32_t *delivered)
{
	memset(cls, 0, 6 * sizeof(uint32_t));
	*lost = 0; *delivered = 0;
	uint32_t first = STRACE.seq > (uint32_t)max ? STRACE.seq - (uint32_t)max + 1 : 1;
	for (uint32_t q = first; q && q <= STRACE.seq; q++)
	{
		usbwd_strec *r = usbwd_st_rec(&STRACE, q);
		if (!r || !r->kbd) continue;
		if (r->outcome == USBWD_ST_DELIVERED) (*delivered)++;
		if (!usbwd_st_is_lost(r->outcome)) continue;
		(*lost)++;
		int k = usbwd_st_class(r, r->by ? usbwd_st_rec(&STRACE, r->by) : 0);
		if (k >= 0 && k < 6) cls[k]++;
	}
}

static void usbwd_ld_feed(usbwd_stjudge j, uint32_t now)
{
	if (!j.judged || !j.kbd) return;                   // the detector judges KEYBOARD presses only
	int lost = usbwd_st_is_lost(j.outcome);
	if (lost)
	{
		usbwd_strec *r = usbwd_st_rec(&STRACE, j.seq);
		if (r && r->port[0]) snprintf(ld_victim, sizeof(ld_victim), "%s", r->port);
	}
	int a = usbwd_ld_note(&LOSSD, lost, now);
	if (a == USBWD_LD_NONE) return;
	uint32_t cls[6], nl, nd;
	usbwd_st_classes(32, cls, &nl, &nd);
	char c[200];
	snprintf(c, sizeof(c), "last 32 writes: keyboard presses %u lost / %u delivered; lost because BELOW %u, LATE %u, UI %u, OTHER %u, ? %u",
		nl, nd, cls[USBWD_LC_BELOW], cls[USBWD_LC_LATE], cls[USBWD_LC_UI], cls[USBWD_LC_OTHER], cls[USBWD_LC_UNKNOWN]);
	switch (a)
	{
	case USBWD_LD_REOPEN:
		usbwd_flight_dump("before reopen -- the OSD is losing keyboard presses");
		usbwd_log("OSD loses keyboard presses (%s) -- reopening every input device (the Main-side half of a KVM switch); "
			"if presses keep getting lost, the hub is reset next", c);
		usbwd_action_log("reopen (the OSD loses keyboard presses: %s)", c);
		reopen_req = 1;
		break;
	case USBWD_LD_KVM:
	{
		char why[240];
		snprintf(why, sizeof(why), "keyboard presses still lost after the reopen (%s)", c);
		if (!ld_victim[0] || !usbwd_request_kvm(TRIG_OSDPATH, ld_victim, 1, why))
			usbwd_log("OSD still loses keyboard presses after the reopen, but no kvm could be requested (victim %s)",
				ld_victim[0] ? ld_victim : "unknown");
		break;
	}
	case USBWD_LD_FIXED_REOPEN:
		usbwd_log("OSD delivers keyboard presses again after the reopen (%u of %u lost since) -- fixed by: reopen (the fault "
			"was Main-side input state, not USB)", LOSSD.post_lost, LOSSD.post_n);
		usbwd_action_log("fixed by reopen (Main-side): %u of %u lost since", LOSSD.post_lost, LOSSD.post_n);
		usbwd_flight_dump("fixed by reopen (Main-side) -- this record shows the state after the cure");
		break;
	case USBWD_LD_FIXED_KVM:
		usbwd_log("OSD delivers keyboard presses again after the hub reset (%u of %u lost since) -- fixed by: kvm (the fault "
			"was at the USB level: the keyboard, the KVM or the host path)", LOSSD.post_lost, LOSSD.post_n);
		usbwd_action_log("fixed by kvm (USB level): %u of %u lost since", LOSSD.post_lost, LOSSD.post_n);
		usbwd_flight_dump("fixed by kvm (USB level) -- this record shows the state after the cure");
		break;
	case USBWD_LD_GIVEUP:
		usbwd_log("OSD still loses keyboard presses after a reopen AND a hub reset (%s) -- giving up for %u min; please note "
			"what cures it (a pad replug? a KVM switch?)", c, USBWD_LD_COOLDOWN_MS / 60000u);
		usbwd_action_log("gave up: neither reopen nor kvm cured the lost presses");
		usbwd_flight_dump("gave up: neither reopen nor kvm cured the lost presses");
		break;
	default:
		break;
	}
	usbwd_write_status(usbwd_ld_name(a));
}

static int usbwd_is_hub_port(const char *port)
{
	return usbwd_port_syntax_ok(port) && usbwd_dev_num(port, "bDeviceClass", 16, -1) == 9;
}

static int usbwd_request_kvm(int trigger, const char *victim, int automatic, const char *why)
{
	if (PEND.active) return 0;
	if (!victim || !usbwd_port_syntax_ok(victim)) return 0;
	if (automatic && !usbwd_port_is_input(victim))
	{
		usbwd_log("%s on %s ignored: not an input device (the watchdog acts only for keyboards, mice and pads)",
			usbwd_trig_name(trigger), victim);
		return 0;
	}
	memset(&PEND, 0, sizeof(PEND));
	PEND.trigger = trigger;
	PEND.automatic = (uint8_t)automatic;
	PEND.since = usbwd_now;
	snprintf(PEND.why, sizeof(PEND.why), "%s", why);
	if (usbwd_is_hub_port(victim))
	{
		snprintf(PEND.target, sizeof(PEND.target), "%s", victim);
	}
	else
	{
		snprintf(PEND.victim, sizeof(PEND.victim), "%s", victim);
		if (!usbwd_find_tt_hub(victim, PEND.target, sizeof(PEND.target)))
		{
			PEND.device_only = 1;
			snprintf(PEND.target, sizeof(PEND.target), "%s", victim);
			PEND.vid = (uint16_t)usbwd_dev_num(victim, "idVendor", 16, 0);
			PEND.pid = (uint16_t)usbwd_dev_num(victim, "idProduct", 16, 0);
		}
	}
	PEND.active = 1;
	usbwd_log("%s requested on %s (victim %s): %s -- %s", PEND.device_only ? "device reset" : "kvm", PEND.target,
		PEND.victim[0] ? PEND.victim : "-", usbwd_trig_name(trigger), why);
	usbwd_action_log("request %s %s (victim %s): %s", PEND.device_only ? "reset" : "kvm", PEND.target,
		PEND.victim[0] ? PEND.victim : "-", usbwd_trig_name(trigger));
	return 1;
}

static int usbwd_keys_held_below(const char *target, const char *victim, char *who, size_t whosz)
{
	unsigned char bits[(KEY_MAX + 7) / 8];
	for (int i = 0; i < USBWD_SLOTS; i++)
	{
		usbwd_dev *d = &D[i];
		if (!d->used || d->fd < 0 || d->mouse || !d->port[0]) continue;
		if (strcmp(d->port, target) && !usbwd_port_under(d->port, target)) continue;
		if (victim && victim[0] && !strcmp(d->port, victim)) continue;
		memset(bits, 0, sizeof(bits));
		if (ioctl(d->fd, EVIOCGKEY(sizeof(bits)), bits) < 0) continue;
		for (unsigned b = 0; b < sizeof(bits); b++)
			if (bits[b]) { snprintf(who, whosz, "%s (%s)", d->name, d->devname); return 1; }
	}
	return 0;
}

static void usbwd_pending_service(uint32_t now)
{
	static uint32_t last = 0;
	if (!PEND.active || usbwd_busy || now - last < 100) return;
	last = now;
	if (PEND.automatic && PEND.victim[0] &&
		(PEND.trigger == TRIG_STUCK || PEND.trigger == TRIG_WIGGLE) && usbwd_kbd_real_since(PEND.victim, PEND.since))
	{
		usbwd_log("kvm %s cancelled: %s recovered by itself before the action ran", PEND.target, PEND.victim);
		usbwd_action_log("cancelled %s: %s recovered by itself (%s)", PEND.target, PEND.victim, usbwd_trig_name(PEND.trigger));
		PEND.active = 0;
		return;
	}
	if (PEND.automatic)
	{
		if (!usbwd_kvm_rl_ok(&KVMRL, now))
		{
			if (now - rl_log > 60000)
			{
				rl_log = now;
				usbwd_log("kvm %s wanted (%s) but the rate limit is closed (%u per %u min, %u s apart) -- waiting; "
					"switch the KVM by hand if it is urgent", PEND.target, usbwd_trig_name(PEND.trigger),
					USBWD_KVM_MAX_IN_WINDOW, USBWD_KVM_WINDOW_MS / 60000u, USBWD_KVM_MIN_GAP_MS / 1000u);
			}
			if (now - PEND.since > 10u * 60u * 1000u) { usbwd_action_log("dropped %s: rate limit", PEND.target); PEND.active = 0; }
			return;
		}
		char who[120] = "";
		if (usbwd_keys_held_below(PEND.target, PEND.victim, who, sizeof(who)))
		{
			uint32_t waited = now - PEND.since;
			int wait = osd_was_visible ? waited < USBWD_KVM_DEFER_OSD_MS : waited < 10u * 60u * 1000u;
			if (!PEND.held_logged)
			{
				PEND.held_logged = 1;
				usbwd_log("kvm %s deferred: a key/button is held on %s -- never while a key is held (%s)", PEND.target, who,
					osd_was_visible ? "OSD open: at most 10 s" : "OSD closed: until it is released");
			}
			if (wait) return;
			if (!osd_was_visible) { usbwd_action_log("dropped %s: key held 10 min", PEND.target); PEND.active = 0; return; }
		}
	}
	int act = PEND.device_only ? USBWD_ACT_RESET : USBWD_ACT_KVM;
	char why[200];
	snprintf(why, sizeof(why), "%s: %s", usbwd_trig_name(PEND.trigger), PEND.why);
	if (!usbwd_spawn(act, PEND.automatic, PEND.target, PEND.vid, PEND.pid, why, PEND.victim)) return;
	snprintf(our_port, sizeof(our_port), "%s", PEND.target);
	our_until = now + 20000;
	if (PEND.automatic) usbwd_kvm_rl_take(&KVMRL, now);
	kvm_actions++;
	if (PEND.trigger == TRIG_OSDPATH) usbwd_ld_started(&LOSSD, now);
	// watch for the evidence: does the keyboard reach the menu again afterwards?
	if ((PEND.trigger == TRIG_STUCK || PEND.trigger == TRIG_WIGGLE) && PEND.victim[0])
	{
		snprintf(watch_port, sizeof(watch_port), "%s", PEND.victim);
		watch_since = now;
		watch_trigger = PEND.trigger;
	}
	usbwd_action_log("%s %s started (%s)", usbwd_action_name(act), PEND.target, usbwd_trig_name(PEND.trigger));
	PEND.active = 0;
	usbwd_write_status("kvm");
}

static int usbwd_ours(const char *port, uint32_t now)
{
	return our_port[0] && (int32_t)(our_until - now) > 0 && (!strcmp(port, our_port) || usbwd_port_under(port, our_port));
}

static void usbwd_kmsg_drain(uint32_t now)
{
	if (usbwd_kmsg_rd < 0) return;
	char rec[1024];
	for (int k = 0; k < 32; k++)
	{
		ssize_t n = read(usbwd_kmsg_rd, rec, sizeof(rec) - 1);
		if (n < 0)
		{
			if (errno == EPIPE) continue;                 // overwritten records: the next read resumes
			break;                                        // EAGAIN: nothing new
		}
		rec[n] = 0;
		uint32_t ts = 0;
		const char *msg = usbwd_kmsg_text(rec, &ts);
		if (!msg) continue;
		usbwd_kparse km;
		int kind = usbwd_kmsg_classify(msg, &km);
		if (kind == USBWD_K_NONE || kind == USBWD_K_OURS) continue;

		char port[32] = "";
		if (kind == USBWD_K_RESUBMIT) usbwd_port_from_devpath(km.devpath, port, sizeof(port));
		else snprintf(port, sizeof(port), "%s", km.port);
		int mine = port[0] && usbwd_ours(port, now);
		char why[200];
		switch (kind)
		{
		case USBWD_K_RESET:
			if (!mine && usbwd_kerr_reset(&KERR, port, now))
			{
				snprintf(why, sizeof(why), "the kernel reset %s %u times in %u s and it keeps failing", port,
					USBWD_KRESET_COUNT, USBWD_KRESET_WINDOW_MS / 1000u);
				usbwd_request_kvm(TRIG_KRESET, port, 1, why);
			}
			break;
		case USBWD_K_RESUBMIT:
			if (!mine && port[0] && usbwd_kerr_resubmit_is_fatal(km.status))
			{
				snprintf(why, sizeof(why), "usbhid could not resubmit %s's IN URB (status %d, no periodic bandwidth): it "
					"retries silently forever without a port reset", port, km.status);
				usbwd_request_kvm(TRIG_KRESUBMIT, port, 1, why);
			}
			break;
		case USBWD_K_IRQSTATUS:
			if (!mine && usbwd_kerr_irqstatus(&KERR, port, now))
			{
				snprintf(why, sizeof(why), "%u 'input irq status' errors from %s in %u s", USBWD_KIRQ_COUNT, port,
					USBWD_KIRQ_WINDOW_MS / 1000u);
				usbwd_request_kvm(TRIG_KIRQ, port, 1, why);
			}
			break;
		case USBWD_K_DISCONNECT:
			if (!mine) usbwd_flight_maybe("the kernel reports a USB disconnect (the KVM switched away, or an unplug)");
			break;
		default:
			break;
		}
	}
}

static void usbwd_triggers(uint32_t now)
{
	char why[200];

	// (5c) a stuck key -- OSD open, a key down, its device silent 20 s
	for (int i = 0; i < USBWD_SLOTS && !PEND.active; i++)
	{
		usbwd_dev *d = &D[i];
		if (!d->used || d->mouse || !d->port[0] || d->stuck_fired) continue;
		if (!usbwd_kt_stuck(&d->kt, now, osd_was_visible)) continue;
		unsigned char bits[(KEY_MAX + 7) / 8];
		memset(bits, 0, sizeof(bits));
		int held = 0;
		if (ioctl(d->fd, EVIOCGKEY(sizeof(bits)), bits) >= 0)
			for (unsigned b = 0; b < sizeof(bits); b++) if (bits[b]) held = 1;
		if (!held) { d->kt.ndown = 0; d->kt.overflow = 0; continue; }
		d->stuck_fired = 1;
		snprintf(why, sizeof(why), "%s (%s) has a key down (code %u) and sent nothing for %u s with the OSD open -- "
			"its release never came", d->name, d->devname, d->kt.ndown ? d->kt.down[0] : 0, (now - d->kt.last_real) / 1000u);
		usbwd_request_kvm(TRIG_STUCK, d->port, 1, why);
	}

	// (5d) lives in the slot hooks (usbwd_osdkey_set/got + usbwd_tick): usbwd_ld_feed()

	if (osd_was_visible && !wiggle_fired && !PEND.active)
	{
		for (int i = 0; i < USBWD_SLOTS; i++)
		{
			usbwd_dev *d = &D[i];
			if (!d->used || !d->is_kbd || !d->port[0]) continue;
			if (!usbwd_wiggle_verdict(osd_was_visible, d->used_in_session, d->kt.last_real, &OSDPATH, &MOUSE, now)) continue;
			wiggle_fired = 1;
			snprintf(why, sizeof(why), "%s (%s) used in this OSD session, silent %u s, no menu key delivered, the mouse "
				"moved in %u distinct seconds", d->name, d->devname, (now - d->kt.last_real) / 1000u,
				usbwd_presence_since(&MOUSE, d->kt.last_real));
			usbwd_request_kvm(TRIG_WIGGLE, d->port, 1, why);
			break;
		}
	}
}

static void usbwd_hb_service(usbwd_hbnode *h, uint32_t now)
{
	struct input_event buf[64];
	uint32_t reports = 0;
	int dropped = 0;
	for (int rd = 0; rd < 8; rd++)
	{
		ssize_t n = read(h->fd, buf, sizeof(buf));
		if (n < 0)
		{
			if (errno == EAGAIN || errno == EINTR) break;
			close(h->fd);
			h->fd = -1;
			return;
		}
		int cnt = (int)(n / (ssize_t)sizeof(struct input_event));
		for (int e = 0; e < cnt; e++)
		{
			if (buf[e].type != EV_SYN) continue;
			if (buf[e].code == SYN_REPORT)
			{
				reports++;
				uint32_t kt = (uint32_t)((uint64_t)buf[e].input_event_sec * 1000u + (uint64_t)buf[e].input_event_usec / 1000u);
				if (h->kprev)
				{
					uint32_t g = kt - h->kprev, s = now / 1000u;
					int ix = s % 60;
					if (h->kgap_sec[ix] != s) { h->kgap_sec[ix] = s; h->kgap[ix] = 0; }
					if (g > h->kgap[ix]) h->kgap[ix] = (uint16_t)(g > 65535u ? 65535u : g);
				}
				h->kprev = kt;
			}
			else if (buf[e].code == SYN_DROPPED) dropped = 1;
		}
		if (cnt < 64) break;
	}
	usbwd_hb_drained(&h->hb, now, reports, dropped);
	int v = usbwd_hb_roll(&h->hb, now);
	if (v < 0) return;                                  // no window closed

	usbwd_ladder_slot *ls = usbwd_ladder_for(h->port, h->vid, h->pid, h->name);
	if (v == USBWD_HB_SILENT || v == USBWD_HB_DEGRADED)
	{
		if (usbwd_busy || PEND.active) return;           // a recovery is still running or queued
		// v3: a KVM rung the rate limiter would refuse is not consumed -- the ladder waits for it
		if (usbwd_ladder_peek(&ls->l, now) == USBWD_ACT_KVM && !usbwd_kvm_rl_ok(&KVMRL, now)) return;
		int a = usbwd_ladder_fault(&ls->l, now);
		if (a == USBWD_ACT_NONE) return;
		char why[160];
		if (v == USBWD_HB_SILENT)
			snprintf(why, sizeof(why), "%s sent NO report for %u s while still enumerated", h->name, USBWD_HB_SILENT_WINDOWS);
		else
			snprintf(why, sizeof(why), "%s report rate %u/s is below %u%% of its own %u/s for %u s",
				h->name, h->hb.last_rate, USBWD_HB_DEGRADED_PCT, h->hb.base_x16 / 16, USBWD_HB_DEGRADED_WINDOWS);
		if (a == USBWD_ACT_GIVEUP)
		{
			usbwd_log("heartbeat: %s on port %s is still failing after a reset of the pad and of its hub -- giving up for %u min; "
				"a physical replug is needed (please note what it took)", h->name, h->port, USBWD_GIVEUP_COOLDOWN_MS / 60000);
			usbwd_write_status("heartbeat gave up");
			return;
		}
		usbwd_write_status("heartbeat incident");
		if (a == USBWD_ACT_KVM) usbwd_request_kvm(TRIG_CANARY, h->port, 1, why);
		else
		{
			usbwd_flight_maybe("heartbeat incident: the streaming pad went silent");
			if (usbwd_spawn(a, 1, h->port, h->vid, h->pid, why))
			{
				snprintf(our_port, sizeof(our_port), "%s", h->port);
				our_until = now + 20000;
				usbwd_action_log("%s %s (canary)", usbwd_action_name(a), h->port);
			}
		}
	}
	else if (v == USBWD_HB_OK && h->hb.ok_run >= USBWD_HB_RECOVERED_WINDOWS && ls->l.active)
	{
		int by = usbwd_ladder_healthy(&ls->l);
		usbwd_log("heartbeat: %s on port %s healthy again (%u reports/s) -- fixed by: %s", h->name, h->port,
			h->hb.last_rate, by == USBWD_ACT_GIVEUP ? "something outside the watchdog (a physical replug?)" : usbwd_action_name(by));
		usbwd_action_log("canary %s healthy again, fixed by %s", h->port, usbwd_action_name(by));
		usbwd_write_status("heartbeat recovered");
	}
}

int usbwd_tick(int osd_visible)
{
	uint32_t now = usbwd_clock_ms();
	usbwd_now = now;

	// the input loop's own health: how long since the previous round
	uint32_t gap = now - t_last_tick;
	t_last_tick = now;
	if (gap > gap_max) gap_max = gap;
	if (gap > gap_last_minute_max) gap_last_minute_max = gap;
	if (gap >= USBWD_STALL_MS)
	{
		stalls++;
		if (now - stall_log > 30000)
		{
			stall_log = now;
			usbwd_log("input loop stall: no input was read for %u ms (%u stalls >= %u ms since start) -- "
				"something held the Main's input/OSD thread", gap, stalls, USBWD_STALL_MS);
		}
	}

	usbwd_ld_feed(usbwd_st_tick(&STRACE, now, gap), now);
	if (usbwd_ld_tick(&LOSSD, now) == USBWD_LD_EXPIRED)
	{
		usbwd_log("OSD lost-press incident: no verdict -- too few keyboard presses in the OSD after the action to tell "
			"whether it helped");
		usbwd_action_log("lost-press incident expired without a verdict");
	}

	if (!osd_was_visible && osd_visible)
	{
		osd_session_start = now;
		wiggle_fired = 0;
		for (int i = 0; i < USBWD_SLOTS; i++) { D[i].used_in_session = 0; D[i].stuck_fired = 0; }
	}

	// OSD closed: quarantines only exist for the OSD
	if (osd_was_visible && !osd_visible)
	{
		for (int i = 0; i < USBWD_SLOTS; i++)
		{
			if (!D[i].used) continue;
			if (D[i].ch.quarantined) usbwd_log("OSD closed: quarantine of %s (%s) lifted", D[i].name, D[i].devname);
			usbwd_chatter_reset(&D[i].ch, now);
			D[i].ndown = 0;
		}
	}
	osd_was_visible = osd_visible;

	// streaming heartbeats
	for (int k = 0; k < USBWD_HB_NODES; k++)
	{
		usbwd_hbnode *h = &HB[k];
		if (h->fd >= 0 && now - h->last_drain >= USBWD_HB_DRAIN_MS) { usbwd_hb_service(h, now); h->last_drain = now; }
	}

	// let quarantined devices that went silent close their windows (every ~100 ms)
	static uint32_t t_roll = 0;
	if (now - t_roll >= 100)
	{
		t_roll = now;
		for (int i = 0; i < USBWD_SLOTS; i++)
			if (D[i].used && D[i].ch.quarantined)
			{
				int ev = usbwd_chatter_roll(&D[i].ch, now);
				if (ev) usbwd_chatter_events(&D[i], ev);
			}
	}

	// v3: the kernel log, the samples, the keyboard triggers, a queued KVM action, the worker's result
	if (now - kmsg_last_drain >= 200) { kmsg_last_drain = now; usbwd_kmsg_drain(now); }
	if (now - trig_last >= 250) { trig_last = now; usbwd_triggers(now); }
	usbwd_pending_service(now);
	if (job_result_seq != job_result_seen)
	{
		char r[200];
		pthread_mutex_lock(&usbwd_log_mx);
		snprintf(r, sizeof(r), "%s", job_result);
		job_result_seen = job_result_seq;
		pthread_mutex_unlock(&usbwd_log_mx);
		if (strstr(r, "REFUSED")) kvm_refusals++;
		usbwd_action_log("result: %s", r);
		usbwd_write_status("action result");
	}

	if (now - t_status >= USBWD_STATUS_EVERY_MS)
	{
		t_status = now;
		usbwd_write_status("periodic");
		gap_last_minute_max = 0;
	}

	if (reopen_req)
	{
		reopen_req = 0;
		reopen_last = now;
		return 1;
	}
	return 0;
}
