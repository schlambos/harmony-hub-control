/* Deterministic corpus runner for libFuzzer targets without libFuzzer.
   Works with Apple Clang, Homebrew LLVM Clang, Linux Clang, and GCC. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int run_file(const char *path) {
    FILE *f = fopen(path, "rb");
    long sz;
    size_t len, got;
    uint8_t *buf;
    if (!f) {
        perror(path);
        return 1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        perror(path);
        fclose(f);
        return 1;
    }
    sz = ftell(f);
    if (sz < 0) {
        perror(path);
        fclose(f);
        return 1;
    }
    rewind(f);
    len = (size_t)sz;
    buf = (uint8_t *)malloc(len ? len : 1);
    if (!buf) {
        fprintf(stderr, "out of memory reading %s\n", path);
        fclose(f);
        return 1;
    }
    got = len ? fread(buf, 1, len, f) : 0;
    fclose(f);
    if (got != len) {
        fprintf(stderr, "short read on %s\n", path);
        free(buf);
        return 1;
    }
    LLVMFuzzerTestOneInput(buf, len);
    free(buf);
    return 0;
}

int main(int argc, char **argv) {
    int i, failed = 0;
    if (argc < 2) {
        uint8_t empty = 0;
        LLVMFuzzerTestOneInput(&empty, 0);
        return 0;
    }
    for (i = 1; i < argc; i++) {
        if (run_file(argv[i]) != 0) failed++;
    }
    return failed ? 1 : 0;
}
