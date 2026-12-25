/*
 * GET /api/version's halCopy (sysconfig.c): the state of the hal copy USB
 * Ethernet needs. test_webui_gates.py builds and runs this with the hub's
 * files in a temporary directory and each hal's MD5 as its text; the other
 * web UI sources are linked in as they are.
 */
#include <stdio.h>
#include <string.h>
#include <sys/statvfs.h>

static long test_free_kb;

static const char *test_path(const char *path) {
    static char out[512];
    const char *name = strrchr(path, '/');
    if (strncmp(path, "/data/", 6) != 0 && strncmp(path, "/usr/bin/hal", 12) != 0 &&
        strcmp(path, "/var/run/codex_hal_gates") != 0) return path;
    snprintf(out, sizeof(out), "%s%s", TEST_DIR, name);
    return out;
}

int read_text(const char *path, char *out, size_t outlen);

int test_read_text(const char *path, char *out, size_t outlen) {
    return read_text(test_path(path), out, outlen);
}

static int test_statvfs(const char *path, struct statvfs *st) {
    (void)path;
    st->f_frsize = 1024;
    st->f_bavail = test_free_kb;
    return 0;
}

int test_file_md5(const char *path, char *out, size_t outlen) {
    FILE *f = fopen(test_path(path), "r");
    if (!f) return -1;
    if (!fgets(out, (int)outlen, f)) out[0] = 0;
    fclose(f);
    return 0;
}

#define read_text test_read_text
#define statvfs(path, st) test_statvfs(path, st)
#define file_md5 test_file_md5
#include "../../payload/source/webui/sysconfig.c"
#undef file_md5
#undef statvfs
#undef read_text

/* NULL removes the file. */
static void put(const char *name, const char *text) {
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    remove(path);
    if (!text) return;
    f = fopen(path, "w");
    if (!f) exit(1);
    fputs(text, f);
    fclose(f);
}

#define STOCK "a3fdd823440c43f36e235fe51c45f008"
#define MULTI "cafdd7930309c7d74a6a41a87642f0c1"
#define OLD "904560dfaa3dc84a175524c2a80ec240"

int main(void) {
    static const struct { const char *what, *conf, *hal, *copy, *gates, *tries; long free_kb; const char *want; } rows[] = {
        {"never set up", NULL, STOCK, NULL, NULL, NULL, 9000, NULL},
        {"USB Ethernet off", "ENABLED=0\n", STOCK, NULL, NULL, NULL, 9000, NULL},
        {"just turned on", "ENABLED=1\n", STOCK, NULL, NULL, NULL, 9000, "missing"},
        {"with multi-remote", "ENABLED=1\n", MULTI, NULL, NULL, NULL, 9000, "missing"},
        {"old copy bound", "ENABLED=1\n", OLD, OLD, "1001\n", "0\n", 9000, "old"},
        {"current, bound for two-screen only", "ENABLED=1\n", PATCHED_MD5, PATCHED_MD5, "100\n", "0\n", 9000, "current"},
        {"current, installed since the boot", "ENABLED=1\n", OLD, PATCHED_MD5, "1001\n", "0\n", 100, "current"},
        {"running", "ENABLED=1\n", PATCHED_MD5, PATCHED_MD5, "0001\n", "1\n", 100, "bound"},
        {"running, with two-screen", "ENABLED=1\n", PATCHED_MD5, PATCHED_MD5, "1001\n", "0\n", 100, "bound"},
        {"no room", "ENABLED=1\n", STOCK, NULL, NULL, NULL, 483, "blocked"},
        {"room", "ENABLED=1\n", STOCK, NULL, NULL, NULL, 484, "missing"},
        {"three bad boots", "ENABLED=1\n", STOCK, PATCHED_MD5, NULL, "3\n", 9000, "blocked"},
        {"another hal", "ENABLED=1\n", "0123", NULL, NULL, NULL, 9000, "blocked"},
    };
    int failures = 0;
    size_t i;
    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        const char *got;
        put("usb_eth.conf", rows[i].conf);
        put("hal", rows[i].hal);
        put("hal_remotes", rows[i].copy);
        put("codex_hal_gates", rows[i].gates);
        put("hal_remotes.tries", rows[i].tries);
        test_free_kb = rows[i].free_kb;
        got = hal_copy_state();
        if (strcmp(got ? got : "-", rows[i].want ? rows[i].want : "-") != 0) {
            printf("FAIL %s: %s, want %s\n", rows[i].what, got ? got : "-", rows[i].want ? rows[i].want : "-");
            failures++;
        }
    }
    printf("%s\n", failures ? "FAILED" : "webui hal copy ok");
    return failures != 0;
}
