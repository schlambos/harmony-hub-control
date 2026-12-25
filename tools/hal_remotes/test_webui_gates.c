/*
 * codex_webui's view of a bound hal (routes_remotes.c): /usr/bin/hal carries
 * the hal_remotes copy for USB Ethernet alone too (issue #705), so a mount on
 * it no longer means multi-remote. test_webui_gates.py builds and runs this
 * with /proc/mounts, the gates file and hal in a temporary directory.
 */
#include <stdio.h>
#include <string.h>

static FILE *test_fopen(const char *path, const char *mode) {
    if (strcmp(path, "/proc/mounts") == 0) path = TEST_DIR "/mounts";
    else if (strcmp(path, "/var/run/codex_hal_gates") == 0) path = TEST_DIR "/gates";
    else if (strcmp(path, "/usr/bin/hal") == 0) path = TEST_DIR "/hal";
    return fopen(path, mode);
}

#define fopen test_fopen
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main
#undef fopen

static int failures;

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

static void expect(const char *what, const char *gates, int got, int want) {
    if (got != want) {
        printf("FAIL %s with gates %s: %d, want %d\n", what, gates ? gates : "(none)", got, want);
        failures++;
    }
}

int main(void) {
    /* gates, /usr/bin/hal mounted, multi-remote active, its hal carried by the copy */
    static const struct { const char *gates; int mounted, active, carried; } rows[] = {
        {NULL, 0, 0, 0},
        {NULL, 1, 1, 0},     /* hal_multiremote: no gates file */
        {"0001\n", 1, 0, 1}, /* USB Ethernet alone */
        {"0101\n", 1, 1, 1},
        {"010\n", 1, 1, 1},  /* kept for multi-remote */
        {"1001\n", 1, 0, 0},
        {"1101\n", 1, 1, 0},
        {"100\n", 1, 0, 0},
        {"110\n", 1, 1, 0},
    };
    char md5[40], reason[512];
    size_t i;
    put("hal", "a hal that is neither stock nor the multi-remote copy");
    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        put("gates", rows[i].gates);
        put("mounts", rows[i].mounted ? "rootfs / rootfs rw 0 0\nubi0 /usr/bin/hal ubifs rw 0 0\n" : "rootfs / rootfs rw 0 0\n");
        expect("active", rows[i].gates, multi_remote_active(), rows[i].active);
        expect("supported", rows[i].gates, multi_remote_supported(md5, sizeof(md5), reason, sizeof(reason)), rows[i].carried);
        if (rows[i].carried) /* nothing to build, and no error */
            expect("build", rows[i].gates, build_multi_remote_hal(reason, sizeof(reason)), 0);
    }
    printf("%s\n", failures ? "FAILED" : "webui gates ok");
    return failures != 0;
}
