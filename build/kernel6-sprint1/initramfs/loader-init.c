// SPDX-License-Identifier: GPL-2.0
/*
 * One-slot Linux 6.18 kexec trampoline (/init for mtd1, <= 983,040 B).
 *
 * Works identically on both partition maps by discovering partitions via /proc/mtd
 * labels (never fixed offsets):
 *   - Stock map ("cache" + "kernel2"): keeps mtd2 untouched so stock 2.6.31 stays
 *     valid for U-Boot's "bootm 0x9f010000 ; bootm 0x9f100000". If stage-2 fails,
 *     halts cleanly with the solid red LED (never panics PID 1).
 *   - Layout R ("store" + "recovery"):
 *       1. Opens a 2-second Pair-button window (GPIO 11 active-low, blinking front
 *          LED). Pressing GPIO 11 during the 2 s window kexecs the mtd2 recovery
 *          image. If U-Boot already appended "factoryreset" (Pair held from cold
 *          power-on), a distinct solid-amber 2-second confirmation runs instead:
 *          releasing Pair strips "factoryreset" and enters mtd2 recovery, and
 *          only a press held through the whole window lets the flag reach
 *          stage-2's mtd4-only factory reset.
 *       2. Otherwise mounts "store" read-only. A one-shot
 *          /kernel6/boot/recovery-request left by a failed stage-2 boot goes
 *          straight to mtd2 recovery, ahead of the boot pointers. With no
 *          request, verifies /kernel6/boot/active (or previous) by SHA-256 +
 *          uImage CRCs, and kexecs stage-2.
 *       3. If stage-2 is missing or fails verification, verifies mtd2 ("recovery")
 *          header + full-length data CRC32 and kexecs recovery instead of halting.
 *       4. Enters fault_halt() (solid red LED, no panic) only if recovery fails too.
 */
#ifndef K6_LOADER_HOST_TEST
#include "nolibc.h"
#include <linux/gpio.h>
#include <linux/kexec.h>
#include <linux/reboot.h>
#endif

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#ifndef K6_LOADER_HOST_TEST
#include "sha256_i.h"
#endif
#include "unlzma.h"

#define NR_NANOSLEEP_O32	4166
#ifndef __NR_kexec_load
#define __NR_kexec_load		4311
#endif

#define STORE_MOUNT		"/mnt/k6-store"
#define BOOT_DIR		STORE_MOUNT "/kernel6/boot"
#define RECOVERY_REQUEST_MARKER	"k6.recovery_request=1"
#define SHA256_HEX		64
#define MAX_UIMAGE_SIZE		(5 * 1024 * 1024)
#define MAX_STAGE2_UNCOMP	(24 * 1024 * 1024)
#define PAGE_SZ			4096U
#define PURGATORY_PHYS		0x00050000U
#define PURGATORY_KSEG0		0x80050000U

#define UIMAGE_MAGIC		0x27051956U
#define IH_OS_LINUX		5
#define IH_ARCH_MIPS		5
#define IH_TYPE_KERNEL		2
#define IH_COMP_NONE		0
#define IH_COMP_LZMA		3

#define HUB_DT_BOOTARGS_PREFIX	"console=ttyGS0,115200 rdinit=/init "
#define BUTTON_WINDOW_TICKS	20	/* 20 x 100 ms = 2.0 s */
#define BUTTON_TICK_MS		100U
#define BUTTON_DEBOUNCE_TICKS	2	/* >= 2 consecutive samples to ignore bounce */

#ifndef K6_LOADER_HOST_TEST
static int kmsg_fd = -1;

static void loader_msleep(unsigned int ms)
{
	struct { int sec; int nsec; } ts = { (int)(ms / 1000), (int)(ms % 1000) * 1000000 };

	while (my_syscall2(NR_NANOSLEEP_O32, &ts, &ts) == -EINTR)
		;
}

static long loader_kexec_load(unsigned long entry, unsigned long nr_segs,
			      struct kexec_segment *segs, unsigned long flags)
{
	return __sysret(my_syscall4(__NR_kexec_load, entry, nr_segs, segs, flags));
}

static void loader_reboot_kexec(void)
{
	reboot(LINUX_REBOOT_CMD_KEXEC);
}
#endif

static void loader_log(const char *msg)
{
	char line[224];
	int fd;

	snprintf(line, sizeof(line), "k6-loader: %s\n", msg);
#ifdef K6_LOADER_HOST_TEST
	loader_host_log(line);
	(void)fd;
#else
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	write(fd >= 0 ? fd : (kmsg_fd >= 0 ? kmsg_fd : 2), line, strlen(line));
	if (fd >= 0)
		close(fd);
#endif
}

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len)
{
	uint32_t crc = 0xFFFFFFFFU;
	size_t i;
	int bit;

	for (i = 0; i < len; i++) {
		crc ^= data[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)-(int32_t)(crc & 1U));
	}
	return crc ^ 0xFFFFFFFFU;
}

static int is_hex64(const char *s)
{
	int i;

	for (i = 0; i < SHA256_HEX; i++) {
		char c = s[i];

		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
			return 0;
	}
	return s[SHA256_HEX] == '\0';
}

static int sha256_matches(struct sha256_state *st, const char *expected_hex)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char digest[32];
	size_t i;

	if (sha256_done(st, digest))
		return 0;
	for (i = 0; i < sizeof(digest); i++) {
		if (expected_hex[2 * i] != hex[digest[i] >> 4] ||
		    expected_hex[2 * i + 1] != hex[digest[i] & 15])
			return 0;
	}
	return 1;
}

static int cmdline_has_word(const char *cmdline, const char *word)
{
	size_t wlen = strlen(word);
	const char *p;

	for (p = cmdline; (p = strstr(p, word)) != NULL; p += wlen) {
		if ((p == cmdline || p[-1] == ' ') &&
		    (p[wlen] == '\0' || p[wlen] == ' ' || p[wlen] == '\n'))
			return 1;
	}
	return 0;
}

/* Remove every whole-word occurrence of `word` (plus one adjoining space). */
static void strip_cmdline_word(char *cmdline, const char *word)
{
	size_t wlen = strlen(word);
	char *p;

	for (p = cmdline; (p = strstr(p, word)) != NULL; ) {
		if ((p == cmdline || p[-1] == ' ') &&
		    (p[wlen] == '\0' || p[wlen] == ' ' || p[wlen] == '\n')) {
			char *from = p + wlen;

			if (*from == ' ')
				from++;
			else if (p > cmdline && p[-1] == ' ')
				p--;
			memmove(p, from, strlen(from) + 1);
		} else {
			p += wlen;
		}
	}
}

static uint32_t parse_hex_u32(const char *s)
{
	uint32_t v = 0;

	while (*s) {
		char c = *s++;
		if (c >= '0' && c <= '9')
			v = (v << 4) | (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v = (v << 4) | (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v = (v << 4) | (uint32_t)(c - 'A' + 10);
		else
			break;
	}
	return v;
}

/* Turn on solid red LED (GPIO 1 active-low) and turn off green (GPIO 17 active-low)
 * via /dev/gpiochip0 when running on the Hub. Safe no-op on Malta or if unavailable. */
static void signal_fault_led(void)
{
	struct gpio_v2_line_request req;
	int chip;

	chip = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (chip < 0)
		return;
	memset(&req, 0, sizeof(req));
	req.offsets[0] = 1;	/* red-gpios = <&gpio 1 GPIO_ACTIVE_LOW> */
	req.offsets[1] = 17;	/* green-gpios = <&gpio 17 GPIO_ACTIVE_LOW> */
	req.num_lines = 2;
	snprintf(req.consumer, sizeof(req.consumer), "k6-loader-fault");
	req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	req.config.num_attrs = 1;
	req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	req.config.attrs[0].attr.values = 1ULL;	/* line 0 (red)=1 (lit), line 1 (green)=0 (off) */
	req.config.attrs[0].mask = 3ULL;
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req) == 0 && req.fd >= 0) {
		/* Keep req.fd open for the lifetime of PID 1 so the LED stays lit. */
		loader_log("fault indicator: front red LED lit");
	}
	close(chip);
}

static void fault_halt(const char *reason)
{
	loader_log(reason);
	loader_log("entering safe fault halt (PID 1 will not panic; mtd2 keeps fallback)");
	signal_fault_led();
#ifdef K6_LOADER_HOST_TEST
	loader_host_halt(reason);
#else
	for (;;)
		loader_msleep(60000);
#endif
}

/* 2-second recovery button window after the loader starts (Layout R only).
 *
 * Gesture separation:
 *   - Pressing Pair during the 2 s blinking-amber window (after U-Boot handed
 *     off without factoryreset) sends the hub into mtd2 recovery.
 *   - Holding Pair from cold power-on makes U-Boot append "factoryreset".
 *     That used to skip this window entirely, so a user holding Pair while
 *     plugging in power to reach recovery silently wiped mtd4. Now a
 *     distinct solid-amber 2-second confirmation runs: releasing Pair strips
 *     "factoryreset" and enters mtd2 recovery, and only a press held through
 *     the full window lets the flag reach stage-2.
 *   - Holding Pair for 5 s after normal boot completes remains recovery_ap.sh.
 *
 * Returns 0 to boot stage-2 normally, 1 to enter mtd2 recovery, and 2 when a
 * factoryreset hold was confirmed through the full window (flag kept).
 */
#define BTN_BOOT_STAGE2		0
#define BTN_ENTER_RECOVERY	1
#define BTN_FACTORY_CONFIRMED	2

static int open_led_button(int *led_fd, int *btn_fd)
{
	struct gpio_v2_line_request led_req, btn_req;
	int chip;

	*led_fd = -1;
	*btn_fd = -1;
	chip = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (chip < 0)
		return -1;

	memset(&led_req, 0, sizeof(led_req));
	led_req.offsets[0] = 1;		/* red active-low */
	led_req.offsets[1] = 17;	/* green active-low */
	led_req.num_lines = 2;
	snprintf(led_req.consumer, sizeof(led_req.consumer), "k6-loader-win");
	led_req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	led_req.config.num_attrs = 1;
	led_req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	led_req.config.attrs[0].attr.values = 0ULL;
	led_req.config.attrs[0].mask = 3ULL;
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &led_req) == 0 && led_req.fd >= 0)
		*led_fd = led_req.fd;

	memset(&btn_req, 0, sizeof(btn_req));
	btn_req.offsets[0] = 11;	/* Pair button active-low */
	btn_req.num_lines = 1;
	snprintf(btn_req.consumer, sizeof(btn_req.consumer), "k6-loader-btn");
	btn_req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	if (ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &btn_req) == 0 && btn_req.fd >= 0)
		*btn_fd = btn_req.fd;
	close(chip);
	return *btn_fd >= 0 ? 0 : -1;
}

/* Returns 1 when Pair is pressed, 0 when released, -1 when the sample
 * could not be read. Callers deciding on an erase must not treat a failed
 * sample as either state. */
static int button_pressed(int btn_fd)
{
	struct gpio_v2_line_values vals;

	vals.mask = 1ULL;
	vals.bits = 0ULL;
	if (ioctl(btn_fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &vals) != 0)
		return -1;
	return (vals.bits & 1ULL) ? 1 : 0;
}

static void set_window_led(int led_fd, uint64_t bits)
{
	struct gpio_v2_line_values vals;

	if (led_fd < 0)
		return;
	vals.mask = 3ULL;
	vals.bits = bits;
	ioctl(led_fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &vals);
}

static int check_recovery_button_window(char *cmdline)
{
	int led_fd = -1, btn_fd = -1, t, consec = 0, triggered = 0, sample_failed = 0;

	if (cmdline_has_word(cmdline, "factoryreset")) {
#ifdef K6_MALTA_TEST
		if (cmdline_has_word(cmdline, "k6.test_button_release=1")) {
			strip_cmdline_word(cmdline, "factoryreset");
			loader_log("Pair released during factoryreset confirmation (Malta test); entering mtd2 recovery");
			return BTN_ENTER_RECOVERY;
		}
		loader_log("factoryreset hold confirmed (Malta test); factory reset proceeds");
		return BTN_FACTORY_CONFIRMED;
#endif
		if (open_led_button(&led_fd, &btn_fd) < 0) {
			if (led_fd >= 0)
				close(led_fd);
			strip_cmdline_word(cmdline, "factoryreset");
			loader_log("factoryreset not confirmed: Pair button unavailable; entering mtd2 recovery");
			return BTN_ENTER_RECOVERY;
		}
		loader_log("factoryreset confirmation open (2 s solid amber: release Pair for recovery, keep holding only to erase all settings)");
		for (t = 0; t < BUTTON_WINDOW_TICKS; t++) {
			int sample;

			set_window_led(led_fd, 3ULL);	/* solid amber */
			sample = button_pressed(btn_fd);
			if (sample < 0) {
				sample_failed = 1;
				triggered = 1;
				break;
			} else if (!sample) {
				consec++;
				if (consec >= BUTTON_DEBOUNCE_TICKS) {
					triggered = 1;
					break;
				}
			} else {
				consec = 0;
			}
			loader_msleep(BUTTON_TICK_MS);
		}
		/* A release first seen on the final sample leaves consec == 1:
		 * the debounce never completed, so the hold is not confirmed. */
		if (consec > 0)
			triggered = 1;
		set_window_led(led_fd, triggered ? 3ULL : 0ULL);
		if (led_fd >= 0)
			close(led_fd);
		close(btn_fd);
		if (triggered) {
			strip_cmdline_word(cmdline, "factoryreset");
			loader_log(sample_failed ?
				   "Pair could not be read during factoryreset confirmation; entering mtd2 recovery" :
				   "Pair released during factoryreset confirmation; entering mtd2 recovery");
			return BTN_ENTER_RECOVERY;
		}
		loader_log("Pair held through factoryreset confirmation; factory reset proceeds");
		return BTN_FACTORY_CONFIRMED;
	}
#ifdef K6_MALTA_TEST
	if (cmdline_has_word(cmdline, "k6.test_button=1")) {
		loader_log("Pair button pressed during 2 s loader window (Malta test); entering recovery");
		return BTN_ENTER_RECOVERY;
	}
#endif
	if (open_led_button(&led_fd, &btn_fd) < 0) {
		if (led_fd >= 0)
			close(led_fd);
		return BTN_BOOT_STAGE2;
	}

	loader_log("recovery button window open (2 s, GPIO11)");
	for (t = 0; t < BUTTON_WINDOW_TICKS; t++) {
		/* Blink amber (red+green) at 2.5 Hz during the 2 s window. */
		set_window_led(led_fd, ((t / 2) & 1) ? 0ULL : 3ULL);
		if (button_pressed(btn_fd) == 1) {
			consec++;
			if (consec >= BUTTON_DEBOUNCE_TICKS) {
				triggered = 1;
				break;
			}
		} else {
			consec = 0;
		}
		loader_msleep(BUTTON_TICK_MS);
	}

	set_window_led(led_fd, triggered ? 3ULL : 0ULL);
	if (led_fd >= 0)
		close(led_fd);
	close(btn_fd);
	if (triggered)
		loader_log("Pair button pressed during 2 s loader window; entering mtd2 recovery");
	return triggered ? BTN_ENTER_RECOVERY : BTN_BOOT_STAGE2;
}

static void read_cmdline(char *buf, size_t size)
{
	int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
	ssize_t n = 0;

	buf[0] = '\0';
	if (fd < 0)
		return;
	n = read(fd, buf, size - 1);
	close(fd);
	if (n <= 0) {
		buf[0] = '\0';
		return;
	}
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
		n--;
	buf[n] = '\0';

	/* On the Hub, this loader shares the DTS whose chosen/bootargs starts with
	 * HUB_DT_BOOTARGS_PREFIX and uses CONFIG_MIPS_CMDLINE_DTB_EXTEND. Strip our
	 * own leading prefix so the kexec'd kernel receives U-Boot's args once. */
	if (!strncmp(buf, HUB_DT_BOOTARGS_PREFIX, sizeof(HUB_DT_BOOTARGS_PREFIX) - 1)) {
		size_t plen = sizeof(HUB_DT_BOOTARGS_PREFIX) - 1;
		memmove(buf, buf + plen, (size_t)n - plen + 1);
	}
}

/* Locate an MTD partition by its exact quoted label in /proc/mtd and return its
 * device name (e.g. "mtd5") and hex byte size. */
static int find_mtd_by_label(const char *label, char *dev, size_t dev_sz, uint32_t *size_out)
{
	char buf[1024], needle[40];
	int fd = open("/proc/mtd", O_RDONLY | O_CLOEXEC);
	ssize_t n;
	char *line, *nl;

	if (fd < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	snprintf(needle, sizeof(needle), "\"%s\"", label);

	for (line = buf; *line; line = nl ? nl + 1 : line + strlen(line)) {
		char *colon, *sp;
		size_t len;

		nl = strchr(line, '\n');
		if (nl)
			*nl = '\0';
		if (strncmp(line, "mtd", 3) != 0 || !strstr(line, needle))
			continue;
		colon = strchr(line, ':');
		if (!colon || (size_t)(colon - line) >= dev_sz)
			continue;
		len = (size_t)(colon - line);
		memcpy(dev, line, len);
		dev[len] = '\0';
		if (size_out) {
			sp = colon + 1;
			while (*sp == ' ')
				sp++;
			*size_out = parse_hex_u32(sp);
		}
		return 0;
	}
	return -1;
}

static int find_store_mtd(char *dev, size_t dev_sz, uint32_t *size_out)
{
	if (find_mtd_by_label("store", dev, dev_sz, size_out) == 0)
		return 0;
	return find_mtd_by_label("cache", dev, dev_sz, size_out);
}

static int read_pointer_id(const char *path, char id_out[SHA256_HEX + 1])
{
	char raw[128];
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, raw, sizeof(raw) - 1);
	close(fd);
	if (n < SHA256_HEX)
		return -1;
	raw[n] = '\0';
	while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r' || raw[n - 1] == ' '))
		raw[--n] = '\0';
	if (n != SHA256_HEX || !is_hex64(raw))
		return -1;
	memcpy(id_out, raw, SHA256_HEX + 1);
	return 0;
}

/* Build a 4 KiB MIPS32r2 purgatory page loaded at PURGATORY_PHYS (KSEG0 PURGATORY_KSEG0).
 * Sets a0 = 2 (argc), a1 = argv (["kexec", cmdline, NULL]), a2 = 0 (envp), a3 = 0,
 * then jumps to kernel_entry. */
static void build_purgatory(uint8_t *page, uint32_t entry_kseg0, const char *cmdline)
{
	uint32_t *code = (uint32_t *)page;
	uint32_t *argv = (uint32_t *)(page + 0x040);
	uint32_t *envp = (uint32_t *)(page + 0x060);
	char *arg0 = (char *)(page + 0x080);
	char *arg1 = (char *)(page + 0x100);
	size_t clen = strlen(cmdline);

	memset(page, 0, PAGE_SZ);
	if (clen > PAGE_SZ - 0x101)
		clen = PAGE_SZ - 0x101;
	memcpy(arg0, "kexec", 6);
	memcpy(arg1, cmdline, clen);
	arg1[clen] = '\0';

	argv[0] = PURGATORY_KSEG0 + 0x080U;
	argv[1] = PURGATORY_KSEG0 + 0x100U;
	argv[2] = 0U;
	envp[0] = 0U;

	code[0] = 0x3c040000U;
	code[1] = 0x34840002U;
	code[2] = 0x3c050000U | ((PURGATORY_KSEG0 + 0x040U) >> 16);
	code[3] = 0x34a50000U | ((PURGATORY_KSEG0 + 0x040U) & 0xffffU);
	code[4] = 0x3c060000U;
	code[5] = 0x3c070000U;
	code[6] = 0x3c190000U | (entry_kseg0 >> 16);
	code[7] = 0x37390000U | (entry_kseg0 & 0xffffU);
	code[8] = 0x03200008U;
	code[9] = 0x00000000U;
}

/* Verify 64-byte U-Boot uImage header + full-length data CRC32, decompress LZMA,
 * build MIPS32r2 purgatory, unmount store if requested, and kexec.
 * Takes ownership of *raw_ptr (unmapping it before kexec_load to save RAM). */
static int verify_and_kexec_uimage(const char *label, uint8_t **raw_ptr, size_t raw_alloc,
				   size_t raw_len, const char *cmdline, int unmount_store)
{
	uint8_t *raw = *raw_ptr, *image = NULL, *purgatory = NULL;
	size_t image_alloc = 0, image_len = 0;
	uint32_t magic, hcrc, dsize, load_addr, entry_addr, dcrc;
	uint8_t hdr_copy[64], os_, arch_, type_, comp_;
	struct kexec_segment segs[2];
	char msg[192];

	if (raw_len < 64) {
		loader_log("uImage too short");
		return -1;
	}
	magic = be32(raw + 0);
	hcrc = be32(raw + 4);
	dsize = be32(raw + 12);
	load_addr = be32(raw + 16);
	entry_addr = be32(raw + 20);
	dcrc = be32(raw + 24);
	os_ = raw[28];
	arch_ = raw[29];
	type_ = raw[30];
	comp_ = raw[31];

	memcpy(hdr_copy, raw, 64);
	hdr_copy[4] = hdr_copy[5] = hdr_copy[6] = hdr_copy[7] = 0;
	if (magic != UIMAGE_MAGIC || crc32_ieee(hdr_copy, 64) != hcrc ||
	    64U + dsize != raw_len || crc32_ieee(raw + 64, dsize) != dcrc) {
		snprintf(msg, sizeof(msg), "%s uImage header or CRC invalid", label);
		loader_log(msg);
		return -1;
	}
	if (os_ != IH_OS_LINUX || arch_ != IH_ARCH_MIPS || type_ != IH_TYPE_KERNEL ||
	    (comp_ != IH_COMP_LZMA && comp_ != IH_COMP_NONE)) {
		snprintf(msg, sizeof(msg), "%s uImage type/arch/comp unsupported", label);
		loader_log(msg);
		return -1;
	}
	if (load_addr < 0x80060000U || load_addr >= 0x90000000U ||
	    (load_addr & (PAGE_SZ - 1)) != 0 || entry_addr < load_addr) {
		snprintf(msg, sizeof(msg), "%s load or entry address out of range", label);
		loader_log(msg);
		return -1;
	}

	if (comp_ == IH_COMP_LZMA) {
		uint64_t uncomp = 0;

		if (unlzma_header_size(raw + 64, dsize, &uncomp) < 0 ||
		    uncomp == 0 || uncomp == ~0ULL || uncomp > MAX_STAGE2_UNCOMP) {
			snprintf(msg, sizeof(msg), "%s LZMA header invalid", label);
			loader_log(msg);
			return -1;
		}
		image_alloc = ((size_t)uncomp + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);
		image = mmap(NULL, image_alloc, PROT_READ | PROT_WRITE,
			     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (image == MAP_FAILED) {
			image = NULL;
			loader_log("out of memory allocating decompression buffer");
			return -1;
		}
		if (unlzma_decode(raw + 64, dsize, image, (size_t)uncomp, &image_len) < 0 ||
		    image_len != (size_t)uncomp) {
			snprintf(msg, sizeof(msg), "%s LZMA decompression failed", label);
			loader_log(msg);
			goto fail;
		}
		munmap(raw, raw_alloc);
		*raw_ptr = NULL;
	} else {
		image = raw + 64;
		image_len = dsize;
		image_alloc = 0;
	}

	if (entry_addr >= load_addr + image_len) {
		snprintf(msg, sizeof(msg), "%s entry point outside decompressed image", label);
		loader_log(msg);
		goto fail;
	}

	purgatory = mmap(NULL, PAGE_SZ, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (purgatory == MAP_FAILED) {
		purgatory = NULL;
		loader_log("out of memory allocating purgatory page");
		goto fail;
	}
	build_purgatory(purgatory, entry_addr, cmdline);

	if (unmount_store)
		umount2(STORE_MOUNT, 0);

	segs[0].buf = purgatory;
	segs[0].bufsz = PAGE_SZ;
	segs[0].mem = (void *)(uintptr_t)PURGATORY_PHYS;
	segs[0].memsz = PAGE_SZ;

	segs[1].buf = image;
	segs[1].bufsz = image_len;
	segs[1].mem = (void *)(uintptr_t)(load_addr & 0x1fffffffU);
	segs[1].memsz = (image_len + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);

	if (loader_kexec_load(PURGATORY_PHYS, 2, segs, KEXEC_ARCH_MIPS) < 0) {
		snprintf(msg, sizeof(msg), "kexec_load failed for %s (errno %d)", label, errno);
		loader_log(msg);
		goto fail;
	}

	snprintf(msg, sizeof(msg), "verified %s (%lu -> %lu B); kexec entry 0x%08x",
		 label, (unsigned long)raw_len, (unsigned long)image_len, entry_addr);
	loader_log(msg);

	loader_reboot_kexec();
	snprintf(msg, sizeof(msg), "reboot(KEXEC) returned for %s (errno %d)", label, errno);
	loader_log(msg);

fail:
	if (purgatory)
		munmap(purgatory, PAGE_SZ);
	if (image && image_alloc)
		munmap(image, image_alloc);
	return -1;
}

static int try_load_stage2(const char *slot_name, const char *id, const char *cmdline)
{
	char path[192], manifest[256], expected_hash[SHA256_HEX + 1], msg[192], lbl[128];
	struct sha256_state st;
	struct stat stbuf;
	uint8_t *raw = NULL;
	size_t raw_alloc = 0, raw_len = 0, got = 0;
	int fd = -1, rc = -1;
	ssize_t n;

	snprintf(msg, sizeof(msg), "checking %s stage-2 %s", slot_name, id);
	loader_log(msg);

	snprintf(path, sizeof(path), BOOT_DIR "/%s/SHA256SUMS", id);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) {
		loader_log("stage-2 manifest missing");
		return -1;
	}
	n = read(fd, manifest, sizeof(manifest) - 1);
	close(fd);
	fd = -1;
	if (n <= SHA256_HEX + 2 || n >= (ssize_t)sizeof(manifest) - 1) {
		loader_log("stage-2 manifest invalid size");
		return -1;
	}
	manifest[n] = '\0';
	sha256_init(&st);
	if (sha256_process(&st, (const unsigned char *)manifest, (size_t)n) < 0 ||
	    !sha256_matches(&st, id)) {
		loader_log("stage-2 manifest SHA-256 mismatch");
		return -1;
	}
	if (manifest[SHA256_HEX] != ' ' || manifest[SHA256_HEX + 1] != ' ' ||
	    strcmp(manifest + SHA256_HEX + 2, "kernel.uImage\n") != 0) {
		loader_log("stage-2 manifest format rejected");
		return -1;
	}
	memcpy(expected_hash, manifest, SHA256_HEX);
	expected_hash[SHA256_HEX] = '\0';
	if (!is_hex64(expected_hash)) {
		loader_log("stage-2 manifest hash invalid");
		return -1;
	}

	snprintf(path, sizeof(path), BOOT_DIR "/%s/kernel.uImage", id);
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0 || fstat(fd, &stbuf) < 0 || !S_ISREG(stbuf.st_mode) ||
	    stbuf.st_size < 64 || stbuf.st_size > MAX_UIMAGE_SIZE) {
		loader_log("stage-2 kernel.uImage missing or bad size");
		goto out;
	}
	raw_len = (size_t)stbuf.st_size;
	raw_alloc = (raw_len + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);
	raw = mmap(NULL, raw_alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (raw == MAP_FAILED) {
		raw = NULL;
		loader_log("out of memory reading stage-2 uImage");
		goto out;
	}
	while (got < raw_len) {
		n = read(fd, raw + got, raw_len - got);
		if (n <= 0) {
			loader_log("short read on stage-2 kernel.uImage");
			goto out;
		}
		got += (size_t)n;
	}
	close(fd);
	fd = -1;

	sha256_init(&st);
	if (sha256_process(&st, raw, raw_len) < 0 || !sha256_matches(&st, expected_hash)) {
		loader_log("stage-2 kernel.uImage SHA-256 mismatch");
		goto out;
	}

	snprintf(lbl, sizeof(lbl), "%s stage-2 %s", slot_name, id);
	rc = verify_and_kexec_uimage(lbl, &raw, raw_alloc, raw_len, cmdline, 1);

out:
	if (fd >= 0)
		close(fd);
	if (raw)
		munmap(raw, raw_alloc);
	return rc;
}

/* Read the mtd2 ("recovery") uImage, check its 64-byte header + header CRC32 +
 * partition size limit + full-length data CRC32, decompress LZMA, and kexec it. */
static int try_load_recovery(const char *rec_dev, uint32_t rec_size, const char *cmdline)
{
	char path[32], msg[160];
	uint8_t hdr[64], hdr_copy[64], *raw = NULL;
	uint32_t magic, hcrc, dsize;
	size_t raw_len, raw_alloc = 0, got = 0;
	int fd = -1, rc = -1;
	ssize_t n;

	snprintf(path, sizeof(path), "/dev/%sro", rec_dev);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		snprintf(path, sizeof(path), "/dev/%s", rec_dev);
		fd = open(path, O_RDONLY | O_CLOEXEC);
	}
	if (fd < 0) {
		loader_log("cannot open recovery MTD device");
		return -1;
	}

	while (got < 64) {
		n = read(fd, hdr + got, 64 - got);
		if (n <= 0) {
			loader_log("short read on recovery uImage header");
			goto out;
		}
		got += (size_t)n;
	}

	magic = be32(hdr + 0);
	hcrc = be32(hdr + 4);
	dsize = be32(hdr + 12);
	memcpy(hdr_copy, hdr, 64);
	hdr_copy[4] = hdr_copy[5] = hdr_copy[6] = hdr_copy[7] = 0;

	if (magic != UIMAGE_MAGIC || crc32_ieee(hdr_copy, 64) != hcrc) {
		loader_log("recovery uImage header magic or CRC invalid");
		goto out;
	}
	if (dsize == 0 || dsize > MAX_UIMAGE_SIZE - 64U ||
	    (rec_size > 0 && 64U + dsize > rec_size)) {
		snprintf(msg, sizeof(msg), "recovery uImage size %u exceeds partition (%u B)",
			 64U + dsize, rec_size);
		loader_log(msg);
		goto out;
	}

	raw_len = 64U + (size_t)dsize;
	raw_alloc = (raw_len + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);
	raw = mmap(NULL, raw_alloc, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (raw == MAP_FAILED) {
		raw = NULL;
		loader_log("out of memory reading recovery uImage");
		goto out;
	}
	memcpy(raw, hdr, 64);
	got = 64;
	while (got < raw_len) {
		n = read(fd, raw + got, raw_len - got);
		if (n <= 0) {
			loader_log("short read on recovery uImage payload");
			goto out;
		}
		got += (size_t)n;
	}
	close(fd);
	fd = -1;

	/* verify_and_kexec_uimage re-checks header CRC, full-length data CRC32,
	 * arch/os/type/comp, LZMA decode, purgatory, and executes kexec. */
	rc = verify_and_kexec_uimage("mtd2 recovery", &raw, raw_alloc, raw_len, cmdline, 0);

out:
	if (fd >= 0)
		close(fd);
	if (raw)
		munmap(raw, raw_alloc);
	return rc;
}

/* A one-shot request left by stage-2 (init.c) when root/data/core/overlay
 * failed on a norescue image: checked after the store mounts and before the
 * active/previous pointers are honored. Any readable non-empty file counts;
 * the file is written by tmp+fsync+rename, so a torn write never appears. */
static int store_has_recovery_request(void)
{
	char buf[16];
	int fd = open(BOOT_DIR "/recovery-request", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	ssize_t n;

	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf));
	close(fd);
	return n > 0;
}

static int loader_run(void)
{
	char cmdline[1024], store_dev[16], rec_dev[16];
	char active_id[SHA256_HEX + 1], prev_id[SHA256_HEX + 1];
	uint32_t store_size = 0, rec_size = 0;
	int have_recovery, have_store, have_active, have_prev;

	read_cmdline(cmdline, sizeof(cmdline));
	strip_cmdline_word(cmdline, RECOVERY_REQUEST_MARKER);
	have_recovery = find_mtd_by_label("recovery", rec_dev, sizeof(rec_dev), &rec_size) == 0;
	have_store = find_store_mtd(store_dev, sizeof(store_dev), &store_size) == 0;

	if (have_recovery) {
		loader_log("Layout R 6.18 kexec trampoline starting (mtd2 recovery available)");
		if (check_recovery_button_window(cmdline) == BTN_ENTER_RECOVERY) {
			try_load_recovery(rec_dev, rec_size, cmdline);
			fault_halt("ERROR: mtd2 recovery failed verification after button trigger");
			return 1;
		}
	} else {
		loader_log("one-slot 6.18 kexec trampoline starting (mtd2 stock fallback untouched)");
	}

	if (!have_store) {
		if (have_recovery) {
			loader_log("store MTD partition not found; falling back to mtd2 recovery");
			try_load_recovery(rec_dev, rec_size, cmdline);
			fault_halt("ERROR: store missing and mtd2 recovery failed");
			return 1;
		}
		fault_halt("ERROR: cache MTD partition (mtd5) not found");
		return 1;
	}

	if (mount(store_dev, STORE_MOUNT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		if (have_recovery) {
			loader_log("cannot mount store read-only; falling back to mtd2 recovery");
			try_load_recovery(rec_dev, rec_size, cmdline);
			fault_halt("ERROR: store unmountable and mtd2 recovery failed");
			return 1;
		}
		fault_halt("ERROR: cannot mount mtd5 read-only");
		return 1;
	}

	if (have_recovery && store_has_recovery_request()) {
		size_t len = strlen(cmdline);

		umount2(STORE_MOUNT, 0);
		/* Mark this genuine one-shot handoff so recovery may clear the
		 * request; no other recovery entry carries the marker. */
		snprintf(cmdline + len, sizeof(cmdline) - len, " %s", RECOVERY_REQUEST_MARKER);
		loader_log("recovery-request on store; entering mtd2 recovery ahead of stage-2 pointers");
		try_load_recovery(rec_dev, rec_size, cmdline);
		fault_halt("ERROR: recovery-request seen but mtd2 recovery failed");
		return 1;
	}

	have_active = read_pointer_id(BOOT_DIR "/active", active_id) == 0;
	have_prev = read_pointer_id(BOOT_DIR "/previous", prev_id) == 0;
	if (!have_active && !have_prev) {
		umount2(STORE_MOUNT, 0);
		if (have_recovery) {
			loader_log("no stage-2 boot pointer on store; falling back to mtd2 recovery");
			try_load_recovery(rec_dev, rec_size, cmdline);
			fault_halt("ERROR: no stage-2 boot pointer and mtd2 recovery failed");
			return 1;
		}
		fault_halt("ERROR: no stage-2 boot pointer (/kernel6/boot/active) on mtd5");
		return 1;
	}

	if (have_active) {
		try_load_stage2("active", active_id, cmdline);
		mount(store_dev, STORE_MOUNT, "jffs2",
		      MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL);
	}
	if (have_prev && (!have_active || strcmp(active_id, prev_id) != 0)) {
		loader_log("active stage-2 unavailable; trying previous fallback");
		try_load_stage2("previous", prev_id, cmdline);
	}

	umount2(STORE_MOUNT, 0);
	if (have_recovery) {
		loader_log("no valid stage-2 kernel on store; falling back to mtd2 recovery");
		try_load_recovery(rec_dev, rec_size, cmdline);
		fault_halt("ERROR: both stage-2 and mtd2 recovery failed verification");
		return 1;
	}
	fault_halt("ERROR: no valid stage-2 kernel could be verified and kexec-loaded from mtd5");
	return 0;
}

#ifndef K6_LOADER_HOST_TEST
int main(void)
{
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	{
		int null_fd = open("/dev/null", O_RDWR);

		while (null_fd >= 0 && null_fd < 3)
			null_fd = dup(null_fd);
		if (null_fd > 2)
			close(null_fd);
	}
	kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	return loader_run();
}
#endif
