#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/platform_device.h>
#include <linux/of.h>

struct k3v2_power_key {
 struct input_dev *input;
 int press_irq;
 int release_irq;
};

static irqreturn_t k3v2_power_key_irq(int irq, void *data)
{
 struct k3v2_power_key *key = data;
 input_report_key(key->input, KEY_POWER, irq == key->press_irq);
 input_sync(key->input);
 return IRQ_HANDLED;
}

static int k3v2_power_key_probe(struct platform_device *pdev)
{
 struct k3v2_power_key *key;
 struct input_dev *input;
 int ret;

 key = devm_kzalloc(&pdev->dev, sizeof(*key), GFP_KERNEL);
 if (!key) return -ENOMEM;
 key->press_irq = platform_get_irq(pdev, 0);
 key->release_irq = platform_get_irq(pdev, 1);
 if (key->press_irq < 0 || key->release_irq < 0) return -EINVAL;
 input = devm_input_allocate_device(&pdev->dev);
 if (!input) return -ENOMEM;
 key->input = input;
 input->name = "k3v2-power-key";
 input->phys = "k3v2-power-key/input0";
 input->id.bustype = BUS_HOST;
 input_set_capability(input, EV_KEY, KEY_POWER);
 ret = devm_request_irq(&pdev->dev, key->press_irq, k3v2_power_key_irq, IRQF_NO_SUSPEND, "k3v2-power-key-press", key);
 if (ret) return ret;
 ret = devm_request_irq(&pdev->dev, key->release_irq, k3v2_power_key_irq, IRQF_NO_SUSPEND, "k3v2-power-key-release", key);
 if (ret) return ret;
 device_init_wakeup(&pdev->dev, true);
 platform_set_drvdata(pdev, key);
 return input_register_device(input);
}

static const struct of_device_id k3v2_power_key_of_match[] = {
 { .compatible = "hisilicon,k3v2-power-key" }, { }
};
MODULE_DEVICE_TABLE(of, k3v2_power_key_of_match);
static struct platform_driver k3v2_power_key_driver = {
 .probe = k3v2_power_key_probe,
 .driver = { .name = "k3v2_power_key", .of_match_table = k3v2_power_key_of_match },
};
module_platform_driver(k3v2_power_key_driver);
MODULE_AUTHOR("Hisilicon K3 Driver Group");
MODULE_DESCRIPTION("K3v2 power key input driver");
MODULE_LICENSE("GPL");
