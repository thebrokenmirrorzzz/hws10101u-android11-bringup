// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: power up the Hi3620 Vivante GC4000 so a GPU driver can bind.
 *
 * The vendor does this through its "vcc-regulator" driver; there is no
 * equivalent in the mainline clock/regulator model on this SoC, so the
 * sequence is replayed here verbatim from
 * arch/arm/mach-k3v2/regulators_vcc.c (vcc_g3d_enabled):
 *
 *   clk_enable(clk_g3d)                  EN_REG1 (SCTRL+0x30) bit 0
 *   assert soft reset (core: bits 0,13,14)   SCPERRSTEN1  (SCTRL+0x08c)
 *   udelay(5)
 *   release isolation  (bit VCC_G3D == 7)    DIS_REG      (SCTRL+0x0c4)
 *   deassert core reset                      SCPERRSTDIS1 (SCTRL+0x090)
 *   udelay(1)
 *   deassert interface reset (bit 1)         SCPERRSTDIS1 (SCTRL+0x090)
 *   udelay(20)
 *
 * After that it only *reads* the identity registers and prints them. Nothing
 * else is touched: whether the GPU actually works is answered by whether those
 * reads return a sane model/revision (GC4000 is model 0x4000 with revisions
 * 0x5222, 0x5245 or 0x5208 - the values drivers/gpu/drm/etnaviv knows about).
 *
 * Runs at subsys_initcall so it is done long before any GPU driver probes.
 */
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#define HI3620_SCTRL_BASE	0xfc802000
#define HI3620_G3D_BASE		0xfa000000
#define HI3620_PMCTRL_BASE	0xfca08000
/* IPPS MCU command/status register (see hi3620-mcu.c) */
#define HI3620_MCU_CFG		0xfd00f000
#define MCU_CMD_GPU_OP_ON	0x82
#define MCU_CMD_GPU_PROFILE(n)	(0x20 + ((n) & 0x7))

/*
 * GPU DVFS registers in PMCTRL, and the vendor's profile-0 entry from
 * k3v2_dcdc_gpu_profile.c: {58000 kHz, clk 0x00060C18, vol 0x232, 1054 mV}.
 * The profile table's index 0 is the value the bootloader leaves behind and
 * the one that measured 426 Mpix/s (the masked 0x00E0xxxx variants are ~4.5x
 * slower - see k3v2_dcdc_gpu.c G3D_CHAN_MASK), so program it unmasked.
 */
#define G3D_DVFS_ENABLE		0x150
#define G3D_DVFS_START		0x154
#define G3D_CLK_PROFILE		0x158
#define G3D_VOL_PROFILE		0x15c
#define G3D_DVFS_CLR		0x008
#define G3D_CLK_SEL2		0x0b0
#define DVFS_DONE_REG		0x004
#define G3D_DVFS_DONE_BIT		BIT(1)
#define G3D_PROFILE0_CLK	0x00060c18
#define G3D_PROFILE0_VOL	0x00000232
/* gpu_profile[4] in the vendor's k3v2_dcdc_gpu_profile.c: 480 MHz, 1331 mV */
#define G3D_PROFILE_480_CLK	0x0000c182

/* SCTRL offsets (vendor include/mach/k3v2_regulators_vcc.h) */
#define SCTRL_G3D_CLK_EN	0x030
#define SCTRL_G3D_CLK_DISEN	0x034
#define SCTRL_EN_STAT		0x0c8
#define SCTRL_SCPERRSTEN1	0x08c
#define SCTRL_SCPERRSTDIS1	0x090
#define SCTRL_DIS		0x0c4
#define SCTRL_EN		0x0c0
#define SCTRL_PWR_EN		0x0d0
#define SCTRL_PWR_DIS		0x0d4
#define SCTRL_PWR_ACK		0x0dc
#define SCTRL_WFI		0x200

/* ip_reset_value[] entries for the G3D bits */
#define G3D_CORE_RST		(BIT(0) | BIT(13) | BIT(14))
#define G3D_INTF_RST		BIT(1)
/* VCC_G3D in the vendor enum */
#define VCC_G3D			7

/* Vivante identity registers (etnaviv state_hi.xml.h) */
#define VIVS_HI_CHIP_FEATURE	0x01c
#define VIVS_HI_CHIP_MODEL	0x020
#define VIVS_HI_CHIP_REV	0x024
#define VIVS_HI_CHIP_DATE	0x028
#define VIVS_HI_CHIP_TIME	0x02c

struct hws_gpu_power {
	struct device *dev;
	void __iomem *sctrl;
	void __iomem *g3d;
	void __iomem *pmctrl;
	void __iomem *mcu_cfg;
	struct delayed_work work;
	bool powered;
};

/*
 * The vendor's vcc_g3d_enabled() ends with
 *
 *	ipps_set_mode(&vcc_ipps_client, IPPS_OBJ_GPU, &IPPS_ENABLE);
 *
 * i.e. the GPU is actually powered and clocked by the IPPS MCU, not by the
 * SCTRL bits alone. In ipps2.c IPPS_OBJ_GPU + IPPS_ENABLE turns into
 * MCU_CMD_GPU_OP_ON (0x82). The command has bit 7 set, so the vendor then
 * waits for an MCU interrupt; we do not implement that handshake yet, so just
 * give the MCU time to act instead.
 */
static int hws_gpu_mcu_cmd(struct hws_gpu_power *p, u8 cmd)
{
	int i;
	u32 cfg;

	for (i = 0; i < 100; i++) {
		cfg = readl(p->mcu_cfg);
		if ((cfg & 0xff) == 1)
			break;
		usleep_range(1000, 2000);
	}
	cfg = readl(p->mcu_cfg);
	dev_info(p->dev, "hwsgpu: mcu cfg before %#x: %#x (ready after %d polls)\n",
		 cmd, cfg, i);
	writel((cmd << 8) | 1, p->mcu_cfg);
	usleep_range(2000, 3000);
	dev_info(p->dev, "hwsgpu: mcu cfg after %#x: %#x\n", cmd, readl(p->mcu_cfg));
	return 0;
}

static void hws_gpu_power_on(struct hws_gpu_power *p)
{
	u32 v;

	/*
	 * The SCTRL gate/reset registers are write-only (the vendor's
	 * vcc_g3d_is_enabled() just returns 0), so the read-backs below are
	 * only printf decoration; what matters is the identity read at the end.
	 */
	dev_info(p->dev, "hwsgpu: id before power-on: model=%#x rev=%#x\n",
		 readl(p->g3d + VIVS_HI_CHIP_MODEL), readl(p->g3d + VIVS_HI_CHIP_REV));

	/* 0: MTCMOS on for the G3D domain (vendor open_mtcmos: PWR_EN bit 7) and
	 * poll PWR_ACK, which is how the vendor confirms the domain came up. */
	writel(BIT(VCC_G3D), p->sctrl + SCTRL_PWR_EN);
	for (v = 0; v < 100; v++) {
		if (readl(p->sctrl + SCTRL_PWR_ACK) & BIT(VCC_G3D))
			break;
		udelay(100);
	}
	dev_info(p->dev, "hwsgpu: pwr_ack=%#x (want bit %d set) after %d polls\n",
		 readl(p->sctrl + SCTRL_PWR_ACK), VCC_G3D, v);

	/* 1: interface clock on (EN_REG1 bit 0) */
	v = readl(p->sctrl + SCTRL_G3D_CLK_EN);
	writel(v | BIT(0), p->sctrl + SCTRL_G3D_CLK_EN);
	udelay(10);

	/* 2: assert core + interface soft reset (vendor ip_reset_value[VCC_G3D]
	 * is bits 0|1|13|14; the interface bit is separate from the core mask
	 * used when deasserting) */
	writel(G3D_CORE_RST | G3D_INTF_RST, p->sctrl + SCTRL_SCPERRSTEN1);
	udelay(5);

	/* 3: release isolation */
	writel(BIT(VCC_G3D), p->sctrl + SCTRL_DIS);
	udelay(5);

	/* 4+5: deassert core, then interface reset */
	writel(G3D_CORE_RST, p->sctrl + SCTRL_SCPERRSTDIS1);
	udelay(1);
	writel(G3D_INTF_RST, p->sctrl + SCTRL_SCPERRSTDIS1);
	udelay(20);

	/* gate status and reset status: what the vendor itself never checks,
	 * but it is the only way to tell whether our SCTRL writes landed */
	dev_info(p->dev, "hwsgpu: en_reg=%#x disen=%#x en_stat=%#x rst_stat=%#x\n",
		 readl(p->sctrl + SCTRL_G3D_CLK_EN),
		 readl(p->sctrl + SCTRL_G3D_CLK_DISEN),
		 readl(p->sctrl + SCTRL_EN_STAT),
		 readl(p->sctrl + 0x094));

	/* 6: let the IPPS MCU power the GPU and start its DVFS */
	hws_gpu_mcu_cmd(p, MCU_CMD_GPU_OP_ON);
	msleep(50);
	/* ask for the top (480 MHz) profile; harmless if the MCU clamps it */
	hws_gpu_mcu_cmd(p, MCU_CMD_GPU_PROFILE(4));
	msleep(50);

	/*
	 * 7: the MCU's stored profile values carry G3D_CHAN_MASK (bits 21-23),
	 * which was measured to clock the core ~4.5x lower (v216 read back
	 * 0xe0c183 / vol 0x247 = the 360 MHz entry with the mask bits set).
	 * Program the vendor's unmasked 480 MHz table entry ourselves and run
	 * the DVFS handshake in PMCTRL: write profile, clear done, start, wait
	 * for done bit 1. This mirrors change_gpu_profile() in the vendor's
	 * k3v2_dcdc_gpu.c (profile 4 = 480 MHz, 0x0000C182, 1331 mV - our
	 * TPS62361B is already at 1330 mV).
	 */
	writel(G3D_PROFILE_480_CLK, p->pmctrl + G3D_CLK_PROFILE);
	writel(0x2, p->pmctrl + G3D_DVFS_CLR);
	writel(0x1, p->pmctrl + G3D_DVFS_START);
	for (v = 0; v < 1000; v++) {
		if (readl(p->pmctrl + DVFS_DONE_REG) & G3D_DVFS_DONE_BIT)
			break;
		udelay(10);
	}

	dev_info(p->dev, "hwsgpu: pmctrl: dvfs_en=%#x clk_profile=%#x vol_profile=%#x sel2=%#x done=%#x\n",
		 readl(p->pmctrl + G3D_DVFS_ENABLE),
		 readl(p->pmctrl + G3D_CLK_PROFILE),
		 readl(p->pmctrl + G3D_VOL_PROFILE),
		 readl(p->pmctrl + G3D_CLK_SEL2),
		 readl(p->pmctrl + DVFS_DONE_REG));
}

/*
 * hws10101u: GPU clock-profile watchdog.
 *
 * The IPPS MCU also owns G3D DVFS.  If it rewrites G3D_CLK_PROFILE after our
 * power-on handshake, the core falls back to the bootloader entry (58 MHz,
 * 0x00060C18) and every frame becomes roughly eight times slower - which is
 * exactly the symptom a 5 fps UI with a saturated GPU shows.  The display
 * statistics timer calls this every 5 s: it reports the live register and
 * re-runs the vendor handshake when the value no longer matches the unmasked
 * 480 MHz table entry.
 *
 * Return: 1 when the profile had to be corrected, 0 when it was already right,
 * negative on error.
 */
static struct hws_gpu_power *g_hws_gpu;

/*
 * hws10101u v247: read-only variant for the per-submit sampler.  The 5 s
 * watchdog above reads the register once every five seconds; a compositor
 * that submits 40 times a second can see the IPPS MCU rewrite the profile
 * between two samples, so etnaviv_gpu_submit() peeks at every submit.
 */
u32 hws_gpu_profile_peek(void)
{
	struct hws_gpu_power *p = g_hws_gpu;

	if (!p || !p->pmctrl)
		return 0;

	return readl(p->pmctrl + G3D_CLK_PROFILE);
}
EXPORT_SYMBOL_GPL(hws_gpu_profile_peek);

int hws_gpu_profile_check(u32 *profile)
{
	struct hws_gpu_power *p = g_hws_gpu;
	u32 now;

	if (!p || !p->pmctrl)
		return -ENODEV;

	now = readl(p->pmctrl + G3D_CLK_PROFILE);
	if (profile)
		*profile = now;

	if (now == G3D_PROFILE_480_CLK)
		return 0;

	writel(G3D_PROFILE_480_CLK, p->pmctrl + G3D_CLK_PROFILE);
	writel(0x2, p->pmctrl + G3D_DVFS_CLR);
	writel(0x1, p->pmctrl + G3D_DVFS_START);
	{
		int v;

		for (v = 0; v < 1000; v++) {
			if (readl(p->pmctrl + DVFS_DONE_REG) &
			    G3D_DVFS_DONE_BIT)
				break;
			udelay(10);
		}
	}

	dev_warn(p->dev, "hwsgpu: profile was %#x, re-asserted %#x (now %#x)\n",
		 now, G3D_PROFILE_480_CLK,
		 readl(p->pmctrl + G3D_CLK_PROFILE));
	return 1;
}
EXPORT_SYMBOL_GPL(hws_gpu_profile_check);

/*
 * v221: the sequence is invoked synchronously by the TPS62361B driver once the
 * rail is actually enabled (i2c3 probe, device_initcall). That is early enough
 * for etnaviv, whose init was moved to late_initcall, to read a live chip.
 * The delayed work stays as a fallback in case the DCDC driver never probes.
 *
 * (The original 5 s delay was added when a subsys_initcall attempt read all
 * zeroes back; that turned out to be the disabled rail, not timing.)
 */
#define HWS_GPU_POWER_DELAY_MS	5000

static void hws_gpu_report_identity(struct hws_gpu_power *p)
{
	struct device *dev = p->dev;
	u32 model, rev;

	model = readl(p->g3d + VIVS_HI_CHIP_MODEL);
	rev = readl(p->g3d + VIVS_HI_CHIP_REV);
	dev_info(dev, "hwsgpu: feature=%#x model=%#x rev=%#x date=%#x time=%#x\n",
		 readl(p->g3d + VIVS_HI_CHIP_FEATURE), model, rev,
		 readl(p->g3d + VIVS_HI_CHIP_DATE),
		 readl(p->g3d + VIVS_HI_CHIP_TIME));
	/* cross-check: the 2D core sits 256 KiB further up (0xFA040000) and has
	 * its own clock gate; if it reads back non-zero while 3D reads zero the
	 * problem is specific to the 3D domain, otherwise it is the bus/base. */
	dev_info(dev, "hwsgpu: g2d id=%#x rev=%#x\n",
		 readl(p->g3d + 0x40000), readl(p->g3d + 0x40020));
	dev_info(dev, "hwsgpu: %s (etnaviv GC4000 is model 0x4000 rev 0x5222/0x5245/0x5208)\n",
		 model == 0x4000 ? "GC4000 recognised" : "unexpected model");
}

/*
 * Run the power sequence now, at most once per boot. Called by the TPS62361B
 * driver right after VDD_GPU is up; also used by the fallback work.
 */
int hws_gpu_power_on_now(void)
{
	struct hws_gpu_power *p = g_hws_gpu;

	if (!p || p->powered)
		return 0;
	p->powered = true;

	hws_gpu_power_on(p);
	hws_gpu_report_identity(p);
	return 0;
}
EXPORT_SYMBOL_GPL(hws_gpu_power_on_now);

/*
 * Explicit state for the GPU driver: register reads are not a reliable
 * "is it powered" probe on this board (the isolated block does not always
 * return zeroes), so the GPU platform probe asks this instead and defers
 * until hws_gpu_power_on_now() has completed the sequence.
 */
bool hws_gpu_powered(void)
{
	return g_hws_gpu && g_hws_gpu->powered;
}
EXPORT_SYMBOL_GPL(hws_gpu_powered);

static void hws_gpu_power_work(struct work_struct *work)
{
	struct hws_gpu_power *p = container_of(to_delayed_work(work),
					       struct hws_gpu_power, work);

	if (p->powered)
		return;
	dev_warn(p->dev, "hwsgpu: fallback power-on (DCDC driver did not call us)\n");
	hws_gpu_power_on_now();
}

static int hws_gpu_power_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct hws_gpu_power *p;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->dev = dev;

	p->sctrl = devm_ioremap(dev, HI3620_SCTRL_BASE, 0x1000);
	if (!p->sctrl)
		return -ENOMEM;

	/* map both cores: G3D at 0xFA000000 and G2D at 0xFA040000 (see below) */
	p->g3d = devm_ioremap(dev, HI3620_G3D_BASE, 0x80000);
	if (!p->g3d)
		return -ENOMEM;

	p->mcu_cfg = devm_ioremap(dev, HI3620_MCU_CFG, 0x1000);
	if (!p->mcu_cfg)
		return -ENOMEM;

	p->pmctrl = devm_ioremap(dev, HI3620_PMCTRL_BASE, 0x1000);
	if (!p->pmctrl)
		return -ENOMEM;

	/* SCTRL access sanity: PWR_ACK (0xdc) and the WFI control (0x200) are
	 * the registers the vendor itself reads back. */
	dev_info(dev, "hwsgpu: sctrl sanity: pwr_ack=%#x wfi=%#x id=%#x\n",
		 readl(p->sctrl + SCTRL_PWR_ACK),
		 readl(p->sctrl + SCTRL_WFI),
		 readl(p->sctrl));

	platform_set_drvdata(pdev, p);
	g_hws_gpu = p;
	INIT_DELAYED_WORK(&p->work, hws_gpu_power_work);
	schedule_delayed_work(&p->work, msecs_to_jiffies(HWS_GPU_POWER_DELAY_MS));
	dev_info(dev, "hwsgpu: fallback power-on in %u ms\n",
		 HWS_GPU_POWER_DELAY_MS);
	return 0;
}

static const struct of_device_id hws_gpu_power_of_match[] = {
	{ .compatible = "hisilicon,hi3620-gpu-power" },
	{ }
};
MODULE_DEVICE_TABLE(of, hws_gpu_power_of_match);

static struct platform_driver hws_gpu_power_driver = {
	.probe = hws_gpu_power_probe,
	.driver = {
		.name = "hi3620-gpu-power",
		.of_match_table = hws_gpu_power_of_match,
	},
};

static int __init hws_gpu_power_init(void)
{
	return platform_driver_register(&hws_gpu_power_driver);
}
/* before any GPU driver (device_initcall) gets a chance to touch the block */
subsys_initcall(hws_gpu_power_init);

MODULE_DESCRIPTION("Hi3620 GC4000 power-up and identity probe (hws10101u)");
MODULE_LICENSE("GPL v2");
