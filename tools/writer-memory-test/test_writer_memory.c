/*
 * Engine writer memory admission (Stage 3, 32 MB heavy paths): writer work
 * makes the Lua plugin snapshot and decode the hub's resource files. On a
 * 32 MB hub with a few MB usable, starting it anyway lets the kernel
 * OOM-killer take dbus-daemon and the engine's Lua instead of failing the
 * allocation. offline_writer_memory_ok() must refuse first, with what to
 * do, and offline_writer_request() must not submit anything in that case.
 *
 * All paths point into TEST_DIR; the meminfo is a file this test rewrites,
 * so the same binary sees a tight hub and then a roomy one. No hub, radio
 * or network is touched.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define PROC_MEMINFO_PATH TEST_DIR "/meminfo"
#define DEVICE_LIST TEST_DIR "/DeviceList.json"
#define FUNCTION_LIST TEST_DIR "/FunctionList.json"
#define PROTOCOL_LIST TEST_DIR "/ProtocolList.json"
#define ACTIVITY_LIST TEST_DIR "/ActivityList.json"
#define MAP_LIST TEST_DIR "/MapList.json"
#define AUTOMATION_CONFIG TEST_DIR "/AutomationConfig.json"

#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void check(const char *name, int ok) {
    checks++;
    if (ok) {
        printf("PASS %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        failures++;
    }
}

static void put_meminfo(const char *text) {
    FILE *f = fopen(PROC_MEMINFO_PATH, "w");
    fputs(text, f);
    fclose(f);
}

static void put_sized(const char *path, size_t bytes) {
    FILE *f = fopen(path, "w");
    size_t i;
    for (i = 0; i < bytes; i++) fputc('x', f);
    fclose(f);
}

/* The tight profile's settled shape (mem=23M): usable is the installer sum
   MemFree + Inactive(file) + SReclaimable = 880 + 2092 + 576 = 3548 kB. */
static const char *TIGHT_MEMINFO =
    "MemTotal:        19556 kB\n"
    "MemFree:           880 kB\n"
    "Inactive:         6924 kB\n"
    "Inactive(file):   2092 kB\n"
    "SReclaimable:      576 kB\n";

/* A roomy hub (64 MB class): far more usable than any decode needs. */
static const char *ROOMY_MEMINFO =
    "MemTotal:        61196 kB\n"
    "MemFree:         15112 kB\n"
    "Inactive(file):  22400 kB\n"
    "SReclaimable:     1148 kB\n";

int main(void) {
    char msg[512];
    char request[128], reply[256];
    int rc;

    /* About 960 kB of resources: the guard needs 3072 + 2*960 = ~5 MB. */
    put_sized(DEVICE_LIST, 300 * 1024);
    put_sized(ACTIVITY_LIST, 300 * 1024);
    put_sized(MAP_LIST, 200 * 1024);
    put_sized(FUNCTION_LIST, 100 * 1024);
    put_sized(PROTOCOL_LIST, 50 * 1024);
    put_sized(AUTOMATION_CONFIG, 10 * 1024);

    put_meminfo(TIGHT_MEMINFO);
    msg[0] = 0;
    check("tight hub: writer work is refused",
          offline_writer_memory_ok(1024, msg, sizeof(msg)) == 0);
    check("tight hub: refusal says what to do",
          strstr(msg, "not enough free memory") &&
          strstr(msg, "nothing was changed") &&
          strstr(msg, "try again"));

    snprintf(request, sizeof(request), "{\"id\":\"t1\",\"op\":\"CommitFavorites\"}");
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, strlen(request), "t1",
                                 reply, sizeof(reply), msg, sizeof(msg));
    check("tight hub: writer request submits nothing and refuses",
          rc == -1 && strstr(msg, "not enough free memory"));

    put_meminfo(ROOMY_MEMINFO);
    msg[0] = 0;
    check("roomy hub: writer work is admitted",
          offline_writer_memory_ok(1024, msg, sizeof(msg)) == 1);

    /* A setup twice as large needs more room, but a roomy hub still fits. */
    put_sized(DEVICE_LIST, 900 * 1024);
    put_sized(ACTIVITY_LIST, 900 * 1024);
    check("roomy hub: large setup still admitted",
          offline_writer_memory_ok(1024, msg, sizeof(msg)) == 1);
    put_meminfo(TIGHT_MEMINFO);
    check("tight hub: large setup refused",
          offline_writer_memory_ok(1024, msg, sizeof(msg)) == 0);

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
