/*
 * The in-tree MD5 (webui/sysread.c) against the RFC 1321 test suite, plus a
 * file round-trip.  No hub, no network: run by tools/ci/run_suites.sh.
 */

#include "sysread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures = 0;

static void check_vector(const char *text, const char *want) {
    char got[40];
    if (md5_buffer_hex((const unsigned char *)text, strlen(text), got, sizeof(got)) != 0 ||
        strcmp(got, want) != 0) {
        printf("FAIL  md5(\"%s\") = %s, want %s\n", text, got, want);
        failures++;
    }
}

static void check_file(const char *text, const char *want) {
    char path[] = "/tmp/codex-md5-test-XXXXXX";
    char got[40];
    int fd = mkstemp(path);
    FILE *f;
    if (fd < 0) {
        printf("FAIL  could not create a temp file\n");
        failures++;
        return;
    }
    f = fdopen(fd, "w");
    if (!f || fputs(text, f) == EOF || fclose(f) != 0) {
        printf("FAIL  could not write the temp file\n");
        failures++;
        unlink(path);
        return;
    }
    if (md5_file_hex(path, got, sizeof(got)) != 0 || strcmp(got, want) != 0) {
        printf("FAIL  md5_file(%s) = %s, want %s\n", path, got, want);
        failures++;
    }
    unlink(path);
}

int main(void) {
    /* RFC 1321, appendix A.5 */
    check_vector("", "d41d8cd98f00b204e9800998ecf8427e");
    check_vector("a", "0cc175b9c0f1b6a831c399e269772661");
    check_vector("abc", "900150983cd24fb0d6963f7d28e17f72");
    check_vector("message digest", "f96b697d7cb7938d525a2f31aaf161d0");
    check_vector("abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b");
    check_vector("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
        "d174ab98d277d9f5a5611c2c9f419d9f");
    check_vector("12345678901234567890123456789012345678901234567890123456789012345678901234567890",
        "57edf4a22be3c955ac49da2e2107b67a");
    /* A file reads the same as a buffer. */
    check_file("abc", "900150983cd24fb0d6963f7d28e17f72");
    check_file("message digest", "f96b697d7cb7938d525a2f31aaf161d0");
    if (failures) {
        printf("%d MD5 check(s) failed\n", failures);
        return 1;
    }
    printf("PASS  in-tree MD5 matches the RFC 1321 vectors\n");
    return 0;
}
