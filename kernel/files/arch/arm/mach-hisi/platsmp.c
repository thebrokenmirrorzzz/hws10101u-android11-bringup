// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2013 Linaro Ltd.
 * Copyright (c) 2013 Hisilicon Limited.
 * Based on arch/arm/mach-vexpress/platsmp.c, Copyright (C) 2002 ARM Ltd.
 */
#include <linux/smp.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/delay.h>

#include <asm/cacheflush.h>
#include <asm/smp_plat.h>
#include <asm/smp_scu.h>
#include <linux/mm.h>
#include <asm/outercache.h>
#include <asm/mach/map.h>

#include "core.h"

#define HIX5HD2_BOOT_ADDRESS		0xffff0000

static void __iomem *ctrl_base;

void hi3xxx_set_cpu_jump(int cpu, void *jump_addr)
{
	cpu = cpu_logical_map(cpu);
	if (!cpu || !ctrl_base)
		return;
	writel_relaxed(__pa_symbol(jump_addr), ctrl_base + ((cpu - 1) << 2));
}

int hi3xxx_get_cpu_jump(int cpu)
{
	cpu = cpu_logical_map(cpu);
	if (!cpu || !ctrl_base)
		return 0;
	return readl_relaxed(ctrl_base + ((cpu - 1) << 2));
}

static void __init hisi_enable_scu_a9(void)
{
	unsigned long base = 0;
	void __iomem *scu_base = NULL;

	if (scu_a9_has_base()) {
		base = scu_a9_get_base();
		scu_base = ioremap(base, SZ_4K);
		if (!scu_base) {
			pr_err("ioremap(scu_base) failed\n");
			return;
		}
		scu_enable(scu_base);
		iounmap(scu_base);
	}
}

/*
 * hws10101u: the shipped K3v2 BootMonitor does not understand mainline's
 * per-core jump registers at sysctrl+smp-offset. It reads the secondary entry
 * address from SCTRL+0x314 and releases a parked core on SGI 1, exactly like
 * the vendor 3.18 kernel does. Writing only 0x31c left cores branching to
 * garbage, which locked up the SoC before the USB gadget even registered.
 */
#define K3V2_SCU_BASE		0xfc000000
#define K3V2_GIC_DIST_BASE	0xfc001000
#define K3V2_SCTRL_MAILBOX	0x314

extern void k3v2_secondary_startup(void);

/* Referenced by headsmp.S; volatile so the spin loop always re-reads it. */
volatile int pen_release = -1;

static DEFINE_SPINLOCK(boot_lock);
static void __iomem *k3v2_gic_dist;
static void __iomem *k3v2_sysctrl;

static void __init hi3xxx_smp_prepare_cpus(unsigned int max_cpus)
{
	struct device_node *np;
	void __iomem *scu;
	void __iomem *sysctrl;
	unsigned int ncores = num_possible_cpus();
	phys_addr_t entry;

	/* Screen breadcrumbs: 0x00BBGGRR, one stripe per completed step. */
	k3fb_smp_mark(0, 0x00ffffff);	/* prepare entered */
	scu = ioremap(K3V2_SCU_BASE, SZ_4K);
	if (scu) {
		k3fb_smp_mark(1, 0x000000ff);	/* SCU ioremapped (blue) */
		ncores = scu_get_core_count(scu);
		scu_enable(scu);
		k3fb_smp_mark(2, 0x0000ff00);	/* SCU enabled (green) */
		iounmap(scu);
	}
	pr_info("hws10101u-smp: SCU enabled, %u cores\n", ncores);

	k3v2_gic_dist = ioremap(K3V2_GIC_DIST_BASE, SZ_4K);

	np = of_find_compatible_node(NULL, NULL, "hisilicon,sysctrl");
	if (!np) {
		pr_err("hws10101u-smp: no hisilicon,sysctrl node\n");
		return;
	}
	sysctrl = of_iomap(np, 0);
	of_node_put(np);
	if (!sysctrl) {
		pr_err("hws10101u-smp: sysctrl ioremap failed\n");
		return;
	}
	k3fb_smp_mark(3, 0x00ff0000);	/* sysctrl mapped (red) */

	k3v2_sysctrl = sysctrl;
	entry = __pa_symbol(k3v2_secondary_startup);
	pr_info("hws10101u-smp: entry 0x%llx (mailbox armed at bring-up)\n",
		(unsigned long long)entry);
	k3fb_smp_mark(4, 0x0000ffff);	/* sysctrl kept for the mailbox (cyan) */
	k3fb_smp_mark(5, 0x00ffffff);	/* prepare done (white) */
}

static void hi3xxx_smp_secondary_init(unsigned int cpu)
{
	pen_release = -1;
	smp_wmb();

	spin_lock(&boot_lock);
	spin_unlock(&boot_lock);
}

static int hi3xxx_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	unsigned long timeout;

	k3fb_smp_mark(6, 0x00000080);	/* boot_secondary entered (dark blue) */

	spin_lock(&boot_lock);
	k3fb_smp_mark(7, 0x00008000);	/* boot_lock taken (dark green) */

	pen_release = cpu;
	k3fb_smp_mark(8, 0x00800000);	/* pen_release written (dark red) */

	__cpuc_flush_dcache_area((void *)&pen_release, sizeof(pen_release));
	k3fb_smp_mark(9, 0x00008080);	/* local dcache flushed (dark cyan) */

	outer_clean_range(__pa(&pen_release), __pa(&pen_release + 1));
	k3fb_smp_mark(10, 0x00800080);	/* outer cache cleaned (purple) */

	smp_wmb();

	/*
	 * The BootMonitor polls SCTRL+0x314 and starts the parked cores as soon
	 * as it is non-zero, so only arm it once pen_release already names the
	 * target: otherwise three cores spin uncached through all of the early
	 * initcalls and starve this CPU on the bus.
	 */
	if (k3v2_sysctrl) {
		writel(__pa_symbol(k3v2_secondary_startup),
		       k3v2_sysctrl + K3V2_SCTRL_MAILBOX);
		wmb();
	}
	k3fb_smp_mark(11, 0x00ff00ff);	/* mailbox armed, about to send SGI 1 */
	if (k3v2_gic_dist)
		writel((1u << (16 + cpu)) | 1, k3v2_gic_dist + 0xf00);
	smp_mb();
	k3fb_smp_mark(12, 0x00ffff00);	/* SGI sent (yellow) */

	timeout = jiffies + 1 * HZ;
	while (time_before(jiffies, timeout)) {
		smp_rmb();
		if (pen_release == -1)
			break;
		udelay(10);
	}

	spin_unlock(&boot_lock);

	if (pen_release != -1) {
		pr_err("hws10101u-smp: cpu%u failed to come online\n", cpu);
		return -ENOSYS;
	}
	k3fb_smp_mark(13, 0x00ffffff);	/* cpu came online */
	return 0;
}

static const struct smp_operations hi3xxx_smp_ops __initconst = {
	.smp_prepare_cpus	= hi3xxx_smp_prepare_cpus,
	.smp_secondary_init	= hi3xxx_smp_secondary_init,
	.smp_boot_secondary	= hi3xxx_boot_secondary,
};

static void __init hisi_common_smp_prepare_cpus(unsigned int max_cpus)
{
	hisi_enable_scu_a9();
}

static void hix5hd2_set_scu_boot_addr(phys_addr_t start_addr, phys_addr_t jump_addr)
{
	void __iomem *virt;

	virt = ioremap(start_addr, PAGE_SIZE);

	writel_relaxed(0xe51ff004, virt);	/* ldr pc, [pc, #-4] */
	writel_relaxed(jump_addr, virt + 4);	/* pc jump phy address */
	iounmap(virt);
}

static int hix5hd2_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	phys_addr_t jumpaddr;

	jumpaddr = __pa_symbol(secondary_startup);
	hix5hd2_set_scu_boot_addr(HIX5HD2_BOOT_ADDRESS, jumpaddr);
	hix5hd2_set_cpu(cpu, true);
	arch_send_wakeup_ipi_mask(cpumask_of(cpu));
	return 0;
}


static const struct smp_operations hix5hd2_smp_ops __initconst = {
	.smp_prepare_cpus	= hisi_common_smp_prepare_cpus,
	.smp_boot_secondary	= hix5hd2_boot_secondary,
#ifdef CONFIG_HOTPLUG_CPU
	.cpu_die		= hix5hd2_cpu_die,
#endif
};


#define SC_SCTL_REMAP_CLR      0x00000100
#define HIP01_BOOT_ADDRESS     0x80000000
#define REG_SC_CTRL            0x000

static void hip01_set_boot_addr(phys_addr_t start_addr, phys_addr_t jump_addr)
{
	void __iomem *virt;

	virt = phys_to_virt(start_addr);

	writel_relaxed(0xe51ff004, virt);
	writel_relaxed(jump_addr, virt + 4);
}

static int hip01_boot_secondary(unsigned int cpu, struct task_struct *idle)
{
	phys_addr_t jumpaddr;
	unsigned int remap_reg_value = 0;
	struct device_node *node;


	jumpaddr = __pa_symbol(secondary_startup);
	hip01_set_boot_addr(HIP01_BOOT_ADDRESS, jumpaddr);

	node = of_find_compatible_node(NULL, NULL, "hisilicon,hip01-sysctrl");
	if (WARN_ON(!node))
		return -1;
	ctrl_base = of_iomap(node, 0);
	of_node_put(node);

	/* set the secondary core boot from DDR */
	remap_reg_value = readl_relaxed(ctrl_base + REG_SC_CTRL);
	barrier();
	remap_reg_value |= SC_SCTL_REMAP_CLR;
	barrier();
	writel_relaxed(remap_reg_value, ctrl_base + REG_SC_CTRL);

	hip01_set_cpu(cpu, true);

	return 0;
}

static const struct smp_operations hip01_smp_ops __initconst = {
	.smp_prepare_cpus       = hisi_common_smp_prepare_cpus,
	.smp_boot_secondary     = hip01_boot_secondary,
};

CPU_METHOD_OF_DECLARE(hi3xxx_smp, "hisilicon,hi3620-smp", &hi3xxx_smp_ops);
CPU_METHOD_OF_DECLARE(hix5hd2_smp, "hisilicon,hix5hd2-smp", &hix5hd2_smp_ops);
CPU_METHOD_OF_DECLARE(hip01_smp, "hisilicon,hip01-smp", &hip01_smp_ops);
