/*
 * de25_fan.cpp -- the DE25-Nano's fan: Main sets the policy, the board's fan controller runs the loop.
 *
 * Ruben Aparicio (@raparici). Part of the DE25 / Agilex 5 platform layer of Main_MiSTer (Misterio-DE25). GPL-3.0, like
 * the rest of Main_MiSTer.
 *
 * THE BOARD. The DE25-Nano's fan is driven by a TI AMC6821 (I2C 0x2E) on the FPGA's HDMI I2C bus, which only the
 * fabric reaches (DE25-Nano user manual Figure 3-13); at power-on it runs a fixed 33 % duty and measures nothing.
 * Cores built on the DE25 framework carry the "board I2C services" block at LW 0x1_0480 ('I2C2', de25_lw_regs.sv): a
 * passthrough to that bus (one SMBus byte operation per command; the ADV7513's address 0x39 is refused by the
 * fabric), a watchdog that performs up to three write-bytes by itself when Main stops kicking it, and a
 * once-a-second mirror of the chip's 64 registers.
 *
 * THE POLICY is MiSTer.ini's (fan_mode, fan_control, fan_min_duty, fan_temp_low, fan_temp_full, fan_fixed_duty,
 * fan_alarm_temp, fan_unmanaged_duty). Two ways to close the loop, chosen at start (fan_control=0 decides by
 * measurement: the chip's remote diode is "on the die" when it reads within 10 C of the SDM's die sensor):
 *  - CHIP: the AMC6821 runs the curve by itself (auto, the larger of its remote- and local-sensor loops). Main
 *    programs it and watches; if Main, Linux or the core above it dies, the fan keeps regulating. Nothing to do
 *    before a core load: an FPGA reconfiguration does not touch the chip.
 *  - MAIN: the chip in software-duty mode, the curve run here from the die temperature (the hottest of the SDM's
 *    inputs), and the fabric watchdog
 *    armed (10 s, action: duty 100 %). Before a core load the duty goes to fan_unmanaged_duty, because the next core
 *    may not carry the block and then nobody would run the loop.
 * In both the chip measures (START = 1) and its THERM limits force full speed by themselves; at fan_alarm_temp (die)
 * Main forces 100 % and says so on the OSD. fan_mode=0 leaves the chip alone; fan_mode=2 is a fixed duty.
 * Everything runs on the A55s in Main's poll loop, once a second, in a few LW word accesses.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <glob.h>
#include <pthread.h>
#include <time.h>

#include "../fpga_io.h"
#include "../cfg.h"
#include "../hardware.h"
#include "../menu.h"
#include "de25_fan.h"
#include "../support/bigmig/de25/bm25_affinity.h"   // the reader thread on the A55s (the CPU contract)

#define I2C_BLK      0x00010480u   // LW offset of the board I2C services
#define R_MAGIC      0x00u
#define R_STATUS     0x04u
#define R_CMD        0x08u
#define R_RESULT     0x0Cu
#define R_WD         0x10u
#define R_ACT0       0x14u
#define R_KICK       0x20u
#define R_MIRROR     0x40u
#define I2C2_MAGIC   0x49324332u
#define AMC          0x2E

// AMC6821 registers (TI SBAS386C)
#define A_CONF1      0x00
#define A_CONF2      0x01
#define A_STAT1      0x02
#define A_STAT2      0x03
#define A_CONF4      0x04
#define A_TEMP_LO    0x06
#define A_TACH_L     0x08
#define A_TACH_H     0x09
#define A_LTEMP      0x0A
#define A_RTEMP      0x0B
#define A_LTHERM     0x16
#define A_RTHERM     0x1A
#define A_DCY_LOW    0x21
#define A_DCY        0x22
#define A_LTF        0x24
#define A_RTF        0x25
#define A_DEVID      0x3D

#define CONF1_SWDCY  0x9D   // THERMOVIE, FDRC 00 (software duty), FAN-FAULT-EN, PWMINV, FANIE, START
#define CONF1_AUTO   0xFD   // the same with FDRC 11 (the larger of the remote and local loops)
#define CONF2_VAL    0x3F   // PWM-EN, TACH-MODE 1 (a 4-wire fan: no forced pulse), TACH-EN, the interrupt enables
#define CONF4_VAL    0x88   // MODE = 1 ("required configure bit"), reserved bit 3

enum { CTRL_NONE = 0, CTRL_PROBE, CTRL_CHIP, CTRL_MAIN, CTRL_FIXED };
static const char *ctrl_name[] = { "off", "probe", "chip", "main", "fixed" };

static int present = 0;
static int ctrl = CTRL_NONE;
static uint8_t mr[64];             // the mirror, last read
static int mr_ok = 0;
static unsigned long poll_t = 0, probe_t = 0, log_t = 0, check_t = 0;
static int duty = 100;             // MAIN / FIXED: the duty Main last wrote, in %
static float die = -1.0f;          // the die temperature = the hottest SDM input, C (-1: unknown)
static int alarm_on = 0, stall_n = 0, stall_said = 0;
static char sdm_dir[256] = {};    // the soc64hwmon device: ALL its temperature inputs are read (the die's hottest)

static uint32_t rd(uint32_t o) { return fpga_core_read(I2C_BLK + o); }
static void wr(uint32_t o, uint32_t v) { fpga_core_write(I2C_BLK + o, v); }

/* One write byte to the AMC6821 through the passthrough; waits for it (a few ms at the bus's 10 kHz). */
static int pt_write(uint8_t reg, uint8_t val)
{
	for (int i = 0; i < 200 && (rd(R_STATUS) & (1u << 15)); i++) usleep(1000);
	if (rd(R_STATUS) & (1u << 15)) return -1;
	uint32_t n0 = rd(R_RESULT) >> 24;
	wr(R_CMD, (AMC << 16) | (reg << 8) | val);
	for (int i = 0; i < 300; i++)
	{
		uint32_t r = rd(R_RESULT);
		if ((r >> 24) != n0) return (r & 0x300) ? -1 : 0;
		usleep(1000);
	}
	return -1;
}

/* The same without waiting (the 1 Hz loop): skipped while a command is in flight, checked on the next pass through the
   mirror. Main's poll loop never blocks on the bus. */
static int pt_write_async(uint8_t reg, uint8_t val)
{
	if (rd(R_STATUS) & (1u << 15)) return -1;
	wr(R_CMD, (AMC << 16) | (reg << 8) | val);
	return 0;
}

static int read_mirror()
{
	for (int t = 0; t < 4; t++)
	{
		uint32_t s0 = rd(R_STATUS) >> 24;
		for (int w = 0; w < 16; w++)
		{
			uint32_t v = rd(R_MIRROR + 4 * w);
			for (int k = 0; k < 4; k++) mr[4 * w + k] = (v >> (8 * k)) & 0xFF;
		}
		if ((rd(R_STATUS) >> 24) == s0) return mr_ok = (rd(R_STATUS) & (1u << 5)) ? 1 : 0;
	}
	return mr_ok = 0;
}

static float t11(uint8_t hi, int lo3) { return (float)(int8_t)hi + lo3 * 0.125f; }
static float chip_local() { return t11(mr[A_LTEMP], (mr[A_TEMP_LO] >> 5) & 7); }
static float chip_remote() { return t11(mr[A_RTEMP], mr[A_TEMP_LO] & 7); }
static int chip_rpm()
{
	unsigned t = mr[A_TACH_L] | (mr[A_TACH_H] << 8);
	return (t == 0 || t == 0xFFFF) ? 0 : 6000000 / t;
}
static int chip_duty() { return (mr[A_DCY] * 100 + 127) / 255; }

static void find_sdm()
{
	glob_t g;
#ifdef DE25_FAN_HWMON_FAKE                                  // fake inputs, for an off-board test build
#define DE25_FAN_HWMON_GLOB "/tmp/fanfake/hwmon*/name"
#else
#define DE25_FAN_HWMON_GLOB "/sys/class/hwmon/hwmon*/name"
#endif
	if (glob(DE25_FAN_HWMON_GLOB, 0, NULL, &g)) return;
	for (size_t i = 0; i < g.gl_pathc; i++)
	{
		char n[64] = {};
		FILE *f = fopen(g.gl_pathv[i], "r");
		if (!f) continue;
		if (fgets(n, sizeof(n), f) && !strncmp(n, "soc64hwmon", 10))
		{
			snprintf(sdm_dir, sizeof(sdm_dir), "%.*s", (int)(strlen(g.gl_pathv[i]) - 5), g.gl_pathv[i]);
		}
		fclose(f);
	}
	globfree(&g);
}

#define DIE_SAMPLE_S  2
#define DIE_STALE_S   10
static int die_inputs = 0;                 // how many inputs the last sample read (written by the reader thread)
static int die_mc = -1000000;              // the hottest, milli-C (-1000000: none); atomics only
static long long die_at_ms = 0;            // CLOCK_MONOTONIC ms of that sample; atomics only

static long long now_ms()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* one sample of every input -- the slow part, only ever on the reader thread (and once at init, before the loop runs) */
static void sample_die()
{
	if (!sdm_dir[0]) return;
	int hot = -1000000, n = 0;
	for (int i = 1; i <= 16; i++)
	{
		char p[300];
		snprintf(p, sizeof(p), "%s/temp%d_input", sdm_dir, i);
		FILE *f = fopen(p, "r");
		if (!f) continue;
		int v = 0;
		int ok = fscanf(f, "%d", &v) == 1;
		fclose(f);
		if (!ok || v < -20000 || v > 150000) continue;
		n++;
		if (v > hot) hot = v;
	}
	__atomic_store_n(&die_inputs, n, __ATOMIC_RELAXED);
	if (n)
	{
		__atomic_store_n(&die_mc, hot, __ATOMIC_RELAXED);
		__atomic_store_n(&die_at_ms, now_ms(), __ATOMIC_RELEASE);
	}
}

static void *die_reader(void *)
{
	for (;;)
	{
		sleep(DIE_SAMPLE_S);
		sample_die();
	}
	return NULL;
}

static void start_die_reader()
{
	static int started = 0;
	if (started) return;
	pthread_attr_t attr;
	struct sched_param sp;
	pthread_t th;
	memset(&sp, 0, sizeof(sp));
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	bm25_attr_a55(&attr);                                     // the A55s: Linux's CPUs (the A76s are not Linux's)
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED); // not the main loop's SCHED_FIFO 48
	pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
	pthread_attr_setschedparam(&attr, &sp);
	int rc = pthread_create(&th, &attr, die_reader, NULL);
	pthread_attr_destroy(&attr);
	if (rc) fprintf(stderr, "de25_fan: no temperature reader thread (%s) -- the loop runs the fan at 100 %%\n", strerror(rc));
	else started = 1;
}

/* the poll loop's view: the cached hottest input, or -1 (none yet, or stale) -- no system call but the clock */
static float read_die()
{
	long long at = __atomic_load_n(&die_at_ms, __ATOMIC_ACQUIRE);
	if (!at || now_ms() - at > DIE_STALE_S * 1000) return -1.0f;
	return __atomic_load_n(&die_mc, __ATOMIC_RELAXED) / 1000.0f;
}

static int curve(float t)
{
	int lo = cfg.fan_temp_low, hi = cfg.fan_temp_full, mn = cfg.fan_min_duty;
	if (t <= lo) return mn;
	if (t >= hi) return 100;
	return mn + (int)((100 - mn) * (t - lo) / (hi - lo) + 0.5f);
}

static int set_duty(int pct)
{
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	if (pt_write(A_DCY, (uint8_t)((pct * 255 + 50) / 100))) return -1;
	duty = pct;
	return 0;
}

/* The chip's own curve: remote loop {LOW-TEMP, slope} with the shared DCY-LOW-TEMP; the slope is the smallest of the
   chip's five that reaches 100 % by fan_temp_full (equation 3 of the datasheet); the local (board-air) loop as a
   second trigger 15 C higher, steep. */
static void chip_curve_regs(uint8_t *rtf, uint8_t *ltf, uint8_t *dcylow)
{
	static const float slope[5] = { 12.55f, 6.27f, 3.14f, 1.57f, 0.78f };
	int lo = cfg.fan_temp_low, hi = cfg.fan_temp_full, mn = cfg.fan_min_duty;
	int lcode = (lo + 2) / 4; if (lcode > 31) lcode = 31;
	float need = (100.0f - mn) / (float)(hi - lcode * 4 > 0 ? hi - lcode * 4 : 1);
	int s = 0;
	for (int i = 0; i < 5; i++) if (slope[i] >= need) s = i;
	*rtf = (uint8_t)((lcode << 3) | s);
	int l2 = (lo + 15 + 2) / 4; if (l2 > 31) l2 = 31;
	*ltf = (uint8_t)((l2 << 3) | 1);
	*dcylow = (uint8_t)((mn * 255 + 50) / 100);
}

static int apply_base()
{
	int e = 0;
	e |= pt_write(A_CONF4, CONF4_VAL);
	e |= pt_write(A_CONF2, CONF2_VAL);
	int rth = cfg.fan_alarm_temp - 5 + 20;
	if (rth > 120) rth = 120;
	e |= pt_write(A_RTHERM, (uint8_t)rth);
	e |= pt_write(A_LTHERM, 70);
	return e;
}

static void go_chip()
{
	uint8_t rtf, ltf, dl;
	chip_curve_regs(&rtf, &ltf, &dl);
	int e = pt_write(A_DCY_LOW, dl) | pt_write(A_RTF, rtf) | pt_write(A_LTF, ltf) | pt_write(A_CONF1, CONF1_AUTO);
	wr(R_WD, 0);                                   // the chip runs the loop: no watchdog
	ctrl = e ? CTRL_MAIN : CTRL_CHIP;
	fprintf(stderr, "de25_fan: the chip runs the loop (remote %02x local %02x dcy-low %02x)%s\n", rtf, ltf, dl, e ? " -- write FAILED, Main runs it" : "");
}

static void go_main()
{
	wr(R_ACT0, (1u << 24) | (AMC << 16) | (A_DCY << 8) | 0xFF);    // the watchdog's action: duty 100 %
	wr(R_ACT0 + 4, (1u << 24) | (AMC << 16) | (A_CONF1 << 8) | CONF1_SWDCY);
	wr(R_ACT0 + 8, 0);
	wr(R_WD, (1u << 31) | 10);
	ctrl = CTRL_MAIN;
	fprintf(stderr, "de25_fan: Main runs the loop on the die temperature (hottest SDM input); fabric watchdog 10 s -> 100 %%\n");
}

void de25_fan_init()
{
	present = 0;
	ctrl = CTRL_NONE;
	if (rd(R_MAGIC) != I2C2_MAGIC)
	{
		fprintf(stderr, "de25_fan: this core has no board I2C services block -- the fan is left as it is\n");
		return;
	}
	find_sdm();
	for (int i = 0; i < 30 && !read_mirror(); i++) usleep(100000);   // the first pass after a core load
	if (!mr_ok || mr[A_DEVID] != 0x21)
	{
		fprintf(stderr, "de25_fan: no AMC6821 answers at 0x2E (mirror %s, id %02x) -- nothing done\n", mr_ok ? "ok" : "not ready", mr[A_DEVID]);
		return;
	}
	present = 1;
	sample_die();          // once here, before the loop serves input (the only synchronous sample), then the thread
	start_die_reader();
	/* what the chip holds before Main touches it: the power-on state (CONF1 d4), a previous Main's set-up, or the
	   fabric watchdog's action (DCY 100 %) taken while Linux went down */
	fprintf(stderr, "de25_fan: found CONF1 %02x CONF2 %02x DCY %d%% (%02x) remote THERM %d\n", mr[A_CONF1], mr[A_CONF2], chip_duty(), mr[A_DCY], mr[A_RTHERM]);
	if (cfg.fan_temp_full < cfg.fan_temp_low + 5) cfg.fan_temp_full = cfg.fan_temp_low + 5 > 90 ? 90 : cfg.fan_temp_low + 5;
	if (cfg.fan_temp_low > cfg.fan_temp_full - 5) cfg.fan_temp_low = cfg.fan_temp_full - 5;
	if (cfg.fan_mode == 0)
	{
		wr(R_WD, 0);
		fprintf(stderr, "de25_fan: fan_mode=0 -- the controller is left as it is\n");
		return;
	}
	die = read_die();
	if (apply_base()) fprintf(stderr, "de25_fan: base set-up write failed\n");
	if (cfg.fan_mode == 2)
	{
		set_duty(cfg.fan_fixed_duty);
		pt_write(A_CONF1, CONF1_SWDCY);
		wr(R_WD, 0);
		ctrl = CTRL_FIXED;
		fprintf(stderr, "de25_fan: fixed duty %d %%\n", duty);
		return;
	}
	/* Already running our chip loop (a Main restart, a core reload): keep it, no probe. */
	uint8_t rtf, ltf, dl;
	chip_curve_regs(&rtf, &ltf, &dl);
	if (cfg.fan_control != 2 && mr[A_CONF1] == CONF1_AUTO && mr[A_RTF] == rtf && mr[A_LTF] == ltf && mr[A_DCY_LOW] == dl)
	{
		wr(R_WD, 0);
		ctrl = CTRL_CHIP;
		fprintf(stderr, "de25_fan: the chip already runs our curve -- kept\n");
		return;
	}
	/* Probe: software duty from the die temperature while the chip takes its first measurements (START = 1);
	   the watchdog guards the probe as it guards the MAIN loop. */
	set_duty(die < 0 ? 100 : curve(die));
	pt_write(A_CONF1, CONF1_SWDCY);
	go_main();
	ctrl = CTRL_PROBE;
	probe_t = GetTimer(4000);
}

static void decide()
{
	read_mirror();
	float r = chip_remote();
	int fault = (mr[A_STAT1] >> 5) & 1;
	int on_die = !fault && mr[A_RTEMP] != 0x80 && die > 0 && r > die - 10 && r < die + 10;
	fprintf(stderr, "de25_fan: probe: die %.1f C, chip remote %.2f C (fault %d), local %.2f C -> the remote diode is %s\n",
		die, r, fault, chip_local(), on_die ? "ON the die" : "NOT on the die");
	int want = cfg.fan_control ? cfg.fan_control : (on_die ? 1 : 2);
	if (want == 1) go_chip(); else go_main();
}

/* The loop's once-a-second pass. Its steady state makes no blocking call: the die temperature is the reader thread's
   cache, the mirror ~20 LW word reads, a duty change one non-waiting passthrough write. Only transitions wait on the bus
   (pt_write, a few ms each): the probe's decision, the alarm's on/off, and a drift repair -- the last at most
   DRIFT_TRIES times in a row, then it gives up (a chip that will not keep its set-up must not cost the input loop
   ~10 ms every 10 s for ever). */
#define DRIFT_TRIES 3
static void poll_once();

void de25_fan_poll()
{
	if (!present || ctrl == CTRL_NONE) return;
	if (poll_t && !CheckTimer(poll_t)) return;
	poll_t = GetTimer(1000);
	poll_once();
}

static void poll_once()
{
	die = read_die();
	read_mirror();
	uint32_t st = rd(R_STATUS);

	if (ctrl == CTRL_PROBE)
	{
		wr(R_KICK, 0);
		if (CheckTimer(probe_t)) decide();
		return;
	}

	/* the alarm: 100 % whoever runs the loop */
	if (die >= cfg.fan_alarm_temp && !alarm_on)
	{
		alarm_on = 1;
		if (ctrl == CTRL_CHIP) pt_write(A_CONF1, CONF1_SWDCY);
		set_duty(100);
		char m[64];
		snprintf(m, sizeof(m), "Die temperature %.0f C\nfan at full speed", die);
		Info(m, 5000);
		fprintf(stderr, "de25_fan: ALARM die %.1f C -- 100 %%\n", die);
	}
	else if (alarm_on && die >= 0 && die < cfg.fan_alarm_temp - 5)
	{
		alarm_on = 0;
		if (ctrl == CTRL_CHIP) pt_write(A_CONF1, CONF1_AUTO);
		fprintf(stderr, "de25_fan: alarm over (die %.1f C)\n", die);
	}

	if (ctrl == CTRL_MAIN)
	{
		wr(R_KICK, 0);
		if (st & (1u << 11)) fprintf(stderr, "de25_fan: the fabric watchdog had fired (duty 100 %%) -- Main resumes\n");
		if (!alarm_on)
		{
			int target;
			if (die < 0) target = 100;                       // no die temperature: full speed
			else
			{
				int up = curve(die), down = curve(die + 4.0f);   // 4 C of hysteresis on the way down
				target = duty;
				if (up > duty) target = up;                   // up at once
				else if (down < duty) target = (duty - down > 3) ? duty - 3 : down;   // down 3 % a second
			}
			// mirror lags by up to a second: re-send only when it still disagrees two passes later
			static int lag = 0;
			if (target != duty) { if (!pt_write_async(A_DCY, (uint8_t)((target * 255 + 50) / 100))) { duty = target; lag = 0; } }
			else if (mr_ok && abs(chip_duty() - duty) > 1 && ++lag >= 3) { lag = 0; pt_write_async(A_DCY, (uint8_t)((duty * 255 + 50) / 100)); }
		}
	}

	/* drift: something reset or rewrote the chip (a power glitch, another tool) -- set it up again */
	if (!check_t || CheckTimer(check_t))
	{
		check_t = GetTimer(10000);
		uint8_t want = (ctrl == CTRL_CHIP && !alarm_on) ? CONF1_AUTO : CONF1_SWDCY;
		static int drift_tries = 0;
		if (!mr_ok || mr[A_CONF1] == want) drift_tries = 0;
		else if (drift_tries < DRIFT_TRIES)
		{
			drift_tries++;
			fprintf(stderr, "de25_fan: CONF1 reads %02x, not %02x -- set up again (try %d of %d)\n", mr[A_CONF1], want, drift_tries, DRIFT_TRIES);
			apply_base();
			if (ctrl == CTRL_CHIP) go_chip();
			else { set_duty(duty); pt_write(A_CONF1, CONF1_SWDCY); }
			if (drift_tries == DRIFT_TRIES) fprintf(stderr, "de25_fan: the chip does not keep its set-up -- no more repairs until it reads right\n");
		}
	}

	/* a stalled fan: no tach at a duty that must spin it */
	if (mr_ok && chip_duty() >= 30 && chip_rpm() == 0) stall_n++; else stall_n = 0;
	if (stall_n >= 5 && !stall_said)
	{
		stall_said = 1;
		Info("Fan not turning?", 5000);
		fprintf(stderr, "de25_fan: no tach at %d %% for 5 s\n", chip_duty());
	}

	if (!log_t || CheckTimer(log_t))
	{
		log_t = GetTimer(60000);
		fprintf(stderr, "de25_fan: %s die %.1f (hottest of %d) local %.2f remote %.2f duty %d%% rpm %d stat %02x/%02x\n", ctrl_name[ctrl], die,
			__atomic_load_n(&die_inputs, __ATOMIC_RELAXED), chip_local(), chip_remote(), chip_duty(), chip_rpm(), mr[A_STAT1], mr[A_STAT2]);
	}
}

void de25_fan_before_load()
{
	if (!present) return;
	if (ctrl == CTRL_MAIN || ctrl == CTRL_PROBE)
	{
		set_duty(cfg.fan_unmanaged_duty);
		wr(R_WD, 0);
		fprintf(stderr, "de25_fan: before the core load: duty %d %% (nobody may run the loop after it)\n", duty);
	}
}

int de25_fan_info(char *s, int len)
{
	if (!present || !mr_ok) return 0;
	// the die = the hottest SDM input (the board-air and remote channels are in Main's log line, not on the OSD's
	// 29 columns); e.g. " Fan 30% 4540rpm  Die 41C"
	snprintf(s, len, " Fan %d%% %drpm  Die %.0fC", chip_duty(), chip_rpm(), die);
	return 1;
}
