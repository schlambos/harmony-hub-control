// SPDX-License-Identifier: MIT
/*
 * mtdflash: write and verify a single image in mtd1 (kernel) or mtd2 (kernel2).
 * Runs on both stock 2.6.31 (BusyBox has no dd, flashcp or flash_erase) and 6.18.
 *
 *   mtdflash write kernel|kernel2 IMAGE   header-last erase, write, and verify (0xFF padding)
 *   mtdflash verify kernel|kernel2 IMAGE  compare only
 *
 * Header-last write safety:
 *   1. Erase block 0x00000 first so any existing U-Boot magic becomes 0xFFFFFFFF.
 *   2. Erase, write, and read-back verify blocks 0x10000..0xe0000.
 *   3. Re-verify all tail blocks 0x10000..0xe0000 before committing the header.
 *   4. Write and read-back verify block 0x00000 (U-Boot magic/CRC header) LAST.
 * A power cut anywhere before step 4 completes leaves mtd1 with invalid magic so
 * U-Boot ("bootm 0x9f010000 ; bootm 0x9f100000") falls straight through to stock mtd2.
 *
 * Refuses unless the slot label and geometry match /proc/mtd.
 *
 * Build: ./docker.sh build.sh mtdflash
 *   (or: zig cc -target mips-linux-musleabi -mcpu=mips32r2 -static -Os -o mtdflash mtdflash.c)
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define PART_SIZE 0xF0000u
#define BLOCK 0x10000u
#define MTD_NORFLASH 3
#define MTD_WRITEABLE 0x400

struct mtd_info_user { uint8_t type; uint32_t flags, size, erasesize, writesize, oobsize; uint64_t padding; };
struct erase_info_user { uint32_t start, length; };
#define MEMGETINFO _IOR('M', 1, struct mtd_info_user)
#define MEMERASE _IOW('M', 2, struct erase_info_user)

static uint8_t img[PART_SIZE], buf[BLOCK];

static int die(const char *m) { fprintf(stderr, "mtdflash: %s\n", m); return 1; }

static int is_kernel_partition(const char *slot, unsigned int index)
{
    char line[128], name[32];
    unsigned int number, size, erase;
    int ok = 0;
    FILE *f = fopen("/proc/mtd", "r");
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "mtd%u: %x %x \"%31[^\"]\"", &number, &size, &erase, name) == 4 &&
            number == index && size == PART_SIZE && erase == BLOCK && !strcmp(name, slot))
            ok = 1;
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

static int compare_range(int fd, const char *what, uint32_t start, uint32_t end)
{
    uint32_t off;
    if (lseek(fd, (off_t)start, SEEK_SET) != (off_t)start)
        return die("seek failed");
    for (off = start; off < end; off += BLOCK) {
        if (read_exact(fd, buf, BLOCK) < 0)
            return die("read failed");
        if (memcmp(buf, img + off, BLOCK)) {
            fprintf(stderr, "mtdflash: %s: MISMATCH in block at 0x%x\n", what, off);
            return 1;
        }
    }
    return 0;
}

static int compare_all(int fd, const char *what)
{
    if (compare_range(fd, what, 0, PART_SIZE))
        return 1;
    printf("mtdflash: %s matches the padded image (%u bytes)\n", what, PART_SIZE);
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

static int write_and_verify_block(int fd, uint32_t off)
{
    if (lseek(fd, (off_t)off, SEEK_SET) != (off_t)off || write_exact(fd, img + off, BLOCK) < 0)
        return die("write failed");
    if (lseek(fd, (off_t)off, SEEK_SET) != (off_t)off || read_exact(fd, buf, BLOCK) < 0 ||
        memcmp(buf, img + off, BLOCK))
        return die("read-back mismatch after write");
    printf("mtdflash: block 0x%05x written and verified\n", off);
    return 0;
}

int main(int argc, char **argv)
{
    struct mtd_info_user mi;
    const char *slot, *device;
    size_t total = 0;
    ssize_t n;
    unsigned int index;
    uint32_t off;
    int fd, write_mode, rc;

    if (argc != 4 || (strcmp(argv[1], "write") && strcmp(argv[1], "verify")) ||
        (strcmp(argv[2], "kernel") && strcmp(argv[2], "kernel2")))
        return die("usage: mtdflash write|verify kernel|kernel2 IMAGE");
    write_mode = !strcmp(argv[1], "write");
    slot = argv[2];
    index = !strcmp(slot, "kernel") ? 1 : 2;
    device = index == 1 ? "/dev/mtd1" : "/dev/mtd2";
    if (!is_kernel_partition(slot, index))
        return die("slot name or geometry in /proc/mtd does not match: refusing");

    memset(img, 0xff, sizeof(img));
    fd = open(argv[3], O_RDONLY);
    if (fd < 0)
        return die("cannot open the image");
    while (total < PART_SIZE) {
        n = read(fd, img + total, PART_SIZE - total);
        if (n < 0) {
            close(fd);
            return die("image read failed");
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    if (total == 0 || (total == PART_SIZE && read(fd, buf, 1) != 0)) {
        close(fd);
        return die("the image is empty or larger than 0xF0000 bytes");
    }
    close(fd);
    printf("mtdflash: image %lu bytes, padded with 0xFF to %u\n", (unsigned long)total, PART_SIZE);

    fd = open(device, (write_mode ? O_RDWR : O_RDONLY) | O_NOFOLLOW);
    if (fd < 0)
        return die("cannot open the named MTD device");
    if (ioctl(fd, MEMGETINFO, &mi) || mi.type != MTD_NORFLASH ||
        mi.size != PART_SIZE || mi.erasesize != BLOCK ||
        (write_mode && !(mi.flags & MTD_WRITEABLE))) {
        close(fd);
        return die("MTD device is not the expected NOR flash: refusing");
    }
    if (!write_mode) {
        rc = compare_all(fd, device);
        close(fd);
        return rc;
    }

    /* Step 1: Erase block 0x00000 first so any prior U-Boot magic is immediately
     * invalidated (0xFFFFFFFF); a cut before step 4 falls through to stock mtd2. */
    if (erase_block(fd, 0) || verify_erased(fd, 0)) {
        close(fd);
        return 1;
    }
    printf("mtdflash: block 0x00000 erased (header invalidated)\n");

    /* Step 2: Erase, write, and verify tail blocks 1..N (0x10000..0xe0000). */
    for (off = BLOCK; off < PART_SIZE; off += BLOCK) {
        if (erase_block(fd, off) || write_and_verify_block(fd, off)) {
            close(fd);
            return 1;
        }
    }

    /* Step 3: Re-verify all tail blocks before committing block 0x00000. */
    if (compare_range(fd, device, BLOCK, PART_SIZE)) {
        close(fd);
        return 1;
    }

    /* Step 4: Commit block 0x00000 (U-Boot magic + CRC header) last. */
    if (write_and_verify_block(fd, 0)) {
        close(fd);
        return 1;
    }
    rc = compare_all(fd, device);
    close(fd);
    return rc;
}
