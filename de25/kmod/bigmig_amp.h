/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-2.0
*/

/* bigmig_amp: the user API of the AMP launcher module. */

#ifndef BIGMIG_AMP_H
#define BIGMIG_AMP_H

#include <linux/ioctl.h>
#include <linux/types.h>

#define BIGMIG_AMP_DEV          "/dev/bigmig_amp"
#define BIGMIG_AMP_API_VERSION  3

struct bigmig_amp_info {
	__u32 api_version;      /* BIGMIG_AMP_API_VERSION */
	__u32 reserved;
	__u64 window_pa;        /* what may be mapped and started into */
	__u64 window_size;
};

struct bigmig_amp_start {
	__u64 mpidr;            /* target CPU, e.g. 0x200 = cpu2 (A76 #0); must be OFFLINE in Linux */
	__u64 entry_pa;         /* inside the window */
	__u64 context_pa;       /* lands in x0 at entry (the DTB); inside the window */
};

struct bigmig_amp_state {
	__u64 mpidr;            /* in */
	__s32 psci_affinity;    /* out: PSCI AFFINITY_INFO (0 ON, 1 OFF, 2 ON_PENDING, <0 error) */
	__s32 linux_cpu;        /* out: the logical Linux CPU with that MPIDR, -1 if none */
	__s32 linux_online;     /* out: 1 if Linux has it online */
	__s32 reserved;
};

#define BIGMIG_AMP_MAX_DOORBELLS 8

struct bigmig_amp_doorbell {
	__u32 spi;              /* in: the SPI number (32..1019), e.g. BM25_SPI_DB_HD */
	__s32 eventfd;          /* in: the eventfd written on every interrupt; -1 = unregister the SPI */
	__u32 flags;            /* in: 0 (reserved) */
	__u32 reserved;
};

struct bigmig_amp_dbstat {
	__u32 spi[BIGMIG_AMP_MAX_DOORBELLS];    /* out: 0 = slot free */
	__u32 count[BIGMIG_AMP_MAX_DOORBELLS];  /* out: interrupts taken since registration */
};

/* API 3: the A76 clock through BL31 b101's SiP call (plat/intel/soc/common/include/socfpga_sip_svc.h). */
#define BM25_SIP_SMC_A76_CLOCK  0xC2000B25u
#define BIGMIG_AMP_CPUCLK_VALIDATE 1u   /* flags: ask BL31 to validate only, write nothing */
#define BIGMIG_AMP_CPUCLK_DSU_SHIFT 16
#define BIGMIG_AMP_CPUCLK_DSU_MASK  0xffff0000u
#define BIGMIG_AMP_CPUCLK_DSU(mhz)  (((__u32)(mhz) << BIGMIG_AMP_CPUCLK_DSU_SHIFT) & BIGMIG_AMP_CPUCLK_DSU_MASK)

struct bigmig_amp_cpuclk {
	__u32 mhz;              /* in: 0 = query; 1400 / 1600 / 1800 = re-plan the main PLL */
	__u32 flags;            /* in: BIGMIG_AMP_CPUCLK_VALIDATE | BIGMIG_AMP_CPUCLK_DSU(MHz), or 0 */
	__u32 mhz_now;          /* out: the A76 clock BL31 reads back from the clock manager (a1) */
	__u32 dsu_mhz;          /* out: the DSU/L3 clock read back (a2) */
	__s32 smc_status;       /* out: a0 -- 0 OK, 2 REJECTED, 4 ERROR, -1 = no such call in this BL31 */
	__u32 lock_ticks;       /* out: a3, system-counter ticks (400 MHz) the relock took; 0 on a query */
};

#define BIGMIG_AMP_IOC_MAGIC    'B'
#define BIGMIG_AMP_INFO         _IOR(BIGMIG_AMP_IOC_MAGIC, 0, struct bigmig_amp_info)
#define BIGMIG_AMP_START        _IOW(BIGMIG_AMP_IOC_MAGIC, 1, struct bigmig_amp_start)
#define BIGMIG_AMP_STATE        _IOWR(BIGMIG_AMP_IOC_MAGIC, 2, struct bigmig_amp_state)
#define BIGMIG_AMP_DOORBELL     _IOW(BIGMIG_AMP_IOC_MAGIC, 3, struct bigmig_amp_doorbell)
#define BIGMIG_AMP_DBSTAT       _IOR(BIGMIG_AMP_IOC_MAGIC, 4, struct bigmig_amp_dbstat)
#define BIGMIG_AMP_CPUCLK       _IOWR(BIGMIG_AMP_IOC_MAGIC, 5, struct bigmig_amp_cpuclk)

#endif /* BIGMIG_AMP_H */
