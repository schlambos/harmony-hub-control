// SPDX-License-Identifier: MIT
/*
 * mtdflash: write an image to the Hub's "kernel" partition (mtd1) ONLY, then verify it.
 * Runs on the stock 2.6.31 Hub (its BusyBox has no dd, flashcp or flash_erase).
 *
 *   mtdflash write IMAGE   erase mtd1 block by block, write IMAGE padded with 0xFF to the full
 *                          960 KB, read every block back and compare; then compare all of mtd1
 *   mtdflash verify IMAGE  compare only (no write)
 *
 * Refuses unless /dev/mtd1 is named "kernel" in /proc/mtd and is 0xF0000 bytes with 64 KB erase
 * blocks, and IMAGE is at most 0xF0000 bytes. No other partition is ever opened.
 *
 * Build: zig cc -target mips-linux-musleabi -mcpu=mips32r2 -static -Os -o mtdflash mtdflash.c
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define DEV "/dev/mtd1"
#define PART_SIZE 0xF0000u
#define BLOCK 0x10000u

struct mtd_info_user { uint8_t type; uint32_t flags, size, erasesize, writesize, oobsize; uint64_t padding; };
struct erase_info_user { uint32_t start, length; };
#define MEMGETINFO _IOR('M', 1, struct mtd_info_user)
#define MEMERASE _IOW('M', 2, struct erase_info_user)

static uint8_t img[PART_SIZE], buf[BLOCK];

static int die(const char *m) { fprintf(stderr, "mtdflash: %s\n", m); return 1; }

static int is_kernel_partition(void)
{
    char line[128];
    int ok = 0;
    FILE *f = fopen("/proc/mtd", "r");
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, "mtd1: 000f0000 00010000 \"kernel\"", 32))
            ok = 1;
    fclose(f);
    return ok;
}

static int compare_all(int fd, const char *what)
{
    uint32_t off;
    if (lseek(fd, 0, SEEK_SET) != 0)
        return die("seek failed");
    for (off = 0; off < PART_SIZE; off += BLOCK) {
        if (read(fd, buf, BLOCK) != (ssize_t)BLOCK)
            return die("read failed");
        if (memcmp(buf, img + off, BLOCK)) {
            fprintf(stderr, "mtdflash: %s: MISMATCH in block at 0x%x\n", what, off);
            return 1;
        }
    }
    printf("mtdflash: %s: mtd1 matches the image (%u bytes)\n", what, PART_SIZE);
    return 0;
}

int main(int argc, char **argv)
{
    struct mtd_info_user mi;
    struct erase_info_user ei;
    ssize_t n;
    uint32_t off;
    int fd, write_mode;

    if (argc != 3 || (strcmp(argv[1], "write") && strcmp(argv[1], "verify")))
        return die("usage: mtdflash write|verify IMAGE");
    write_mode = !strcmp(argv[1], "write");
    if (!is_kernel_partition())
        return die("/proc/mtd has no 'mtd1: 000f0000 00010000 \"kernel\"': refusing");

    memset(img, 0xff, sizeof(img));
    fd = open(argv[2], O_RDONLY);
    if (fd < 0)
        return die("cannot open the image");
    n = read(fd, img, PART_SIZE);
    if (n <= 0 || read(fd, buf, 1) != 0)
        return die("the image is empty or larger than 0xF0000 bytes");
    close(fd);
    printf("mtdflash: image %ld bytes, padded with 0xFF to %u\n", (long)n, PART_SIZE);

    fd = open(DEV, write_mode ? O_RDWR : O_RDONLY);
    if (fd < 0)
        return die("cannot open " DEV);
    if (ioctl(fd, MEMGETINFO, &mi) || mi.size != PART_SIZE || mi.erasesize != BLOCK)
        return die(DEV " is not 0xF0000 bytes with 64 KB erase blocks: refusing");
    if (!write_mode)
        return compare_all(fd, "verify");

    for (off = 0; off < PART_SIZE; off += BLOCK) {
        ei.start = off;
        ei.length = BLOCK;
        if (ioctl(fd, MEMERASE, &ei))
            return die("erase failed");
        if (lseek(fd, off, SEEK_SET) != (off_t)off || write(fd, img + off, BLOCK) != (ssize_t)BLOCK)
            return die("write failed");
        if (lseek(fd, off, SEEK_SET) != (off_t)off || read(fd, buf, BLOCK) != (ssize_t)BLOCK ||
            memcmp(buf, img + off, BLOCK))
            return die("read-back mismatch after write");
        printf("mtdflash: block 0x%05x written and verified\n", off);
    }
    return compare_all(fd, "write");
}
