// SPDX-License-Identifier: GPL-2.0
/*
 * From Harmony-NG (iranl/harmony-ng, feat/kernel6-remote fc6320b, GPL-2.0), unchanged.
 *
 * /dev/rfspi for the Logitech Harmony Hub (AR9330) on Linux 6.x: the CC2544 RF transceiver of
 * the Harmony remotes, on the SPI bus it shares with the NOR flash (chip select GPIO 8).
 * Also the screen remotes (DA850, "logitech,harmony-remote-cc2544"): see the remote variant below.
 * It keeps the interface of the stock 2.6.31 module cc2544.ko that hub_rf uses
 * (payload/source/rf_spi.c):
 *
 *   write  one frame to the CC2544 (full duplex: a frame the CC2544 sends at the same time is
 *          queued for read); returns 0, as the stock driver did
 *   read   blocks until a frame is queued, returns it whole (its length from the first byte)
 *
 * Transfer, as cc2544.ko cc2544_spi_readwrite: wait until the ready line (GPIO 6) is low, chip
 * select low, 20 us, then bytes in SPI mode 0, 5 us apart. The first byte the CC2544 sends gives
 * the frame length (table below); max(write length, frame length) bytes are clocked. The CC2544
 * raises its interrupt line (GPIO 14, level high) when it has a frame: the threaded handler
 * clocks it out with zeros. The SPI bus is held for the whole frame, so no flash access can come
 * between its bytes.
 *
 * GPIO 15 is the CC2544's reset (active low). The probe drives it high, as the stock module did:
 * the same line also resets the CSR8811 Bluetooth chip, which needs it high too.
 */
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define MAX_FRAME	64
#define QUEUE_LEN	128	/* frames waiting for read */
#define DRAIN_MAX	32	/* frames read per interrupt (thread drain loop) */
#define READY_WAIT_MS	1000

#define REMOTE_FRAME	32	/* remote variant: every transfer clocks 32 bytes */

struct frame {
	u8 len;
	u8 data[MAX_FRAME];
};

/*
 * The remote's stock cc2544.ko (2.6.37, same source as the Hub's) differs only in the transfer:
 * SPI mode 3 at 1 MHz, no chip select delay, and one 32-byte full-duplex transfer per frame
 * (the frame length table still sorts what comes in). Its GPIOs: reset 15, interrupt / debug
 * clock 11 (rising edge), ready / debug data 14.
 */
struct cc2544_variant {
	u32 mode;
	u32 cs_setup_us;
	bool whole_frame;	/* a REMOTE_FRAME-byte exchange, not sized by the first byte */
	u32 byte_gap_us;	/* whole_frame: pause after each byte, chip select held */
	bool reset_in_sleep;	/* in reset, its lines low, while the system sleeps and at shutdown */
};

static const struct cc2544_variant hub_variant = { .mode = SPI_MODE_0, .cs_setup_us = 20 };
/* remote: the CC2544 needs time after chip select before its first byte, and between bytes to
 * load the next one. The stock 2.6.37 driver gave both by taking an interrupt per byte; 6.18
 * clocks the 32 bytes back to back, and the frames came late (4 to 11 bytes, first byte lost)
 * or with doubled bytes (11 11 ff b5 03 03 ...), so the long replies (0x11) and the Hub's
 * frames were lost */
static const struct cc2544_variant remote_variant = {
	.mode = SPI_MODE_3, .cs_setup_us = 200, .whole_frame = true, .byte_gap_us = 10,
	.reset_in_sleep = true,
};

struct cc2544 {
	struct spi_device *spi;
	const struct cc2544_variant *var;
	struct gpio_desc *ready;
	struct miscdevice fw_misc;	/* /dev/rffw, Sprint 2 (A3) */
	struct mutex xfer_lock;		/* one transfer at a time */
	spinlock_t q_lock;
	wait_queue_head_t rx_wait;
	struct frame q[QUEUE_LEN];
	unsigned int q_head, q_tail;	/* q_head == q_tail: empty */
	unsigned long q_dropped;	/* frames dropped on a full ring */
	atomic_t users;
	struct miscdevice misc;
	struct gpio_desc *dc;		/* the interrupt line, read by the threaded handler */
	struct gpio_desc *reset;	/* active low */
	/* under xfer_lock; too big for the kernel stack */
	struct spi_transfer t[MAX_FRAME];
	u8 txb[MAX_FRAME];
	u8 rxb[MAX_FRAME];
};

/* frame length announced by the first byte the CC2544 sends (cc2544.ko) */
static int frame_len(u8 id)
{
	switch (id) {
	case 0x01: case 0x02: case 0x10: return 7;
	case 0x03: return 4;
	case 0x04: case 0x08: return 1;
	case 0x11: return 20;
	case 0x12: return 30;
	case 0x20: return 32;
	}
	return 0;
}

static void queue_frame(struct cc2544 *c, const u8 *data, int len)
{
	unsigned long flags;
	unsigned int next;
	unsigned long dropped = 0;

	spin_lock_irqsave(&c->q_lock, flags);
	next = (c->q_head + 1) % QUEUE_LEN;
	if (next == c->q_tail) {		/* full: drop the oldest */
		c->q_tail = (c->q_tail + 1) % QUEUE_LEN;
		dropped = ++c->q_dropped;
	}
	c->q[c->q_head].len = len;
	memcpy(c->q[c->q_head].data, data, len);
	c->q_head = next;
	spin_unlock_irqrestore(&c->q_lock, flags);
	if (dropped)
		dev_warn_ratelimited(&c->spi->dev, "rx ring full, oldest frame dropped (%lu total)\n",
				     dropped);
	wake_up_interruptible(&c->rx_wait);
}

/* One frame exchange. tx may be NULL (read on interrupt). Returns the received frame length
 * (0: none) or a negative error. */
static int cc2544_xfer(struct cc2544 *c, const u8 *tx, int tx_len)
{
	struct spi_controller *ctlr = c->spi->controller;
	struct spi_transfer *t = c->t;
	u8 *txb = c->txb, *rxb = c->rxb;
	struct spi_message m;
	unsigned long end;
	int rx_len, n, i, ret;

	if (tx_len > MAX_FRAME)
		return -EINVAL;
	mutex_lock(&c->xfer_lock);
	/* a read on interrupt: a write that held the lock may have taken the frame out already */
	if (!tx && !gpiod_get_value_cansleep(c->dc)) {
		ret = 0;
		goto out;
	}
	memset(txb, 0, MAX_FRAME);
	if (tx)
		memcpy(txb, tx, tx_len);

	end = jiffies + msecs_to_jiffies(READY_WAIT_MS);
	while (gpiod_get_value_cansleep(c->ready)) {
		if (time_after(jiffies, end)) {
			ret = -EIO;
			goto out;
		}
		usleep_range(500, 1000);
	}

	if (c->var->whole_frame) {
		n = max(tx_len, REMOTE_FRAME);
		memset(t, 0, sizeof(c->t));
		for (i = 0; i < n; i++) {
			t[i].tx_buf = &txb[i];
			t[i].rx_buf = &rxb[i];
			t[i].len = 1;
			t[i].delay.value = c->var->byte_gap_us;
			t[i].delay.unit = SPI_DELAY_UNIT_USECS;
		}
		spi_message_init_with_transfers(&m, t, n);
		ret = spi_sync(c->spi, &m);
		rx_len = ret ? 0 : frame_len(rxb[0]);
		if (!ret && !rx_len && rxb[0])
			dev_warn_ratelimited(&c->spi->dev, "frame length 0x%02x unknown\n", rxb[0]);
		goto done;
	}

	spi_bus_lock(ctlr);
	/* first byte: chip select stays low after it (cs_change on the last transfer) */
	memset(t, 0, sizeof(c->t));
	t[0].tx_buf = txb;
	t[0].rx_buf = rxb;
	t[0].len = 1;
	t[0].delay.value = 5;
	t[0].delay.unit = SPI_DELAY_UNIT_USECS;
	t[0].cs_change = 1;
	spi_message_init_with_transfers(&m, t, 1);
	ret = spi_sync_locked(c->spi, &m);
	if (ret)
		goto unlock;

	rx_len = frame_len(rxb[0]);
	if (!rx_len && rxb[0])
		dev_warn_ratelimited(&c->spi->dev, "frame length 0x%02x unknown\n", rxb[0]);
	n = max(rx_len, tx_len);
	if (n > 1) {
		memset(t, 0, sizeof(c->t));
		for (i = 1; i < n; i++) {
			t[i - 1].tx_buf = &txb[i];
			t[i - 1].rx_buf = &rxb[i];
			t[i - 1].len = 1;
			t[i - 1].delay.value = 5;
			t[i - 1].delay.unit = SPI_DELAY_UNIT_USECS;
		}
		spi_message_init_with_transfers(&m, t, n - 1);
		ret = spi_sync_locked(c->spi, &m);
	} else {
		/* nothing more: a zero-length message ends the chip select */
		memset(t, 0, sizeof(c->t));
		spi_message_init_with_transfers(&m, t, 1);
		ret = spi_sync_locked(c->spi, &m);
	}
unlock:
	spi_bus_unlock(ctlr);
done:
	if (!ret && rx_len && atomic_read(&c->users))
		queue_frame(c, rxb, rx_len);
	if (!ret)
		ret = rx_len;
out:
	mutex_unlock(&c->xfer_lock);
	return ret;
}

/* gpio-ath79 runs its interrupts with handle_simple_irq, which does not mask a level interrupt
 * while the thread runs (IRQF_ONESHOT masks only with handle_level_irq): the line, high until
 * the frame is read, fired thousands of times per frame, each counted as unhandled, and the
 * kernel disabled interrupt 14 ("nobody cared") within a minute of boot. The interrupt is
 * masked here and unmasked once the thread has read the frame. */
static irqreturn_t cc2544_irq(int irq, void *data)
{
	disable_irq_nosync(irq);
	return IRQ_WAKE_THREAD;
}

static irqreturn_t cc2544_irq_thread(int irq, void *data)
{
	struct cc2544 *c = data;
	int n;

	for (n = 0; n < DRAIN_MAX && gpiod_get_value_cansleep(c->dc); n++) {
		if (cc2544_xfer(c, NULL, 0) < 0)
			break;
	}
	enable_irq(irq);
	return IRQ_HANDLED;
}

static struct cc2544 *to_cc(struct file *f)
{
	return container_of(f->private_data, struct cc2544, misc);
}

static int cc2544_open(struct inode *inode, struct file *f)
{
	atomic_inc(&to_cc(f)->users);
	return 0;
}

static int cc2544_release(struct inode *inode, struct file *f)
{
	atomic_dec(&to_cc(f)->users);
	return 0;
}

static ssize_t cc2544_write(struct file *f, const char __user *ubuf, size_t len, loff_t *off)
{
	struct cc2544 *c = to_cc(f);
	u8 buf[MAX_FRAME];
	int ret;

	if (len > MAX_FRAME)
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	ret = cc2544_xfer(c, buf, len);
	return ret < 0 ? ret : 0;
}

static ssize_t cc2544_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	struct cc2544 *c = to_cc(f);
	struct frame fr;
	unsigned long flags;
	int ret;

	for (;;) {
		spin_lock_irqsave(&c->q_lock, flags);
		if (c->q_head != c->q_tail) {
			fr = c->q[c->q_tail];
			c->q_tail = (c->q_tail + 1) % QUEUE_LEN;
			spin_unlock_irqrestore(&c->q_lock, flags);
			break;
		}
		spin_unlock_irqrestore(&c->q_lock, flags);
		if (f->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(c->rx_wait, READ_ONCE(c->q_head) != READ_ONCE(c->q_tail));
		if (ret)
			return ret;
	}
	if (len > fr.len)
		len = fr.len;
	if (copy_to_user(ubuf, fr.data, len))
		return -EFAULT;
	return len;
}

static const struct file_operations cc2544_fops = {
	.owner		= THIS_MODULE,
	.open		= cc2544_open,
	.release	= cc2544_release,
	.read		= cc2544_read,
	.write		= cc2544_write,
	.llseek		= noop_llseek,
};

/* ---- /dev/rffw: CC2544 firmware over the TI 2-wire debug port (Sprint 2, A3) ----
 * Ported from the stock cc2544.ko behaviour (re/reports/rf-cc2544.md SS1.3, decompile
 * re/ghidra/c/cc2544_ko.c). Debug clock = GPIO14 (dc), data = GPIO6 (ready/DD),
 * reset = GPIO15. The 8051 stubs below are transcribed from the stock module; the
 * byte marked by the page address is FADDRH (page byte-address >> 8). Programming
 * runs only after GET_CHIP_ID reports a CC2544 (high byte 0x44); anything else is
 * refused, and every release ends with a chip reset and the lines back as inputs. */
#define RFFW_SIZE	0x8000
#define RFFW_FLASH_END	0x7000

struct rffw_ctx {
	struct cc2544 *c;
	u8 *shadow;
};

static const u8 rffw_erase_stub[] = {	/* 29 bytes, [6] = FADDRH */
	0x74, 0x00, 0x90, 0x62, 0x71, 0xf0, 0x74, 0x00, 0x90, 0x62, 0x72, 0xf0,
	0x90, 0x62, 0x70, 0xe0, 0xd2, 0xe0, 0xf0, 0x00, 0x90, 0x62, 0x70, 0xe0,
	0xa2, 0xe7, 0x40, 0xf8, 0xa5
};
static const u8 rffw_write_stub[] = {	/* 116 bytes, [6] = FADDRH */
	0x74, 0x00, 0x90, 0x62, 0x71, 0xf0, 0x74, 0x00, 0x90, 0x62, 0x72, 0xf0,
	0x90, 0x62, 0x70, 0xe0, 0xd2, 0xe1, 0xf0, 0x78, 0x00, 0x79, 0x00, 0xc3,
	0xe8, 0x94, 0x00, 0xe9, 0x94, 0x04, 0xa2, 0xd2, 0x65, 0xd0, 0x33, 0x50,
	0x4e, 0x74, 0x00, 0x28, 0xf5, 0x82, 0x74, 0x00, 0x39, 0xf5, 0x83, 0xe0,
	0x90, 0x62, 0x73, 0xf0, 0x74, 0x01, 0x28, 0xf5, 0x82, 0x74, 0x00, 0x39,
	0xf5, 0x83, 0xe0, 0x90, 0x62, 0x73, 0xf0, 0x74, 0x02, 0x28, 0xf5, 0x82,
	0x74, 0x00, 0x39, 0xf5, 0x83, 0xe0, 0x90, 0x62, 0x73, 0xf0, 0x74, 0x03,
	0x28, 0xf5, 0x82, 0x74, 0x00, 0x39, 0xf5, 0x83, 0xe0, 0x90, 0x62, 0x73,
	0xf0, 0x90, 0x62, 0x70, 0xe0, 0xa2, 0xe6, 0x40, 0xf8, 0xe8, 0x24, 0x04,
	0xf8, 0xe9, 0x34, 0x00, 0xf9, 0x80, 0xa4, 0xa5
};

static void rffw_dc(struct cc2544 *c, int v) { gpiod_set_value(c->dc, v); }
static void rffw_dd_out(struct cc2544 *c, int v) { gpiod_set_value(c->ready, v); }

static void rffw_reset_chip(struct cc2544 *c)
{
	gpiod_set_value(c->reset, 1);	/* active-low line: physical low */
	mdelay(20);
	gpiod_set_value(c->reset, 0);
}

static void rffw_debug_init(struct cc2544 *c)
{
	gpiod_set_value(c->reset, 0);
	mdelay(20);
	gpiod_set_value(c->reset, 1);
	mdelay(10);
	rffw_dc(c, 1); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */; rffw_dc(c, 0); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
	rffw_dc(c, 1); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */; rffw_dc(c, 0); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
	mdelay(10);
	gpiod_set_value(c->reset, 0);
}

static void rffw_debug_out(struct cc2544 *c, u8 byte)
{
	int i;

	udelay(2);
	gpiod_direction_output(c->ready, 0);
	for (i = 7; i >= 0; i--) {
		rffw_dc(c, 1); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
		rffw_dd_out(c, (byte >> i) & 1);
		rffw_dc(c, 0); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
	}
}

static u8 rffw_debug_in(struct cc2544 *c)
{
	u8 v = 0;
	int i;

	for (i = 0; i < 8; i++) {
		rffw_dc(c, 1); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
		v = (v << 1) | (gpiod_get_value(c->ready) ? 1 : 0);
		rffw_dc(c, 0); udelay(1) /* stock: 20 ns half-clock; 1 us is within the CC debug spec */;
	}
	return v;
}

static void rffw_wait_response(struct cc2544 *c)
{
	gpiod_direction_input(c->ready);
	udelay(2);
	if (gpiod_get_value(c->ready)) {
		rffw_debug_in(c);
		udelay(2);
	}
}

static u8 rffw_debug_instr1(struct cc2544 *c, u8 instr)
{
	rffw_debug_out(c, 0x55);
	rffw_debug_out(c, instr);
	rffw_wait_response(c);
	return rffw_debug_in(c);
}

static void rffw_debug_instr3(struct cc2544 *c, u8 a, u8 b, u8 cc)
{
	rffw_debug_out(c, 0x57);
	rffw_debug_out(c, a);
	rffw_debug_out(c, b);
	rffw_debug_out(c, cc);
	rffw_wait_response(c);
	rffw_debug_in(c);
}

static u8 rffw_read_status(struct cc2544 *c)
{
	rffw_debug_out(c, 0x34);
	rffw_wait_response(c);
	return rffw_debug_in(c);
}

static void rffw_resume(struct cc2544 *c)
{
	rffw_debug_out(c, 0x4c);
	rffw_wait_response(c);
	rffw_debug_in(c);
}

static int rffw_wait_halt(struct cc2544 *c)
{
	int i;

	for (i = 0; i < 100; i++) {
		if (rffw_read_status(c) & 0x20)
			return 0;
		udelay(100);
	}
	return -ETIMEDOUT;
}

static void rffw_write_xdata(struct cc2544 *c, u16 addr, const u8 *data, unsigned int len)
{
	unsigned int i;

	rffw_debug_instr3(c, 0x90, addr >> 8, addr & 0xff);
	for (i = 0; i < len; i++) {
		rffw_debug_out(c, 0x56);
		rffw_debug_out(c, 0x74);
		rffw_debug_out(c, data[i]);
		rffw_wait_response(c);
		rffw_debug_in(c);
		rffw_debug_instr1(c, 0xf0);
		rffw_debug_instr1(c, 0xa3);
	}
}

static void rffw_read_flash_page(struct cc2544 *c, u16 addr, u8 *out)
{
	int i;

	rffw_debug_instr3(c, 0x75, 0xc7, 0);
	rffw_debug_instr3(c, 0x90, addr >> 8, addr & 0xff);
	for (i = 0; i < 0x400; i++) {
		rffw_debug_instr1(c, 0xe4);
		out[i] = rffw_debug_instr1(c, 0x93);
		rffw_debug_instr1(c, 0xa3);
	}
}

static int rffw_erase_page(struct cc2544 *c, u16 addr)
{
	u8 stub[sizeof(rffw_erase_stub)];
	int ret;

	memcpy(stub, rffw_erase_stub, sizeof(stub));
	stub[7] = addr >> 8;
	rffw_write_xdata(c, 0, stub, sizeof(stub));
	rffw_debug_out(c, 0x57); rffw_debug_out(c, 0x02);
	rffw_debug_out(c, 0x80); rffw_debug_out(c, 0x00);
	rffw_wait_response(c); rffw_debug_in(c);
	rffw_debug_instr3(c, 0x75, 0xc7, 8);
	rffw_resume(c);
	ret = rffw_wait_halt(c);
	rffw_debug_instr3(c, 0x75, 0xc7, 0);
	return ret;
}

static int rffw_program_page(struct cc2544 *c, u16 addr, const u8 *page, u8 *verify)
{
	u8 stub[sizeof(rffw_write_stub)];
	int ret, i;
	bool erased = true;

	for (i = 0; i < 0x400; i++)
		if (page[i] != 0xff)
			erased = false;
	if (erased)
		return 0;
	memcpy(stub, rffw_write_stub, sizeof(stub));
	stub[7] = addr >> 8;
	rffw_write_xdata(c, 0, page, 0x400);
	rffw_write_xdata(c, 0x400, stub, sizeof(stub));
	rffw_debug_out(c, 0x57); rffw_debug_out(c, 0x02);
	rffw_debug_out(c, 0x84); rffw_debug_out(c, 0x00);
	rffw_wait_response(c); rffw_debug_in(c);
	rffw_debug_instr3(c, 0x75, 0xc7, 8);
	rffw_resume(c);
	ret = rffw_wait_halt(c);
	rffw_debug_instr3(c, 0x75, 0xc7, 0);
	if (ret)
		return ret;
	rffw_read_flash_page(c, addr, verify);
	if (memcmp(verify, page, 0x400)) {
		dev_err(&c->spi->dev, "rffw: verification error, page %04x\n", addr);
		return -EIO;
	}
	return 0;
}

/* Caller holds xfer_lock and has the IRQ disabled. Lines are restored on exit. */
static int rffw_program(struct cc2544 *c, struct rffw_ctx *ctx, bool write_only)
{
	u8 *verify;
	u16 addr;
	int ret = 0;

	gpiod_direction_output(c->dc, 0);
	gpiod_direction_output(c->ready, 0);
	rffw_debug_init(c);
	/* GET_CHIP_ID (0x68): refuse anything that is not a CC2544 (0x44xx). */
	rffw_debug_out(c, 0x68);
	rffw_wait_response(c);
	{
		u8 hi = rffw_debug_in(c);

		if (hi != 0x44) {
			dev_err(&c->spi->dev, "rffw: chip id %02x not cc2544; refusing\n", hi);
			ret = -EINVAL;
			goto out;
		}
	}
	if (!write_only)
		goto out;
	if (!memcmp(ctx->shadow, "erase", 5)) {
		rffw_debug_out(c, 0x14);	/* CHIP_ERASE */
		rffw_wait_response(c);
		rffw_debug_in(c);
		dev_info(&c->spi->dev, "rffw: chip erase done\n");
		goto out;
	}
	verify = kmalloc(0x400, GFP_KERNEL);
	if (!verify) {
		ret = -ENOMEM;
		goto out;
	}
	for (addr = 0; addr < RFFW_FLASH_END && !ret; addr += 0x400)
		ret = rffw_erase_page(c, addr);
	for (addr = 0x400; addr < RFFW_FLASH_END && !ret; addr += 0x400) {
		ret = rffw_program_page(c, addr, ctx->shadow + addr, verify);
		schedule();
	}
	if (!ret)
		ret = rffw_program_page(c, 0, ctx->shadow, verify);
	kfree(verify);
	if (!ret)
		dev_info(&c->spi->dev, "rffw: flash programmed\n");
out:
	rffw_reset_chip(c);
	gpiod_direction_input(c->dc);
	gpiod_direction_input(c->ready);
	return ret;
}

static int cc2544_fw_open(struct inode *inode, struct file *f)
{
	struct cc2544 *c = container_of(f->private_data, struct cc2544, fw_misc);
	struct rffw_ctx *ctx;
	u16 addr;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;
	ctx->c = c;
	ctx->shadow = kmalloc(RFFW_SIZE, GFP_KERNEL);
	if (!ctx->shadow) {
		kfree(ctx);
		return -ENOMEM;
	}
	memset(ctx->shadow, 0xff, RFFW_SIZE);
	f->private_data = ctx;
	if ((f->f_flags & O_ACCMODE) == O_RDONLY) {
		/* Stock behaviour: cat /dev/rffw dumps flash 0x0000-0x6fff. */
		mutex_lock(&c->xfer_lock);
		disable_irq(c->spi->irq);
		gpiod_direction_output(c->dc, 0);
		gpiod_direction_output(c->ready, 0);
		rffw_debug_init(c);
		for (addr = 0; addr < RFFW_FLASH_END; addr += 0x400) {
			rffw_read_flash_page(c, addr, ctx->shadow + addr);
			schedule();
		}
		rffw_reset_chip(c);
		gpiod_direction_input(c->dc);
		gpiod_direction_input(c->ready);
		enable_irq(c->spi->irq);
		mutex_unlock(&c->xfer_lock);
	}
	return 0;
}

static ssize_t cc2544_fw_read(struct file *f, char __user *ubuf, size_t len, loff_t *off)
{
	struct rffw_ctx *ctx = f->private_data;

	if (*off >= RFFW_SIZE)
		return 0;
	len = min(len, (size_t)(RFFW_SIZE - *off));
	if (copy_to_user(ubuf, ctx->shadow + *off, len))
		return -EFAULT;
	*off += len;
	return len;
}

static ssize_t cc2544_fw_write(struct file *f, const char __user *ubuf, size_t len, loff_t *off)
{
	struct rffw_ctx *ctx = f->private_data;

	if (*off >= RFFW_SIZE)
		return -ENOSPC;
	len = min(len, (size_t)(RFFW_SIZE - *off));
	if (copy_from_user(ctx->shadow + *off, ubuf, len))
		return -EFAULT;
	*off += len;
	return len;
}

static int cc2544_fw_release(struct inode *inode, struct file *f)
{
	struct rffw_ctx *ctx = f->private_data;
	struct cc2544 *c = ctx->c;
	bool write_only = (f->f_flags & O_ACCMODE) == O_WRONLY;

	mutex_lock(&c->xfer_lock);
	disable_irq(c->spi->irq);
	rffw_program(c, ctx, write_only);
	enable_irq(c->spi->irq);
	mutex_unlock(&c->xfer_lock);
	kfree(ctx->shadow);
	kfree(ctx);
	return 0;
}

static const struct file_operations cc2544_fw_fops = {
	.owner		= THIS_MODULE,
	.open		= cc2544_fw_open,
	.read		= cc2544_fw_read,
	.write		= cc2544_fw_write,
	.release	= cc2544_fw_release,
	.llseek		= noop_llseek,
};

static int cc2544_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	struct cc2544 *c;
	int ret;

	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	c->spi = spi;
	c->var = of_device_get_match_data(dev) ?: &hub_variant;
	mutex_init(&c->xfer_lock);
	spin_lock_init(&c->q_lock);
	init_waitqueue_head(&c->rx_wait);

	c->ready = devm_gpiod_get(dev, "ready", GPIOD_IN);
	if (IS_ERR(c->ready))
		return dev_err_probe(dev, PTR_ERR(c->ready), "ready-gpios\n");
	/* out of reset now (the CSR8811 Bluetooth needs the line high as well) */
	c->reset = devm_gpiod_get(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(c->reset))
		return dev_err_probe(dev, PTR_ERR(c->reset), "reset-gpios\n");
	/* the interrupt line: the threaded handler reads its level */
	c->dc = devm_gpiod_get(dev, "dc", GPIOD_ASIS);
	if (IS_ERR(c->dc))
		return dev_err_probe(dev, PTR_ERR(c->dc), "dc-gpios\n");
	spi->mode = c->var->mode;
	spi->bits_per_word = 8;
	spi->cs_setup.value = c->var->cs_setup_us;
	spi->cs_setup.unit = SPI_DELAY_UNIT_USECS;
	ret = spi_setup(spi);
	if (ret)
		return ret;
	if (!spi->irq)
		return dev_err_probe(dev, -EINVAL, "no interrupt\n");
	ret = request_threaded_irq(spi->irq, cc2544_irq, cc2544_irq_thread, 0, "cc2544", c);
	if (ret)
		return ret;

	c->misc.minor = MISC_DYNAMIC_MINOR;
	c->misc.name = "rfspi";
	c->misc.fops = &cc2544_fops;
	c->misc.mode = 0600;
	ret = misc_register(&c->misc);
	if (ret)
		goto err_irq;
	c->fw_misc.minor = MISC_DYNAMIC_MINOR;
	c->fw_misc.name = "rffw";
	c->fw_misc.fops = &cc2544_fw_fops;
	c->fw_misc.mode = 0600;
	ret = misc_register(&c->fw_misc);
	if (ret) {
		misc_deregister(&c->misc);
		goto err_irq;
	}
	spi_set_drvdata(spi, c);
	dev_info(dev, "/dev/rfspi and /dev/rffw ready (irq %d)\n", spi->irq);
	return 0;

err_irq:
	free_irq(spi->irq, c);
	return ret;
}

static void cc2544_remove(struct spi_device *spi)
{
	struct cc2544 *c = spi_get_drvdata(spi);

	misc_deregister(&c->fw_misc);
	misc_deregister(&c->misc);
	free_irq(spi->irq, c);
}

/*
 * Remote only, as the stock cc2544_spi_suspend / _shutdown: the CC2544 in reset (no line driven
 * high into it) while it has no power (harmony_juniper_pm takes RF enable, GPIO 60, low for the
 * sleep), its interrupt off. Stock also drove the interrupt and ready lines low; they are inputs
 * here (gpiolib refuses an output on a line in use as an interrupt), so nothing drives them.
 * Resume as cc2544_spi_resume: out of reset. Not on the Hub: its reset line also resets the
 * Bluetooth chip.
 */
static void cc2544_hold_reset(struct cc2544 *c)
{
	disable_irq(c->spi->irq);
	mutex_lock(&c->xfer_lock);	/* no transfer runs into the reset */
	gpiod_set_value_cansleep(c->reset, 1);
	mutex_unlock(&c->xfer_lock);
}

static int cc2544_suspend(struct device *dev)
{
	struct cc2544 *c = dev_get_drvdata(dev);

	if (c->var->reset_in_sleep)
		cc2544_hold_reset(c);
	return 0;
}

static int cc2544_resume(struct device *dev)
{
	struct cc2544 *c = dev_get_drvdata(dev);

	if (!c->var->reset_in_sleep)
		return 0;
	gpiod_set_value_cansleep(c->reset, 0);
	enable_irq(c->spi->irq);
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(cc2544_pm, cc2544_suspend, cc2544_resume);

static void cc2544_shutdown(struct spi_device *spi)
{
	struct cc2544 *c = spi_get_drvdata(spi);

	if (c && c->var->reset_in_sleep)
		cc2544_hold_reset(c);
}

static const struct of_device_id cc2544_of_match[] = {
	{ .compatible = "logitech,harmony-hub-cc2544", .data = &hub_variant },
	{ .compatible = "logitech,harmony-remote-cc2544", .data = &remote_variant },
	{}
};
MODULE_DEVICE_TABLE(of, cc2544_of_match);

static const struct spi_device_id cc2544_ids[] = {
	{ "harmony-hub-cc2544" },
	{ "harmony-remote-cc2544" },
	{}
};
MODULE_DEVICE_TABLE(spi, cc2544_ids);

static struct spi_driver cc2544_driver = {
	.probe		= cc2544_probe,
	.remove		= cc2544_remove,
	.shutdown	= cc2544_shutdown,
	.id_table	= cc2544_ids,
	.driver		= {
		.name = "harmony-cc2544",
		.of_match_table = cc2544_of_match,
		.pm = pm_sleep_ptr(&cc2544_pm),
	},
};
module_spi_driver(cc2544_driver);

MODULE_DESCRIPTION("Harmony Hub / remote CC2544 RF transceiver (/dev/rfspi, cc2544.ko interface)");
MODULE_LICENSE("GPL");
