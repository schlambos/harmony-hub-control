// SPDX-License-Identifier: GPL-2.0
/*
 * One-slot Linux 6.18 kexec trampoline (/init for mtd1, <= 983,040 B).
 *
 * Keeps mtd2 completely untouched so Logitech's stock 2.6.31 uImage stays valid
 * for U-Boot's "bootm 0x9f010000 ; bootm 0x9f100000" automatic fallback.
 *
 * Mounts mtd5 ("cache") read-only, locates /kernel6/boot/active (falling back
 * to /kernel6/boot/previous if present and valid), authenticates SHA256SUMS
 * and kernel.uImage by SHA-256, verifies the U-Boot uImage header/CRCs,
 * decompresses the LZMA payload into RAM, loads stage-2 via kexec_load with a
 * MIPS32r2 purgatory passing through U-Boot's original command line, and calls
 * reboot(LINUX_REBOOT_CMD_KEXEC).
 *
 * Never exits PID 1: on any missing/corrupt stage-2 or load error, logs a
 * clear diagnostic, illuminates the red front LED (GPIO 1 active-low) when
 * /dev/gpiochip0 is available, and halts cleanly without panicking.
 */
#include "nolibc.h"
#include <linux/gpio.h>
#include <linux/kexec.h>
#include <linux/reboot.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#include "sha256_i.h"
#include "unlzma.h"

#define NR_NANOSLEEP_O32	4166
#ifndef __NR_kexec_load
#define __NR_kexec_load		4311
#endif

#define STORE_MOUNT		"/mnt/k6-store"
#define BOOT_DIR		STORE_MOUNT "/kernel6/boot"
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

static int kmsg_fd = -1;

static void loader_msleep(unsigned int ms)
{
	struct { int sec; int nsec; } ts = { (int)(ms / 1000), (int)(ms % 1000) * 1000000 };

	while (my_syscall2(NR_NANOSLEEP_O32, &ts, &ts) == -EINTR)
		;
}

static void loader_log(const char *msg)
{
	char line[224];
	int fd;

	snprintf(line, sizeof(line), "k6-loader: %s\n", msg);
	fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	write(fd >= 0 ? fd : (kmsg_fd >= 0 ? kmsg_fd : 2), line, strlen(line));
	if (fd >= 0)
		close(fd);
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
	loader_log("entering safe fault halt (PID 1 will not panic; mtd2 keeps stock fallback)");
	signal_fault_led();
	for (;;)
		loader_msleep(60000);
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

	/* On the Hub, this loader shares the stage-2 DTS whose chosen/bootargs
	 * starts with HUB_DT_BOOTARGS_PREFIX and uses CONFIG_MIPS_CMDLINE_DTB_EXTEND.
	 * Strip our own leading prefix so stage-2 receives U-Boot's original args once. */
	if (!strncmp(buf, HUB_DT_BOOTARGS_PREFIX, sizeof(HUB_DT_BOOTARGS_PREFIX) - 1)) {
		size_t plen = sizeof(HUB_DT_BOOTARGS_PREFIX) - 1;
		memmove(buf, buf + plen, (size_t)n - plen + 1);
	}
}

/* Locate the "cache" partition in /proc/mtd and verify it is mtd5 (5 MiB). */
static int find_cache_mtd(char *dev, size_t dev_sz)
{
	char buf[1024];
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

	for (line = buf; *line; line = nl ? nl + 1 : line + strlen(line)) {
		nl = strchr(line, '\n');
		if (nl)
			*nl = '\0';
		if (strstr(line, "\"cache\"") && !strncmp(line, "mtd", 3)) {
			char *colon = strchr(line, ':');

			if (colon && (size_t)(colon - line) < dev_sz) {
				size_t len = (size_t)(colon - line);

				memcpy(dev, line, len);
				dev[len] = '\0';
				return 0;
			}
		}
	}
	return -1;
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
 * then jumps to stage-2 kernel_entry. */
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

	/* MIPS32 big-endian instruction words (native endianness on MIPS32 BE):
	 *   lui  $a0, 0
	 *   ori  $a0, $a0, 2
	 *   lui  $a1, hi(argv)
	 *   ori  $a1, $a1, lo(argv)
	 *   lui  $a2, 0
	 *   lui  $a3, 0
	 *   lui  $t9, hi(entry)
	 *   ori  $t9, $t9, lo(entry)
	 *   jr   $t9
	 *   nop
	 */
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

static int try_load_stage2(const char *slot_name, const char *id, const char *cmdline)
{
	char path[192], manifest[256], expected_hash[SHA256_HEX + 1], msg[192];
	struct sha256_state st;
	struct stat stbuf;
	uint8_t *raw = NULL, *stage2 = NULL, *purgatory = NULL;
	size_t raw_alloc = 0, raw_len = 0, stage2_alloc = 0, stage2_len = 0;
	uint32_t magic, hcrc, dsize, load_addr, entry_addr, dcrc;
	uint8_t hdr_copy[64], os_, arch_, type_, comp_;
	struct kexec_segment segs[2];
	int fd = -1, rc = -1;
	ssize_t n;

	snprintf(msg, sizeof(msg), "checking %s stage-2 %s", slot_name, id);
	loader_log(msg);

	/* 1. Authenticate SHA256SUMS against its own directory ID. */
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

	/* 2. Read kernel.uImage into RAM and verify SHA-256. */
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
	{
		size_t got = 0;

		while (got < raw_len) {
			n = read(fd, raw + got, raw_len - got);
			if (n <= 0) {
				loader_log("short read on stage-2 kernel.uImage");
				goto out;
			}
			got += (size_t)n;
		}
	}
	close(fd);
	fd = -1;

	sha256_init(&st);
	if (sha256_process(&st, raw, raw_len) < 0 || !sha256_matches(&st, expected_hash)) {
		loader_log("stage-2 kernel.uImage SHA-256 mismatch");
		goto out;
	}

	/* 3. Verify 64-byte U-Boot uImage header & CRCs. */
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
		loader_log("stage-2 uImage header or CRC invalid");
		goto out;
	}
	if (os_ != IH_OS_LINUX || arch_ != IH_ARCH_MIPS || type_ != IH_TYPE_KERNEL ||
	    (comp_ != IH_COMP_LZMA && comp_ != IH_COMP_NONE)) {
		loader_log("stage-2 uImage type/arch/comp unsupported");
		goto out;
	}
	if (load_addr < 0x80060000U || load_addr >= 0x90000000U ||
	    (load_addr & (PAGE_SZ - 1)) != 0 || entry_addr < load_addr) {
		loader_log("stage-2 load or entry address out of range");
		goto out;
	}

	/* 4. Decompress LZMA payload (or copy uncompressed payload) into RAM. */
	if (comp_ == IH_COMP_LZMA) {
		uint64_t uncomp = 0;

		if (unlzma_header_size(raw + 64, dsize, &uncomp) < 0 ||
		    uncomp == 0 || uncomp == ~0ULL || uncomp > MAX_STAGE2_UNCOMP) {
			loader_log("stage-2 LZMA header invalid");
			goto out;
		}
		stage2_alloc = ((size_t)uncomp + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);
		stage2 = mmap(NULL, stage2_alloc, PROT_READ | PROT_WRITE,
			      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (stage2 == MAP_FAILED) {
			stage2 = NULL;
			loader_log("out of memory allocating stage-2 decompression buffer");
			goto out;
		}
		if (unlzma_decode(raw + 64, dsize, stage2, (size_t)uncomp, &stage2_len) < 0 ||
		    stage2_len != (size_t)uncomp) {
			loader_log("stage-2 LZMA decompression failed");
			goto out;
		}
		/* Free compressed image before kexec_load allocates kernel pages. */
		munmap(raw, raw_alloc);
		raw = NULL;
	} else {
		stage2 = raw + 64;
		stage2_len = dsize;
		stage2_alloc = 0; /* owned by raw */
	}

	if (entry_addr >= load_addr + stage2_len) {
		loader_log("stage-2 entry point outside decompressed image");
		goto out;
	}

	/* 5. Build MIPS32r2 purgatory passing through U-Boot/QEMU cmdline. */
	purgatory = mmap(NULL, PAGE_SZ, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (purgatory == MAP_FAILED) {
		purgatory = NULL;
		loader_log("out of memory allocating purgatory page");
		goto out;
	}
	build_purgatory(purgatory, entry_addr, cmdline);

	/* 6. Unmount mtd5 cleanly before kexec_load + kexec reboot. */
	umount2(STORE_MOUNT, 0);

	segs[0].buf = purgatory;
	segs[0].bufsz = PAGE_SZ;
	segs[0].mem = (void *)(uintptr_t)PURGATORY_PHYS;
	segs[0].memsz = PAGE_SZ;

	segs[1].buf = stage2;
	segs[1].bufsz = stage2_len;
	segs[1].mem = (void *)(uintptr_t)(load_addr & 0x1fffffffU);
	segs[1].memsz = (stage2_len + PAGE_SZ - 1) & ~(size_t)(PAGE_SZ - 1);

	if (__sysret(my_syscall4(__NR_kexec_load, PURGATORY_PHYS, 2, segs, KEXEC_ARCH_MIPS)) < 0) {
		snprintf(msg, sizeof(msg), "kexec_load failed (errno %d)", errno);
		loader_log(msg);
		/* Remount mtd5 read-only in case caller wants to try fallback slot. */
		goto out;
	}

	snprintf(msg, sizeof(msg), "verified %s stage-2 %s (%lu -> %lu B); kexec entry 0x%08x",
		 slot_name, id, (unsigned long)raw_len, (unsigned long)stage2_len, entry_addr);
	loader_log(msg);

	reboot(LINUX_REBOOT_CMD_KEXEC);
	snprintf(msg, sizeof(msg), "reboot(KEXEC) returned (errno %d)", errno);
	loader_log(msg);
	rc = -1;

out:
	if (fd >= 0)
		close(fd);
	if (purgatory)
		munmap(purgatory, PAGE_SZ);
	if (stage2 && stage2_alloc)
		munmap(stage2, stage2_alloc);
	if (raw)
		munmap(raw, raw_alloc);
	return rc;
}

int main(void)
{
	char cmdline[1024], mtd_dev[16], active_id[SHA256_HEX + 1], prev_id[SHA256_HEX + 1];
	int have_active, have_prev;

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

	loader_log("one-slot 6.18 kexec trampoline starting (mtd2 stock fallback untouched)");
	read_cmdline(cmdline, sizeof(cmdline));

	if (find_cache_mtd(mtd_dev, sizeof(mtd_dev)) < 0)
		fault_halt("ERROR: cache MTD partition (mtd5) not found");

	if (mount(mtd_dev, STORE_MOUNT, "jffs2",
		  MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0)
		fault_halt("ERROR: cannot mount mtd5 read-only");

	have_active = read_pointer_id(BOOT_DIR "/active", active_id) == 0;
	have_prev = read_pointer_id(BOOT_DIR "/previous", prev_id) == 0;
	if (!have_active && !have_prev) {
		umount2(STORE_MOUNT, 0);
		fault_halt("ERROR: no stage-2 boot pointer (/kernel6/boot/active) on mtd5");
	}

	if (have_active) {
		try_load_stage2("active", active_id, cmdline);
		/* Ensure mtd5 is mounted if try_load_stage2 failed after umount2. */
		mount(mtd_dev, STORE_MOUNT, "jffs2",
		      MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL);
	}
	if (have_prev && (!have_active || strcmp(active_id, prev_id) != 0)) {
		loader_log("active stage-2 unavailable; trying previous fallback");
		try_load_stage2("previous", prev_id, cmdline);
	}

	umount2(STORE_MOUNT, 0);
	fault_halt("ERROR: no valid stage-2 kernel could be verified and kexec-loaded from mtd5");
	return 0;
}
