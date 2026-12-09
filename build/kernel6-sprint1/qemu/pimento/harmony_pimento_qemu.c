// SPDX-License-Identifier: GPL-2.0
/*
 * Test rig for harmony_pimento on the QEMU malta kernel (qemu_test.sh night). Malta has none of
 * the AR9330's GPIOs, so this module stands in for them: a small GPIO chip that records the
 * physical level of every line, the lookup table that gives the driver its button, red and
 * green lines (active low, GPIO 11, 1 and 17 as on the Hub), and the platform device the
 * driver binds to. The driver under test is the Hub's harmony_pimento.c, unchanged.
 *
 * /sys/devices/pimento_qemu/lit reports what the light physically shows:
 *   red=<lit|dark> green=<lit|dark> red_edges=<n> green_edges=<n>
 * edges counts physical level changes, so a steady dark light has a constant count and a
 * blinking one does not.
 *
 * Load this module before harmony_pimento.
 */
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define CHIP_LABEL	"pimento-qemu-gpio"
#define NGPIO		24
#define GPIO_BUTTON	11
#define GPIO_RED	1
#define GPIO_GREEN	17

static int level[NGPIO];	/* physical level */
static unsigned int edges[NGPIO];
static int button_irq;
static struct gpio_chip chip;
static unsigned long regs;	/* stand-in for the GPIO registers the driver maps */
static struct platform_device *pimento_pdev;
static struct device *rig;

static int qemu_get(struct gpio_chip *gc, unsigned int offset)
{
	return level[offset];
}

static int qemu_set(struct gpio_chip *gc, unsigned int offset, int value)
{
	value = !!value;
	if (level[offset] != value)
		edges[offset]++;
	level[offset] = value;
	return 0;
}

static int qemu_dir_in(struct gpio_chip *gc, unsigned int offset)
{
	return 0;
}

static int qemu_dir_out(struct gpio_chip *gc, unsigned int offset, int value)
{
	return qemu_set(gc, offset, value);
}

static int qemu_to_irq(struct gpio_chip *gc, unsigned int offset)
{
	if (!button_irq) {
		button_irq = irq_alloc_descs(-1, 16, 1, NUMA_NO_NODE);
		if (button_irq < 0)
			return button_irq;
		irq_set_chip_and_handler(button_irq, &dummy_irq_chip, handle_simple_irq);
	}
	return button_irq;
}

static ssize_t lit_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	/* active low: lit when the line is low */
	return sysfs_emit(buf, "red=%s green=%s red_edges=%u green_edges=%u\n",
			  level[GPIO_RED] ? "dark" : "lit", level[GPIO_GREEN] ? "dark" : "lit",
			  edges[GPIO_RED], edges[GPIO_GREEN]);
}
static DEVICE_ATTR_RO(lit);

static struct gpiod_lookup_table lookup = {
	.dev_id = "harmony-pimento",
	.table = {
		GPIO_LOOKUP(CHIP_LABEL, GPIO_BUTTON, "button", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP(CHIP_LABEL, GPIO_RED, "red", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP(CHIP_LABEL, GPIO_GREEN, "green", GPIO_ACTIVE_LOW),
		{ }
	},
};

static int __init pimento_qemu_init(void)
{
	struct resource res[2];
	int i, ret;

	for (i = 0; i < NGPIO; i++)
		level[i] = 1;	/* every line high: both LEDs dark, button not pressed */
	chip.label = CHIP_LABEL;
	chip.owner = THIS_MODULE;
	chip.base = -1;
	chip.ngpio = NGPIO;
	chip.get = qemu_get;
	chip.set = qemu_set;
	chip.direction_input = qemu_dir_in;
	chip.direction_output = qemu_dir_out;
	chip.to_irq = qemu_to_irq;
	ret = gpiochip_add_data(&chip, NULL);
	if (ret)
		return ret;
	gpiod_add_lookup_table(&lookup);

	/* the driver ioremaps two register ranges: a reserved page is a safe target (ioremap
	 * refuses ordinary RAM) */
	regs = get_zeroed_page(GFP_KERNEL);
	if (!regs) {
		ret = -ENOMEM;
		goto err_chip;
	}
	SetPageReserved(virt_to_page(regs));
	memset(res, 0, sizeof(res));
	res[0] = (struct resource)DEFINE_RES_MEM(virt_to_phys((void *)regs), 0x100);
	res[1] = (struct resource)DEFINE_RES_MEM(virt_to_phys((void *)regs) + 0x100, 0x100);
	pimento_pdev = platform_device_register_resndata(NULL, "harmony-pimento", PLATFORM_DEVID_NONE,
							 res, 2, NULL, 0);
	if (IS_ERR(pimento_pdev)) {
		ret = PTR_ERR(pimento_pdev);
		goto err_page;
	}
	rig = root_device_register("pimento_qemu");
	if (IS_ERR(rig)) {
		ret = PTR_ERR(rig);
		goto err_pdev;
	}
	ret = device_create_file(rig, &dev_attr_lit);
	if (ret)
		goto err_rig;
	return 0;
err_rig:
	root_device_unregister(rig);
err_pdev:
	platform_device_unregister(pimento_pdev);
err_page:
	ClearPageReserved(virt_to_page(regs));
	free_page(regs);
err_chip:
	gpiod_remove_lookup_table(&lookup);
	gpiochip_remove(&chip);
	return ret;
}

static void __exit pimento_qemu_exit(void)
{
	device_remove_file(rig, &dev_attr_lit);
	root_device_unregister(rig);
	platform_device_unregister(pimento_pdev);
	gpiod_remove_lookup_table(&lookup);
	gpiochip_remove(&chip);
	ClearPageReserved(virt_to_page(regs));
	free_page(regs);
}

module_init(pimento_qemu_init);
module_exit(pimento_qemu_exit);
MODULE_DESCRIPTION("QEMU malta GPIO stand-in for harmony_pimento tests");
MODULE_LICENSE("GPL");
