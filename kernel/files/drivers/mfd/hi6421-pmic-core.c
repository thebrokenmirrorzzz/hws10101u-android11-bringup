/*
 * Device driver for Hi6421 IC
 *
 * Copyright (c) <2011-2014> HiSilicon Technologies Co., Ltd.
 *              http://www.hisilicon.com
 * Copyright (c) <2013-2014> Linaro Ltd.
 *              http://www.linaro.org
 *
 * Author: Guodong Xu <guodong.xu@linaro.org>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/mfd/core.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/mfd/hi6421-pmic.h>
#include <linux/irqdomain.h>
#include <linux/irqchip/chained_irq.h>

static const struct resource hi6421_power_key_resources[] = {
	{ .start = 7, .end = 7, .flags = IORESOURCE_IRQ },
	{ .start = 6, .end = 6, .flags = IORESOURCE_IRQ },
};
static const struct mfd_cell hi6421_devs[] = {
	{ .name = "hi6421-regulator", },
	{ .name = "k3v2_power_key", .of_compatible = "hisilicon,k3v2-power-key",
	  .num_resources = ARRAY_SIZE(hi6421_power_key_resources),
	  .resources = hi6421_power_key_resources },
};

static struct regmap_config hi6421_regmap_config = {
	.reg_bits = 32,
	.reg_stride = 4,
	.val_bits = 8,
	.max_register = HI6421_REG_TO_BUS_ADDR(HI6421_REG_MAX),
};

static void hi6421_irq_mask(struct irq_data *d)
{
	struct hi6421_pmic *pmic = irq_data_get_irq_chip_data(d);
	unsigned int reg = (HI6421_IRQM1_REG + (irqd_to_hwirq(d) / 8) * 4);
	regmap_update_bits(pmic->regmap, reg, BIT(irqd_to_hwirq(d) % 8), BIT(irqd_to_hwirq(d) % 8));
}
static void hi6421_irq_unmask(struct irq_data *d)
{
	struct hi6421_pmic *pmic = irq_data_get_irq_chip_data(d);
	unsigned int reg = (HI6421_IRQM1_REG + (irqd_to_hwirq(d) / 8) * 4);
	regmap_update_bits(pmic->regmap, reg, BIT(irqd_to_hwirq(d) % 8), 0);
}
static struct irq_chip hi6421_irq_chip = {
	.name = "hi6421-pmic", .irq_mask = hi6421_irq_mask, .irq_unmask = hi6421_irq_unmask,
};
static int hi6421_irq_map(struct irq_domain *d, unsigned int virq, irq_hw_number_t hwirq)
{
	irq_set_chip_data(virq, d->host_data);
	irq_set_chip_and_handler(virq, &hi6421_irq_chip, handle_level_irq);
	return 0;
}
static const struct irq_domain_ops hi6421_irq_domain_ops = {
	.map = hi6421_irq_map, .xlate = irq_domain_xlate_twocell,
};
static void hi6421_irq_handler(struct irq_desc *desc)
{
	struct hi6421_pmic *pmic = irq_desc_get_handler_data(desc);
	struct irq_chip *chip = irq_desc_get_chip(desc);
	unsigned int status, i;
	if (chip)
		chained_irq_enter(chip, desc);
	for (i = 0; i < 3; i++) {
		if (regmap_read(pmic->regmap, (HI6421_IRQ1_REG + i * 4), &status))
			continue;
		if (status)
			regmap_write(pmic->regmap, (HI6421_IRQ1_REG + i * 4), status);
		while (status) {
			unsigned int bit = __ffs(status);
			generic_handle_irq(irq_find_mapping(pmic->irq_domain, i * 8 + bit));
			status &= ~BIT(bit);
		}
	}
	if (chip)
		chained_irq_exit(chip, desc);
}

static int hi6421_pmic_probe(struct platform_device *pdev)
{
	struct hi6421_pmic *pmic;
	struct resource *res;
	void __iomem *base;
	int ret, irq;

	pmic = devm_kzalloc(&pdev->dev, sizeof(*pmic), GFP_KERNEL);
	if (!pmic)
		return -ENOMEM;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(base))
		return PTR_ERR(base);

	pmic->regmap = devm_regmap_init_mmio_clk(&pdev->dev, NULL, base,
						 &hi6421_regmap_config);
	if (IS_ERR(pmic->regmap)) {
		dev_err(&pdev->dev,
			"regmap init failed: %ld\n", PTR_ERR(pmic->regmap));
		return PTR_ERR(pmic->regmap);
	}

	/* set over-current protection debounce 8ms */
	regmap_update_bits(pmic->regmap, HI6421_OCP_DEB_CTRL_REG,
				(HI6421_OCP_DEB_SEL_MASK
				 | HI6421_OCP_EN_DEBOUNCE_MASK
				 | HI6421_OCP_AUTO_STOP_MASK),
				(HI6421_OCP_DEB_SEL_8MS
				 | HI6421_OCP_EN_DEBOUNCE_ENABLE));

	platform_set_drvdata(pdev, pmic);
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;
	pmic->irq_domain = irq_domain_add_linear(pdev->dev.of_node, 24,
		&hi6421_irq_domain_ops, pmic);
	if (!pmic->irq_domain)
		return -ENOMEM;
	/* 5.4: irq_set_chained_handler() forwards NULL as handler data, which
	 * would wipe pmic and crash the handler on its first regmap access
	 * (observed as "PC is at hi6421_irq_handler+0x8", NULL deref at 0x54).
	 */
	irq_set_chained_handler_and_data(irq, hi6421_irq_handler, pmic);
	ret = mfd_add_devices(&pdev->dev, 0, hi6421_devs,
			ARRAY_SIZE(hi6421_devs), NULL, 0, pmic->irq_domain);
	if (ret) {
		dev_err(&pdev->dev, "add mfd devices failed: %d\n", ret);
		return ret;
	}

	return 0;
}

static int hi6421_pmic_remove(struct platform_device *pdev)
{
	struct hi6421_pmic *pmic = platform_get_drvdata(pdev);
	int irq = platform_get_irq(pdev, 0);
	mfd_remove_devices(&pdev->dev);
	irq_set_chained_handler_and_data(irq, NULL, NULL);
	irq_domain_remove(pmic->irq_domain);

	return 0;
}

static struct of_device_id of_hi6421_pmic_match_tbl[] = {
	{ .compatible = "hisilicon,hi6421-pmic", },
	{ },
};

static struct platform_driver hi6421_pmic_driver = {
	.driver = {
		.name	= "hi6421_pmic",
		.of_match_table = of_hi6421_pmic_match_tbl,
	},
	.probe	= hi6421_pmic_probe,
	.remove	= hi6421_pmic_remove,
};
module_platform_driver(hi6421_pmic_driver);

MODULE_AUTHOR("Guodong Xu <guodong.xu@linaro.org>");
MODULE_DESCRIPTION("Hi6421 PMIC driver");
MODULE_LICENSE("GPL v2");
