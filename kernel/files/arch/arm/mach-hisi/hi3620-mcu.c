// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: Hi3620 "IPPS" MCU bring-up.
 *
 * The vendor kernel loads a 32 KiB firmware image (ipps/ipps-v2.bin for the CS
 * chip, boardid 0x36200110) into the power-management MCU's shared RAM, masks
 * its interrupts and enables it. The MCU then owns CPU/GPU/DDR DVFS: the
 * firmware ships a CPU profile table of 200/400/600/800/1000/1200/1399/1400
 * MHz with the "safe" and runtime index at 1 (400 MHz), which is exactly the
 * clock the A9s were stuck at in this port (BogoMIPS 824, ~36 Miter/s).
 *
 * This driver only does the bring-up: enable the MCU clock, load the built-in
 * firmware, apply the same policy the vendor applies for a CS chip, upload the
 * RAM image and start the MCU. No IPPS framework, no cpufreq client - the MCU
 * runs the policy itself.
 *
 * Policy, taken from arch/arm/mach-k3v2/ipps2.c in the vendor tree:
 *   - get_chipid() == CS_CHIP_ID replaces the firmware's CPU/GPU/DDR tables
 *     with the ones built from ipps_para_s10.xls;
 *   - cpu_profile_adjust() sets only max/max1 (1200 MHz -> index 5, max1 = 6)
 *     and leaves min/safe as the new tables have them (0/1);
 *   - trim_patch() adds two AVS steps (~14 mV) because the stock cmdline
 *     carries hpm_value=67 against TRIM_REF_VALUE 0x42;
 *   - the DDR policy is capped to 450 MHz.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <asm/unaligned.h>

#include "hi3620-mcu-fw.h"

#define MCU_RAM_SIZE		SZ_32K
#define MCU_CFG			0xf000
#define MCU_INT_STAT		0xf004
#define MCU_INT_MASK		0xf008
#define MCU_CPU_RUNTIME		0x5000
#define MCU_GPU_RUNTIME		0x5004
#define MCU_DDR_RUNTIME		0x5008
#define MCU_CUR_POLICY		0x500c
#define MCU_CPU_PARAM		0x5010
#define MCU_DDR_PARAM		0x5018
#define MCU_CPU_PROFILE		0x6000
#define MCU_GPU_PROFILE		0x7000
#define MCU_DDR_PROFILE		0x7800
#define MCU_PROFILE_STRIDE	256

#define HI3620_PCTRL_BASE	0xfca09000
#define HI3620_PMCTRL_BASE	0xfca08000
#define PCTRL_RESOURCE_LOCK	0x174
#define PCTRL_EFUSE3		0x1d0
#define PCTRL_EFUSE2		0x1d4
#define PCTRL_EFUSE0		0x1dc
#define PMCTRL_DVFS_PULLBACK	0x100

#define MCU_CFG_ENABLE		0x1
#define MCU_CFG_DISABLE		0x0

/* stock kernel cmdline on this product: hpm_value=67 */
#define HPM_VALUE		67
#define TRIM_REF_VALUE		0x42
#define TRIM_STEPS		(HPM_VALUE - TRIM_REF_VALUE + 1)

#define CPU_POLICY_MHZ		1200
#define DDR_POLICY_KHZ		450000

struct hi3620_mcu {
	struct device *dev;
	void __iomem *base;
	void __iomem *pctrl;
	void __iomem *pmctrl;
	struct clk *clk;
};

/* One way of building the MCU shadow, i.e. one policy to try. */
struct mcu_policy {
	const char *name;
	bool cs_tables;		/* replace the firmware tables with CS ones */
	bool trim;		/* apply hpm_value voltage trim */
	bool pin;		/* pin min/max/safe/max1 and the runtime index */
};

static const struct mcu_policy mcu_policies[] = {
	/* Firmware tables with min/max/safe pinned to index 5 (1200 MHz) and
	 * max1 = max + 1, which is how the vendor's cpu_profile_adjust() fills
	 * the param block. Writing max1 == max capped every earlier build at
	 * index 4 (1000 MHz) because max1 is the exclusive upper bound. */
	{ "fw-pin",	false,	false,	true	},
};

static u32 mcu_freq_of(const u8 *tab, unsigned int idx)
{
	return get_unaligned_be16(tab + idx * MCU_PROFILE_STRIDE) * 1000;
}

static unsigned int mcu_index_of(const u8 *tab, u32 khz)
{
	unsigned int i = 0;

	while (i < 16 && mcu_freq_of(tab, i)) {
		if (mcu_freq_of(tab, i) >= khz)
			break;
		i++;
	}
	if (i && !mcu_freq_of(tab, i))
		i--;

	return i;
}

/*
 * v189 measured the A9 cycle counter here, but PMCCNTR on this SoC keeps
 * counting at the same ~416 MHz whatever the policy: it is not on the CPU clock
 * domain, so it cannot tell 400 from 1200 MHz. The MCU's own runtime byte and
 * the userspace cpuprobe are the trustworthy signals.
 */
static u32 mcu_runtime_idx(struct hi3620_mcu *mcu)
{
	return readl(mcu->base + MCU_CPU_RUNTIME) & 0xf;
}

/*
 * cpu_profile_adjust() in the vendor tree picks the maximum frequency from the
 * CPU eFuse, not from the profile table: {1200000, 1399999, 1400000, 1500000,
 * 1508000, 1200000} indexed by cpu_level/iddq (version 1) or cpu_level and
 * update_level (version >= 2). Log what this die would be granted, so a cap at
 * index 4 can be told apart from a MCU that simply refuses to ramp.
 */
static int mcu_vendor_max_freq(struct hi3620_mcu *mcu)
{
	static const int max_freq_array[] = {
		1200000, 1399999, 1400000, 1500000, 1508000, 1200000
	};
	u32 e0 = readl(mcu->pctrl + PCTRL_EFUSE0);
	unsigned int version = (e0 >> 29) & 0x7;
	unsigned int level = 0, iddq = 0, date = 0, update = 0;
	int index, max_freq = 1200000;

	if (version == 1) {
		u32 e2 = readl(mcu->pctrl + PCTRL_EFUSE2);
		u32 e3 = readl(mcu->pctrl + PCTRL_EFUSE3);

		level = (e0 >> 18) & 0x3f;
		iddq = ((e2 & 0x1) << 7) | (e3 >> 25);
		date = (e2 >> 17) & 0x1fff;
		if (date > 0x1952) {
			if ((level == 8) && iddq <= 40)
				max_freq = max_freq_array[4];
			else if ((level == 7) && iddq <= 40)
				max_freq = max_freq_array[3];
			else if (level >= 3 && level <= 8 && iddq <= 50)
				max_freq = max_freq_array[1];
		} else {
			if (level >= 5 && level <= 7 && iddq <= 35)
				max_freq = max_freq_array[2];
			else if (iddq <= 40 && level >= 3 && level <= 7)
				max_freq = max_freq_array[1];
		}
	} else if (version >= 2) {
		level = (e0 >> 22) & 0xf;
		update = (e0 >> 26) & 0x7;
		index = update > 2 ? (int)level - (update - 2) : (int)level + update;
		index--;
		if (index < 0)
			index = 0;
		if (index > 5)
			index = 5;
		max_freq = max_freq_array[index];
	}

	dev_info(mcu->dev,
		 "hws-mcu efuse: v%u level=%u iddq=%u date=%#x update=%u -> %d kHz\n",
		 version, level, iddq, date, update, max_freq);
	return max_freq;
}

static void mcu_build_shadow(struct hi3620_mcu *mcu, const struct firmware *fw,
			     const struct mcu_policy *pol, u8 *ram)
{
	unsigned int idx, ddr_idx, i;
	u8 *cpu;

	memcpy(ram, fw->data, MCU_RAM_SIZE);

	if (pol->cs_tables) {
		memcpy(ram + MCU_CPU_RUNTIME, ipps_common, sizeof(ipps_common));
		memcpy(ram + MCU_CPU_PROFILE, ipps_cpu_profile,
		       sizeof(ipps_cpu_profile));
		memcpy(ram + MCU_GPU_PROFILE, ipps_gpu_profile,
		       sizeof(ipps_gpu_profile));
		memcpy(ram + MCU_DDR_PROFILE, ipps_ddr_profile,
		       sizeof(ipps_ddr_profile));
	}

	cpu = ram + MCU_CPU_PROFILE;
	idx = mcu_index_of(cpu, CPU_POLICY_MHZ * 1000);

	if (pol->pin) {
		ram[MCU_CPU_RUNTIME] = idx;
		ram[MCU_CPU_PARAM + 0] = idx;		/* min */
		ram[MCU_CPU_PARAM + 1] = idx;		/* max */
		ram[MCU_CPU_PARAM + 2] = idx;		/* safe */
		/* max1 is the *exclusive* upper bound: cpu_profile_adjust() in
		 * the vendor driver sets max1 = max + 1. Writing max1 == max
		 * tells the MCU the highest usable index is max - 1, which is
		 * exactly the 1000 MHz cap every earlier build ran into. */
		ram[MCU_CPU_PARAM + 3] = idx + 1;
	} else {
		/* cpu_profile_adjust(): max/max1 only, min/safe keep the
		 * values the tables shipped with. */
		ram[MCU_CPU_PARAM + 1] = idx;
		ram[MCU_CPU_PARAM + 3] =
			(mcu_freq_of(cpu, idx) <= CPU_POLICY_MHZ * 1000) ?
			idx + 1 : idx;
	}

	/* trim_patch(): HPM 67 > TRIM_REF 66, so every used profile gets two
	 * AVS steps of extra voltage. Field offsets follow struct cpu_profile
	 * (verified against the vendor object with gcc). */
	if (pol->trim) {
		for (i = 0; i <= idx; i++) {
			u8 *p = cpu + i * MCU_PROFILE_STRIDE;

			p[9] += TRIM_STEPS;	/* avs_para5_2_low */
			p[11] += TRIM_STEPS;	/* avs_para5_4_low */
			p[23] += TRIM_STEPS;	/* vol */
		}
	}

	/* DDR policy is capped to 450 MHz in the CS path */
	ddr_idx = mcu_index_of(ram + MCU_DDR_PROFILE, DDR_POLICY_KHZ);
	ram[MCU_DDR_PARAM + 1] = ddr_idx;

	dev_info(mcu->dev,
		 "hws-mcu %s: cpu idx %u (%u MHz) param %*ph ddr idx %u\n",
		 pol->name, idx, mcu_freq_of(cpu, idx) / 1000, 4,
		 ram + MCU_CPU_PARAM, ddr_idx);
	dev_info(mcu->dev, "hws-mcu %s: entry %u avs2_low=%u avs4_low=%u vol=%u\n",
		 pol->name, idx, cpu[idx * MCU_PROFILE_STRIDE + 9],
		 cpu[idx * MCU_PROFILE_STRIDE + 11],
		 cpu[idx * MCU_PROFILE_STRIDE + 23]);
}

/*
 * mcu_command() in the vendor driver: wait until the MCU has dropped CFG back
 * to "enabled" (meaning it is idle and can take a command), then write
 * (command << 8) | enable. Commands with bit 7 set also wait for an interrupt;
 * MCU_CMD_CPU_PROFILE() does not (0x10 + index), so the profile can be switched
 * without the vendor's completion plumbing.
 */
static int mcu_send_cmd(struct hi3620_mcu *mcu, u8 cmd)
{
	int i;

	for (i = 0; i < 100; i++) {
		if (readl(mcu->base + MCU_CFG) == MCU_CFG_ENABLE)
			break;
		usleep_range(1000, 2000);
	}
	if (readl(mcu->base + MCU_CFG) != MCU_CFG_ENABLE) {
		dev_warn(mcu->dev, "hws-mcu: not ready for cmd %#x (cfg=%#x)\n",
			 cmd, readl(mcu->base + MCU_CFG));
		return -ETIMEDOUT;
	}

	writel((cmd << 8) | MCU_CFG_ENABLE, mcu->base + MCU_CFG);
	return 0;
}

static void mcu_upload_enable(struct hi3620_mcu *mcu, const u8 *ram)
{
	int i;

	writel(MCU_CFG_DISABLE, mcu->base + MCU_CFG);
	if (!(readl(mcu->pmctrl + PMCTRL_DVFS_PULLBACK) & 1)) {
		for (i = 0; i < MCU_RAM_SIZE; i += 4)
			writel(get_unaligned_le32(ram + i), mcu->base + i);
	} else {
		dev_info(mcu->dev, "dvfs pull-back set, keeping running firmware\n");
	}
	writel(0, mcu->base + MCU_INT_STAT);
	writel(0x3ff, mcu->base + MCU_INT_MASK);
	writel(0xf, mcu->pctrl + PCTRL_RESOURCE_LOCK);
	writel(MCU_CFG_ENABLE, mcu->base + MCU_CFG);
}

static void mcu_apply(struct hi3620_mcu *mcu, const struct firmware *fw,
		      const struct mcu_policy *pol, u8 *ram)
{
	mcu_build_shadow(mcu, fw, pol, ram);
	mcu_upload_enable(mcu, ram);
}

static int hi3620_mcu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct hi3620_mcu *mcu;
	const struct firmware *fw;
	struct resource *res;
	u8 *ram;
	int i, ret;

	mcu = devm_kzalloc(dev, sizeof(*mcu), GFP_KERNEL);
	if (!mcu)
		return -ENOMEM;
	mcu->dev = dev;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	mcu->base = devm_ioremap_resource(dev, res);
	if (IS_ERR(mcu->base))
		return PTR_ERR(mcu->base);

	mcu->pctrl = devm_ioremap(dev, HI3620_PCTRL_BASE, 0x1000);
	mcu->pmctrl = devm_ioremap(dev, HI3620_PMCTRL_BASE, 0x1000);
	if (!mcu->pctrl || !mcu->pmctrl) {
		dev_err(dev, "cannot map PCTRL/PMCTRL\n");
		return -ENOMEM;
	}

	mcu->clk = devm_clk_get(dev, NULL);
	if (IS_ERR(mcu->clk)) {
		dev_err(dev, "no mcu clock: %ld\n", PTR_ERR(mcu->clk));
		return PTR_ERR(mcu->clk);
	}
	ret = clk_prepare_enable(mcu->clk);
	if (ret) {
		dev_err(dev, "cannot enable mcu clock: %d\n", ret);
		return ret;
	}

	ret = request_firmware(&fw, "ipps/ipps-v2.bin", dev);
	if (ret) {
		dev_err(dev, "cannot get ipps/ipps-v2.bin: %d\n", ret);
		goto err_clk;
	}
	if (fw->size != MCU_RAM_SIZE) {
		dev_err(dev, "firmware is %zu bytes, expected %d\n",
			fw->size, MCU_RAM_SIZE);
		ret = -EINVAL;
		goto err_fw;
	}

	ram = kmemdup(fw->data, fw->size, GFP_KERNEL);
	if (!ram) {
		ret = -ENOMEM;
		goto err_fw;
	}

	mcu_vendor_max_freq(mcu);
	mcu_apply(mcu, fw, &mcu_policies[0], ram);

	/* One upload per boot: a second mcu_apply() in the same boot leaves the
	 * MCU running the previous policy (v197 read idx 1 after re-uploading
	 * 05 05 05 06), so every A/B comparison needs its own boot. */
	msleep(100);
	dev_info(dev, "hws-mcu %s: runtime idx %u at 100ms\n",
		 mcu_policies[0].name, mcu_runtime_idx(mcu));
	msleep(900);
	dev_info(dev, "hws-mcu %s: runtime idx %u at 1s\n",
		 mcu_policies[0].name, mcu_runtime_idx(mcu));

	for (i = 0; i < 8; i++) {
		u32 f = get_unaligned_be16(ram + MCU_CPU_PROFILE +
					   i * MCU_PROFILE_STRIDE) * 1000;

		if (!f)
			break;
		dev_info(dev, "cpu profile %d: %u MHz\n", i, f / 1000);
	}

	kfree(ram);
	release_firmware(fw);
	return 0;

err_fw:
	release_firmware(fw);
err_clk:
	clk_disable_unprepare(mcu->clk);
	return ret;
}

static const struct of_device_id hi3620_mcu_of_match[] = {
	{ .compatible = "hisilicon,hi3620-mcu" },
	{ }
};

static struct platform_driver hi3620_mcu_driver = {
	.probe = hi3620_mcu_probe,
	.driver = {
		.name = "hi3620-mcu",
		.of_match_table = hi3620_mcu_of_match,
	},
};
builtin_platform_driver(hi3620_mcu_driver);

MODULE_DESCRIPTION("Hi3620 IPPS MCU bring-up (hws10101u)");
MODULE_LICENSE("GPL v2");
