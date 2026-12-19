// SPDX-License-Identifier: GPL-2.0
/*
 * Host test of the harmony_i2s register and state-machine transitions.
 *
 *   cc -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
 *      -I build/kernel6-sprint1/tests/host-shim -I build/kernel6-sprint1/drivers \
 *      -o /tmp/harmony_i2s_state_test build/kernel6-sprint1/tests/harmony_i2s_state_test.c
 *
 * The two -Wno flags are host artefacts, not driver problems: the kernel builds this file
 * with its own flags, where an unused callback parameter and `return done ? done : -EFAULT`
 * (size_t vs long) are not diagnostics.
 *   /tmp/harmony_i2s_state_test
 *
 * The driver source itself is compiled in (this file includes it after the host model in
 * host_shim.h), so what runs here is the same hi2s_open/read/write/ioctl/irq code the hub
 * runs, against a modelled MBOX DMA that completes one descriptor per step and raises the
 * matching interrupt. The sequence driven is the one the stock hal uses, from
 * re/reports/ir.md and the ath_i2s.ko decompile:
 *
 *   ir.cap / ir.loopback receive:  open O_RDONLY -> I2S_DSIZE 16 -> I2S_MODE 2 -> I2S_VOLUME 15
 *                                  -> read (starts the RX DMA, returns 0) -> read (768 per buffer)
 *   ir send / hold:                open O_WRONLY -> DSIZE/MODE/VOLUME -> I2S_FREQ
 *                                  -> write -> I2S_START(ports<<16 | loop) -> ... -> I2S_DRAIN
 *   the reported Hub 2 failure:    I2S_FREQ while the RX DMA is already running
 *                                  (ir.loopback starts capturing, then the send thread re-clocks)
 *
 * It is a regression guard, not a hardware model: it cannot tell whether the AR9330 stereo
 * block really delivers samples after a clock change. What it does pin down is the register
 * and descriptor sequence, so a change that breaks IR send, IR hold or the receive re-arm
 * fails here.
 */
#include "host_shim.h"
#include "../drivers/harmony_i2s.c"

static int failures;
static const char *section = "";

static void check(int ok, const char *what)
{
	if (ok) {
		printf("ok   - %s: %s\n", section, what);
	} else {
		printf("FAIL - %s: %s\n", section, what);
		failures++;
	}
}

static struct platform_device pdev;
static struct hi2s *s;
static struct file rx_f, tx_f, extra_f;

static void reset_machine(void)
{
	memset(host_mbox, 0, sizeof(host_mbox));
	memset(host_stereo, 0, sizeof(host_stereo));
	memset(host_gpio, 0, sizeof(host_gpio));
	memset(&host_dma, 0, sizeof(host_dma));
	host_mbox_reset_count = 0;
	host_stereo_reset_count = 0;
	host_ports.value = 0;
}

static struct file make_file(unsigned int mode)
{
	struct file f;

	memset(&f, 0, sizeof(f));
	f.f_mode = mode;
	f.private_data = &s->misc;
	return f;
}

static long ioctl_on(struct file *f, unsigned int cmd, unsigned long arg)
{
	return hi2s_ioctl(f, cmd, arg);
}

int main(void)
{
	static char rxbuf[768 * 8];
	static char frame[768 * 4];
	long ret;
	unsigned long before;
	int i;

	memset(&pdev, 0, sizeof(pdev));
	pdev.res[0].start = 0x180a0000UL;
	pdev.res[0].size = 0x100;
	pdev.res[1].start = 0x180b0000UL;
	pdev.res[1].size = 0x40;
	pdev.res[2].start = 0x18040028UL;
	pdev.res[2].size = 0x4;

	reset_machine();
	check(hi2s_probe(&pdev) == 0, "probe succeeds");
	s = platform_get_drvdata(&pdev);
	host_dev = s;
	check(s != NULL, "probe published the device");
	check(host_misc_registered, "/dev/i2s is registered");
	check(host_irq_registered, "the MBOX interrupt is requested");
	/* ath_i2s.ko init_module: GPIO_FUNCTION_1 |= 0x24000000, CLK_DIV 0x215999, CONFIG 0xa21302. */
	check(host_gpio[0] == 0x24000000u, "GPIO_FUNCTION_1 has the I2S bits (0x24000000)");
	check(host_stereo[0x1c / 4] == 0x215999u, "power-on stereo clock divider is 0x215999 (1334 ns)");
	check((host_stereo[0] & ~0x80000u) == 0xa21302u,
	      "power-on stereo config is 0xa21302 (16-bit) plus the reset bit stereo_reset() pulses");
	check(host_mbox_reset_count == 1 && host_stereo_reset_count == 1,
	      "probe ran one stereo reset");

	/* ---- open: the stock interface ------------------------------------------ */
	section = "open";
	rx_f = make_file(FMODE_READ);
	check(hi2s_open(NULL, &rx_f) == 0, "O_RDONLY opens the receive ring");
	check(s->rx.open && !s->tx.open, "only the receive ring is open");
	check(host_mbox[0x10 / 4] == 98, "the first open wrote the DMA policy (0x62)");
	extra_f = make_file(FMODE_READ);
	check(hi2s_open(NULL, &extra_f) == -EBUSY, "a second reader is -EBUSY (I2S mic busy)");
	extra_f = make_file(FMODE_WRITE);
	ret = hi2s_open(NULL, &extra_f);
	check(ret == 0, "O_WRONLY opens the transmit ring beside it");
	if (ret == 0) {
		check(s->tx.open && s->rx.open, "both rings are open, as hal holds them");
		check(hi2s_release(NULL, &extra_f) == 0, "the transmit ring closes again");
		check(!s->tx.open, "the transmit ring is closed");
	}

	/* ---- hal's open-time ioctls --------------------------------------------- */
	section = "hal open";
	check(ioctl_on(&rx_f, I2S_DSIZE, 16) == 0, "I2S_DSIZE 16 accepted");
	check(host_stereo[0] == (0xa21302u | 0x80000u), "DSIZE wrote 0xa21302 and pulsed the reset bit");
	check(ioctl_on(&rx_f, I2S_MODE, 2) == 0, "I2S_MODE 2 accepted");
	check((host_stereo[0] & ST_CONFIG_SPKR) == 0, "MODE 2 clears the speaker bit (receive)");
	check(ioctl_on(&rx_f, I2S_VOLUME, 15) == 0, "I2S_VOLUME 15 accepted");
	check(host_stereo[0x04 / 4] == 0, "volume 15 is 0 in both channels");

	/* ---- receive: the learn / loopback read sequence ------------------------- */
	section = "receive";
	host_dma.rx_pattern = 0x5a;
	ret = hi2s_read(&rx_f, rxbuf, 192, NULL);
	check(ret == 0, "the first read only starts the RX DMA and returns 0 (ath_i2s_read)");
	check(host_mbox[0x24 / 4] == DMA_START, "the first read wrote DMA_START to MBOX_RX_CTRL");
	check(host_mbox[0x20 / 4] == s->rx.desc_dma, "the first read programmed MBOX_RX_DESC");
	check(s->rx.started, "the RX ring is marked started");
	check((host_mbox[0x4c / 4] & INT_RX) != 0, "the RX interrupt is enabled");

	ret = hi2s_read(&rx_f, rxbuf, 192, NULL);
	check(ret == 768, "a later read returns one whole 768-byte buffer for a 192-byte request");
	check(host_dma.rx_completed == 1, "exactly one RX descriptor completed");
	check(rxbuf[0] == 0x5a, "the received buffer reached the caller");
	/* The descriptor handed back to the DMA takes the length hal asked for (192), the way
	 * ath_i2s_read does: *desc = (*desc & ~0xfff) | (len & 0xfff) | OWN. */
	check((s->rx.desc[0].ctrl & 0xfff) == 192, "the re-armed RX descriptor is sized 192, not 768");
	check((s->rx.desc[0].ctrl & DESC_OWN) != 0, "the re-armed RX descriptor is owned by the DMA");
	check((s->rx.desc[0].ctrl & (BUF_SIZE << 12)) == (BUF_SIZE << 12),
	      "the re-armed RX descriptor keeps its 768-byte length field");
	check(s->rx.head == 1, "the read advanced the RX head by one buffer");

	for (i = 0; i < 3; i++) {
		ret = hi2s_read(&rx_f, rxbuf, 192, NULL);
		if (ret != 768)
			break;
	}
	check(ret == 768 && host_dma.rx_completed == 4,
	      "consecutive reads keep delivering buffers (the ring re-arms and wraps)");

	/* ---- the reported failure: I2S_FREQ under a running capture -------------- */
	section = "clock change under capture";
	before = host_mbox_reset_count;
	check(ioctl_on(&rx_f, I2S_FREQ, 0x215999u) == 0, "the unchanged divider is a no-op");
	check(host_mbox_reset_count == before, "an unchanged clock does not reset the stereo block");
	check(ioctl_on(&rx_f, I2S_FREQ, 0x258000u) == 0, "hal's 1500 ns learn clock (0x258000) accepted");
	check(host_stereo[0x1c / 4] == 0x258000u, "the divider register holds 0x258000");
	check(host_mbox_reset_count == before + 1, "a changed clock runs exactly one stereo reset");
	/* ath_i2s.ko's I2S_FREQ pauses a running RX, resets, then resumes it. */
	check(host_mbox[0x24 / 4] == DMA_RESUME, "the RX DMA is resumed after the reset");
	check(host_dma.rx_state == 1, "the RX DMA model is running again");
	before = host_dma.rx_completed;
	ret = hi2s_read(&rx_f, rxbuf, 192, NULL);
	check(ret == 768, "a read after the clock change still returns a buffer");
	check(host_dma.rx_completed == before + 1, "the RX DMA delivered after the clock change");
	check(rxbuf[0] == 0x5a, "the post-clock-change buffer carries samples");

	/* ---- transmit: one-shot send -------------------------------------------- */
	section = "transmit";
	tx_f = make_file(FMODE_WRITE);
	check(hi2s_open(NULL, &tx_f) == 0, "O_WRONLY opens the transmit ring");
	check(ioctl_on(&tx_f, I2S_DSIZE, 16) == 0, "DSIZE 16 on the transmit fd");
	check(ioctl_on(&tx_f, I2S_MODE, 2) == 0, "MODE 2 on the transmit fd");
	check(ioctl_on(&tx_f, I2S_VOLUME, 15) == 0, "VOLUME 15 on the transmit fd");
	check(ioctl_on(&tx_f, I2S_FREQ, 0x341999u) == 0, "a 40 kHz send clock (0x341999) accepted");

	memset(frame, 0xa5, sizeof(frame));
	check(hi2s_write(&tx_f, frame, 768 * 2, NULL) == 768 * 2, "a two-buffer frame is queued");
	check(s->tx.head == 2, "the write advanced the head by two buffers");
	check(s->tx.replay == 0, "the write recorded its first descriptor as the replay start");
	check((s->tx.desc[0].ctrl & DESC_OWN) && (s->tx.desc[1].ctrl & DESC_OWN),
	      "both descriptors are owned by the DMA");
	check((s->tx.desc[0].ctrl & DESC_EOM) && (s->tx.desc[1].ctrl & DESC_EOM),
	      "each written descriptor carries EOM");

	/* hal: write_start(fd, loop=0, ports=7) -> ioctl(0x80044e30, ports<<16 | loop) */
	check(ioctl_on(&tx_f, I2S_START, (7UL << 16) | 0) == 0, "I2S_START with all three ports, no loop");
	check(host_ports.value == 7, "all three IR output enables are driven");
	check(host_mbox[0x18 / 4] == s->tx.desc_dma, "the first START programmed MBOX_TX_DESC");
	check(host_mbox[0x1c / 4] == DMA_START, "the first START wrote DMA_START to MBOX_TX_CTRL");
	check(s->tx.started, "the TX ring is marked started");
	check(s->tx.replay == s->tx.head, "loop = 0 clears replay (replay start == head)");

	host_dma_step();
	host_dispatch_irq();
	check(host_dma.tx_completed == 1, "the first buffer played");
	host_dma_step();
	host_dispatch_irq();
	check(host_dma.tx_completed == 2, "the second buffer played");
	check(s->tx.head == 2 && s->tx.replay == 2, "a one-shot send never replays");

	/* ---- transmit: hold (I2S_START loop bit + I2S_DRAIN) --------------------- */
	section = "hold";
	check(hi2s_write(&tx_f, frame, 768, NULL) == 768, "the repeat frame is queued");
	check(s->tx.replay == 2, "the repeat frame's first descriptor is the replay start");
	check(ioctl_on(&tx_f, I2S_START, (7UL << 16) | 1) == 0, "I2S_START with the loop bit");
	check(s->tx.replay == 2 && s->tx.head == 3, "loop = 1 keeps the replay start");
	/* Let the interrupt replay it: every descriptor of the last write is handed back and the
	 * DMA restarts at the first of them (ath_i2s_intr, 0x109a0). */
	for (i = 0; i < 6; i++) {
		host_dma_step();
		host_dispatch_irq();
	}
	check(host_dma.tx_completed == 8, "the held frame replayed in hardware (6 more buffers)");
	if (host_dma.tx_completed != 8)
		printf("     (tx_completed=%lu head=%d replay=%d tx_state=%d)\n",
		       host_dma.tx_completed, s->tx.head, s->tx.replay, host_dma.tx_state);
	check(host_mbox[0x18 / 4] == s->tx.desc_dma + 2 * sizeof(struct mbox_desc),
	      "the replay restarted at the first descriptor of the last write");
	check(host_dma.tx_state == 1, "the replay left the TX DMA running");

	/* hal: writes the finish frame, then write_complete() -> ioctl(0x80044e31). */
	check(hi2s_write(&tx_f, frame, 768, NULL) == 768, "the finish frame is queued");
	ret = ioctl_on(&tx_f, I2S_DRAIN, 0);
	check(ret == 0, "I2S_DRAIN completes without timing out");
	check(s->tx.replay == s->tx.head, "DRAIN stopped the replay");
	check(host_dma.tx_state == 0 || host_dma.tx_completed > 8, "DRAIN played what was queued");

	/* ---- I2S_FREQ with an idle transmit ring --------------------------------- */
	section = "clock change, idle tx";
	check(ioctl_on(&tx_f, I2S_FREQ, 0x258000u) == 0, "the learn clock on the transmit fd");
	check(host_stereo[0x1c / 4] == 0x258000u, "the divider changed to 0x258000");
	/* Deliberate divergence from ath_i2s.ko, kept and pinned here: the clock ioctl does not
	 * resume an idle transmit DMA. README "Hub 2 validation": resuming an empty transmit DMA
	 * after the reset left the receiver reading only idle samples. Untested on hardware. */
	check(host_mbox[0x1c / 4] != DMA_RESUME || host_dma.tx_state != 1,
	      "an idle transmit DMA stays stopped across a clock change");

	/* ---- close: the rings are handed back before they are freed -------------- */
	section = "close";
	host_mbox[0x44 / 4] |= INT_TX;
	check(hi2s_release(NULL, &tx_f) == 0, "the transmit fd closes");
	check(!s->tx.open, "the TX ring is closed");
	check(!s->tx.started, "close clears the TX started flag");
	check((host_mbox[0x44 / 4] & INT_TX) == 0, "close clears the latched TX interrupt status");
	check(host_ports.value == 0, "the IR output enables are released");
	check(host_mbox[0x1c / 4] == DMA_RESUME, "close resumes the engine so it stops on an empty ring");
	check((s->tx.desc == NULL), "the TX ring memory is freed");
	host_mbox[0x44 / 4] |= INT_RX;
	check(hi2s_release(NULL, &rx_f) == 0, "the receive fd closes");
	check(!s->rx.started, "close clears the RX started flag");
	check((host_mbox[0x44 / 4] & INT_RX) == 0, "close clears the latched RX interrupt status");
	check(host_mbox[0x24 / 4] == DMA_RESUME, "close resumes the RX engine so it stops on an empty ring");

	/* ---- open after close: O_RDWR takes the receive ring, as on 2.6.31 ------- */
	section = "O_RDWR";
	extra_f = make_file(FMODE_READ | FMODE_WRITE);
	ret = hi2s_open(NULL, &extra_f);
	check(ret == 0, "O_RDWR is accepted (ath_i2s_open lets the read bit win)");
	if (ret == 0) {
		check(s->rx.open && !s->tx.open, "O_RDWR took the receive ring");
		check(hi2s_release(NULL, &extra_f) == 0, "the O_RDWR fd closes");
	}
	extra_f = make_file(FMODE_WRITE);
	ret = hi2s_open(NULL, &extra_f);
	check(ret == 0, "O_WRONLY takes the transmit ring");
	if (ret == 0) {
		check(s->tx.open && !s->rx.open, "O_WRONLY took the transmit ring");
		check(hi2s_release(NULL, &extra_f) == 0, "the O_WRONLY fd closes");
	}

	/* ---- Harmony-NG port: irq gate, FREQ after close, DRAIN error, enable lock -- */
	section = "ng port";
	check(host_int_enable_unlocked == 0, "every MBOX_INT_ENABLE write held irq_lock");
	extra_f = make_file(FMODE_READ);
	check(hi2s_open(NULL, &extra_f) == 0, "the receive ring reopens");
	check(s->rx.open && !s->rx.started, "a reopened receive ring is not started");
	host_mbox[0x24 / 4] = DMA_PAUSE;
	host_mbox[0x44 / 4] = INT_RX;
	hi2s_irq(7, s);
	check(host_mbox[0x24 / 4] == DMA_PAUSE, "the interrupt does not resume a ring that never started");
	check(hi2s_read(&extra_f, rxbuf, 192, NULL) == 0, "the first read starts the reopened RX ring");
	check(s->rx.started, "the reopened RX ring is started by the read");
	check(hi2s_release(NULL, &extra_f) == 0, "the reopened receive ring closes");
	host_mbox[0x24 / 4] = DMA_PAUSE;
	host_mbox[0x1c / 4] = DMA_PAUSE;
	check(ioctl_on(&extra_f, I2S_FREQ, 0x215999u) == 0, "a clock change after close is accepted");
	check(host_stereo[0x1c / 4] == 0x215999u, "the clock change after close wrote the divider");
	check(host_mbox[0x24 / 4] == DMA_PAUSE, "a clock change after close does not resume the closed RX ring");
	check(host_mbox[0x1c / 4] == DMA_PAUSE, "a clock change after close does not resume the closed TX ring");
	extra_f = make_file(FMODE_WRITE);
	check(hi2s_open(NULL, &extra_f) == 0, "the transmit ring reopens for the drain check");
	host_wait_force_error = -ERESTARTSYS;
	ret = ioctl_on(&extra_f, I2S_DRAIN, 0);
	check(ret == -ERESTARTSYS, "I2S_DRAIN returns a signal error instead of a timeout");
	check(hi2s_release(NULL, &extra_f) == 0, "the drain-check transmit ring closes");

	if (failures) {
		printf("%d failure(s)\n", failures);
		return 1;
	}
	printf("harmony_i2s state machine: all checks passed\n");
	return 0;
}
