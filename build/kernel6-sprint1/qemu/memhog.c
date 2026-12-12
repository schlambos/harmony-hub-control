/* memhog: allocate MiB of anonymous memory, touch every page, hold it.
 *
 * Usage: memhog <MiB> <hold_seconds>
 *
 * Each page is filled with one 256-byte LCG block repeated 16 times: varied
 * enough per page that the pages differ, repetitive enough within a page
 * that LZ4 (zram) compresses them several-fold, like real heap. Prints
 * MEMHOG_READY once touched, MEMHOG_DONE before exiting 0; exits 3 if the
 * allocation itself fails. Used by the matter gate's memory-spike replay
 * (qemu_test.sh matter), in the spirit of the review's Malta spike test.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <MiB> <hold_seconds>\n", argv[0]);
        return 2;
    }
    size_t bytes = (size_t)strtoul(argv[1], NULL, 10) << 20;
    unsigned hold = (unsigned)strtoul(argv[2], NULL, 10);
    char *p = malloc(bytes ? bytes : 1);
    if (!p) {
        fprintf(stderr, "MEMHOG_NOMEM %zu\n", bytes);
        return 3;
    }
    for (size_t off = 0; off < bytes; off += 4096) {
        uint32_t s = 0x9e3779b9u ^ (uint32_t)(off >> 12) * 2654435761u;
        unsigned char block[256];
        for (size_t i = 0; i < sizeof(block); i++) {
            s = s * 1664525u + 1013904223u;
            block[i] = (unsigned char)(s >> 24);
        }
        for (size_t i = 0; i < 4096; i += sizeof(block))
            memcpy(p + off + i, block, sizeof(block));
    }
    printf("MEMHOG_READY pid=%d bytes=%zu\n", (int)getpid(), bytes);
    fflush(stdout);
    sleep(hold);
    printf("MEMHOG_DONE\n");
    fflush(stdout);
    free(p);
    return 0;
}
