// SPDX-License-Identifier: MIT
/*
 * Host unit test for tools/mtdflash.c header-last write ordering, cut safety,
 * Layout R variable mtd2 size (1,728 KiB), protected-partition refusal, and
 * write-range support.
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

#define MOCK_MTD1_FD	100
#define MOCK_MTD2_FD	102
#define MOCK_IMG_FD	101
#define MOCK_MTD3_FD	103
#define MOCK_MTD4_FD	104
#define MOCK_PART1_SIZE	0xF0000u
#define MOCK_PART2_SIZE	0x1B0000u	/* 1,728 KiB Layout R recovery */
#define MOCK_PART3_SIZE	0x310000u	/* Layout R root */
#define MOCK_PART4_SIZE	0x590000u	/* Layout R data */
#define MOCK_BLOCK	0x10000u

static uint8_t mock_flash1[MOCK_PART1_SIZE];
static uint8_t mock_flash2[MOCK_PART2_SIZE];
static uint8_t mock_flash3[MOCK_PART3_SIZE];
static uint8_t mock_flash4[MOCK_PART4_SIZE];
static uint8_t mock_img[MOCK_PART2_SIZE + 64];
static size_t mock_img_len;
static size_t mock_flash_pos;
static size_t mock_img_pos;
static int mock_cut_before_header_write;
static int mock_use_layout_r;

struct mock_op {
	int kind; /* 1 = erase, 2 = write */
	uint32_t off;
};
static struct mock_op mock_ops[128];
static int mock_op_count;

static const char mock_proc_mtd_stock[] =
	"dev:    size   erasesize  name\n"
	"mtd0: 00010000 00010000 \"u-boot\"\n"
	"mtd1: 000f0000 00010000 \"kernel\"\n"
	"mtd2: 000f0000 00010000 \"kernel2\"\n"
	"mtd6: 00010000 00010000 \"mfg\"\n";

static const char mock_proc_mtd_layoutr[] =
	"dev:    size   erasesize  name\n"
	"mtd0: 00010000 00010000 \"u-boot\"\n"
	"mtd1: 000f0000 00010000 \"loader\"\n"
	"mtd2: 001b0000 00010000 \"recovery\"\n"
	"mtd3: 00310000 00010000 \"root\"\n"
	"mtd4: 00590000 00010000 \"data\"\n"
	"mtd5: 004a0000 00010000 \"store\"\n"
	"mtd6: 00010000 00010000 \"mfg\"\n";

static uint8_t *active_flash(int fd, size_t *sz)
{
	if (fd == MOCK_MTD1_FD) {
		*sz = MOCK_PART1_SIZE;
		return mock_flash1;
	}
	if (fd == MOCK_MTD2_FD) {
		*sz = mock_use_layout_r ? MOCK_PART2_SIZE : MOCK_PART1_SIZE;
		return mock_flash2;
	}
	if (fd == MOCK_MTD3_FD) {
		*sz = MOCK_PART3_SIZE;
		return mock_flash3;
	}
	if (fd == MOCK_MTD4_FD) {
		*sz = MOCK_PART4_SIZE;
		return mock_flash4;
	}
	return NULL;
}

static FILE *mock_fopen(const char *path, const char *mode)
{
	if (!strcmp(path, "/proc/mtd")) {
		const char *tbl = mock_use_layout_r ? mock_proc_mtd_layoutr : mock_proc_mtd_stock;
		FILE *f = tmpfile();
		if (f) {
			fwrite(tbl, 1, strlen(tbl), f);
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
		return MOCK_MTD1_FD;
	}
	if (!strcmp(path, "/dev/mtd2")) {
		mock_flash_pos = 0;
		return MOCK_MTD2_FD;
	}
	if (!strcmp(path, "/dev/mtd3")) {
		mock_flash_pos = 0;
		return MOCK_MTD3_FD;
	}
	if (!strcmp(path, "/dev/mtd4")) {
		mock_flash_pos = 0;
		return MOCK_MTD4_FD;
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
	if (fd == MOCK_MTD1_FD || fd == MOCK_MTD2_FD || fd == MOCK_IMG_FD ||
	    fd == MOCK_MTD3_FD || fd == MOCK_MTD4_FD)
		return 0;
	return close(fd);
}

static off_t mock_lseek(int fd, off_t offset, int whence)
{
	size_t sz = 0;
	if (fd == MOCK_IMG_FD) {
		off_t base = whence == SEEK_END ? (off_t)mock_img_len :
			     whence == SEEK_CUR ? (off_t)mock_img_pos : 0;
		off_t np = base + offset;
		if ((whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) ||
		    np < 0 || (size_t)np > mock_img_len + MOCK_BLOCK)
			{ errno = EINVAL; return (off_t)-1; }
		mock_img_pos = (size_t)np;
		return np;
	}
	if (active_flash(fd, &sz) && whence == SEEK_SET && offset >= 0 && (size_t)offset <= sz) {
		mock_flash_pos = (size_t)offset;
		return offset;
	}
	errno = EINVAL;
	return (off_t)-1;
}

static ssize_t mock_read(int fd, void *dst, size_t count)
{
	size_t sz = 0;
	uint8_t *fl = active_flash(fd, &sz);

	if (fl) {
		size_t avail = sz - mock_flash_pos;
		size_t n = count < avail ? count : avail;
		memcpy(dst, fl + mock_flash_pos, n);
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
	size_t sz = 0;
	uint8_t *fl = active_flash(fd, &sz);

	if (fl) {
		if (mock_cut_before_header_write && mock_flash_pos == 0) {
			errno = EIO;
			return -1;
		}
		if (mock_flash_pos + count > sz) {
			errno = ENOSPC;
			return -1;
		}
		/* Real NOR flash can only clear bits (1 -> 0) without erasing. */
		for (size_t i = 0; i < count; i++)
			fl[mock_flash_pos + i] &= ((const uint8_t *)src)[i];
		if (mock_op_count < 128) {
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
	size_t sz = 0;
	uint8_t *fl = active_flash(fd, &sz);
	va_list ap;
	void *arg;

	if (!fl) {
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
		mi->size = (uint32_t)sz;
		mi->erasesize = MOCK_BLOCK;
		mi->writesize = 1;
		return 0;
	}
	if (req == _IOW('M', 2, struct mock_erase_info)) {
		struct mock_erase_info *ei = (struct mock_erase_info *)arg;
		if (ei->start % MOCK_BLOCK != 0 || ei->length != MOCK_BLOCK ||
		    ei->start + ei->length > sz) {
			errno = EINVAL;
			return -1;
		}
		memset(fl + ei->start, 0xff, ei->length);
		if (mock_op_count < 128) {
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
	char *argv_rec_write[] = { "mtdflash", "write", "recovery", "mock.uImage", NULL };
	char *argv_rec_verify[] = { "mtdflash", "verify", "recovery", "mock.uImage", NULL };
	char *argv_uboot[] = { "mtdflash", "write", "u-boot", "mock.uImage", NULL };
	char *argv_mfg[] = { "mtdflash", "write", "mfg", "mock.uImage", NULL };
	int rc;

	/* Test 1 (stock map): simulated power cut immediately before block 0x00000 write. */
	mock_use_layout_r = 0;
	fill_fake_uimage(mock_flash1, MOCK_PART1_SIZE, 0xaa);
	mock_img_len = 0x95432;
	fill_fake_uimage(mock_img, mock_img_len, 0x55);
	mock_cut_before_header_write = 1;
	mock_op_count = 0;
	rc = mtdflash_main(4, argv_write);
	if (rc == 0) {
		fprintf(stderr, "FAIL: cut before header write unexpectedly succeeded\n");
		return 1;
	}
	if (mock_flash1[0] != 0xff || mock_flash1[1] != 0xff ||
	    mock_flash1[2] != 0xff || mock_flash1[3] != 0xff) {
		fprintf(stderr, "FAIL: block 0 magic not invalidated on cut\n");
		return 1;
	}
	for (size_t i = MOCK_BLOCK; i < mock_img_len; i++) {
		if (mock_flash1[i] != mock_img[i]) {
			fprintf(stderr, "FAIL: tail byte 0x%zx mismatch before header cut\n", i);
			return 1;
		}
	}

	/* Test 2 (stock map): full header-last write verifies exact 30-op sequence. */
	fill_fake_uimage(mock_flash1, MOCK_PART1_SIZE, 0xaa);
	mock_cut_before_header_write = 0;
	mock_op_count = 0;
	rc = mtdflash_main(4, argv_write);
	if (rc != 0) {
		fprintf(stderr, "FAIL: full write failed (%d)\n", rc);
		return 1;
	}
	if (mock_op_count != 30 ||
	    mock_ops[0].kind != 1 || mock_ops[0].off != 0 ||
	    mock_ops[mock_op_count - 1].kind != 2 || mock_ops[mock_op_count - 1].off != 0) {
		fprintf(stderr, "FAIL: unexpected op sequence (count=%d)\n", mock_op_count);
		return 1;
	}
	for (int i = 0; i < mock_op_count - 1; i++) {
		if (mock_ops[i].kind == 2 && mock_ops[i].off == 0) {
			fprintf(stderr, "FAIL: block 0 written early at op %d\n", i);
			return 1;
		}
	}
	if (mtdflash_main(4, argv_verify) != 0) {
		fprintf(stderr, "FAIL: verify after write failed\n");
		return 1;
	}

	/* Test 3 (Layout R): 1,728 KiB (27 EBs) recovery slot header-last write (54 ops). */
	mock_use_layout_r = 1;
	fill_fake_uimage(mock_flash2, MOCK_PART2_SIZE, 0xbb);
	mock_img_len = 1623323; /* > 960 KiB, fits 1,728 KiB */
	fill_fake_uimage(mock_img, mock_img_len, 0x33);
	mock_cut_before_header_write = 0;
	mock_op_count = 0;
	if (mtdflash_main(4, argv_rec_write) != 0) {
		fprintf(stderr, "FAIL: Layout R 1,728 KiB recovery write failed\n");
		return 1;
	}
	if (mock_op_count != 54 ||
	    mock_ops[0].kind != 1 || mock_ops[0].off != 0 ||
	    mock_ops[mock_op_count - 1].kind != 2 || mock_ops[mock_op_count - 1].off != 0) {
		fprintf(stderr, "FAIL: unexpected Layout R op sequence (count=%d)\n", mock_op_count);
		return 1;
	}
	if (mtdflash_main(4, argv_rec_verify) != 0) {
		fprintf(stderr, "FAIL: Layout R recovery verify failed\n");
		return 1;
	}

	/* Test 4: oversized image (> 1,728 KiB) refused. */
	mock_img_len = MOCK_PART2_SIZE + 1;
	if (mtdflash_main(4, argv_rec_write) == 0) {
		fprintf(stderr, "FAIL: oversized recovery image unexpectedly accepted\n");
		return 1;
	}

	/* Test 5: u-boot and mfg unconditionally refused. */
	mock_img_len = 4096;
	if (mtdflash_main(4, argv_uboot) == 0 || mtdflash_main(4, argv_mfg) == 0) {
		fprintf(stderr, "FAIL: protected u-boot/mfg unexpectedly accepted\n");
		return 1;
	}

	/* Test 6 (Layout R): write-range-from streams a member out of a larger
	 * source file at an offset, padding the rest of the range with 0xFF. */
	{
		char *argv_from[] = { "mtdflash", "write-range-from", "recovery",
				      "10000", "20000", "200", "10000", "mock.uImage", NULL };
		char *argv_vfrom[] = { "mtdflash", "verify-range-from", "recovery",
				       "10000", "20000", "200", "10000", "mock.uImage", NULL };
		fill_fake_uimage(mock_flash2, MOCK_PART2_SIZE, 0xcc);
		memset(mock_img, 0x77, sizeof(mock_img));
		mock_img_len = 0x200 + 0x10000;
		memset(mock_img + 0x200, 0x5a, 0x10000);
		mock_cut_before_header_write = 0;
		if (mtdflash_main(8, argv_from) != 0) {
			fprintf(stderr, "FAIL: write-range-from failed\n");
			return 1;
		}
		for (size_t i = 0; i < 0x10000; i++) {
			if (mock_flash2[0x10000 + i] != 0x5a) {
				fprintf(stderr, "FAIL: write-range-from byte 0x%zx mismatch\n", i);
				return 1;
			}
		}
		for (size_t i = 0; i < 0x10000; i++) {
			if (mock_flash2[0x20000 + i] != 0xff) {
				fprintf(stderr, "FAIL: write-range-from pad byte 0x%zx not 0xFF\n", i);
				return 1;
			}
		}
		if (mtdflash_main(8, argv_vfrom) != 0) {
			fprintf(stderr, "FAIL: verify-range-from failed\n");
			return 1;
		}
		/* Source range past the end of the source file is refused pre-write. */
		{
			char *argv_short[] = { "mtdflash", "write-range-from", "recovery",
					       "10000", "20000", "200", "40000", "mock.uImage", NULL };
			uint8_t before = mock_flash2[0x10000];
			if (mtdflash_main(8, argv_short) == 0 || mock_flash2[0x10000] != before) {
				fprintf(stderr, "FAIL: short source range not refused pre-write\n");
				return 1;
			}
		}
	}

	/* Test 7: invalidate erases only block 0 of loader/kernel, nothing else. */
	{
		char *argv_inv[] = { "mtdflash", "invalidate", "kernel", NULL };
		char *argv_inv_root[] = { "mtdflash", "invalidate", "root", NULL };
		mock_use_layout_r = 0;
		fill_fake_uimage(mock_flash1, MOCK_PART1_SIZE, 0xaa);
		if (mtdflash_main(3, argv_inv) != 0) {
			fprintf(stderr, "FAIL: invalidate kernel failed\n");
			return 1;
		}
		for (size_t i = 0; i < MOCK_BLOCK; i++) {
			if (mock_flash1[i] != 0xff) {
				fprintf(stderr, "FAIL: invalidate left block 0 byte 0x%zx\n", i);
				return 1;
			}
		}
		if (mock_flash1[MOCK_BLOCK] != 0xaa) {
			fprintf(stderr, "FAIL: invalidate touched block 1\n");
			return 1;
		}
		mock_use_layout_r = 1;
		if (mtdflash_main(3, argv_inv_root) == 0) {
			fprintf(stderr, "FAIL: invalidate root unexpectedly accepted\n");
			return 1;
		}
	}

	/* Test 8 (Layout R): root (0x310000) and data (0x590000) geometry writes. */
	{
		char *argv_root[] = { "mtdflash", "write", "root", "mock.uImage", NULL };
		char *argv_data[] = { "mtdflash", "write", "data", "mock.uImage", NULL };
		mock_use_layout_r = 1;
		fill_fake_uimage(mock_flash3, MOCK_PART3_SIZE, 0xdd);
		fill_fake_uimage(mock_flash4, MOCK_PART4_SIZE, 0xee);
		mock_img_len = 0x8000;
		fill_fake_uimage(mock_img, mock_img_len, 0x44);
		if (mtdflash_main(4, argv_root) != 0 || mock_flash3[0] != 0x27 ||
		    mock_flash3[0x8000] != 0xff) {
			fprintf(stderr, "FAIL: Layout R root write failed\n");
			return 1;
		}
		if (mtdflash_main(4, argv_data) != 0 || mock_flash4[0] != 0x27 ||
		    mock_flash4[0x8000] != 0xff) {
			fprintf(stderr, "FAIL: Layout R data write failed\n");
			return 1;
		}
	}

	printf("ok: mtdflash header-last write ordering, Layout R 1728 KiB mtd2, cut-before-header safety, streaming range-from, invalidate, and root/data geometry\n");
	return 0;
}
