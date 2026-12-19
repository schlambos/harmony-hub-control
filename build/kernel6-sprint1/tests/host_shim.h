/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Host model of the AR9330 MBOX DMA + stereo block, so tests/harmony_i2s_state_test.c can
 * compile and drive build/kernel6-sprint1/drivers/harmony_i2s.c unchanged.
 *
 * Nothing here is a stub of the driver: the driver's own hi2s_open/read/write/ioctl/irq are
 * the code under test. What is faked is the machine around it:
 *   - the three MMIO windows (MBOX 0x180a0000, stereo 0x180b0000, GPIO_FUNCTION_1 0x18040028)
 *     as plain memory, with writel() hooked so MBOX control writes reach the DMA model;
 *   - a MBOX DMA engine that completes ONE owned descriptor per step, clears its owner bit
 *     and raises the matching interrupt status bit, exactly as the hardware does;
 *   - the blocking waits (wait_event_interruptible*) run that engine until the condition the
 *     driver is waiting on becomes true, so a driver that waits for something the hardware
 *     would never deliver fails here instead of hanging.
 *
 * The test includes this header and then the driver source, so a change to the driver's
 * register or state-machine logic is what the test sees.
 */
#ifndef HARMONY_I2S_HOST_SHIM_H
#define HARMONY_I2S_HOST_SHIM_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>

/* ---- kernel types ------------------------------------------------------- */
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned long dma_addr_t;
/* glibc's <sys/types.h> (reached through <stdlib.h>) already declares loff_t and ssize_t;
 * macOS declares neither. Use the system ones where they exist. */
#if !defined(__linux__)
typedef long long loff_t;
typedef long ssize_t;
#endif
typedef unsigned int gfp_t;
typedef int irqreturn_t;
typedef unsigned long spinlock_t;
typedef int wait_queue_head_t;
typedef struct mutex { int locked; } mutex_t;
#define __user
#define __iomem
#define __init
#define __exit
#define BIT(n) (1UL << (n))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define wmb() do { } while (0)
#define rmb() do { } while (0)
#define container_of(ptr, type, member) \
	((type *)((char *)(ptr) - offsetof(type, member)))
#define resource_size(r) ((unsigned long)(r)->size)
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4096UL)
#define PTR_ERR(p) ((long)(p))
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define GFP_KERNEL 0
#define DMA_BIT_MASK(n) ((uint64_t)((1ULL << (n)) - 1))
#define IRQ_HANDLED 1
#define IRQ_NONE 0
#define ERESTARTSYS 512
#define ENOTSUPP 524
#define HZ 1000
/* MIPS ioctl encoding (arch/mips/include/uapi/asm/ioctl.h): dir<<29 | size<<13 | type<<8 | nr.
 * Only the distinctness matters here, but keep the real encoding so the numbers in a log
 * match what hal sends. */
#define _IOC(dir, type, nr, size) \
	(((dir) << 29) | ((size) << 13) | ((type) << 8) | (nr))
#define _IOC_WRITE 1
#define _IOW(type, nr, size) _IOC(_IOC_WRITE, (type), (nr), sizeof(size))
#define FMODE_READ 0x1
#define FMODE_WRITE 0x2
#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR 2
#define IORESOURCE_MEM 0
#define GPIOD_OUT_LOW 0
#define MISC_DYNAMIC_MINOR 255
#define THIS_MODULE ((void *)0)
#define MODULE_DEVICE_TABLE(type, name) struct host_unused_##name
#define MODULE_DESCRIPTION(x)
#define MODULE_LICENSE(x)
#define MODULE_AUTHOR(x)

struct device { int dummy; };
struct resource { unsigned long start; unsigned long size; };
struct platform_device {
	struct device dev;
	struct resource res[3];
	void *drvdata;
};
struct gpio_descs {
	unsigned int ndescs;
	unsigned long desc;
	unsigned long info;
	unsigned long value;	/* last value gpiod_set_array_value() was given */
};
struct reset_control { int asserted; };
struct inode { int dummy; };
struct file {
	void *private_data;
	unsigned int f_mode;
};
struct file_operations {
	void *owner;
	int (*open)(struct inode *, struct file *);
	int (*release)(struct inode *, struct file *);
	ssize_t (*read)(struct file *, char *, size_t, loff_t *);
	ssize_t (*write)(struct file *, const char *, size_t, loff_t *);
	long (*unlocked_ioctl)(struct file *, unsigned int, unsigned long);
	loff_t (*llseek)(struct file *, loff_t, int);
};
struct miscdevice {
	int minor;
	const char *name;
	const struct file_operations *fops;
	int mode;
};
struct of_device_id { const char *compatible; };
struct platform_driver {
	int (*probe)(struct platform_device *);
	void (*remove)(struct platform_device *);
	struct { const char *name; const struct of_device_id *of_match_table; } driver;
};
static loff_t noop_llseek(struct file *f, loff_t off, int whence) { (void)f; (void)off; (void)whence; return 0; }
#define module_platform_driver(drv) \
	struct platform_driver *host_platform_driver(void) { return &drv; }

/* ---- MMIO --------------------------------------------------------------- */
#define HOST_MBOX_WORDS 64
#define HOST_STEREO_WORDS 16
#define HOST_GPIO_WORDS 4
static u32 host_mbox[HOST_MBOX_WORDS];
static u32 host_stereo[HOST_STEREO_WORDS];
static u32 host_gpio[HOST_GPIO_WORDS];
static u32 host_mbox_reset_count;	/* MBOX_FIFO_RESET writes */
static int host_lock_depth;		/* spinlocks currently held (irq_lock tracking) */
static unsigned long host_int_enable_unlocked;	/* MBOX_INT_ENABLE writes with no spinlock held */
static int host_wait_force_error;	/* when set, the next timeout wait returns it at once */
static u32 host_stereo_reset_count;	/* ST_CONFIG reset-bit writes */

/* ---- DMA buffers -------------------------------------------------------- */
#define HOST_MAX_BUFS 8
struct host_buf { void *virt; dma_addr_t dma; size_t len; int live; };
static struct host_buf host_bufs[HOST_MAX_BUFS];

static void *host_dma_to_virt(dma_addr_t dma)
{
	int i;

	for (i = 0; i < HOST_MAX_BUFS; i++)
		if (host_bufs[i].live && dma >= host_bufs[i].dma &&
		    dma < host_bufs[i].dma + host_bufs[i].len)
			return (u8 *)host_bufs[i].virt + (dma - host_bufs[i].dma);
	return NULL;
}

static void *dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *dma, gfp_t gfp)
{
	int i;

	(void)dev; (void)gfp;
	for (i = 0; i < HOST_MAX_BUFS; i++) {
		if (host_bufs[i].live)
			continue;
		host_bufs[i].virt = calloc(1, size);
		if (!host_bufs[i].virt)
			return NULL;
		/* Every buffer gets a distinct, non-zero, 28-bit DMA address, the way the
		 * descriptors mask them (ath_i2s.ko: buf & 0xfffffff). */
		host_bufs[i].dma = 0x10000000UL + (unsigned long)i * 0x100000UL;
		host_bufs[i].len = size;
		host_bufs[i].live = 1;
		*dma = host_bufs[i].dma;
		return host_bufs[i].virt;
	}
	return NULL;
}

static void dma_free_coherent(struct device *dev, size_t size, void *ptr, dma_addr_t dma)
{
	int i;

	(void)dev; (void)size; (void)ptr;
	for (i = 0; i < HOST_MAX_BUFS; i++)
		if (host_bufs[i].live && host_bufs[i].dma == dma) {
			free(host_bufs[i].virt);
			host_bufs[i].virt = NULL;
			host_bufs[i].live = 0;
	}
}

static int dma_set_mask_and_coherent(struct device *dev, uint64_t mask) { (void)dev; (void)mask; return 0; }

/* ---- MBOX DMA engine ---------------------------------------------------- */
#define HOST_DESC_OWN BIT(31)
struct host_desc { u32 ctrl; u32 buf; u32 next; };

struct host_dma {
	int tx_state;		/* 0 idle, 1 running, 2 paused */
	int rx_state;
	dma_addr_t tx_desc;
	dma_addr_t rx_desc;
	unsigned long tx_completed;	/* descriptors the engine finished */
	unsigned long rx_completed;
	unsigned long rx_pattern;	/* what the engine writes into an RX buffer */
};
static struct host_dma host_dma;

/* What the driver is registered on; the waits use it to deliver interrupts. */
static struct hi2s *host_dev;
static irqreturn_t hi2s_irq(int irq, void *data);

static void host_dispatch_irq(void)
{
	if (host_dev && host_mbox[0x44 / 4])
		hi2s_irq(7, host_dev);
}

/* One hardware step: finish the next owned descriptor of a running direction. */
static int host_dma_step(void)
{
	struct host_desc *d;

	if (host_dma.tx_state == 1) {
		d = host_dma_to_virt(host_dma.tx_desc);
		if (d && (d->ctrl & HOST_DESC_OWN)) {
			d->ctrl &= ~(u32)HOST_DESC_OWN;
			host_mbox[0x44 / 4] |= 0x400;	/* INT_TX, in MBOX_INT_STATUS */
			host_dma.tx_desc = d->next;
			host_dma.tx_completed++;
			return 1;
		}
		host_dma.tx_state = 0;
	}
	if (host_dma.rx_state == 1) {
		d = host_dma_to_virt(host_dma.rx_desc);
		if (d && (d->ctrl & HOST_DESC_OWN)) {
			u8 *buf = host_dma_to_virt(d->buf);

			if (buf)
				memset(buf, (int)(host_dma.rx_pattern & 0xff),
				       d->ctrl & 0xfff);
			d->ctrl &= ~(u32)HOST_DESC_OWN;
			host_mbox[0x44 / 4] |= 0x40;	/* INT_RX, in MBOX_INT_STATUS */
			host_dma.rx_desc = d->next;
			host_dma.rx_completed++;
			return 1;
		}
		host_dma.rx_state = 0;
	}
	return 0;
}

static void host_mmio_hook(const void *p, u32 value)
{
	uintptr_t a = (uintptr_t)p;
	uintptr_t base = (uintptr_t)host_mbox;
	long off;

	if (a < base || a >= base + sizeof(host_mbox))
		return;
	off = (long)((a - base) / 4) * 4;
	switch (off) {
	case 0x18: host_dma.tx_desc = value; break;
	case 0x1c: host_dma.tx_state = value == 2 ? 1 : (value == 4 ? 1 : (value == 1 ? 2 : 0)); break;
	case 0x20: host_dma.rx_desc = value; break;
	case 0x24: host_dma.rx_state = value == 2 ? 1 : (value == 4 ? 1 : (value == 1 ? 2 : 0)); break;
	case 0x44: host_mbox[0x44 / 4] &= ~value; break;	/* write-1-to-clear */
	case 0x58: host_mbox_reset_count++; break;
	default: break;
	}
}

static u32 host_readl(const void *p) { return *(const volatile u32 *)p; }

static void host_writel(u32 value, void *p)
{
	uintptr_t a = (uintptr_t)p;

	if (a == (uintptr_t)(host_mbox + 0x4c / 4) && host_lock_depth == 0)
		host_int_enable_unlocked++;
	*(volatile u32 *)p = value;
	if (a == (uintptr_t)host_stereo && (value & 0x80000))
		host_stereo_reset_count++;
	host_mmio_hook(p, value);
}

#define readl(p) host_readl(p)
#define writel(v, p) host_writel((u32)(v), (void *)(p))

/* ---- waits -------------------------------------------------------------- */
static void init_waitqueue_head(wait_queue_head_t *wq) { *wq = 0; }
static void wake_up_interruptible(wait_queue_head_t *wq) { (void)wq; }
#define HOST_WAIT_STEPS 8192
#define wait_event_interruptible(wq, cond)					\
	({ int __r = 0, __n = 0;						\
	   while (!(cond) && __n++ < HOST_WAIT_STEPS) {				\
		   host_dma_step(); host_dispatch_irq();				\
	   }									\
	   (cond) ? (__r = 0) : (__r = -ERESTARTSYS); __r; })
#define wait_event_interruptible_timeout(wq, cond, tmo)				\
	({ long __r = 0; int __n = 0; (void)(tmo);				\
	   if (host_wait_force_error) { __r = host_wait_force_error; host_wait_force_error = 0; } \
	   else { while (!(cond) && __n++ < HOST_WAIT_STEPS) {			\
		   host_dma_step(); host_dispatch_irq();				\
	   }									\
	   __r = (cond) ? 1 : 0; } __r; })

/* ---- locks -------------------------------------------------------------- */
static void mutex_init(mutex_t *m) { m->locked = 0; }
static void mutex_lock(mutex_t *m) { m->locked = 1; }
static void mutex_unlock(mutex_t *m) { m->locked = 0; }
#define spin_lock_init(l) do { *(l) = 0; } while (0)
#define spin_lock(l) do { (void)(l); host_lock_depth++; } while (0)
#define spin_unlock(l) do { (void)(l); host_lock_depth--; } while (0)
#define spin_lock_irqsave(l, flags) do { (void)(l); (flags) = 0; host_lock_depth++; } while (0)
#define spin_unlock_irqrestore(l, flags) do { (void)(l); (void)(flags); host_lock_depth--; } while (0)

/* ---- user copies, delays, gpio, reset, irq, misc ------------------------ */
static int copy_from_user(void *dst, const void *src, unsigned long n) { memcpy(dst, src, n); return 0; }
static int copy_to_user(void *dst, const void *src, unsigned long n) { memcpy(dst, src, n); return 0; }
static void udelay(unsigned long us) { (void)us; }
static void mdelay(unsigned long ms) { (void)ms; }

static struct gpio_descs host_ports;
static struct reset_control host_reset;

static struct gpio_descs *devm_gpiod_get_array(struct device *dev, const char *con, int flags)
{
	(void)dev; (void)con; (void)flags;
	host_ports.ndescs = 3;
	host_ports.desc = 0;
	host_ports.info = 0;
	host_ports.value = 0;
	return &host_ports;
}

static void gpiod_set_array_value(unsigned int n, unsigned long desc, unsigned long info,
				  const unsigned long *values)
{
	(void)n; (void)desc; (void)info;
	host_ports.value = values ? *values : 0;
}

static struct reset_control *devm_reset_control_get_exclusive(struct device *dev, const char *id)
{
	(void)dev; (void)id;
	host_reset.asserted = 0;
	return &host_reset;
}
static void reset_control_assert(struct reset_control *r) { r->asserted = 1; }
static void reset_control_deassert(struct reset_control *r) { r->asserted = 0; }

static int host_irq_registered;
static int devm_request_irq(struct device *dev, int irq, irqreturn_t (*handler)(int, void *),
			    unsigned long flags, const char *name, void *data)
{
	(void)dev; (void)irq; (void)handler; (void)flags; (void)name; (void)data;
	host_irq_registered = 1;
	return 0;
}

static void *devm_kzalloc(struct device *dev, size_t size, gfp_t gfp)
{
	(void)dev; (void)gfp;
	return calloc(1, size);
}

static void *devm_platform_ioremap_resource(struct platform_device *pdev, unsigned int index)
{
	(void)pdev;
	switch (index) {
	case 0: return host_mbox;
	case 1: return host_stereo;
	default: return NULL;
	}
}

static struct resource *platform_get_resource(struct platform_device *pdev, unsigned int type,
					      unsigned int num)
{
	(void)type;
	return num < 3 ? &pdev->res[num] : NULL;
}

static void *devm_ioremap(struct device *dev, unsigned long start, unsigned long size)
{
	(void)dev; (void)start; (void)size;
	return host_gpio;
}

static int platform_get_irq(struct platform_device *pdev, unsigned int num) { (void)pdev; (void)num; return 7; }
static void platform_set_drvdata(struct platform_device *pdev, void *data) { pdev->drvdata = data; }
static void *platform_get_drvdata(struct platform_device *pdev) { return pdev->drvdata; }

static int host_misc_registered;
static int misc_register(struct miscdevice *m) { (void)m; host_misc_registered = 1; return 0; }
static void misc_deregister(struct miscdevice *m) { (void)m; host_misc_registered = 0; }

#define dev_info(dev, ...) do { printf("  [dev] " __VA_ARGS__); } while (0)
#define dev_err_probe(dev, err, ...) ({ (void)(dev); printf("  [dev] error " __VA_ARGS__); (err); })

#endif /* HARMONY_I2S_HOST_SHIM_H */
