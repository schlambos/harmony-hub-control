/*
 * Before/after probe for the restore fixes. Includes whichever codex_webui.c
 * WEBUI_SOURCE names (the old one from origin/main, or this tree's) and
 * reports, with a counted heap, what a restore does:
 *
 *   probe form <bundle.json>    restore through POST /import (form-encoded)
 *   probe raw  <bundle.json>    restore through POST /api/import (raw JSON)
 *   probe export                the keys a fresh export carries
 *   probe devices <devices.json>  a devices-only form import: the reload flag
 *
 * All files live in PROBE_DIR. No hub is contacted.
 */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/file.h>
#include <sys/types.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <dirent.h>
#include <time.h>
#include <signal.h>
#include <stdint.h>
#include <limits.h>
#include <poll.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/statvfs.h>
#include <sys/time.h>

static size_t heap_now, heap_peak;
static void *cm_malloc(size_t n) {
    size_t *p = (size_t *)malloc(n + 16);
    if (!p) return NULL;
    p[0] = n;
    heap_now += n;
    if (heap_now > heap_peak) heap_peak = heap_now;
    return (char *)p + 16;
}
static void cm_free(void *q) {
    size_t *p;
    if (!q) return;
    p = (size_t *)((char *)q - 16);
    heap_now -= p[0];
    free(p);
}
static void *cm_calloc(size_t a, size_t b) { void *q = cm_malloc(a * b); if (q) memset(q, 0, a * b); return q; }
static void *cm_realloc(void *q, size_t n) {
    void *r;
    size_t old;
    if (!q) return cm_malloc(n);
    old = ((size_t *)((char *)q - 16))[0];
    r = cm_malloc(n);
    if (!r) return NULL;
    memcpy(r, q, old < n ? old : n);
    cm_free(q);
    return r;
}
static char *cm_strdup(const char *s) { size_t n = strlen(s) + 1; char *r = (char *)cm_malloc(n); if (r) memcpy(r, s, n); return r; }
#define malloc(n) cm_malloc(n)
#define free(p) cm_free(p)
#define calloc(a, b) cm_calloc(a, b)
#define realloc(p, n) cm_realloc(p, n)
#define strdup(s) cm_strdup(s)

#define sync() ((void)0)
#define MQTT_CONFIG PROBE_DIR "/mqtt.json"
#define WPA_CONFIG PROBE_DIR "/wpa_supplicant.conf"
#define WEBUI_AUTH_CONFIG PROBE_DIR "/webui_auth.conf"
#define CLOUD_BLOCKER_CONFIG PROBE_DIR "/cloud_blocker.conf"
#define HOSTS_FILE PROBE_DIR "/hosts"
#define HUB_ID_FILE PROBE_DIR "/hub_id"
#define RESOURCE_BACKUP_DIR PROBE_DIR "/backups"
#define BT_DEVICE_STORE PROBE_DIR "/bt-devices.json"
#define DEVICE_LIST PROBE_DIR "/resources/DeviceList.json"
#define FUNCTION_LIST PROBE_DIR "/resources/FunctionList.json"
#define PROTOCOL_LIST PROBE_DIR "/resources/ProtocolList.json"
#define ACTIVITY_LIST PROBE_DIR "/resources/ActivityList.json"
#define MAP_LIST PROBE_DIR "/resources/MapList.json"
#define AUTOMATION_CONFIG PROBE_DIR "/resources/AutomationConfig.json"
#define RESOURCES_DIR PROBE_DIR "/resources"
#define RESOURCE_RELOAD_FLAG PROBE_DIR "/reload_resources"
#define CONFIG_READY_FILE PROBE_DIR "/ready.json"
#define CONFIG_READY_UPTIME_FILE PROBE_DIR "/uptime"
#define ACTIVITY_RESTRICTIONS PROBE_DIR "/restrictions.json"
#define ACTIVITY_RESTRICTIONS_LOCK PROBE_DIR "/restrictions.lock"
#define IMPORT_LOCK_FILE PROBE_DIR "/import.lock"
#define TIMEZONE_CONFIG PROBE_DIR "/timezone.conf"
#define NTP_SERVERS_CONFIG PROBE_DIR "/ntp_servers.conf"
#define PAIRING_MARKER_DIR PROBE_DIR "/markers"
#define main codex_webui_main
#include WEBUI_SOURCE
#undef main
#undef malloc
#undef free
#undef calloc
#undef realloc
#undef strdup

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long len;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    rewind(f);
    buf = (char *)malloc((size_t)len + 1);
    len = (long)fread(buf, 1, (size_t)len, f);
    buf[len] = 0;
    fclose(f);
    if (n) *n = (size_t)len;
    return buf;
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    fputs(text, f);
    fclose(f);
}

static int request(const char *method, const char *path, const char *ctype, const char *body, size_t len, char **reply) {
    char head[512], resp_path[256];
    int sv[2], status = 0, tmp;
    pid_t pid;
    char *resp;
    snprintf(resp_path, sizeof(resp_path), "%s/response.bin", PROBE_DIR);
    snprintf(head, sizeof(head), "%s %s HTTP/1.1\r\nHost: hub.local\r\nContent-Type: %s\r\nContent-Length: %lu\r\n\r\n",
        method, path, ctype, (unsigned long)len);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    pid = fork();
    if (pid == 0) {
        FILE *out = fopen(resp_path, "wb");
        char buf[65536];
        ssize_t got;
        close(sv[0]);
        send_all(sv[1], head, strlen(head));
        if (len) send_all(sv[1], body, len);
        shutdown(sv[1], SHUT_WR);
        while ((got = read(sv[1], buf, sizeof(buf))) > 0) fwrite(buf, 1, (size_t)got, out);
        fclose(out);
        _exit(0);
    }
    close(sv[1]);
    handle_client(sv[0]);
    close(sv[0]);
    while (waitpid(pid, &tmp, 0) < 0 && errno == EINTR) {}
    resp = slurp(resp_path, NULL);
    if (resp) sscanf(resp, "HTTP/1.%*d %d", &status);
    *reply = resp;
    return status;
}

static void seed(void) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s/resources'", PROBE_DIR, PROBE_DIR);
    system(cmd);
    put(HUB_ID_FILE, "20263244");
    put(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}");
    put(FUNCTION_LIST, "{\"FunctionMaps\":[]}");
    put(PROTOCOL_LIST, "{\"Protocols\":[]}");
    put(WPA_CONFIG, "network={\n ssid=\"x\"\n psk=\"y\"\n}\n");
    put(MQTT_CONFIG, "{\"broker\":{},\"baseTopic\":\"h\"}");
    put(CONFIG_READY_UPTIME_FILE, "1000.00 1.00\n");
    put(CONFIG_READY_FILE, "{\"ready\":true,\"reason\":\"ready\",\"localMode\":true,\"uptime\":1000}\n");
}

static void url_encode(FILE *f, const char *s) {
    for (; *s; s++) {
        if (isalnum((unsigned char)*s)) fputc(*s, f); else fprintf(f, "%%%02X", (unsigned char)*s);
    }
}

int main(int argc, char **argv) {
    char *reply = NULL, *bundle;
    size_t blen = 0;
    int status;
    signal(SIGPIPE, SIG_IGN);
    if (argc < 2) return 2;
    seed();
    if ((strcmp(argv[1], "form") == 0 || strcmp(argv[1], "raw") == 0) && argc >= 3) {
        size_t base;
        bundle = slurp(argv[2], &blen);
        base = heap_now;
        heap_peak = heap_now;
        if (strcmp(argv[1], "form") == 0) {
            char *enc = NULL;
            size_t enc_n = 0;
            FILE *f = open_memstream(&enc, &enc_n);
            fputs("target=bundle&payload=", f);
            url_encode(f, bundle);
            fclose(f);
            status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_n, &reply);
            printf("form: bundle %zu bytes, encoded request %zu bytes (%.1f%% of the 1 MiB form limit), HTTP %d\n",
                blen, enc_n, enc_n * 100.0 / (1024 * 1024), status);
        } else {
            status = request("POST", "/api/import?target=bundle", "application/json", bundle, blen, &reply);
            printf("raw: bundle %zu bytes, HTTP %d\n", blen, status);
        }
        {
            char *body = reply ? strstr(reply, "\r\n\r\n") : NULL;
            char *dl = slurp(DEVICE_LIST, NULL);
            printf("  device list on disk: %zu bytes (a restored list is the bundle's, not the empty seed)\n", dl ? strlen(dl) : 0);
            printf("  reply: %.140s\n", body ? body + 4 : "(none)");
            free(dl);
        }
        printf("  peak requested heap during the restore: %zu bytes (%.2f MiB)\n", heap_peak - base,
            (heap_peak - base) / (1024.0 * 1024.0));
        return 0;
    }
    if (strcmp(argv[1], "export") == 0) {
        request("GET", "/export/bundle", "-", "", 0, &reply);
        printf("export: formatVersion=%s source.hubId=%s timezone.conf=%s two_screen.conf=%s resources/=%s account/=%s\n",
            strstr(reply, "\"formatVersion\"") ? "yes" : "no", strstr(reply, "\"hubId\"") ? "yes" : "no",
            strstr(reply, "timezone.conf") ? "yes" : "no", strstr(reply, "two_screen.conf") ? "yes" : "no",
            strstr(reply, "\"resources/") ? "yes" : "no", strstr(reply, "\"account/") ? "yes" : "no");
        printf("  format: %.60s\n", strstr(reply, "\r\n\r\n") + 4);
        return 0;
    }
    if (strcmp(argv[1], "devices") == 0 && argc >= 3) {
        char *devs = slurp(argv[2], NULL), *enc = NULL, *flag;
        size_t enc_n = 0;
        FILE *f = open_memstream(&enc, &enc_n);
        fputs("target=devices&payload=", f);
        url_encode(f, devs);
        fclose(f);
        status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_n, &reply);
        flag = slurp(RESOURCE_RELOAD_FLAG, NULL);
        printf("devices-only import: HTTP %d, engine reload flag = %s\n", status, flag ? flag : "(none)");
        {
            char *body = strstr(reply, "<div class='msg'>");
            printf("  message: %.200s\n", body ? body + 17 : "(none)");
        }
        return 0;
    }
    return 2;
}
