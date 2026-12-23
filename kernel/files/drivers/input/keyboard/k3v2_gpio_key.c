#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#define K3V2_GPIO_KEY_DEBOUNCE_MS 10
struct k3v2_gpio_key;
struct k3v2_gpio_key_button { struct k3v2_gpio_key *key; struct gpio_desc *gpio; struct delayed_work work; unsigned int code; int irq; int last_state; };
struct k3v2_gpio_key { struct input_dev *input; struct k3v2_gpio_key_button button[2]; };
static void k3v2_gpio_key_work(struct work_struct *work)
{
 struct k3v2_gpio_key_button *b = container_of(to_delayed_work(work), struct k3v2_gpio_key_button, work);
 int state = gpiod_get_value(b->gpio);
 if (state < 0 || state == b->last_state) return;
 b->last_state = state; input_report_key(b->key->input, b->code, state); input_sync(b->key->input);
}
static irqreturn_t k3v2_gpio_key_irq(int irq, void *data)
{
 struct k3v2_gpio_key_button *b = data;
 /* mod_* 而不是 schedule_*：抖动期间每个边沿都重新计时，保证最终电平被读到一次。 */
 mod_delayed_work(system_wq, &b->work, msecs_to_jiffies(K3V2_GPIO_KEY_DEBOUNCE_MS));
 return IRQ_HANDLED;
}
static int k3v2_gpio_key_probe(struct platform_device *pdev)
{
 static const char * const names[] = { "volume-up", "volume-down" };
 static const unsigned int codes[] = { KEY_VOLUMEUP, KEY_VOLUMEDOWN };
 struct k3v2_gpio_key *key = devm_kzalloc(&pdev->dev, sizeof(*key), GFP_KERNEL);
 struct input_dev *input; int i, ret;
 if (!key) return -ENOMEM;
 input = devm_input_allocate_device(&pdev->dev); if (!input) return -ENOMEM;
 input->name = "k3v2-volume-keys"; input->phys = "k3v2-volume-keys/input0"; input->id.bustype = BUS_HOST;
 set_bit(EV_KEY, input->evbit); set_bit(EV_SYN, input->evbit);
 input_set_capability(input, EV_KEY, KEY_VOLUMEUP); input_set_capability(input, EV_KEY, KEY_VOLUMEDOWN); key->input = input;
 for (i = 0; i < 2; i++) {
  struct k3v2_gpio_key_button *b = &key->button[i]; b->key = key; b->code = codes[i];
  b->gpio = devm_gpiod_get_index(&pdev->dev, "volume", i, GPIOD_IN); if (IS_ERR(b->gpio)) return PTR_ERR(b->gpio);
  b->irq = gpiod_to_irq(b->gpio); if (b->irq < 0) return b->irq;
  b->last_state = gpiod_get_value(b->gpio); if (b->last_state < 0) return b->last_state;
  INIT_DELAYED_WORK(&b->work, k3v2_gpio_key_work);
  ret = devm_request_irq(&pdev->dev, b->irq, k3v2_gpio_key_irq, IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING | IRQF_NO_SUSPEND, names[i], b);
  if (ret) return ret;
 }
 platform_set_drvdata(pdev, key); return input_register_device(input);
}
static int k3v2_gpio_key_remove(struct platform_device *pdev)
{
 struct k3v2_gpio_key *key = platform_get_drvdata(pdev); int i;
 for (i = 0; i < 2; i++) cancel_delayed_work_sync(&key->button[i].work);
 input_unregister_device(key->input); return 0;
}
static const struct of_device_id k3v2_gpio_key_of_match[] = { { .compatible = "hisilicon,k3v2-gpio-volume-keys" }, { } };
MODULE_DEVICE_TABLE(of, k3v2_gpio_key_of_match);
static struct platform_driver k3v2_gpio_key_driver = { .probe = k3v2_gpio_key_probe, .remove = k3v2_gpio_key_remove, .driver = { .name = "k3v2_gpio_volume_key", .of_match_table = k3v2_gpio_key_of_match } };
module_platform_driver(k3v2_gpio_key_driver);
MODULE_DESCRIPTION("K3V2 GPIO volume keys"); MODULE_LICENSE("GPL");
