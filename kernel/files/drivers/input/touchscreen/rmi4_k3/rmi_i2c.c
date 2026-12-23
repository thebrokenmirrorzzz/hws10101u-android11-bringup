/*
 * Copyright (c) 2011 Synaptics Incorporated
 * Copyright (c) 2011 Unixphere
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

#define COMMS_DEBUG 0

#define IRQ_DEBUG 0

#if COMMS_DEBUG || IRQ_DEBUG
#define DEBUG
#endif

#include <linux/kernel.h>
#include <linux/lockdep.h>
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/pm.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/irq.h>
#include "rmi.h"

#include <linux/regulator/consumer.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/err.h>
#include <linux/io.h>

/* 3.18 移植：原厂用板级 platform_data 传 GPIO/供电回调，这里改成设备树。 */
static struct gpio_desc *k3_attn_gpio;


#define RMI_PAGE_SELECT_REGISTER 0xff
#define RMI_I2C_PAGE(addr) (((addr) >> 8) & 0xff)

static char *phys_proto_name = "i2c";
int tp_probe_status = 0;
struct rmi_i2c_data {
	struct mutex page_mutex;
	int page;
	int enabled;
	int irq;
	int irq_flags;
	struct rmi_phys_device *phys;
};

irqreturn_t rmi_i2c_irq_thread(int irq, void *p)
{
	struct rmi_phys_device *phys = p;
	struct rmi_device *rmi_dev = phys->rmi_dev;
	struct rmi_driver *driver = rmi_dev->driver;
	static unsigned long win_start;
	static unsigned int win_cnt;

	/*
	 * 设备树里 attn 是 ACTIVE_LOW，gpiod_get_value 返回逻辑值：
	 * 1 = 已拉低 = 控制器请求服务，0 = 已释放。
	 *
	 * 中断改成下降沿之后，仍要在这里做一次确认：如果进线程时 ATTN
	 * 已经释放，说明这条边沿是屏蔽期间积压的旧事件，不必再跑一遍 I2C。
	 */
	if (k3_attn_gpio && !gpiod_get_value(k3_attn_gpio)) {
		phys->info.attn_count++;
		return IRQ_HANDLED;
	}

	/*
	 * 风暴看门狗：正常情况下触摸上报频率是几十 Hz，1 秒内进线程超过
	 * 300 次就一定是异常（电平卡低 / ATTN 没释放 / 从设备没应答）。
	 * 只告警不丢事件，避免万一真丢触摸；之前的 level 触发就是在这里
	 * 无声无息地堆到十万次，把 CPU0 占死。
	 */
	if (!win_start || time_after(jiffies, win_start + HZ)) {
		if (win_start && win_cnt > 300)
			dev_err(phys->dev, "attn storm: %u irqs in last second\n",
				win_cnt);
		win_start = jiffies;
		win_cnt = 0;
	}
	win_cnt++;

	/*
	 * 边沿触发下不能依赖"还有数据会再来一次中断"：如果一次没有把报告
	 * 读干净，ATTN 会一直是低，再也不会产生下降沿，触摸就假死了。
	 * 所以这里最多补跑 4 轮，直到 ATTN 释放为止（有上限，不会变成风暴）。
	 */
	{
		int i;
		for (i = 0; i < 4; i++) {
			if (k3_attn_gpio && !gpiod_get_value(k3_attn_gpio))
				break;
			phys->info.attn_count++;
			if (driver && driver->irq_handler && rmi_dev)
				driver->irq_handler(rmi_dev, irq);
		}
	}

	return IRQ_HANDLED;
}

/*
 * rmi_set_page - Set RMI page
 * @phys: The pointer to the rmi_phys_device struct
 * @page: The new page address.
 *
 * RMI devices have 16-bit addressing, but some of the physical
 * implementations (like SMBus) only have 8-bit addressing. So RMI implements
 * a page address at 0xff of every page so we can reliable page addresses
 * every 256 registers.
 *
 * The page_mutex lock must be held when this function is entered.
 *
 * Returns zero on success, non-zero on failure.
 */
static int rmi_set_page(struct rmi_phys_device *phys, unsigned int page)
{
	struct i2c_client *client = to_i2c_client(phys->dev);
	struct rmi_i2c_data *data = phys->data;
	char txbuf[2] = {RMI_PAGE_SELECT_REGISTER, page};
	int retval;

#if COMMS_DEBUG
	dev_dbg(&client->dev, "RMI4 I2C writes 3 bytes: %02x %02x\n",
		txbuf[0], txbuf[1]);
#endif
	phys->info.tx_count++;
	phys->info.tx_bytes += sizeof(txbuf);
	retval = i2c_master_send(client, txbuf, sizeof(txbuf));
	if (retval != sizeof(txbuf)) {
		phys->info.tx_errs++;
		dev_err(&client->dev,
			"%s: set page failed: %d.", __func__, retval);
		return (retval < 0) ? retval : -EIO;
	}
	data->page = page;
	return 0;
}

static int rmi_i2c_write_block(struct rmi_phys_device *phys, u16 addr, u8 *buf,
			       int len)
{
	struct i2c_client *client = to_i2c_client(phys->dev);
	struct rmi_i2c_data *data = phys->data;
	u8 txbuf[len + 1];
	int retval;
#if	COMMS_DEBUG
	int i;
#endif

	txbuf[0] = addr & 0xff;
	memcpy(txbuf + 1, buf, len);

	mutex_lock(&data->page_mutex);

	if (RMI_I2C_PAGE(addr) != data->page) {
		retval = rmi_set_page(phys, RMI_I2C_PAGE(addr));
		if (retval < 0)
			goto exit;
	}

#if COMMS_DEBUG
	dev_dbg(&client->dev, "RMI4 I2C writes %d bytes: ", sizeof(txbuf));
	for (i = 0; i < sizeof(txbuf); i++)
		dev_dbg(&client->dev, "%02x ", txbuf[i]);
	dev_dbg(&client->dev, "\n");
#endif

	phys->info.tx_count++;
	phys->info.tx_bytes += sizeof(txbuf);
	retval = i2c_master_send(client, txbuf, sizeof(txbuf));
	if (retval < 0)
		phys->info.tx_errs++;

exit:
	mutex_unlock(&data->page_mutex);
	return retval;
}

static int rmi_i2c_write(struct rmi_phys_device *phys, u16 addr, u8 data)
{
	int retval = rmi_i2c_write_block(phys, addr, &data, 1);
	return (retval < 0) ? retval : 0;
}

static int rmi_i2c_read_block(struct rmi_phys_device *phys, u16 addr, u8 *buf,
			      int len)
{
	struct i2c_client *client = to_i2c_client(phys->dev);
	struct rmi_i2c_data *data = phys->data;
	u8 txbuf[1] = {addr & 0xff};
	int retval;
#if	COMMS_DEBUG
	int i;
#endif

	mutex_lock(&data->page_mutex);

	if (RMI_I2C_PAGE(addr) != data->page) {
		retval = rmi_set_page(phys, RMI_I2C_PAGE(addr));
		if (retval < 0)
			goto exit;
	}

#if COMMS_DEBUG
	dev_dbg(&client->dev, "RMI4 I2C writes 1 bytes: %02x\n", txbuf[0]);
#endif
	phys->info.tx_count++;
	phys->info.tx_bytes += sizeof(txbuf);
	retval = i2c_master_send(client, txbuf, sizeof(txbuf));
	if (retval != sizeof(txbuf)) {
		phys->info.tx_errs++;
		retval = (retval < 0) ? retval : -EIO;
		goto exit;
	}

	retval = i2c_master_recv(client, buf, len);
	phys->info.rx_count++;
	phys->info.rx_bytes += len;
    //dev_err(&client->dev,"%s: i2c_master_recv,retval = %d\n", __func__, retval);
	if (retval < 0){
		phys->info.rx_errs++;
        dev_err(&client->dev,"%s: i2c_master_recv,retval = %d\n", __func__, retval);
	}
#if COMMS_DEBUG
	else {
		dev_dbg(&client->dev, "RMI4 I2C received %d bytes: ", len);
		for (i = 0; i < len; i++)
			dev_dbg(&client->dev, "%02x ", buf[i]);
		dev_dbg(&client->dev, "\n");
	}
#endif

exit:
	mutex_unlock(&data->page_mutex);
	return retval;
}

static int rmi_i2c_read(struct rmi_phys_device *phys, u16 addr, u8 *buf)
{
	int retval = rmi_i2c_read_block(phys, addr, buf, 1);
	return (retval < 0) ? retval : 0;
}


/*
 * 探测总线上哪些地址会 ACK。RMI4 在 0x70；如果这里一个都不出现，说明
 * 触摸没上电/还在复位；出现别的地址则说明地址或接线判断有误。
 */
static void rmi_i2c_scan_bus(struct i2c_adapter *adap)
{
	u8 addr, val;
	int found = 0;
	int i;

	for (addr = 0x08; addr < 0x78; addr++) {
		struct i2c_msg msg = {
			.addr = addr,
			.flags = I2C_M_RD,
			.len = 1,
			.buf = &val,
		};

		if (i2c_transfer(adap, &msg, 1) == 1) {
			pr_info("rmi_i2c: bus %d found device at 0x%02x\n",
				adap->nr, addr);
			found++;
		}
	}
	pr_info("rmi_i2c: bus %d scan done, %d device(s)\n", adap->nr, found);
	(void)i;
}

static int acquire_attn_irq(struct rmi_i2c_data *data)
{
	/*
	 * 3.18 的 request_threaded_irq 不允许 handler=NULL 且没有 IRQF_ONESHOT
	 * 的请求（会直接返回 -EINVAL，日志是
	 * "Threaded irq requested with handler=NULL and !ONESHOT"）。
	 * 原厂 3.0.8 没有这个检查。ATTN 是电平中断，ONESHOT 也正好是正确语义：
	 * 线程处理完之前一直屏蔽这条线。
	 */
	return request_threaded_irq(data->irq, NULL, rmi_i2c_irq_thread,
			data->irq_flags | IRQF_ONESHOT, dev_name(data->phys->dev),
			data->phys);
}

static int enable_device(struct rmi_phys_device *phys)
{
	int retval = 0;

	struct rmi_i2c_data *data = phys->data;

	if (data->enabled)
		return 0;

	retval = acquire_attn_irq(data);
	if (retval)
		goto error_exit;

	data->enabled = true;
	dev_dbg(phys->dev, "Physical device enabled.\n");
	return 0;

error_exit:
	dev_err(phys->dev, "Failed to enable physical device. Code=%d.\n",
		retval);
	return retval;
}


static void disable_device(struct rmi_phys_device *phys)
{
	struct rmi_i2c_data *data = phys->data;

	if (!data->enabled)
		return;

	disable_irq(data->irq);
	free_irq(data->irq, data->phys);

	dev_dbg(phys->dev, "Physical device disabled.\n");
	data->enabled = false;
}

#if 1   //syna
static struct rmi_device_platform_data *rmi_ts = NULL;
struct rmi_device_platform_data *rmi_i2c_get_platform_data(void)
{
	return rmi_ts;
}
#endif

/*
 * 触摸链路硬件自检（上电、复位释放之后调用）。
 *
 * 关键映射（厂商 3.0.8 arch/arm/mach-k3v2 里能一一对上）：
 *   I2C2_SCL = pmx0 pin26 = iomg26(0x068)，PL061 bank7 line7 = GPIO63
 *   I2C2_SDA = pmx0 pin27 = iomg27(0x06c)，PL061 bank8 line0 = GPIO64
 *   供电 EN  = pmx0 pin24 = iomg24(0x060)，PL061 bank7 line5 = GPIO61
 * 这里既打印寄存器（确认 pinctrl 生效），也把总线切到 GPIO 读真实电平。
 */
#define HI_PMX0_BASE	0xFC803000UL
#define HI_PMX1_BASE	0xFC803800UL
#define HI_GPIO7_BASE	0xFC80D000UL
#define HI_GPIO8_BASE	0xFC80E000UL
#define HI_I2C2_BASE	0xFCB0C000UL

static void rmi_k3_touch_diag(struct device *dev)
{
	void __iomem *ioc, *ioc1, *g7, *g8, *i2c;
	u32 iomg24, iomg26, iomg27, iocg77, iocg79, iocg80;
	u8 dir7, dir8, d7, d8;
	int scl, sda;

	ioc = ioremap(HI_PMX0_BASE, 0x1000);
	ioc1 = ioremap(HI_PMX1_BASE, 0x1000);
	g7 = ioremap(HI_GPIO7_BASE, 0x1000);
	g8 = ioremap(HI_GPIO8_BASE, 0x1000);
	i2c = ioremap(HI_I2C2_BASE, 0x1000);
	if (!ioc || !ioc1 || !g7 || !g8 || !i2c)
		goto out;

	iomg24 = readl(ioc + 0x060);
	iomg26 = readl(ioc + 0x068);
	iomg27 = readl(ioc + 0x06c);
	iocg77 = readl(ioc1 + 0x110);
	iocg79 = readl(ioc1 + 0x118);
	iocg80 = readl(ioc1 + 0x11c);

	/* 临时切 GPIO 读总线电平，读完立刻恢复复用功能。 */
	writel(1, ioc + 0x068);
	writel(1, ioc + 0x06c);
	udelay(20);
	dir7 = readb(g7 + 0x400);
	dir8 = readb(g8 + 0x400);
	writeb(dir7 & ~0x80, g7 + 0x400);
	writeb(dir8 & ~0x01, g8 + 0x400);
	udelay(20);
	d7 = readb(g7 + 0x3FC);
	d8 = readb(g8 + 0x3FC);
	writeb(dir7, g7 + 0x400);
	writeb(dir8, g8 + 0x400);
	writel(iomg26, ioc + 0x068);
	writel(iomg27, ioc + 0x06c);
	scl = !!(d7 & 0x80);
	sda = !!(d8 & 0x01);

	dev_info(dev, "touch hw: scl=%d sda=%d iomg24=%#x iomg26=%#x iomg27=%#x iocg77=%#x iocg79=%#x iocg80=%#x\n",
		 scl, sda, iomg24, iomg26, iomg27, iocg77, iocg79, iocg80);
	dev_info(dev, "touch hw: gpio7 dir=%#x dat=%#x gpio8 dir=%#x dat=%#x\n",
		 readb(g7 + 0x400), readb(g7 + 0x3FC),
		 readb(g8 + 0x400), readb(g8 + 0x3FC));
	dev_info(dev, "i2c2 regs: con=%#x ss_hcnt=%#x ss_lcnt=%#x fs_hcnt=%#x fs_lcnt=%#x status=%#x\n",
		 readl(i2c + 0x00), readl(i2c + 0x14), readl(i2c + 0x18),
		 readl(i2c + 0x1c), readl(i2c + 0x20), readl(i2c + 0x70));
out:
	if (ioc)
		iounmap(ioc);
	if (ioc1)
		iounmap(ioc1);
	if (g7)
		iounmap(g7);
	if (g8)
		iounmap(g8);
	if (i2c)
		iounmap(i2c);
}
static int rmi_i2c_probe(struct i2c_client *client,
			  const struct i2c_device_id *id)
{
	struct rmi_phys_device *rmi_phys;
	struct rmi_i2c_data *data;
	struct rmi_device_platform_data *pdata;
	struct gpio_desc *rst, *pwr, *boost;
	int error;

	if (1 == tp_probe_status) {
		dev_info(&client->dev, "touch already probed, skipping\n");
		return -EBUSY;
	}

	/* 用设备树信息合成原厂驱动期望的 platform_data。 */
	pdata = devm_kzalloc(&client->dev, sizeof(*pdata), GFP_KERNEL);
	if (!pdata)
		return -ENOMEM;
	pdata->driver_name = "rmi_generic";
	pdata->sensor_name = "sensor00";
	pdata->attn_polarity = RMI_ATTN_ACTIVE_LOW;
	pdata->reset_delay_ms = 50;
	client->dev.platform_data = pdata;

	pr_info("%s: probing %s at %#02x irq %d\n", __func__, pdata->sensor_name,
		client->addr, client->irq);

#ifdef CONFIG_UPDATE_RMI4_FIRMWARE
	rmi_ts = pdata;
#endif

	/* 供电：1v8/3v3 使能与 5V boost，原厂要求上电后保持。 */
	pwr = devm_gpiod_get_optional(&client->dev, "tp-power", GPIOD_OUT_HIGH);
	if (IS_ERR(pwr)) {
		dev_err(&client->dev, "tp-power gpio error %ld\n", PTR_ERR(pwr));
		return PTR_ERR(pwr);
	}
	boost = devm_gpiod_get_optional(&client->dev, "tp-boost", GPIOD_OUT_HIGH);
	if (IS_ERR(boost)) {
		dev_err(&client->dev, "tp-boost gpio error %ld\n", PTR_ERR(boost));
		return PTR_ERR(boost);
	}
	msleep(20);

	/* 复位：低 5 ms（复位）→ 高（释放），再等芯片启动。 */
	rst = devm_gpiod_get_optional(&client->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(rst)) {
		dev_err(&client->dev, "reset gpio error %ld\n", PTR_ERR(rst));
		return PTR_ERR(rst);
	}
	if (rst) {
		msleep(5);
		gpiod_set_value_cansleep(rst, 1);
	}
	msleep(100);

	k3_attn_gpio = devm_gpiod_get_optional(&client->dev, "attn", GPIOD_IN);
	if (IS_ERR(k3_attn_gpio)) {
		dev_err(&client->dev, "attn gpio error %ld\n",
			PTR_ERR(k3_attn_gpio));
		return PTR_ERR(k3_attn_gpio);
	}

	error = i2c_check_functionality(client->adapter, I2C_FUNC_I2C);
	if (!error) {
		dev_err(&client->dev, "i2c_check_functionality error %d.\n",
			error);
		return error;
	}

	rmi_phys = kzalloc(sizeof(struct rmi_phys_device), GFP_KERNEL);
	if (!rmi_phys)
		return -ENOMEM;

	data = kzalloc(sizeof(struct rmi_i2c_data), GFP_KERNEL);
	if (!data) {
		error = -ENOMEM;
		goto err_phys;
	}

	data->enabled = true;	/* We plan to come up enabled. */
	data->irq = client->irq;
	data->irq_flags = irq_get_trigger_type(client->irq);
	if (!data->irq_flags)
		data->irq_flags = IRQF_TRIGGER_FALLING;
	data->phys = rmi_phys;

	rmi_phys->data = data;
	rmi_phys->dev = &client->dev;

	rmi_phys->write = rmi_i2c_write;
	rmi_phys->write_block = rmi_i2c_write_block;
	rmi_phys->read = rmi_i2c_read;
	rmi_phys->read_block = rmi_i2c_read_block;
	rmi_phys->enable_device = enable_device;
	rmi_phys->disable_device = disable_device;

	rmi_phys->info.proto = phys_proto_name;

	mutex_init(&data->page_mutex);

	dev_info(&client->dev, "attn level=%d reset gpio=%d pwr gpio=%d boost gpio=%d\n",
		 k3_attn_gpio ? gpiod_get_value(k3_attn_gpio) : -1,
		 rst ? gpiod_get_value(rst) : -1,
		 pwr ? gpiod_get_value(pwr) : -1,
		 boost ? gpiod_get_value(boost) : -1);

	rmi_k3_touch_diag(&client->dev);

	/* Setting the page to zero will (a) make sure the PSR is in a
	 * known state, and (b) make sure we can talk to the device.
	 */

	error = rmi_set_page(rmi_phys, 0);
	if (error) {
		dev_err(&client->dev, "Failed to set page select to 0 (err %d).\n",
			error);
		rmi_i2c_scan_bus(client->adapter);
		goto err_set_page;
	}
	error = rmi_register_phys_device(rmi_phys);
	if (error) {
		dev_err(&client->dev,
			"failed to register physical driver at 0x%.2X.\n",
			client->addr);
		goto err_set_page;
	}
	i2c_set_clientdata(client, rmi_phys);

	if (client->irq > 0) {
		error = acquire_attn_irq(data);
		if (error < 0) {
			dev_err(&client->dev, "request_threaded_irq failed %d\n",
				error);
			goto err_unregister;
		}
	}

	dev_info(&client->dev, "registered rmi i2c driver at 0x%.2X.\n",
			client->addr);
	/* 原厂的全局标记：只允许一颗触摸控制器绑定。 */
	tp_probe_status = 1;
	return 0;

err_unregister:
	rmi_unregister_phys_device(rmi_phys);
err_set_page:
	if (pdata->set_power)
		pdata->set_power(0, "synaptics");
	kfree(data);
err_phys:
	kfree(rmi_phys);
	return error;
}
static int rmi_i2c_remove(struct i2c_client *client)
{
	struct rmi_phys_device *phys = i2c_get_clientdata(client);

	rmi_unregister_phys_device(phys);
	kfree(phys->data);
	kfree(phys);

	return 0;
}
static const struct i2c_device_id rmi_id[] = {
	//{ "rmi", 0 },
	{ "rmi_i2c", 0 },
#if defined(S10_PRODUCT_S10)
	{ "rmi_i2c1", 0 },
#endif	
	{ }
};
MODULE_DEVICE_TABLE(i2c, rmi_id);

static const struct of_device_id rmi_i2c_of_match[] = {
	{ .compatible = "synaptics,rmi4-i2c" },
	{ }
};
MODULE_DEVICE_TABLE(of, rmi_i2c_of_match);

static struct i2c_driver rmi_i2c_driver = {
	.driver = {
		.owner	= THIS_MODULE,
		.name	= "rmi_i2c",
		.of_match_table = rmi_i2c_of_match,
	},
	.id_table	= rmi_id,
	.probe		= rmi_i2c_probe,
	.remove		= rmi_i2c_remove,
};

static int __init rmi_i2c_init(void)
{
	return i2c_add_driver(&rmi_i2c_driver);
}

static void __exit rmi_i2c_exit(void)
{
	i2c_del_driver(&rmi_i2c_driver);
}

MODULE_AUTHOR("Christopher Heiny <cheiny@synaptics.com>");
MODULE_DESCRIPTION("RMI I2C driver");
MODULE_LICENSE("GPL");

module_init(rmi_i2c_init);
module_exit(rmi_i2c_exit);
