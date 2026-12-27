/*
    Copyright © 2026 Ruben Aparicio (@raparici)

    SPDX-License-Identifier: GPL-2.0
*/

/* bigmig_amp: the AMP launcher module (a window onto the BigMig reservation, PSCI CPU_ON of an offlined CPU, doorbells). */

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/uaccess.h>
#include <linux/cpu.h>
#include <linux/of.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/interrupt.h>
#include <linux/eventfd.h>
#include <linux/mutex.h>
#include <linux/arm-smccc.h>
#include <uapi/linux/psci.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>

#include "bigmig_amp.h"

static unsigned long window_pa = 0x9D800000UL;   /* BM25_OWN_PA   (contract 3.0: the 552 MB reservation; 2.0: 0xA0000000 + 512 MB) */
static unsigned long window_size = 0x22800000UL; /* BM25_OWN_SIZE (1.x: 0xA2000000 + 0x1E000000)                                  */
module_param(window_pa, ulong, 0444);
MODULE_PARM_DESC(window_pa, "physical base of the AMP window (inside a no-map reservation)");
module_param(window_size, ulong, 0444);
MODULE_PARM_DESC(window_size, "size of the AMP window");

static unsigned int a55_mask = 0x3;              /* cpu0-1: where a doorbell may be served */
module_param(a55_mask, uint, 0444);
MODULE_PARM_DESC(a55_mask, "CPUs a doorbell interrupt may run on (bit per CPU; the A76s are reserved)");

static unsigned long emu68_mpidr = 0x200UL;      /* BM25_EMU68_MPIDR: the core cpuclk must find stopped */
module_param(emu68_mpidr, ulong, 0444);
MODULE_PARM_DESC(emu68_mpidr, "MPIDR of the core Emu68 runs on (cpuclk is refused while it runs)");

static unsigned int probe_spi;
static unsigned int probe_n = 1;
module_param(probe_spi, uint, 0444);
MODULE_PARM_DESC(probe_spi, "first SPI of a level-high probe range (0 = no probe)");
module_param(probe_n, uint, 0444);
MODULE_PARM_DESC(probe_n, "SPIs in the probe range (1..16)");

static DEFINE_MUTEX(amp_lock);
static atomic_t amp_open = ATOMIC_INIT(0);

static bool in_window(u64 pa, u64 len)
{
	return pa >= window_pa && len <= window_size && pa - window_pa <= window_size - len;
}

/* The Linux CPU whose DT node has reg == mpidr (cpu_logical_map() is not exported). */
static int mpidr_to_linux_cpu(u64 mpidr)
{
	unsigned int cpu;

	for_each_possible_cpu(cpu) {
		struct device_node *np = of_get_cpu_node(cpu, NULL);
		u32 reg;
		int ret;

		if (!np)
			continue;
		ret = of_property_read_u32(np, "reg", &reg);
		of_node_put(np);
		if (!ret && reg == mpidr)
			return cpu;
	}
	return -1;
}

static long psci_call(unsigned long fn, unsigned long a1, unsigned long a2, unsigned long a3)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, a1, a2, a3, 0, 0, 0, 0, &res);
	return (long)res.a0;
}

static long amp_start(struct bigmig_amp_start __user *uarg)
{
	struct bigmig_amp_start s;
	int cpu;
	long ret;

	if (copy_from_user(&s, uarg, sizeof(s)))
		return -EFAULT;
	if (!in_window(s.entry_pa, 4) || !in_window(s.context_pa, 4) || (s.entry_pa & 3))
		return -EINVAL;
	cpu = mpidr_to_linux_cpu(s.mpidr);
	if (cpu < 0)
		return -ENODEV;
	if (cpu_online(cpu)) {
		pr_warn("bigmig_amp: cpu%d (mpidr 0x%llx) is online in Linux; offline it first\n",
			cpu, s.mpidr);
		return -EBUSY;
	}
	mb();   /* every write the caller made through the window has reached memory */
	ret = psci_call(PSCI_0_2_FN64_CPU_ON, s.mpidr, s.entry_pa, s.context_pa);
	pr_info("bigmig_amp: CPU_ON(mpidr 0x%llx = cpu%d, entry 0x%llx, x0 0x%llx) = %ld\n",
		s.mpidr, cpu, s.entry_pa, s.context_pa, ret);
	switch (ret) {
	case PSCI_RET_SUCCESS:          return 0;
	case PSCI_RET_ALREADY_ON:
	case PSCI_RET_ON_PENDING:       return -EBUSY;
	case PSCI_RET_INVALID_PARAMS:
	case PSCI_RET_INVALID_ADDRESS:  return -EINVAL;
	case PSCI_RET_NOT_SUPPORTED:    return -EOPNOTSUPP;
	default:                        return -EIO;
	}
}

static long amp_state(struct bigmig_amp_state __user *uarg)
{
	struct bigmig_amp_state s;
	int cpu;

	if (copy_from_user(&s, uarg, sizeof(s)))
		return -EFAULT;
	cpu = mpidr_to_linux_cpu(s.mpidr);
	s.linux_cpu = cpu;
	s.linux_online = cpu >= 0 ? cpu_online(cpu) : 0;
	s.psci_affinity = (s32)psci_call(PSCI_0_2_FN64_AFFINITY_INFO, s.mpidr, 0, 0);
	s.reserved = 0;
	return copy_to_user(uarg, &s, sizeof(s)) ? -EFAULT : 0;
}

/* ---- doorbells (API 2) ---------------------------------------------------------------------- */

struct amp_doorbell {
	u32 spi;                        /* 0 = slot free */
	int virq;
	struct eventfd_ctx *efd;
	atomic_t count;
	char name[16];
};
static struct amp_doorbell doorbells[BIGMIG_AMP_MAX_DOORBELLS];

/* A GIC SPI as a Linux interrupt, by number, the way a DT "interrupts = <GIC_SPI n type>" would
   be mapped: through the GICv3 node's irq domain. A mapping that already exists is returned as is. */
static int spi_to_virq(u32 spi, u32 type)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	struct irq_fwspec fws;
	int virq;

	if (!np)
		return -ENODEV;
	memset(&fws, 0, sizeof(fws));
	fws.fwnode = of_fwnode_handle(np);
	fws.param_count = 3;
	fws.param[0] = GIC_SPI;
	fws.param[1] = spi;
	fws.param[2] = type;
	virq = irq_create_fwspec_mapping(&fws);
	of_node_put(np);
	return virq > 0 ? virq : -EINVAL;
}

static void pin_to_a55(int virq)
{
	struct cpumask m;
	unsigned int cpu;

	cpumask_clear(&m);
	for_each_online_cpu(cpu)
		if (cpu < 32 && (a55_mask & (1u << cpu)))
			cpumask_set_cpu(cpu, &m);
	if (!cpumask_empty(&m) && irq_set_affinity(virq, &m))
		pr_warn("bigmig_amp: irq %d: affinity to 0x%x refused\n", virq, a55_mask);
}

static irqreturn_t doorbell_irq(int irq, void *dev)
{
	struct amp_doorbell *d = dev;

	atomic_inc(&d->count);
	eventfd_signal(d->efd);
	return IRQ_HANDLED;
}

static void doorbell_drop(struct amp_doorbell *d)
{
	if (!d->spi)
		return;
	free_irq(d->virq, d);
	eventfd_ctx_put(d->efd);
	pr_info("bigmig_amp: doorbell SPI %u released after %u interrupts\n", d->spi, atomic_read(&d->count));
	memset(d, 0, sizeof(*d));
}

static long amp_doorbell(struct bigmig_amp_doorbell __user *uarg)
{
	struct bigmig_amp_doorbell a;
	struct amp_doorbell *d = NULL, *slot = NULL;
	struct eventfd_ctx *efd;
	int i, virq, ret;

	if (copy_from_user(&a, uarg, sizeof(a)))
		return -EFAULT;
	if (a.flags || a.reserved || a.spi < 32 || a.spi >= 1020)
		return -EINVAL;
	for (i = 0; i < BIGMIG_AMP_MAX_DOORBELLS; i++) {
		if (doorbells[i].spi == a.spi)
			d = &doorbells[i];
		else if (!doorbells[i].spi && !slot)
			slot = &doorbells[i];
	}
	if (a.eventfd < 0) {
		if (!d)
			return -ENOENT;
		doorbell_drop(d);
		return 0;
	}
	if (d)
		doorbell_drop(d);       /* registered again: the new eventfd replaces the old one */
	else
		d = slot;
	if (!d)
		return -ENOSPC;

	efd = eventfd_ctx_fdget(a.eventfd);
	if (IS_ERR(efd))
		return PTR_ERR(efd);
	virq = spi_to_virq(a.spi, IRQ_TYPE_EDGE_RISING);
	if (virq < 0) {
		eventfd_ctx_put(efd);
		return virq;
	}
	d->spi = a.spi;
	d->virq = virq;
	d->efd = efd;
	atomic_set(&d->count, 0);
	snprintf(d->name, sizeof(d->name), "bigmig-db%u", a.spi);
	ret = request_irq(virq, doorbell_irq, 0, d->name, d);
	if (ret) {
		pr_warn("bigmig_amp: doorbell SPI %u: request_irq(%d) = %d\n", a.spi, virq, ret);
		eventfd_ctx_put(efd);
		memset(d, 0, sizeof(*d));
		return ret;
	}
	pin_to_a55(virq);
	pr_info("bigmig_amp: doorbell SPI %u = irq %d -> eventfd %d, on CPUs 0x%x\n", a.spi, virq, a.eventfd, a55_mask);
	return 0;
}

static long amp_dbstat(struct bigmig_amp_dbstat __user *uarg)
{
	struct bigmig_amp_dbstat s;
	int i;

	memset(&s, 0, sizeof(s));
	for (i = 0; i < BIGMIG_AMP_MAX_DOORBELLS; i++) {
		s.spi[i] = doorbells[i].spi;
		s.count[i] = doorbells[i].spi ? atomic_read(&doorbells[i].count) : 0;
	}
	return copy_to_user(uarg, &s, sizeof(s)) ? -EFAULT : 0;
}

static void doorbells_drop_all(void)
{
	int i;

	for (i = 0; i < BIGMIG_AMP_MAX_DOORBELLS; i++)
		doorbell_drop(&doorbells[i]);
}

#define PROBE_MAX 16
static struct { u32 spi; int virq; atomic_t hits; char name[16]; } probes[PROBE_MAX];
static unsigned int probes_live;

static irqreturn_t probe_irq(int irq, void *dev)
{
	int i = (int)(uintptr_t)dev;

	if (atomic_inc_return(&probes[i].hits) == 1) {
		disable_irq_nosync(irq);        /* a level the fabric holds: once is the whole answer */
		pr_info("bigmig_amp: PROBE: SPI %u (irq %d) fired -- disabled; this is f2h_irq0 line %d if the range started at it\n",
			probes[i].spi, irq, i);
	}
	return IRQ_HANDLED;
}

static void probe_start(void)
{
	unsigned int i, n = probe_n;

	if (!probe_spi)
		return;
	if (n < 1 || n > PROBE_MAX)
		n = 1;
	for (i = 0; i < n; i++) {
		u32 spi = probe_spi + i;
		int virq, ret;

		if (spi < 32 || spi >= 1020)
			continue;
		virq = spi_to_virq(spi, IRQ_TYPE_LEVEL_HIGH);
		if (virq < 0) {
			pr_warn("bigmig_amp: PROBE: SPI %u: no mapping (%d)\n", spi, virq);
			continue;
		}
		probes[i].spi = spi;
		probes[i].virq = virq;
		atomic_set(&probes[i].hits, 0);
		snprintf(probes[i].name, sizeof(probes[i].name), "bm25-probe%u", spi);
		ret = request_irq(virq, probe_irq, 0, probes[i].name, (void *)(uintptr_t)i);
		if (ret) {
			pr_warn("bigmig_amp: PROBE: SPI %u: request_irq(%d) = %d (owned by a driver?)\n", spi, virq, ret);
			probes[i].spi = 0;
			continue;
		}
		pin_to_a55(virq);
		probes_live++;
	}
	pr_info("bigmig_amp: PROBE: %u of SPIs %u..%u armed level-high; the first to fire says so in dmesg\n",
		probes_live, probe_spi, probe_spi + n - 1);
}

static void probe_stop(void)
{
	unsigned int i;

	for (i = 0; i < PROBE_MAX; i++) {
		if (!probes[i].spi)
			continue;
		pr_info("bigmig_amp: PROBE: SPI %u: %d hit(s)\n", probes[i].spi, atomic_read(&probes[i].hits));
		free_irq(probes[i].virq, (void *)(uintptr_t)i);
		probes[i].spi = 0;
	}
}

/* ---- the device ------------------------------------------------------------------------------ */

static long amp_cpuclk(struct bigmig_amp_cpuclk __user *uarg)
{
	struct bigmig_amp_cpuclk c;
	struct arm_smccc_res res;
	int cpu;
	long aff;

	if (copy_from_user(&c, uarg, sizeof(c)))
		return -EFAULT;
	if (c.mhz != 0 && c.mhz != 1400 && c.mhz != 1600 && c.mhz != 1800)
		return -EINVAL;
	if (c.flags & ~(BIGMIG_AMP_CPUCLK_VALIDATE | BIGMIG_AMP_CPUCLK_DSU_MASK))
		return -EINVAL;
	if (c.mhz && !(c.flags & BIGMIG_AMP_CPUCLK_VALIDATE)) {
		cpu = mpidr_to_linux_cpu(emu68_mpidr);
		aff = psci_call(PSCI_0_2_FN64_AFFINITY_INFO, emu68_mpidr, 0, 0);
		if (cpu >= 0 && !cpu_online(cpu) && (aff == 0 || aff == 2)) {
			pr_warn("bigmig_amp: cpuclk %u MHz refused: mpidr 0x%lx runs outside Linux (PSCI %ld)\n",
				c.mhz, emu68_mpidr, aff);
			return -EBUSY;
		}
	}
	arm_smccc_smc(BM25_SIP_SMC_A76_CLOCK, c.mhz, c.flags & BIGMIG_AMP_CPUCLK_VALIDATE,
		      c.flags >> BIGMIG_AMP_CPUCLK_DSU_SHIFT, 0, 0, 0, 0, &res);
	c.smc_status = (s32)res.a0;
	c.mhz_now = (u32)res.a1;
	c.dsu_mhz = (u32)res.a2;
	c.lock_ticks = (u32)res.a3;
	if (c.mhz)
		pr_info("bigmig_amp: cpuclk %u MHz DSU %u%s: status %ld, A76 %lu MHz, DSU %lu MHz, relock %lu ticks\n",
			c.mhz, c.flags >> BIGMIG_AMP_CPUCLK_DSU_SHIFT,
			(c.flags & BIGMIG_AMP_CPUCLK_VALIDATE) ? " (validate)" : "",
			(long)res.a0, res.a1, res.a2, res.a3);
	if (copy_to_user(uarg, &c, sizeof(c)))
		return -EFAULT;
	switch ((long)res.a0) {
	case 0:   return 0;
	case 2:   return -EINVAL;        /* REJECTED: not a known plan, or the tree is not ours */
	case -1:  return -EOPNOTSUPP;    /* SMC_UNK: a BL31 before b101 */
	default:  return -EIO;           /* ERROR: no lock (BL31 restored the previous plan) */
	}
}

static long amp_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	long ret;

	mutex_lock(&amp_lock);
	switch (cmd) {
	case BIGMIG_AMP_INFO: {
		struct bigmig_amp_info i = {
			.api_version = BIGMIG_AMP_API_VERSION,
			.window_pa = window_pa,
			.window_size = window_size,
		};
		ret = copy_to_user((void __user *)arg, &i, sizeof(i)) ? -EFAULT : 0;
		break;
	}
	case BIGMIG_AMP_START:
		ret = amp_start((void __user *)arg);
		break;
	case BIGMIG_AMP_STATE:
		ret = amp_state((void __user *)arg);
		break;
	case BIGMIG_AMP_DOORBELL:
		ret = amp_doorbell((void __user *)arg);
		break;
	case BIGMIG_AMP_DBSTAT:
		ret = amp_dbstat((void __user *)arg);
		break;
	case BIGMIG_AMP_CPUCLK:
		ret = amp_cpuclk((void __user *)arg);
		break;
	default:
		ret = -ENOTTY;
	}
	mutex_unlock(&amp_lock);
	return ret;
}

static int amp_mmap(struct file *f, struct vm_area_struct *vma)
{
	u64 pa = (u64)vma->vm_pgoff << PAGE_SHIFT;
	u64 len = vma->vm_end - vma->vm_start;

	if (!in_window(pa, len))
		return -EINVAL;
	vma->vm_page_prot = pgprot_writecombine(vma->vm_page_prot);   /* Normal non-cacheable */
	return remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, len, vma->vm_page_prot);
}

static int amp_open_fn(struct inode *i, struct file *f)
{
	if (!capable(CAP_SYS_RAWIO))
		return -EPERM;
	if (atomic_cmpxchg(&amp_open, 0, 1))
		return -EBUSY;
	return 0;
}

static int amp_release(struct inode *i, struct file *f)
{
	mutex_lock(&amp_lock);
	doorbells_drop_all();   /* the opener's: its eventfds go with it */
	mutex_unlock(&amp_lock);
	atomic_set(&amp_open, 0);
	return 0;
}

static const struct file_operations amp_fops = {
	.owner = THIS_MODULE,
	.open = amp_open_fn,
	.release = amp_release,
	.unlocked_ioctl = amp_ioctl,
	.mmap = amp_mmap,
};

static struct miscdevice amp_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "bigmig_amp",
	.fops = &amp_fops,
	.mode = 0600,
};

static int __init amp_init(void)
{
	int ret;

	if (!window_size || (window_pa & ~PAGE_MASK) || (window_size & ~PAGE_MASK))
		return -EINVAL;
	ret = misc_register(&amp_dev);
	if (!ret) {
		pr_info("bigmig_amp: api %d, window 0x%lx + 0x%lx, doorbells on CPUs 0x%x\n",
			BIGMIG_AMP_API_VERSION, window_pa, window_size, a55_mask);
		probe_start();
	}
	return ret;
}

static void __exit amp_exit(void)
{
	probe_stop();
	doorbells_drop_all();
	misc_deregister(&amp_dev);
}

module_init(amp_init);
module_exit(amp_exit);
MODULE_AUTHOR("Ruben Aparicio (@raparici)");
MODULE_DESCRIPTION("BigMig DE25: start one CPU outside Linux through PSCI CPU_ON; its doorbells as eventfds");
MODULE_LICENSE("GPL");
