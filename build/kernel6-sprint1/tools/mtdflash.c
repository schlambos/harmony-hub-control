// SPDX-License-Identifier: MIT
/*
 * mtdflash: header-last NOR flash writer and verifier for Harmony Hub MTD slots.
 * Runs on stock 2.6.31 (BusyBox has no dd, flashcp or flash_erase), 6.18 normal
 * boot, and the Layout R mtd2 recovery image.
 *
 *   mtdflash write  <slot> IMAGE                      header-last erase, write, verify (0xFF pad)
 *   mtdflash verify <slot> IMAGE                      compare only (0xFF pad)
 *   mtdflash erase  <slot>                            erase data/store/cache clean to 0xFF
 *   mtdflash invalidate <slot>                        erase block 0 only (loader/kernel slots)
 *   mtdflash write-range <slot> <hex_off> <hex_len> IMAGE
 *                                                     write an eraseblock-aligned subrange
 *                                                     (header-last when hex_off == 0)
 *   mtdflash write-range-from <slot> <hex_off> <hex_len> <hex_src_off> <hex_src_len> IMAGE
 *                                                     like write-range, but the image bytes are
 *                                                     read from IMAGE at <hex_src_off> and only
 *                                                     <hex_src_len> of them; the rest of the
 *                                                     range is padded with 0xFF. Lets the stock
 *                                                     restore stream members straight out of the
 *                                                     backup tar with no extraction copy.
 *   mtdflash verify-range-from <slot> <hex_off> <hex_len> <hex_src_off> <hex_src_len> IMAGE
 *                                                     compare only, same source addressing.
 *
 * Allowed slots (looked up dynamically by label in /proc/mtd, never fixed offsets):
 *   - kernel / loader       (960 KiB, header-last)
 *   - kernel2 / recovery    (960 KiB..2,560 KiB, supports Layout R mtd2 size, header-last)
 *   - root                  (1..4 MiB, requires kernel MTD_WRITEABLE — recovery only)
 *   - data / store / cache  (1..8 MiB, requires kernel MTD_WRITEABLE)
 *   u-boot and mfg are unconditionally refused.
 *
 * All image and readback traffic uses bounded 64 KiB buffers: no partition-sized
 * allocation is ever made, however large the target range is.
 *
 * Header-last write safety:
 *   1. Erase block 0x00000 first so any existing U-Boot/SquashFS magic becomes 0xFFFFFFFF.
 *   2. Erase, write, and read-back verify tail blocks 0x10000..(size - 0x10000).
 *   3. Re-verify all tail blocks before committing block 0x00000.
 *   4. Write and read-back verify block 0x00000 (magic/header) LAST.
 * A power cut anywhere before step 4 completes leaves mtd1 with invalid magic so
 * U-Boot ("bootm 0x9f010000 ; bootm 0x9f100000") falls straight through to mtd2.
 *
 * Build: ./docker.sh build.sh mtdflash
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define BLOCK		0x10000u
#define ONE_SLOT	0xF0000u
#define MAX_REC_SIZE	0x280000u
#define MAX_ROOT_SIZE	0x400000u
#define MAX_FS_SIZE	0x800000u
#define MTD_RAM		1
#define MTD_NORFLASH	3
#define MTD_WRITEABLE	0x400

struct mtd_info_user {
	uint8_t type;
	uint32_t flags, size, erasesize, writesize, oobsize;
	uint64_t padding;
};
struct erase_info_user {
	uint32_t start, length;
};
#define MEMGETINFO	_IOR('M', 1, struct mtd_info_user)
#define MEMERASE	_IOW('M', 2, struct erase_info_user)

static uint8_t buf[BLOCK];
static uint8_t imgbuf[BLOCK];

static int die(const char *m)
{
	fprintf(stderr, "mtdflash: %s\n", m);
	return 1;
}

static int slot_size_allowed(const char *slot, uint32_t size)
{
	if (size == 0 || (size % BLOCK) != 0)
		return 0;
	if (!strcmp(slot, "u-boot") || !strcmp(slot, "mfg"))
		return 0;
	if (!strcmp(slot, "kernel") || !strcmp(slot, "loader"))
		return size == ONE_SLOT;
	if (!strcmp(slot, "kernel2") || !strcmp(slot, "recovery"))
		return size >= ONE_SLOT && size <= MAX_REC_SIZE;
	if (!strcmp(slot, "root"))
		return size >= 0x100000u && size <= MAX_ROOT_SIZE;
	if (!strcmp(slot, "data") || !strcmp(slot, "store") || !strcmp(slot, "cache"))
		return size >= 0x100000u && size <= MAX_FS_SIZE;
	return 0;
}

static int find_partition(const char *slot, unsigned int *idx_out, uint32_t *size_out)
{
	char line[128], name[32];
	unsigned int number, size, erase;
	int ok = 0;
	FILE *f = fopen("/proc/mtd", "r");

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "mtd%u: %x %x \"%31[^\"]\"", &number, &size, &erase, name) == 4 &&
		    !strcmp(name, slot) && erase == BLOCK && slot_size_allowed(slot, size)) {
			*idx_out = number;
			*size_out = size;
			ok = 1;
			break;
		}
	}
	fclose(f);
	return ok;
}

static int read_exact(int fd, uint8_t *dst, size_t len)
{
	size_t got = 0;

	while (got < len) {
		ssize_t r = read(fd, dst + got, len - got);
		if (r <= 0)
			return -1;
		got += (size_t)r;
	}
	return 0;
}

static int write_exact(int fd, const uint8_t *src, size_t len)
{
	size_t put = 0;

	while (put < len) {
		ssize_t w = write(fd, src + put, len - put);
		if (w <= 0)
			return -1;
		put += (size_t)w;
	}
	return 0;
}

/* Seekable image source: bytes [src_off, src_off + src_len) of the file are the
 * image; anything past src_len up to the target range reads as 0xFF padding. */
struct img_src {
	int fd;
	uint32_t src_off;
	uint32_t src_len;
};

static int read_image_block(const struct img_src *img, uint32_t rel_off, uint8_t *dst)
{
	uint32_t want;

	if (rel_off >= img->src_len) {
		memset(dst, 0xff, BLOCK);
		return 0;
	}
	want = img->src_len - rel_off;
	if (want > BLOCK)
		want = BLOCK;
	if (lseek(img->fd, (off_t)(img->src_off + rel_off), SEEK_SET) !=
	    (off_t)(img->src_off + rel_off) ||
	    read_exact(img->fd, dst, want) < 0)
		return die("image read failed");
	if (want < BLOCK)
		memset(dst + want, 0xff, BLOCK - want);
	return 0;
}

static int compare_range(int fd, const struct img_src *img, const char *what,
			 uint32_t base_off, uint32_t start, uint32_t end)
{
	uint32_t off;

	for (off = start; off < end; off += BLOCK) {
		if (lseek(fd, (off_t)(base_off + off), SEEK_SET) != (off_t)(base_off + off) ||
		    read_exact(fd, buf, BLOCK) < 0)
			return die("read failed");
		if (read_image_block(img, off, imgbuf) != 0)
			return 1;
		if (memcmp(buf, imgbuf, BLOCK)) {
			fprintf(stderr, "mtdflash: %s: MISMATCH in block at 0x%x\n",
				what, base_off + off);
			return 1;
		}
	}
	return 0;
}

static int erase_block(int fd, uint32_t off)
{
	struct erase_info_user ei;

	ei.start = off;
	ei.length = BLOCK;
	if (ioctl(fd, MEMERASE, &ei))
		return die("erase failed");
	return 0;
}

static int verify_erased(int fd, uint32_t off)
{
	size_t i;

	if (lseek(fd, (off_t)off, SEEK_SET) != (off_t)off || read_exact(fd, buf, BLOCK) < 0)
		return die("read failed after erase");
	for (i = 0; i < BLOCK; i++) {
		if (buf[i] != 0xff)
			return die("block did not erase to 0xFF");
	}
	return 0;
}

static int write_and_verify_block(int fd, const struct img_src *img,
				  uint32_t base_off, uint32_t rel_off)
{
	uint32_t mtd_off = base_off + rel_off;

	if (read_image_block(img, rel_off, imgbuf) != 0)
		return 1;
	if (lseek(fd, (off_t)mtd_off, SEEK_SET) != (off_t)mtd_off ||
	    write_exact(fd, imgbuf, BLOCK) < 0)
		return die("write failed");
	if (lseek(fd, (off_t)mtd_off, SEEK_SET) != (off_t)mtd_off ||
	    read_exact(fd, buf, BLOCK) < 0 ||
	    memcmp(buf, imgbuf, BLOCK))
		return die("read-back mismatch after write");
	printf("mtdflash: block 0x%05x written and verified\n", mtd_off);
	return 0;
}

static int mtd_type_ok(uint8_t type)
{
#ifdef K6_MALTA_TEST
	return type == MTD_NORFLASH || type == MTD_RAM;
#else
	return type == MTD_NORFLASH;
#endif
}

static int parse_hex_u32(const char *s, uint32_t *out)
{
	char *end = NULL;
	unsigned long v;

	if (!s || !*s)
		return -1;
	v = strtoul(s, &end, 16);
	if (!end || *end != '\0' || v > 0xFFFFFFFFUL)
		return -1;
	*out = (uint32_t)v;
	return 0;
}

int main(int argc, char **argv)
{
	struct mtd_info_user mi;
	struct img_src img;
	const char *cmd, *slot, *img_path = NULL;
	char device[32];
	unsigned int index = 0;
	uint32_t part_size = 0, range_off = 0, range_len = 0, off;
	uint32_t src_off = 0, src_len = 0;
	int fd = -1, write_mode = 0, erase_mode = 0, range_mode = 0, from_mode = 0;
	int invalidate_mode = 0, rc = 1;

	img.fd = -1;
	if (argc < 3)
		return die("usage: mtdflash write|verify <slot> IMAGE | erase <slot> | invalidate <slot> | write-range <slot> <hex_off> <hex_len> IMAGE | write-range-from|verify-range-from <slot> <hex_off> <hex_len> <hex_src_off> <hex_src_len> IMAGE");
	cmd = argv[1];
	slot = argv[2];

	if (!strcmp(cmd, "write") && argc == 4) {
		write_mode = 1;
		img_path = argv[3];
	} else if (!strcmp(cmd, "verify") && argc == 4) {
		img_path = argv[3];
	} else if (!strcmp(cmd, "erase") && argc == 3) {
		if (strcmp(slot, "data") && strcmp(slot, "store") && strcmp(slot, "cache"))
			return die("erase is only allowed on data, store, or cache");
		erase_mode = 1;
	} else if (!strcmp(cmd, "invalidate") && argc == 3) {
		if (strcmp(slot, "loader") && strcmp(slot, "kernel"))
			return die("invalidate is only allowed on loader or kernel");
		invalidate_mode = 1;
		write_mode = 1;
	} else if (!strcmp(cmd, "write-range") && argc == 6) {
		if (parse_hex_u32(argv[3], &range_off) < 0 ||
		    parse_hex_u32(argv[4], &range_len) < 0)
			return die("invalid hex offset or length");
		write_mode = 1;
		range_mode = 1;
		img_path = argv[5];
	} else if ((!strcmp(cmd, "write-range-from") || !strcmp(cmd, "verify-range-from")) && argc == 8) {
		if (parse_hex_u32(argv[3], &range_off) < 0 ||
		    parse_hex_u32(argv[4], &range_len) < 0 ||
		    parse_hex_u32(argv[5], &src_off) < 0 ||
		    parse_hex_u32(argv[6], &src_len) < 0)
			return die("invalid hex offset or length");
		write_mode = !strcmp(cmd, "write-range-from");
		range_mode = 1;
		from_mode = 1;
		img_path = argv[7];
	} else {
		return die("usage: mtdflash write|verify <slot> IMAGE | erase <slot> | invalidate <slot> | write-range <slot> <hex_off> <hex_len> IMAGE | write-range-from|verify-range-from <slot> <hex_off> <hex_len> <hex_src_off> <hex_src_len> IMAGE");
	}

	if (!strcmp(slot, "u-boot") || !strcmp(slot, "mfg"))
		return die("refusing to touch read-only protected partition (u-boot/mfg)");
	if (!find_partition(slot, &index, &part_size))
		return die("slot name or geometry in /proc/mtd does not match: refusing");

	if (!range_mode) {
		range_off = 0;
		range_len = part_size;
	} else {
		if (range_len == 0 || (range_off % BLOCK) != 0 || (range_len % BLOCK) != 0 ||
		    range_off > part_size || range_len > part_size - range_off)
			return die("write-range offset/length misaligned or out of bounds");
	}

	if (!erase_mode && !invalidate_mode) {
		off_t file_size;

		img.fd = open(img_path, O_RDONLY);
		if (img.fd < 0)
			return die("cannot open the image");
		file_size = lseek(img.fd, 0, SEEK_END);
		if (file_size < 0) {
			close(img.fd);
			return die("cannot size the image");
		}
		if (from_mode) {
			if (src_len == 0 || src_len > range_len ||
			    (uint64_t)src_off + src_len > (uint64_t)file_size) {
				close(img.fd);
				return die("image source range is empty or past the end of the image");
			}
		} else {
			if (file_size == 0 || (uint64_t)file_size > range_len) {
				close(img.fd);
				return die("the image is empty or larger than the target partition/range");
			}
			src_off = 0;
			src_len = (uint32_t)file_size;
		}
		img.src_off = src_off;
		img.src_len = src_len;
		printf("mtdflash: image %u bytes, padded with 0xFF to %u\n", src_len, range_len);
	}

	snprintf(device, sizeof(device), "/dev/mtd%u", index);
	fd = open(device, ((write_mode || erase_mode) ? O_RDWR : O_RDONLY) | O_NOFOLLOW);
	if (fd < 0) {
		if (img.fd >= 0)
			close(img.fd);
		return die("cannot open the named MTD device");
	}
	if (ioctl(fd, MEMGETINFO, &mi) || !mtd_type_ok(mi.type) ||
	    mi.size != part_size || mi.erasesize != BLOCK ||
	    ((write_mode || erase_mode) && !(mi.flags & MTD_WRITEABLE))) {
		close(fd);
		if (img.fd >= 0)
			close(img.fd);
		return die("MTD device is not the expected NOR flash: refusing");
	}

	if (erase_mode) {
		for (off = 0; off < part_size; off += BLOCK) {
			if (erase_block(fd, off) || verify_erased(fd, off)) {
				close(fd);
				return 1;
			}
		}
		printf("mtdflash: %s erased clean (%u bytes)\n", device, part_size);
		close(fd);
		return 0;
	}

	if (invalidate_mode) {
		if (erase_block(fd, 0) || verify_erased(fd, 0)) {
			close(fd);
			return 1;
		}
		printf("mtdflash: %s block 0x00000 erased (header invalidated)\n", device);
		close(fd);
		return 0;
	}

	if (!write_mode) {
		rc = compare_range(fd, &img, device, range_off, 0, range_len);
		if (rc == 0)
			printf("mtdflash: %s matches the padded image (%u bytes)\n",
			       device, range_len);
		close(fd);
		close(img.fd);
		return rc;
	}

	if (range_off == 0) {
		/* Step 1: Erase block 0x00000 first so any prior magic is immediately
		 * invalidated (0xFFFFFFFF); a cut before step 4 falls through to mtd2. */
		if (erase_block(fd, 0) || verify_erased(fd, 0))
			goto out;
		printf("mtdflash: block 0x00000 erased (header invalidated)\n");

		/* Step 2: Erase, write, and verify tail blocks 1..N. */
		for (off = BLOCK; off < range_len; off += BLOCK) {
			if (erase_block(fd, off) || write_and_verify_block(fd, &img, 0, off))
				goto out;
		}

		/* Step 3: Re-verify all tail blocks before committing block 0x00000. */
		if (range_len > BLOCK && compare_range(fd, &img, device, 0, BLOCK, range_len))
			goto out;

		/* Step 4: Commit block 0x00000 (magic + header) last. */
		if (write_and_verify_block(fd, &img, 0, 0))
			goto out;
	} else {
		for (off = 0; off < range_len; off += BLOCK) {
			if (erase_block(fd, range_off + off) ||
			    write_and_verify_block(fd, &img, range_off, off))
				goto out;
		}
	}

	rc = compare_range(fd, &img, device, range_off, 0, range_len);
	if (rc == 0)
		printf("mtdflash: %s matches the padded image (%u bytes)\n", device, range_len);

out:
	close(fd);
	if (img.fd >= 0)
		close(img.fd);
	return rc;
}
