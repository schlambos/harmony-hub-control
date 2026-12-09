// SPDX-License-Identifier: MIT
/*
 * mtdflash: write and verify a single fragment in mtd1 (kernel) or mtd2 (kernel2).
 * Runs on the stock 2.6.31 Hub (its BusyBox has no dd, flashcp or flash_erase).
 *
 *   mtdflash write kernel|kernel2 IMAGE   erase, write, and verify the full slot (0xFF padding)
 *   mtdflash verify kernel|kernel2 IMAGE  compare only
 *
 * Refuses unless the slot label and geometry match /proc/mtd. The operator must
 * install the combined image tail (kernel2) first and verify both before reboot.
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
    printf("mtdflash: %s matches the padded image (%u bytes)\n", what, PART_SIZE);
    return 0;
}

int main(int argc, char **argv)
{
    struct mtd_info_user mi;
    struct erase_info_user ei;
    const char *slot, *device;
    ssize_t n;
    unsigned int index;
    uint32_t off;
    int fd, write_mode;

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
    n = read(fd, img, PART_SIZE);
    if (n <= 0 || read(fd, buf, 1) != 0)
        return die("the image is empty or larger than 0xF0000 bytes");
    close(fd);
    printf("mtdflash: image %ld bytes, padded with 0xFF to %u\n", (long)n, PART_SIZE);

    fd = open(device, (write_mode ? O_RDWR : O_RDONLY) | O_NOFOLLOW);
    if (fd < 0)
        return die("cannot open the named MTD device");
    if (ioctl(fd, MEMGETINFO, &mi) || mi.type != MTD_NORFLASH ||
        mi.size != PART_SIZE || mi.erasesize != BLOCK ||
        (write_mode && !(mi.flags & MTD_WRITEABLE)))
        return die("MTD device is not the expected NOR flash: refusing");
    if (!write_mode)
        return compare_all(fd, device);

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
    return compare_all(fd, device);
}
