// SPDX-License-Identifier: GPL-2.0
/*
 * From Harmony-NG (iranl/harmony-ng, feat/kernel6-remote fc6320b, GPL-2.0),
 * build/kernel6/drivers/harmony_pimento.c. Sprint 1e changes for the stock hal: input0 under
 * /sys/devices/virtual, usbdcp attribute, tde in the stock format (constant 0).
 *
 * Pair button and front light of the Logitech Harmony Hub on Linux 6.x, with the interface of
 * the stock 2.6.31 kernel's built-in "Pimento" driver that Harmony-NG uses:
 *
 *   input device "Pimento" (input0, /dev/input/event0): the Pair button as key 30
 *   /sys/class/input/input0/led: red mode in bits 0-1, green in bits 2-3 (payload/source/hub_led.h)
 *       mode 0 off, 1 solid, 2 fast flash, 3 slow flash. Both flashing at one rate: out of phase
 *       (red and green alternate). Two different modes, neither off: fast is off, slow is solid.
 *   /sys/class/input/input0/tde: "0 Reg: 0x<GPIO_OE>", always 0. Stock tde_show read GPIO 23,
 *       but a 1 sends stock rcS.local into factory test mode, which on a hub without /sbin/nart
 *       (and /etc in RAM) reboots forever; the pin's setup under 6.18 is unverified, so the flag
 *       is a constant 0 as in Harmony-NG (the device tree's tde-gpios is ignored)
 *   /sys/class/input/input0/usbdcp: 1 when the boot-time probe found a USB dedicated charging
 *       port (stock ar7240_platform_init: drive GPIO 21 low then high, wait 100 us, GPIO 7 low
 *       means DCP; dcp-drive-gpios and dcp-sense-gpios)
 *   The input device has no parent, so it is /sys/devices/virtual/input/input0 as on stock:
 *   stock hal fopen()s /sys/devices/virtual/input/input0/{tde,usbdcp} and reads them unchecked.
 *   /sys/class/input/input0/button: 1 while the Pair button is pressed (build/kernel6/rc.sh,
 *       factory reset at boot; not stock)
 *
 * Night mode (issue #279), not stock; hal never touches these and led is unchanged:
 *   night_mode (rw, 0/1): while 1, the light shows only the values in PIMENTO_NIGHT_SHOW
 *       (harmony_pimento_policy.h has the table of what hal writes): red errors (1, 10), the
 *       pairing blink (3) and factory mode (15). Everything else, including the green
 *       idle state and the IR-fire flash, is dark. The last value hal wrote is kept, so
 *       turning night mode off shows it again at once.
 *   led_find (rw, 0-15): "Find my hub". Writing shows that pattern for 10 s whatever night
 *       mode says, then returns to the hal state; 0 cancels. Reads the running override (0
 *       when none). Only Melodious writes it.
 *   led_shown (ro): the value the light shows now (led after the night mode filter and
 *       the led_find override).
 *
 * GPIOs read from a stock Hub: button GPIO 11 (low when pressed), red GPIO 1 and green GPIO 17
 * (both lit when low).
 *
 * The probe also disables JTAG (GPIO_FUNCTION_1 bit 0, as the stock kernel did): the JTAG pins
 * are GPIO 6, 7, 8 and 11, which are the CC2544 ready line and chip select and the Pair button.
 * Load this module before harmony_cc2544.
 */
#include <linux/gpio/consumer.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/timer.h>

#include "harmony_pimento_policy.h"

#define PIMENTO_KEY	30
#define FAST_MS		125
#define SLOW_MS		500
#define FUNC1_JTAG_DISABLE	BIT(0)

enum { UNLIT, SOLID, FAST, SLOW };

struct pimento {
	struct input_dev *input;
	struct gpio_desc *button, *red, *green;
	struct timer_list timer, find_timer;
	spinlock_t lock;
	int value;		/* last value hal wrote to led */
	int shown;		/* what the light shows: led after night mode and led_find */
	bool night;		/* night_mode */
	bool find_active;	/* led_find override running */
	int find_value;
	int red_mode, green_mode;
	void __iomem *gpio_in;	/* 0x18040000, printed in the tde "Reg:" field as stock did */
	int usbdcp;
	int irq;
	unsigned int tick;	/* FAST_MS steps since the pattern started */
};

static void pimento_apply(struct pimento *p)
{
	unsigned int fast_phase = p->tick & 1;		/* toggles every FAST_MS */
	unsigned int slow_phase = (p->tick / (SLOW_MS / FAST_MS)) & 1;
	bool same_rate = p->red_mode == p->green_mode;
	int lit[2], modes[2] = { p->red_mode, p->green_mode };
	int i;

	for (i = 0; i < 2; i++) {
		int m = modes[i];

		/* two different modes, neither off: fast reads as off, slow as solid */
		if (modes[0] != modes[1] && modes[0] != UNLIT && modes[1] != UNLIT)
			m = m == FAST ? UNLIT : m == SLOW ? SOLID : m;
		switch (m) {
		case SOLID: lit[i] = 1; break;
		case FAST:  lit[i] = fast_phase ^ (same_rate && i); break;
		case SLOW:  lit[i] = slow_phase ^ (same_rate && i); break;
		default:    lit[i] = 0;
		}
	}
	gpiod_set_value(p->red, lit[0]);
	gpiod_set_value(p->green, lit[1]);
}

static bool pimento_flashing(struct pimento *p)
{
	return p->red_mode >= FAST || p->green_mode >= FAST;
}

static void pimento_timer(struct timer_list *t)
{
	struct pimento *p = timer_container_of(p, t, timer);
	unsigned long flags;

	spin_lock_irqsave(&p->lock, flags);
	p->tick++;
	pimento_apply(p);
	if (pimento_flashing(p))
		mod_timer(&p->timer, jiffies + msecs_to_jiffies(FAST_MS));
	spin_unlock_irqrestore(&p->lock, flags);
}

/* Start the pattern for the value the light shows now. Caller holds p->lock. */
static void pimento_show(struct pimento *p)
{
	int v = pimento_shown_value(p->value, p->night, p->find_active, p->find_value);

	p->shown = v;
	p->red_mode = v & 3;
	p->green_mode = (v >> 2) & 3;
	p->tick = 0;
	pimento_apply(p);
	if (pimento_flashing(p))
		mod_timer(&p->timer, jiffies + msecs_to_jiffies(FAST_MS));
}

static void pimento_find_timer(struct timer_list *t)
{
	struct pimento *p = timer_container_of(p, t, find_timer);
	unsigned long flags;

	spin_lock_irqsave(&p->lock, flags);
	p->find_active = false;
	pimento_show(p);
	spin_unlock_irqrestore(&p->lock, flags);
}

static ssize_t led_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "%d\n", p->value);
}

static ssize_t led_store(struct device *dev, struct device_attribute *attr, const char *buf,
			 size_t count)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));
	unsigned long flags;
	int v, ret;

	ret = kstrtoint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 0 || v > PIMENTO_LED_MAX)
		return -EINVAL;
	spin_lock_irqsave(&p->lock, flags);
	p->value = v;
	pimento_show(p);
	spin_unlock_irqrestore(&p->lock, flags);
	return count;
}
static DEVICE_ATTR_RW(led);

static ssize_t led_shown_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->shown));
}
static DEVICE_ATTR_RO(led_shown);

static ssize_t night_mode_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->night));
}

static ssize_t night_mode_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));
	unsigned long flags;
	bool on;
	int ret;

	ret = kstrtobool(buf, &on);
	if (ret)
		return ret;
	spin_lock_irqsave(&p->lock, flags);
	if (p->night != on) {
		p->night = on;
		pimento_show(p);
	}
	spin_unlock_irqrestore(&p->lock, flags);
	return count;
}
static DEVICE_ATTR_RW(night_mode);

static ssize_t led_find_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));
	unsigned long flags;
	int v;

	spin_lock_irqsave(&p->lock, flags);
	v = p->find_active ? p->find_value : 0;
	spin_unlock_irqrestore(&p->lock, flags);
	return sysfs_emit(buf, "%d\n", v);
}

static ssize_t led_find_store(struct device *dev, struct device_attribute *attr, const char *buf,
			      size_t count)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));
	unsigned long flags;
	int v, ret;

	ret = kstrtoint(buf, 0, &v);
	if (ret)
		return ret;
	if (v < 0 || v > PIMENTO_LED_MAX)
		return -EINVAL;
	spin_lock_irqsave(&p->lock, flags);
	p->find_active = v != 0;
	p->find_value = v;
	if (v)
		mod_timer(&p->find_timer, jiffies + msecs_to_jiffies(PIMENTO_FIND_MS));
	else
		timer_delete(&p->find_timer);
	pimento_show(p);
	spin_unlock_irqrestore(&p->lock, flags);
	return count;
}
static DEVICE_ATTR_RW(led_find);

static ssize_t tde_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "0 Reg: 0x%x\n", p->gpio_in ? readl(p->gpio_in) : 0);
}
static DEVICE_ATTR_RO(tde);

static ssize_t usbdcp_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "%d\n", p->usbdcp);
}
static DEVICE_ATTR_RO(usbdcp);

/* The stock kernel's USB charger probe (ar7240_platform_init), run once at probe. */
static int pimento_probe_dcp(struct device *dev)
{
	struct gpio_desc *drive, *sense;
	int dcp;

	sense = gpiod_get_optional(dev, "dcp-sense", GPIOD_IN);
	if (IS_ERR_OR_NULL(sense))
		return 0;
	drive = gpiod_get_optional(dev, "dcp-drive", GPIOD_OUT_LOW);
	if (IS_ERR_OR_NULL(drive)) {
		gpiod_put(sense);
		return 0;
	}
	gpiod_set_value_cansleep(drive, 1);
	udelay(100);
	dcp = gpiod_get_value_cansleep(sense) > 0;	/* active low: 1 when the line is low */
	gpiod_set_value_cansleep(drive, 0);
	gpiod_direction_input(drive);
	gpiod_put(drive);
	gpiod_put(sense);
	return dcp;
}

static ssize_t button_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct pimento *p = input_get_drvdata(to_input_dev(dev));

	return sysfs_emit(buf, "%d\n", gpiod_get_value_cansleep(p->button));
}
static DEVICE_ATTR_RO(button);

static struct attribute *pimento_attrs[] = {
	&dev_attr_led.attr,
	&dev_attr_night_mode.attr,
	&dev_attr_led_find.attr,
	&dev_attr_led_shown.attr,
	&dev_attr_tde.attr,
	&dev_attr_usbdcp.attr,
	&dev_attr_button.attr,
	NULL
};
ATTRIBUTE_GROUPS(pimento);

static irqreturn_t pimento_button_irq(int irq, void *data)
{
	struct pimento *p = data;

	input_report_key(p->input, PIMENTO_KEY, gpiod_get_value_cansleep(p->button));
	input_sync(p->input);
	return IRQ_HANDLED;
}

static int pimento_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res;
	void __iomem *func1;
	struct pimento *p;
	int irq, ret;

	/* GPIO_FUNCTION_1 is in the GPIO controller's range: map it without claiming it */
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -EINVAL;
	func1 = devm_ioremap(dev, res->start, resource_size(res));
	if (!func1)
		return -ENOMEM;
	writel(readl(func1) | FUNC1_JTAG_DISABLE, func1);

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	spin_lock_init(&p->lock);
	timer_setup(&p->timer, pimento_timer, 0);
	timer_setup(&p->find_timer, pimento_find_timer, 0);

	p->button = devm_gpiod_get(dev, "button", GPIOD_IN);
	if (IS_ERR(p->button))
		return dev_err_probe(dev, PTR_ERR(p->button), "button-gpios\n");
	p->red = devm_gpiod_get(dev, "red", GPIOD_OUT_LOW);
	if (IS_ERR(p->red))
		return dev_err_probe(dev, PTR_ERR(p->red), "red-gpios\n");
	p->green = devm_gpiod_get(dev, "green", GPIOD_OUT_LOW);
	if (IS_ERR(p->green))
		return dev_err_probe(dev, PTR_ERR(p->green), "green-gpios\n");

	res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (res)
		p->gpio_in = devm_ioremap(dev, res->start, resource_size(res));
	p->usbdcp = pimento_probe_dcp(dev);
	dev_info(dev, "USBDCP %d\n", p->usbdcp);

	/*
	 * No parent: /sys/devices/virtual/input/input0, the stock path hal opens. Not
	 * devm_input_allocate_device(): a devres-managed input device registers its devres on
	 * dev.parent (input_register_device), which would be NULL here. remove() frees the
	 * IRQ, then unregisters it.
	 */
	p->input = input_allocate_device();
	if (!p->input)
		return -ENOMEM;
	p->input->name = "Pimento";
	p->input->dev.groups = pimento_groups;
	input_set_capability(p->input, EV_KEY, PIMENTO_KEY);
	input_set_drvdata(p->input, p);
	ret = input_register_device(p->input);
	if (ret) {
		input_free_device(p->input);
		return ret;
	}

	irq = gpiod_to_irq(p->button);
	ret = irq < 0 ? irq : request_threaded_irq(irq, NULL, pimento_button_irq,
						   IRQF_ONESHOT | IRQF_TRIGGER_RISING |
						   IRQF_TRIGGER_FALLING, "button", p);
	if (ret) {
		input_unregister_device(p->input);
		return ret;
	}
	p->irq = irq;
	platform_set_drvdata(pdev, p);
	return 0;
}

static void pimento_remove(struct platform_device *pdev)
{
	struct pimento *p = platform_get_drvdata(pdev);

	free_irq(p->irq, p);
	input_unregister_device(p->input);
	timer_shutdown_sync(&p->timer);
	timer_shutdown_sync(&p->find_timer);
}

static const struct of_device_id pimento_of_match[] = {
	{ .compatible = "logitech,harmony-hub-pimento" },
	{}
};
MODULE_DEVICE_TABLE(of, pimento_of_match);

static struct platform_driver pimento_driver = {
	.probe	= pimento_probe,
	.remove	= pimento_remove,
	.driver	= {
		.name = "harmony-pimento",
		.of_match_table = pimento_of_match,
	},
};
module_platform_driver(pimento_driver);

MODULE_DESCRIPTION("Harmony Hub Pair button and front light (stock Pimento interface)");
MODULE_LICENSE("GPL");
