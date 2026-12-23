// SPDX-License-Identifier: GPL-2.0-only
/*
 * hws10101u: TPS62361B GPU core supply on I2C3.
 *
 * The GPU's VDD_GPU rail is not one of the hi6421 outputs: this board
 * (PROD_FEATURE_GPU_DCDC_SUPPLY == 1) carries a discrete TPS6236x buck on
 * I2C3 address 0x60, enabled by GPIO2_3. The vendor drives it purely through
 * the regulator framework:
 *
 *   board-k3v2oem1.c        hisik3_i2c_gpudcdc_devs -> bus 3, 0x60
 *   extral_dynamic_dcdc.c   vcc_extral_dynamic_dcdc_enable/set_voltage
 *   k3v2_regulators_vcc.c   VCC_G3D.supply_regulator = VCC_EXTRAL_DYNAMIC_DCDC
 *   gc_hal_kernel_os.c      regulator_enable(vcc_g3d) when the 3D core is
 *                           powered
 *
 * so without this driver our GPU power-up sequence leaves the core unpowered
 * and every identity register reads 0.
 *
 * Register layout (extral_dynamic_dcdc.c):
 *   reg 0x03  VSEL for SET3   (S10 straps VSEL0=VSEL1=high)
 *   reg 0x06  RAMPCTRL, vendor writes 0x62 once at probe
 *   reg 0x08  ID0
 *   vout = 500 mV + (reg & 0x7f) * 10 mV   (TPS62361B)
 *   reg   = (reg & 0x80) | step
 *
 * 1330 mV is the vendor's 480 MHz GPU profile voltage (gpu_profile[4] in
 * k3v2_dcdc_gpu_profile.c is 1331000 uV; the 10 mV step rounds to 1330).
 *
 * This driver deliberately does not register with the regulator framework:
 * there is exactly one consumer (our GPU bring-up) and the point right now is
 * to observe every register access in the boot log.
 */
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/of.h>

#define TPS_REG_VSEL3		0x03
#define TPS_REG_RAMPCTRL	0x06
#define TPS_REG_ID0		0x08
#define TPS_REG_ID1		0x09
#define TPS_RAMP_VALUE		0x62
#define TPS62361B_MIN_UV	500000
#define TPS62361B_STEP_UV	10000
#define TPS_GPU_TARGET_UV	1330000

/* hi3620-gpu-power.c: SCTRL MTCMOS/reset + IPPS MCU, called once per boot */
extern int hws_gpu_power_on_now(void);

static int tps_read(struct i2c_client *c, u8 reg, const char *what)
{
	int v = i2c_smbus_read_byte_data(c, reg);

	if (v < 0)
		dev_err(&c->dev, "hwsdcdc: read %s (reg %#x) failed: %d\n",
			what, reg, v);
	return v;
}

static int tps_write(struct i2c_client *c, u8 reg, u8 val, const char *what)
{
	int ret = i2c_smbus_write_byte_data(c, reg, val);

	if (ret)
		dev_err(&c->dev, "hwsdcdc: write %s (reg %#x) failed: %d\n",
			what, reg, ret);
	return ret;
}

static int tps6236x_probe(struct i2c_client *client,
			  const struct i2c_device_id *id)
{
	struct device *dev = &client->dev;
	struct gpio_desc *en;
	int id0, id1, vsel, ret, step;

	if (!i2c_check_functionality(client->adapter,
				     I2C_FUNC_SMBUS_BYTE_DATA)) {
		dev_err(dev, "hwsdcdc: adapter lacks SMBUS byte access\n");
		return -EIO;
	}

	id0 = tps_read(client, TPS_REG_ID0, "ID0");
	id1 = tps_read(client, TPS_REG_ID1, "ID1");
	vsel = tps_read(client, TPS_REG_VSEL3, "VSEL3");
	dev_info(dev, "hwsdcdc: id0=%#x id1=%#x set3=%#x (%d mV out of reset)\n",
		 id0, id1, vsel,
		 vsel < 0 ? -1 : (TPS62361B_MIN_UV +
				 (vsel & 0x7f) * TPS62361B_STEP_UV) / 1000);
	if (id0 < 0 || vsel < 0)
		return -ENODEV;

	/* vendor probe writes the ramp control once, before any voltage */
	ret = tps_write(client, TPS_REG_RAMPCTRL, TPS_RAMP_VALUE, "RAMPCTRL");
	if (ret)
		return ret;

	/*
	 * Preserve bit 7 like the vendor does. Step for 1330 mV:
	 * (1330000 - 500000) / 10000 = 83.
	 */
	step = (TPS_GPU_TARGET_UV - TPS62361B_MIN_UV) / TPS62361B_STEP_UV;
	ret = tps_write(client, TPS_REG_VSEL3, (vsel & 0x80) | step, "VSEL3");
	if (ret)
		return ret;

	vsel = tps_read(client, TPS_REG_VSEL3, "VSEL3 back");
	dev_info(dev, "hwsdcdc: set3 now %#x -> %d mV (target %d mV)\n",
		 vsel,
		 vsel < 0 ? -1 : (TPS62361B_MIN_UV +
				 (vsel & 0x7f) * TPS62361B_STEP_UV) / 1000,
		 TPS_GPU_TARGET_UV / 1000);

	/*
	 * Enable. This is GPIO2_3 in the vendor numbering; the vendor never
	 * touches the IOMUX for it, so the pad is expected to be in GPIO mode
	 * already (the bootloader leaves it that way).
	 */
	en = devm_gpiod_get(dev, "enable", GPIOD_OUT_HIGH);
	if (IS_ERR(en)) {
		/* -EPROBE_DEFER must propagate so the bus core retries later */
		ret = PTR_ERR(en);
		dev_err(dev, "hwsdcdc: enable gpio failed: %d\n", ret);
		return ret;
	}
	msleep(2);
	dev_info(dev, "hwsdcdc: enable gpio driven high (value=%d)\n",
		 gpiod_get_value_cansleep(en));

	/*
	 * The rail is live now, so run the GPU power sequence (SCTRL MTCMOS /
	 * resets + IPPS MCU). etnaviv's init runs at late_initcall, i.e. after
	 * every device_initcall (including this i2c probe), so by the time it
	 * binds the identity registers read 0x4000/0x5222 instead of 0.
	 */
	ret = hws_gpu_power_on_now();
	dev_info(dev, "hwsdcdc: gpu power-on %s (%d)\n",
		 ret ? "failed" : "done", ret);
	return ret;
}

static const struct i2c_device_id tps6236x_ids[] = {
	{ "tps62361b", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tps6236x_ids);

static const struct of_device_id tps6236x_of_match[] = {
	{ .compatible = "ti,tps62361b" },
	{ }
};
MODULE_DEVICE_TABLE(of, tps6236x_of_match);

static struct i2c_driver tps6236x_driver = {
	.driver = {
		.name = "tps6236x-hws",
		.of_match_table = tps6236x_of_match,
	},
	.probe = tps6236x_probe,
	.id_table = tps6236x_ids,
};

static int __init tps6236x_init(void)
{
	return i2c_add_driver(&tps6236x_driver);
}
/*
 * Before the GPU power driver's deferred work (+5 s) and before anything can
 * touch the GPU. i2c_add_driver() is safe at this point: the I2C3 adapter is
 * a platform device created by of_platform_populate at arch_initcall_sync.
 */
subsys_initcall(tps6236x_init);

static void __exit tps6236x_exit(void)
{
	i2c_del_driver(&tps6236x_driver);
}
module_exit(tps6236x_exit);

MODULE_DESCRIPTION("TPS62361B GPU core supply (hws10101u, I2C3 0x60)");
MODULE_LICENSE("GPL v2");
