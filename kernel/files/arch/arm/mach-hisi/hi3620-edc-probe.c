// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: read-only Hi3620 EDC0 register probe.
 *
 * v199 tried to take the framebuffer over from simple-framebuffer and touch
 * EDC0 at probe time. That hung the kernel before init: the vendor driver
 * always does clk_enable(edc_clk) before going anywhere near these registers
 * (drivers/video/k3/k3_fb.c:1015, 1102, 2258, 2700), and it also runs an
 * "clk_edc0_rst" pulse sequence. Reading an unclocked block stalls the bus.
 *
 * This driver therefore does the minimum possible: enable clk_edc0 through the
 * clock framework, read the display registers, print them, and leave everything
 * else alone. No writes, no framebuffer, no pan. Its only job is to tell us
 * what the bootloader actually programmed, so the next step (colour-order bit
 * and page flipping) can be built on measured values instead of assumptions.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

/* EDC0 register offsets (vendor drivers/video/k3/edc_reg.h) */
#define EDC_CH1L_ADDR		0x004
#define EDC_CH1_STRIDE		0x00c
#define EDC_CH1_SIZE		0x014
#define EDC_CH1_CTL		0x018
#define EDC_CH2L_ADDR		0x024
#define EDC_CH2_STRIDE		0x02c
#define EDC_CH2_SIZE		0x034
#define EDC_CH2_CTL		0x038
#define EDC_CH12_OVLY		0x044
#define EDC_DISP_SIZE		0x090
#define EDC_DISP_CTL		0x094
#define EDC_INTS		0x0a0
#define EDC_INTE		0x0a4

#define CH2_PIX_FMT_SHIFT	16
#define CH2_PIX_FMT_MASK	(0x7 << CH2_PIX_FMT_SHIFT)
#define CH2_BGR			BIT(19)
#define CH2_EN			BIT(21)
#define CH1_PIX_FMT_SHIFT	16
#define CH1_PIX_FMT_MASK	(0x7 << CH1_PIX_FMT_SHIFT)
#define CH1_BGR			BIT(19)
#define CH1_EN			BIT(24)
#define CH1_ROT_SHIFT		21
#define CH1_ROT_MASK		(0x3 << CH1_ROT_SHIFT)
#define DISP_CFG_OK		BIT(1)
#define DISP_PIX_FMT_SHIFT	6
#define DISP_PIX_FMT_MASK	(0x3 << DISP_PIX_FMT_SHIFT)
#define DISP_EDC_EN		BIT(10)
#define DISP_DITHER		BIT(8)

static const struct {
	unsigned int off;
	const char *name;
} edc_dumps[] = {
	{ EDC_CH1L_ADDR,	"ch1_addr" },
	{ EDC_CH1_STRIDE,	"ch1_stride" },
	{ EDC_CH1_SIZE,		"ch1_size" },
	{ EDC_CH1_CTL,		"ch1_ctl" },
	{ EDC_CH2L_ADDR,	"ch2_addr" },
	{ EDC_CH2_STRIDE,	"ch2_stride" },
	{ EDC_CH2_SIZE,		"ch2_size" },
	{ EDC_CH2_CTL,		"ch2_ctl" },
	{ EDC_CH12_OVLY,	"ch12_ovly" },
	{ EDC_DISP_SIZE,	"disp_size" },
	{ EDC_DISP_CTL,		"disp_ctl" },
	{ EDC_INTS,		"ints" },
	{ EDC_INTE,		"inte" },
};

/*
 * Probe deliberately does *nothing* to the hardware: it only schedules the
 * dump. The read happens 180 s later, once userspace is up and the relay has
 * already produced a full boot log, so if touching the block still stalls the
 * bus we keep the evidence up to that point instead of losing everything like
 * v199 did.
 */
#define HWS_EDC_DUMP_DELAY_MS	180000

struct hi3620_edc {
	struct device *dev;
	void __iomem *base;
	struct delayed_work dump_work;
};

static void hi3620_edc_dump(struct work_struct *work)
{
	struct hi3620_edc *edc = container_of(to_delayed_work(work),
					      struct hi3620_edc, dump_work);
	struct device *dev = edc->dev;
	struct clk *clk;
	u32 ch1_ctl, ch2_ctl, disp_ctl;
	int i, ret;

	clk = clk_get(dev, "edc0");
	if (IS_ERR(clk))
		clk = clk_get(NULL, "clk_edc0");
	if (IS_ERR(clk)) {
		dev_warn(dev, "hwsedc: no edc0 clock (%ld), not touching registers\n",
			 PTR_ERR(clk));
		return;
	}
	ret = clk_prepare_enable(clk);
	if (ret) {
		dev_warn(dev, "hwsedc: cannot enable edc0 clock: %d\n", ret);
		return;
	}
	dev_info(dev, "hwsedc: edc0 clock enabled, reading registers\n");

	/* let the clock settle before the first register access */
	usleep_range(1000, 2000);

	for (i = 0; i < ARRAY_SIZE(edc_dumps); i++)
		dev_info(dev, "hwsedc: %-11s = %#010x\n", edc_dumps[i].name,
			 readl(edc->base + edc_dumps[i].off));

	ch1_ctl = readl(edc->base + EDC_CH1_CTL);
	ch2_ctl = readl(edc->base + EDC_CH2_CTL);
	disp_ctl = readl(edc->base + EDC_DISP_CTL);

	dev_info(dev, "hwsedc: ch1 pixfmt=%u bgr=%u en=%u rot=%u\n",
		 (ch1_ctl & CH1_PIX_FMT_MASK) >> CH1_PIX_FMT_SHIFT,
		 !!(ch1_ctl & CH1_BGR), !!(ch1_ctl & CH1_EN),
		 (ch1_ctl & CH1_ROT_MASK) >> CH1_ROT_SHIFT);
	dev_info(dev, "hwsedc: ch2 pixfmt=%u bgr=%u en=%u\n",
		 (ch2_ctl & CH2_PIX_FMT_MASK) >> CH2_PIX_FMT_SHIFT,
		 !!(ch2_ctl & CH2_BGR), !!(ch2_ctl & CH2_EN));
	dev_info(dev, "hwsedc: disp out_pixfmt=%u edc_en=%u cfg_ok=%u dither=%u\n",
		 (disp_ctl & DISP_PIX_FMT_MASK) >> DISP_PIX_FMT_SHIFT,
		 !!(disp_ctl & DISP_EDC_EN), !!(disp_ctl & DISP_CFG_OK),
		 !!(disp_ctl & DISP_DITHER));
	dev_info(dev, "hwsedc: dump done\n");
}

static int hi3620_edc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct hi3620_edc *edc;
	struct resource *res;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -ENODEV;

	edc = devm_kzalloc(dev, sizeof(*edc), GFP_KERNEL);
	if (!edc)
		return -ENOMEM;
	edc->dev = dev;

	edc->base = devm_ioremap(dev, res->start, resource_size(res));
	if (!edc->base)
		return -ENOMEM;

	platform_set_drvdata(pdev, edc);
	INIT_DELAYED_WORK(&edc->dump_work, hi3620_edc_dump);
	schedule_delayed_work(&edc->dump_work,
			      msecs_to_jiffies(HWS_EDC_DUMP_DELAY_MS));
	dev_info(dev, "hwsedc: registered, register dump in %u s\n",
		 HWS_EDC_DUMP_DELAY_MS / 1000);
	return 0;
}

static const struct of_device_id hi3620_edc_of_match[] = {
	{ .compatible = "hisilicon,hi3620-edc" },
	{ }
};
MODULE_DEVICE_TABLE(of, hi3620_edc_of_match);

static struct platform_driver hi3620_edc_driver = {
	.probe = hi3620_edc_probe,
	.driver = {
		.name = "hi3620-edc",
		.of_match_table = hi3620_edc_of_match,
	},
};
builtin_platform_driver(hi3620_edc_driver);

MODULE_DESCRIPTION("Hi3620 EDC0 read-only register probe (hws10101u)");
MODULE_LICENSE("GPL v2");
