// SPDX-License-Identifier: GPL-2.0
/*
 * hws10101u (Hi3620/K3V2) dwc2 gadget glue.
 *
 * 主线 dwc2 没有这块板子的板级知识，这里补齐三件事：
 *   1. FIFO 布局（vendor usb_phy.c 的 8 个专用 TX FIFO）；
 *   2. USB 多路开关的 PL061 直写（否则 ID/VBUS 检测把 5V 开关切错方向）；
 *   3. UTMI PHY 的 SCTRL/PCTRL 上电序列 + usbphy_clk + 两路 regulator。
 * 序列数值逐条来自原厂 3.0.8 内核 mach-k3v2/usb_phy.c，见 3.18 树的
 * hi3620.c 首次移植记录。
 */
#include <linux/kernel.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/regulator/consumer.h>

#include "core.h"

/* GRXFSIZ/GNPTXFSIZ/DPTXFSIZN 与主线 dwc2 相同的寄存器布局。 */
void hi3620_init_fifo(struct dwc2_hsotg *hsotg)
{
	unsigned int ep;

	dwc2_writel(hsotg, 0x00000200, GRXFSIZ);
	dwc2_writel(hsotg, 0x01000200, GNPTXFSIZ);
	for (ep = 1; ep <= 8; ep++)
		dwc2_writel(hsotg, (0x200 + ep * 0x100) | (0x100 << 16),
			    DPTXFSIZN(ep));
}

static int hi3620_pl061_output(phys_addr_t phys, unsigned int bit, int value)
{
	void __iomem *base;
	unsigned int mask = BIT(bit);

	base = ioremap(phys, 0x1000);
	if (!base)
		return -ENOMEM;

	writeb(value ? mask : 0, base + (mask << 2));
	writeb(readb(base + 0x400) | mask, base + 0x400);
	writeb(value ? mask : 0, base + (mask << 2));
	iounmap(base);
	return 0;
}

/*
 * USB ID/VBUS 多路开关：vendor mach-k3v2/usb_switch.c 的 GPIO 直写序列。
 * 顺序和方向都不能动，切错一次 5V 开关整块板子就没 USB 了。
 */
void hi3620_usb_switch_device(void)
{
	int out5v, ap5v, id, balong;

	out5v = hi3620_pl061_output(0xfc810000, 2, 0);
	ap5v = hi3620_pl061_output(0xfc818000, 1, 1);
	id = hi3620_pl061_output(0xfc808000, 5, 0);
	balong = hi3620_pl061_output(0xfc80e000, 4, 0);

	if (out5v || ap5v || id || balong)
		pr_err("dwc2-hi3620: USB switch direct GPIO failed %d/%d/%d/%d\n",
		       out5v, ap5v, id, balong);
}

static struct clk *hi3620_phy_clk;
static bool hi3620_keep_boot_phy;

static int __init hi3620_usbkeep_setup(char *str)
{
	hi3620_keep_boot_phy = true;
	return 1;
}
__setup("k3usbkeep", hi3620_usbkeep_setup);

/*
 * UTMI PHY 上电：regulator + usbphy_clk + SCTRL/PCTRL 序列。
 * 与 3.18 版的差异：regulator 改为自取（主线 platform.c 的 supplies
 * 名字是 vusb_d/vusb_a，与本板 DTS 的 usb20-vcc/usbphy-vcc 不匹配）。
 */
void hi3620_usb_phy_enable(struct dwc2_hsotg *hsotg)
{
	static const char *const names[] = { "usb20-vcc", "usbphy-vcc" };
	struct regulator_bulk_data supplies[ARRAY_SIZE(names)];
	void __iomem *sctrl;
	void __iomem *pctrl;
	u32 v;
	int i, ret;

	for (i = 0; i < ARRAY_SIZE(supplies); i++) {
		supplies[i].supply = names[i];
		supplies[i].consumer = NULL;
	}

	ret = devm_regulator_bulk_get(hsotg->dev, ARRAY_SIZE(supplies),
				      supplies);
	if (ret) {
		dev_warn(hsotg->dev, "dwc2-hi3620: USB regulators: %d\n", ret);
	} else {
		ret = regulator_bulk_enable(ARRAY_SIZE(supplies), supplies);
		if (ret)
			dev_warn(hsotg->dev, "dwc2-hi3620: USB regulator enable: %d\n",
				 ret);
	}

	if (!hi3620_phy_clk) {
		hi3620_phy_clk = clk_get(NULL, "usbphy_clk");
		if (IS_ERR(hi3620_phy_clk)) {
			pr_err("dwc2-hi3620: no usbphy_clk: %ld\n",
			       PTR_ERR(hi3620_phy_clk));
			hi3620_phy_clk = NULL;
		}
	}
	if (hi3620_phy_clk)
		clk_prepare_enable(hi3620_phy_clk);

	if (hi3620_keep_boot_phy)
		return;

	sctrl = ioremap(0xfc802000, 0x1000);
	pctrl = ioremap(0xfca09000, 0x400);
	if (!sctrl || !pctrl) {
		if (pctrl)
			iounmap(pctrl);
		if (sctrl)
			iounmap(sctrl);
		return;
	}

	writel(BIT(17) | BIT(28) | BIT(31), sctrl + 0x0a4);
	writel(BIT(24), sctrl + 0x08c);
	pr_emerg("dwc2-hi3620: phy seq start (sctrl a4/8c written)\n");

	v = readl(pctrl + 0x40);
	v &= ~BIT(0);
	v |= BIT(31);
	v &= ~BIT(9);
	v |= 0x3 << 10;
	v &= ~(0x7 << 17);
	v |= 0x6 << 17;
	writel(v, pctrl + 0x40);

	v = readl(pctrl + 0x44);
	v &= ~0x3f;
	v |= 0x03 | (0x0a << 2) | BIT(15) | BIT(17) | (0x1 << 6);
	v &= ~(0x3 << 17);
	v |= 0x1 << 17;
	writel(v, pctrl + 0x44);

	v = readl(pctrl + 0x1f4);
	v &= ~((0x3 << 1) | (0x3 << 8) | (0x3 << 10));
	v |= (0x1 << 1) | (0x3 << 8) | (0x1 << 10);
	writel(v, pctrl + 0x1f4);

	v = readl(pctrl + 0x00);
	v &= ~BIT(7);
	writel(v, pctrl + 0x00);

	v = readl(pctrl + 0x38);
	v &= ~(BIT(0) | BIT(5) | BIT(6));
	writel(v, pctrl + 0x38);

	v = readl(pctrl + 0x3c);
	v &= ~BIT(8);
	v &= ~BIT(9);
	v &= ~(0x7 << 2);
	v |= BIT(5);
	writel(v, pctrl + 0x3c);

	writel(BIT(24), sctrl + 0x30);
	udelay(10);
	writel(BIT(24), sctrl + 0x090);
	writel(BIT(31), sctrl + 0x0a8);
	udelay(1000);
	writel(BIT(17), sctrl + 0x50);
	writel(BIT(28), sctrl + 0x0a8);
	udelay(1);
	writel(BIT(17), sctrl + 0x0a8);
	udelay(1);

	for (i = 0; i < 1000; i++) {
		if (readl(sctrl + 0x58) & BIT(17))
			break;
		writel(BIT(17), sctrl + 0x50);
		udelay(10);
	}
	pr_emerg("dwc2-hi3620: phy poll tries=%d status=%08x sctrl40=%08x\n",
		 i, readl(sctrl + 0x58), readl(sctrl + 0x40));
	pr_emerg("dwc2-hi3620: pctrl 00=%08x 38=%08x 3c=%08x 40=%08x 44=%08x 1f4=%08x\n",
		 readl(pctrl + 0x00), readl(pctrl + 0x38), readl(pctrl + 0x3c),
		 readl(pctrl + 0x40), readl(pctrl + 0x44), readl(pctrl + 0x1f4));

	/* Hand the raw facts to the panic bottom-line dumper (mach-hisi). */
	{
		extern u32 k3_usb_diag_tries;
		extern u32 k3_usb_diag_status;
		extern u32 k3_usb_diag_sctrl40;
		extern u32 k3_usb_diag_pctrl[6];
		extern bool k3_usb_diag_valid;
		unsigned int n;

		k3_usb_diag_tries = i;
		k3_usb_diag_status = readl(sctrl + 0x58);
		k3_usb_diag_sctrl40 = readl(sctrl + 0x40);
		k3_usb_diag_pctrl[0] = readl(pctrl + 0x00);
		k3_usb_diag_pctrl[1] = readl(pctrl + 0x38);
		k3_usb_diag_pctrl[2] = readl(pctrl + 0x3c);
		k3_usb_diag_pctrl[3] = readl(pctrl + 0x40);
		k3_usb_diag_pctrl[4] = readl(pctrl + 0x44);
		k3_usb_diag_pctrl[5] = readl(pctrl + 0x1f4);
		k3_usb_diag_valid = true;
	}

	mdelay(1);
	iounmap(pctrl);
	iounmap(sctrl);
}
