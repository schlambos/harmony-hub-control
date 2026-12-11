// SPDX-License-Identifier: MIT
/*
 * Host unit test for tools/mtdflash.c header-last write ordering and cut safety.
 *
 * Compiles tools/mtdflash.c directly with mocked /proc/mtd and /dev/mtd1 I/O
 * so every erase, write, and read-back order is verified without touching
 * real flash hardware.
 *
 *   cc -Wall -Wextra -Werror -o /tmp/mtdflash_test tests/mtdflash_test.c && /tmp/mtdflash_test
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MOCK_MTD_FD 100
#define MOCK_IMG_FD 101
#define MOCK_PART_SIZE 0xF0000u
#define MOCK_BLOCK 0x10000u

static uint8_t mock_flash[MOCK_PART_SIZE];
static uint8_t mock_img[MOCK_PART_SIZE];
static size_t mock_img_len;
static size_t mock_flash_pos;
static size_t mock_img_pos;
static int mock_cut_before_header_write;

struct mock_op {
	int kind; /* 1 = erase, 2 = write */
	uint32_t off;
};
static struct mock_op mock_ops[64];
static int mock_op_count;

static const char mock_proc_mtd[] =
	"dev:    size   erasesize  name\n"
	"mtd0: 00010000 00010000 \"u-boot\"\n"
	"mtd1: 000f0000 00010000 \"kernel\"\n"
	"mtd2: 000f0000 00010000 \"kernel2\"\n";

static FILE *mock_fopen(const char *path, const char *mode)
{
	if (!strcmp(path, "/proc/mtd")) {
		FILE *f = tmpfile();
		if (f) {
			fwrite(mock_proc_mtd, 1, sizeof(mock_proc_mtd) - 1, f);
			rewind(f);
		}
		return f;
	}
	return fopen(path, mode);
}

static int mock_open(const char *path, int flags, ...)
{
	(void)flags;
	if (!strcmp(path, "/dev/mtd1")) {
		mock_flash_pos = 0;
		return MOCK_MTD_FD;
	}
	if (!strcmp(path, "mock.uImage")) {
		mock_img_pos = 0;
		return MOCK_IMG_FD;
	}
	errno = ENOENT;
	return -1;
}

static int mock_close(int fd)
{
	if (fd == MOCK_MTD_FD || fd == MOCK_IMG_FD)
		return 0;
	return close(fd);
}

static off_t mock_lseek(int fd, off_t offset, int whence)
{
	if (fd == MOCK_MTD_FD && whence == SEEK_SET && offset >= 0 &&
	    (size_t)offset <= MOCK_PART_SIZE) {
		mock_flash_pos = (size_t)offset;
		return offset;
	}
	errno = EINVAL;
	return (off_t)-1;
}

static ssize_t mock_read(int fd, void *dst, size_t count)
{
	if (fd == MOCK_MTD_FD) {
		size_t avail = MOCK_PART_SIZE - mock_flash_pos;
		size_t n = count < avail ? count : avail;
		memcpy(dst, mock_flash + mock_flash_pos, n);
		mock_flash_pos += n;
		return (ssize_t)n;
	}
	if (fd == MOCK_IMG_FD) {
		size_t avail = mock_img_len - mock_img_pos;
		size_t n = count < avail ? count : avail;
		memcpy(dst, mock_img + mock_img_pos, n);
		mock_img_pos += n;
		return (ssize_t)n;
	}
	return read(fd, dst, count);
}

static ssize_t mock_write(int fd, const void *src, size_t count)
{
	if (fd == MOCK_MTD_FD) {
		if (mock_cut_before_header_write && mock_flash_pos == 0) {
			errno = EIO;
			return -1;
		}
		if (mock_flash_pos + count > MOCK_PART_SIZE) {
			errno = ENOSPC;
			return -1;
		}
		/* Real NOR flash can only clear bits (1 -> 0) without erasing. */
		for (size_t i = 0; i < count; i++)
			mock_flash[mock_flash_pos + i] &= ((const uint8_t *)src)[i];
		if (mock_op_count < 64) {
			mock_ops[mock_op_count].kind = 2;
			mock_ops[mock_op_count].off = (uint32_t)mock_flash_pos;
			mock_op_count++;
		}
		mock_flash_pos += count;
		return (ssize_t)count;
	}
	return write(fd, src, count);
}

struct mock_mtd_info { uint8_t type; uint32_t flags, size, erasesize, writesize, oobsize; uint64_t padding; };
struct mock_erase_info { uint32_t start, length; };

static int mock_ioctl(int fd, unsigned long req, ...)
{
	va_list ap;
	void *arg;

	if (fd != MOCK_MTD_FD) {
		errno = EINVAL;
		return -1;
	}
	va_start(ap, req);
	arg = va_arg(ap, void *);
	va_end(ap);

	if (req == _IOR('M', 1, struct mock_mtd_info)) {
		struct mock_mtd_info *mi = (struct mock_mtd_info *)arg;
		memset(mi, 0, sizeof(*mi));
		mi->type = 3;
		mi->flags = 0x400;
		mi->size = MOCK_PART_SIZE;
		mi->erasesize = MOCK_BLOCK;
		mi->writesize = 1;
		return 0;
	}
	if (req == _IOW('M', 2, struct mock_erase_info)) {
		struct mock_erase_info *ei = (struct mock_erase_info *)arg;
		if (ei->start % MOCK_BLOCK != 0 || ei->length != MOCK_BLOCK ||
		    ei->start + ei->length > MOCK_PART_SIZE) {
			errno = EINVAL;
			return -1;
		}
		memset(mock_flash + ei->start, 0xff, ei->length);
		if (mock_op_count < 64) {
			mock_ops[mock_op_count].kind = 1;
			mock_ops[mock_op_count].off = ei->start;
			mock_op_count++;
		}
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

#define fopen mock_fopen
#define open mock_open
#define close mock_close
#define lseek mock_lseek
#define read mock_read
#define write mock_write
#define ioctl mock_ioctl
#define main mtdflash_main
#include "../tools/mtdflash.c"
#undef main
#undef fopen
#undef open
#undef close
#undef lseek
#undef read
#undef write
#undef ioctl

static void fill_fake_uimage(uint8_t *dst, size_t len, uint8_t tag)
{
	memset(dst, tag, len);
	dst[0] = 0x27; dst[1] = 0x05; dst[2] = 0x19; dst[3] = 0x56; /* U-Boot magic */
}

int main(void)
{
	char *argv_write[] = { "mtdflash", "write", "kernel", "mock.uImage", NULL };
	char *argv_verify[] = { "mtdflash", "verify", "kernel", "mock.uImage", NULL };
	int rc;

	/* Seed mtd1 with a prior valid image so header invalidation is genuinely tested. */
	fill_fake_uimage(mock_flash, MOCK_PART_SIZE, 0xaa);
	mock_img_len = 0x95432;
	fill_fake_uimage(mock_img, mock_img_len, 0x55);

	/* Test 1: simulated power cut immediately before block 0x00000 write. */
	mock_cut_before_header_write = 1;
	mock_op_count = 0;
	rc = mtdflash_main(4, argv_write);
	if (rc == 0) {
		fprintf(stderr, "FAIL: cut before header write unexpectedly succeeded\n");
		return 1;
	}
	/* Block 0 must be erased (invalid U-Boot magic 0xFFFFFFFF -> falls back to mtd2). */
	if (mock_flash[0] != 0xff || mock_flash[1] != 0xff ||
	    mock_flash[2] != 0xff || mock_flash[3] != 0xff) {
		fprintf(stderr, "FAIL: block 0 magic not invalidated on cut: %02x%02x%02x%02x\n",
			mock_flash[0], mock_flash[1], mock_flash[2], mock_flash[3]);
		return 1;
	}
	/* Tail blocks 0x10000..0xe0000 must already be written and match padded image. */
	for (size_t i = MOCK_BLOCK; i < mock_img_len; i++) {
		if (mock_flash[i] != mock_img[i]) {
			fprintf(stderr, "FAIL: tail byte 0x%zx mismatch before header cut\n", i);
			return 1;
		}
	}

	/* Test 2: full header-last write verifies exact op sequence. */
	fill_fake_uimage(mock_flash, MOCK_PART_SIZE, 0xaa);
	mock_cut_before_header_write = 0;
	mock_op_count = 0;
	rc = mtdflash_main(4, argv_write);
	if (rc != 0) {
		fprintf(stderr, "FAIL: full write failed (%d)\n", rc);
		return 1;
	}
	/* First op must be erase(0x00000); last op must be write(0x00000). */
	if (mock_op_count != 30 ||
	    mock_ops[0].kind != 1 || mock_ops[0].off != 0 ||
	    mock_ops[mock_op_count - 1].kind != 2 || mock_ops[mock_op_count - 1].off != 0) {
		fprintf(stderr, "FAIL: unexpected op sequence (count=%d first=%d@0x%x last=%d@0x%x)\n",
			mock_op_count, mock_ops[0].kind, mock_ops[0].off,
			mock_ops[mock_op_count - 1].kind, mock_ops[mock_op_count - 1].off);
		return 1;
	}
	/* No write to block 0 may precede any tail write. */
	for (int i = 0; i < mock_op_count - 1; i++) {
		if (mock_ops[i].kind == 2 && mock_ops[i].off == 0) {
			fprintf(stderr, "FAIL: block 0 written early at op %d\n", i);
			return 1;
		}
	}
	/* Verify mode must confirm full padded image matches. */
	if (mtdflash_main(4, argv_verify) != 0) {
		fprintf(stderr, "FAIL: verify after write failed\n");
		return 1;
	}

	printf("ok: mtdflash header-last write ordering and cut-before-header safety\n");
	return 0;
}
