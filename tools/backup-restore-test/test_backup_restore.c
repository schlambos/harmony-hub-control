/*
 * Backup and restore fixes, with no hub, no radio and no network. Includes the
 * real codex_webui.c and drives handle_client over socketpairs; every file it
 * touches lives in TEST_DIR. Each group fails on the source before the fix.
 *
 *   - POST /api/import takes the bundle as a raw JSON body (no URL-encoding)
 *     and a ~1.2 MB bundle restores; the form path still works when small
 *   - the peak heap of a restore (counted malloc bytes) stays small
 *   - a full backup holds the time zone, NTP, two-screen/multi-remote,
 *     remote settings and backgrounds, and the Logitech account files
 *   - same hub restores everything; another hub skips Bluetooth and Wi-Fi,
 *     keeps its own id, and takes the account files only when asked
 *   - the Bluetooth keyboard target, wired Ethernet settings and paired
 *     network TVs ride along same-hub only; another hub skips and lists
 *     them, an old bundle leaves them alone, web sign-in and key-only SSH
 *     settings are never in a bundle
 *   - v1 and v2 bundles restore as before
 *   - a devices-only restore brings the protocols its commands need (#310)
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

/* Heap high-water mark in requested bytes: each block carries its size. */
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
static void *cm_calloc(size_t a, size_t b) {
    void *q = cm_malloc(a * b);
    if (q) memset(q, 0, a * b);
    return q;
}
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
static char *cm_strdup(const char *s) {
    size_t n = strlen(s) + 1;
    char *r = (char *)cm_malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}
#define malloc(n) cm_malloc(n)
#define free(p) cm_free(p)
#define calloc(a, b) cm_calloc(a, b)
#define realloc(p, n) cm_realloc(p, n)
#define strdup(s) cm_strdup(s)

/* write_file_atomic syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
#ifndef TEST_DIR
#define TEST_DIR "/tmp/codex-backup-restore-test"
#endif
#define MQTT_CONFIG TEST_DIR "/mqtt.json"
#define WPA_CONFIG TEST_DIR "/wpa_supplicant.conf"
#define WEBUI_AUTH_CONFIG TEST_DIR "/webui_auth.conf"
#define CLOUD_BLOCKER_CONFIG TEST_DIR "/cloud_blocker.conf"
#define HOSTS_FILE TEST_DIR "/hosts"
#define HUB_ID_FILE TEST_DIR "/hub_id"
#define RESOURCE_BACKUP_DIR TEST_DIR "/backups"
#define BT_DEVICE_STORE TEST_DIR "/bt-devices.json"
#define DEVICE_LIST TEST_DIR "/resources/DeviceList.json"
#define FUNCTION_LIST TEST_DIR "/resources/FunctionList.json"
#define PROTOCOL_LIST TEST_DIR "/resources/ProtocolList.json"
#define ACTIVITY_LIST TEST_DIR "/resources/ActivityList.json"
#define MAP_LIST TEST_DIR "/resources/MapList.json"
#define AUTOMATION_CONFIG TEST_DIR "/resources/AutomationConfig.json"
#define RESOURCES_DIR TEST_DIR "/resources"
#define RESOURCE_RELOAD_FLAG TEST_DIR "/reload_resources"
#define CONFIG_READY_FILE TEST_DIR "/ready.json"
#define CONFIG_READY_UPTIME_FILE TEST_DIR "/uptime"
#define ACTIVITY_RESTRICTIONS TEST_DIR "/restrictions.json"
#define ACTIVITY_RESTRICTIONS_LOCK TEST_DIR "/restrictions.lock"
#define IMPORT_LOCK_FILE TEST_DIR "/import.lock"
#define TIMEZONE_CONFIG TEST_DIR "/timezone.conf"
#define NTP_SERVERS_CONFIG TEST_DIR "/ntp_servers.conf"
#define BACKUP_TWO_SCREEN_CONF TEST_DIR "/two_screen.conf"
#define BACKUP_MULTI_REMOTE_CONF TEST_DIR "/multi_remote.conf"
#define BT_TARGET_FILE TEST_DIR "/bthid_target"
#define BT_PROFILE_FILE TEST_DIR "/bthid_profile"
#define BACKUP_USB_ETH_CONF TEST_DIR "/usb_eth.conf"
#define BACKUP_ANDROIDTV_DIR TEST_DIR "/androidtv"
#define BACKUP_WEBOS_DIR TEST_DIR "/webos"
#define SSH_KEY_ONLY_CONF TEST_DIR "/ssh_key_only.conf"
#define ACCOUNT_PREFERENCES_FILE TEST_DIR "/luaworks/provision/preferences"
#define ACCOUNT_STATEDIGEST_FILE TEST_DIR "/luaworks/statedigest"
#define ACCOUNT_POLICYMGR_FILE TEST_DIR "/luaworks/policymgr.json"
#define PAIRING_MARKER_DIR TEST_DIR "/markers"
#define CONFIG_READY_MODE_WAIT_S 1
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main
#undef malloc
#undef free
#undef calloc
#undef realloc
#undef strdup

static int failures, checks;

static void check(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

static void put(const char *path, const char *text) {
    FILE *f;
    mkdir_parent(path);
    f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void put_bytes(const char *path, const char *data, size_t n) {
    FILE *f;
    mkdir_parent(path);
    f = fopen(path, "wb");
    if (!f) { perror(path); exit(2); }
    fwrite(data, 1, n, f);
    fclose(f);
}

/* The file's text in a malloc'd (uncounted) buffer, or NULL. */
static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = (char *)malloc((size_t)n + 1);
    n = (long)fread(buf, 1, (size_t)n, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static int same_file(const char *path, const char *want) {
    char *got = slurp(path);
    int ok = got && strcmp(got, want) == 0;
    free(got);
    return ok;
}

/* Byte-for-byte, embedded NULs included (the .der TV files). */
static int same_bytes(const char *path, const unsigned char *want, size_t n) {
    struct stat st;
    char *got;
    int ok;
    if (stat(path, &st) != 0 || (size_t)st.st_size != n) return 0;
    got = slurp(path);
    ok = got && memcmp(got, want, n) == 0;
    free(got);
    return ok;
}

static int exists(const char *path) { return access(path, F_OK) == 0; }

static int mode_of(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (int)(st.st_mode & 0777) : -1;
}

static void wipe(const char *path) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", path);
    system(cmd);
}

/* One request through handle_client, run here (not in a child) so the heap
   counters see it; a forked client feeds the request and collects the reply.
   Returns the HTTP status; *reply gets the whole response (malloc'd). */
static int request(const char *method, const char *path, const char *ctype, const char *body, size_t body_len,
                   char **reply) {
    char head[1024];
    int sv[2], status = 0, tmp;
    pid_t pid;
    char resp_path[256];
    char *resp;
    snprintf(resp_path, sizeof(resp_path), "%s/response.bin", TEST_DIR);
    snprintf(head, sizeof(head),
        "%s %s HTTP/1.1\r\nHost: hub.local\r\nAuthorization: Basic YWRtaW46cHc=\r\n"
        "Content-Type: %s\r\nContent-Length: %lu\r\n\r\n", method, path, ctype, (unsigned long)body_len);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    pid = fork();
    if (pid == 0) {
        FILE *out = fopen(resp_path, "wb");
        char buf[65536];
        ssize_t got;
        close(sv[0]);
        send_all(sv[1], head, strlen(head));
        if (body_len) send_all(sv[1], body, body_len);
        shutdown(sv[1], SHUT_WR);
        while ((got = read(sv[1], buf, sizeof(buf))) > 0) fwrite(buf, 1, (size_t)got, out);
        fclose(out);
        _exit(0);
    }
    close(sv[1]);
    handle_client(sv[0]);
    close(sv[0]);
    while (waitpid(pid, &tmp, 0) < 0 && errno == EINTR) {}
    resp = slurp(resp_path);
    if (resp) sscanf(resp, "HTTP/1.%*d %d", &status);
    if (reply) *reply = resp; else free(resp);
    return status;
}

static const char *body_of(const char *resp) {
    const char *p = resp ? strstr(resp, "\r\n\r\n") : NULL;
    return p ? p + 4 : "";
}

/* The bundle text the hub would export, via the real route. */
static char *export_bundle(void) {
    char *resp;
    char *body;
    request("GET", "/export/bundle", "-", "", 0, &resp);
    body = strdup(body_of(resp));
    free(resp);
    return body;
}

/* ---- Fixtures ---------------------------------------------------------- */

static void set_uptime_ready(void) {
    char text[128];
    FILE *f;
    put(CONFIG_READY_UPTIME_FILE, "1000.00 1.00\n");
    snprintf(text, sizeof(text), "{\"ready\":true,\"reason\":\"ready\",\"localMode\":true,\"uptime\":1000}\n");
    f = fopen(CONFIG_READY_FILE, "w");
    fputs(text, f);
    fclose(f);
}

static const char *PNG_BYTES = "\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR\x00\x00\x00\x01\x00\x00\x00\x01\x08\x06\x00\x00\x00";
#define PNG_LEN 29
/* Stand-in network-TV files: binary DER bytes (embedded NULs, so only the
   base64 member shape can carry them byte for byte). */
static const unsigned char ATV_KEY[] = {0x30, 0x82, 0x01, 0x00, 0x02, 0x01, 0x00, 0xfa, 0xfb, 0x00, 0xff, 'F', 'A', 'K', 'E', 'K', 'E', 'Y'};
static const unsigned char ATV_CRT[] = {0x30, 0x82, 0x02, 0x00, 0x03, 0x01, 0x00, 0xfa, 'C', 'E', 'R', 'T', 0x00, 0xfe};
#define SRC_BTHID_TARGET "type=btkeyboard\nbdaddr=AA:BB:CC:DD:EE:01\n"
#define SRC_BTHID_PROFILE "type=btkeyboard\n"
#define SRC_USB_ETH "ENABLED=1\nWIFI_OFF=0\nIP_MODE=dhcp\n"
#define SRC_ATV_TVS "androidtv1a2b3c4d\t192.0.2.50\tAA:BB:CC:DD:EE:09\t\tSource TV\n"
#define SRC_ATV_INPUTS "input\thdmi1\n"
#define SRC_WEBOS_TVS "webos1a2b3c4d\t192.0.2.51\tAA:BB:CC:DD:EE:10\tsimulated\tSource TV\tsource-client-key\n"
#define TGT_BTHID_TARGET "type=ps3\nbdaddr=AA:BB:CC:DD:EE:99\n"
#define TGT_BTHID_PROFILE "type=ps3\n"
#define TGT_USB_ETH "ENABLED=0\nWIFI_OFF=1\nIP_MODE=static\n"
#define TGT_ATV_TVS "androidtv99999999\t192.0.2.99\t-\t-\tTarget TV\n"
#define TGT_WEBOS_TVS "webos99999999\t192.0.2.98\t-\tsimulated\tTarget TV\t-\n"
#define BG_NAME "13279029_5f0dd788-ba13-46ee-87ea-012d9018be0d.png"
#define PREFS_SRC \
    "{\"mode\":3,\"remoteId\":15390924,\"accountId\":\"13279029\",\"authToken\":\"tok-MASKED\"," \
    "\"cloudAuth\":\"15390924:abc\",\"challengeSecret\":\"s15390924x\",\"reqChannel\":\"ch-15390924\"," \
    "\"susChannel\":\"Production\"}"
#define PREFS_DST "{\"mode\":3,\"remoteId\":20263244,\"accountId\":\"hub-local-20263244\",\"name\":\"Harmony Hub\"}"
#define DIGEST_SRC \
    "{\"activityId\":\"1878029876\",\"activityStatus\":2,\"remoteId\":15390924,\"runningZoneList\":{\"a\":1}," \
    "\"runningActivityList\":\"x\",\"stateVersion\":77}"
#define POLICY "{\"default_hbus_http\":{\"hardExpires\":\"never\"},\"fromTabasco\":{}}"
#define HA_PROTO_ID "91684060"

static const char *DEVICES_HA =
    "{\"DevicesWithFeatures\":[{\"Device\":{\"Id-\":\"91684085\",\"Name\":\"Amplifier\",\"Transport\":64},"
    "\"Commands\":[{\"Name\":\"PowerOn\",\"KeyCode\":\"\",\"Raw\":null,\"TransportType\":64,\"ProtocolId\":" HA_PROTO_ID
    ",\"Parameters\":[{\"Key\":\"{c}\",\"Value\":\"poweron\"}]}]}]}";
static const char *PROTOCOLS_HA =
    "{\"Protocols\":[{\"Id-\":" HA_PROTO_ID ",\"Name\":\"melodious-ha\"},{\"Id-\":2,\"Name\":\"Toshiba 32 Bit\"}]}";
static const char *PROTOCOLS_OLD = "{\"Protocols\":[{\"Id-\":2,\"Name\":\"Toshiba 32 Bit\"}]}";

/* A hub as the source of a backup: every member a v3 export carries. */
static void make_source_hub(const char *hub_id) {
    put(HUB_ID_FILE, hub_id);
    put(WEBUI_AUTH_CONFIG, "enabled=1\nusername=admin\npassword=pw\n");
    put(DEVICE_LIST, DEVICES_HA);
    put(FUNCTION_LIST, "{\"FunctionMaps\":[{\"Id-\":1}]}\n");
    put(PROTOCOL_LIST, PROTOCOLS_HA);
    put(ACTIVITY_LIST, "{\"Activities\":[{\"Id-\":\"5\",\"Name\":\"Watch TV\"}]}");
    put(MAP_LIST, "{\"ButtonMaps\":[{\"Id-\":\"m1\"}]}");
    put(AUTOMATION_CONFIG, "{\"enableXMPP\":0}");
    put(MQTT_CONFIG, "{\"enabled\":false,\"broker\":{\"host\":\"192.0.2.5\",\"password\":\"mqtt-secret\"},\"baseTopic\":\"harmony/hub\"}");
    put(WPA_CONFIG, "network={\n  ssid=\"SourceNet\"\n  psk=\"source-psk\"\n}\n");
    put(BT_DEVICE_STORE, "{\"version\":1,\"devices\":[{\"name\":\"Keyboard\",\"address\":\"AA:BB:CC:DD:EE:01\"}]}");
    put(CLOUD_BLOCKER_CONFIG, "1\n");
    put(TIMEZONE_CONFIG, "America/New_York\nEST5EDT,M3.2.0,M11.1.0");
    put(NTP_SERVERS_CONFIG, "pool.example.org\n");
    put(BACKUP_TWO_SCREEN_CONF, "1\n");
    put(BACKUP_MULTI_REMOTE_CONF, "0\n");
    put(RESOURCES_DIR "/Settings.json", "{\"RemoteName\":\"Harmony Touch\"}");
    put(RESOURCES_DIR "/ContentUser.json", "{\"favorites\":[1,2]}");
    put(RESOURCES_DIR "/CapabilityList.json", "{\"caps\":[]}");
    put(RESOURCES_DIR "/CD_65521940.json", "{\"id\":\"cd\"}");
    put(RESOURCES_DIR "/CS_11111111.json", "{\"id\":\"cs\"}");
    put_bytes(RESOURCES_DIR "/" BG_NAME, PNG_BYTES, PNG_LEN);
    put(RESOURCES_DIR "/index.json",
        "{\"DeviceList\":\"{\\\"etag\\\":\\\"d1\\\"}\",\"Settings\":\"{\\\"etag\\\":\\\"s1\\\"}\","
        "\"Context\":\"{\\\"etag\\\":\\\"person@example.invalid\\\"}\","
        "\"13279029_5f0dd788-ba13-46ee-87ea-012d9018be0d\":\"{\\\"etag\\\":\\\"p1\\\"}\"}");
    put(RESOURCES_DIR "/Context.json", "{\"AccountId-\":13279029}");
    put(ACCOUNT_PREFERENCES_FILE, PREFS_SRC);
    put(ACCOUNT_STATEDIGEST_FILE, DIGEST_SRC);
    put(ACCOUNT_POLICYMGR_FILE, POLICY);
    /* The same-hub-only settings. The empty .tsv and the symlink next to them
       must never become members (the symlink is named in exportSkipped). */
    put(BT_TARGET_FILE, SRC_BTHID_TARGET);
    put(BT_PROFILE_FILE, SRC_BTHID_PROFILE);
    put(BACKUP_USB_ETH_CONF, SRC_USB_ETH);
    put_bytes(BACKUP_ANDROIDTV_DIR "/client.key.der", (const char *)ATV_KEY, sizeof(ATV_KEY));
    put_bytes(BACKUP_ANDROIDTV_DIR "/tv-androidtv1a2b3c4d.crt.der", (const char *)ATV_CRT, sizeof(ATV_CRT));
    put(BACKUP_ANDROIDTV_DIR "/tvs.tsv", SRC_ATV_TVS);
    put(BACKUP_ANDROIDTV_DIR "/inputs-androidtv1a2b3c4d.tsv", SRC_ATV_INPUTS);
    put(BACKUP_ANDROIDTV_DIR "/empty.tsv", "");
    if (symlink("tvs.tsv", BACKUP_ANDROIDTV_DIR "/link.tsv") != 0) { /* already there */ }
    put(BACKUP_WEBOS_DIR "/tvs.tsv", SRC_WEBOS_TVS);
    put(SSH_KEY_ONLY_CONF, "1\n");
}

/* A hub that has been restored onto: its own identity, files, network. */
static void make_target_hub(const char *hub_id) {
    wipe(TEST_DIR "/resources");
    wipe(TEST_DIR "/luaworks");
    wipe(TEST_DIR "/backups");
    put(HUB_ID_FILE, hub_id);
    put(WEBUI_AUTH_CONFIG, "enabled=1\nusername=admin\npassword=pw\n");
    put(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}");
    put(FUNCTION_LIST, "{\"FunctionMaps\":[]}");
    put(PROTOCOL_LIST, PROTOCOLS_OLD);
    put(WPA_CONFIG, "network={\n  ssid=\"TargetNet\"\n  psk=\"target-psk\"\n}\n");
    put(MQTT_CONFIG, "{\"enabled\":false,\"broker\":{\"host\":\"\",\"password\":\"\"},\"baseTopic\":\"harmony/hub\"}");
    unlink(BT_DEVICE_STORE);
    unlink(TIMEZONE_CONFIG);
    unlink(NTP_SERVERS_CONFIG);
    unlink(BACKUP_TWO_SCREEN_CONF);
    unlink(BACKUP_MULTI_REMOTE_CONF);
    unlink(RESOURCE_RELOAD_FLAG);
    /* The target hub's own same-hub-only settings: a same-hub restore
       replaces them, another hub's (or an old bundle's) leaves them be. */
    wipe(BACKUP_ANDROIDTV_DIR);
    wipe(BACKUP_WEBOS_DIR);
    put(BT_TARGET_FILE, TGT_BTHID_TARGET);
    put(BT_PROFILE_FILE, TGT_BTHID_PROFILE);
    put(BACKUP_USB_ETH_CONF, TGT_USB_ETH);
    put(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS);
    put(BACKUP_WEBOS_DIR "/tvs.tsv", TGT_WEBOS_TVS);
    put(ACCOUNT_PREFERENCES_FILE, PREFS_DST);
    unlink(ACCOUNT_STATEDIGEST_FILE);
    unlink(ACCOUNT_POLICYMGR_FILE);
}


/* open_memstream's buffer comes from libc: copy it into the counted heap so
   free() (counted) is right for it. */
static char *own_buffer(char *libc_buf, size_t n) {
    char *copy = (char *)malloc(n + 1);
    memcpy(copy, libc_buf, n);
    copy[n] = 0;
    (free)(libc_buf);
    return copy;
}


/* application/x-www-form-urlencoded, as the web app's postHubForm sends it. */
static char *form_encode(const char *target, const char *payload, size_t *len) {
    size_t cap = strlen(payload) * 3 + 64, w;
    char *out = (char *)malloc(cap);
    const char *p;
    w = (size_t)snprintf(out, cap, "target=%s&payload=", target);
    for (p = payload; *p; p++) {
        if (isalnum((unsigned char)*p)) out[w++] = *p;
        else w += (size_t)sprintf(out + w, "%%%02X", (unsigned char)*p);
    }
    out[w] = 0;
    *len = w;
    return out;
}

/* A synthetic bundle (no real data), assembled member by member. */
static char *build_bundle(int version, const char *hub_id, const char *devices, const char *protocols,
                          int with_extras) {
    char *buf = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&buf, &size);
    struct bundle_out out;
    out.f = f;
    out.count = 0;
    if (version >= 3) {
        fprintf(f, "{\"format\":\"harmony-owner-bundle-v3\",\"formatVersion\":3,\"source\":{\"hubId\":\"%s\"},\"files\":{", hub_id);
    } else if (version == 2) {
        fputs("{\"format\":\"harmony-owner-bundle-v2\",\"files\":{", f);
    } else {
        fputs("{\"format\":\"harmony-owner-bundle-v1\",", f);
    }
#define MEMBER(key, text) do { \
        if (out.count++) fputc(',', f); \
        json_write_string_strict(f, key, strlen(key)); fputc(':', f); \
        json_write_string_strict(f, text, strlen(text)); } while (0)
    MEMBER("DeviceList.json", devices);
    MEMBER("FunctionList.json", "{\"FunctionMaps\":[]}");
    MEMBER("ProtocolList.json", protocols);
    if (version >= 2) {
        MEMBER("ActivityList.json", "{\"Activities\":[]}");
        MEMBER("MapList.json", "{\"ButtonMaps\":[]}");
        MEMBER("AutomationConfig.json", "{}");
    }
    MEMBER("mqtt-config.json", "{\"broker\":{},\"baseTopic\":\"harmony\"}");
    MEMBER("wpa_supplicant.conf", "network={\n  ssid=\"BundleNet\"\n  psk=\"bundle-psk\"\n}\n");
    if (with_extras) {
        MEMBER("bt-devices.json", "{\"version\":1,\"devices\":[{\"name\":\"Other\",\"address\":\"AA:BB:CC:DD:EE:02\"}]}");
        MEMBER("timezone.conf", "Europe/Paris\nCET-1CEST,M3.5.0,M10.5.0/3");
        MEMBER("two_screen.conf", "1\n");
    }
    fputs(version >= 2 ? "}}" : "}", f);
#undef MEMBER
    fclose(f);
    return own_buffer(buf, size);
}

/* A v3 bundle carrying the same-hub-only settings, assembled by hand so the
   bad-shape and path-traversal members below can be built (an exported
   bundle never contains them). bad != 0 corrupts the profile and the .der. */
static char *build_bundle_new_settings(const char *hub_id, int bad, int traversal) {
    char *buf = NULL;
    size_t size = 0;
    FILE *f = open_memstream(&buf, &size);
    struct bundle_out out;
    out.f = f;
    out.count = 0;
    fprintf(f, "{\"format\":\"harmony-owner-bundle-v3\",\"formatVersion\":3,\"source\":{\"hubId\":\"%s\"},\"files\":{", hub_id);
#define MEMBER(key, text) do { \
        if (out.count++) fputc(',', f); \
        json_write_string_strict(f, key, strlen(key)); fputc(':', f); \
        json_write_string_strict(f, text, strlen(text)); } while (0)
    MEMBER("DeviceList.json", DEVICES_HA);
    MEMBER("FunctionList.json", "{\"FunctionMaps\":[]}");
    MEMBER("ProtocolList.json", PROTOCOLS_HA);
    MEMBER("ActivityList.json", "{\"Activities\":[]}");
    MEMBER("MapList.json", "{\"ButtonMaps\":[]}");
    MEMBER("AutomationConfig.json", "{}");
    MEMBER("mqtt-config.json", "{\"broker\":{},\"baseTopic\":\"harmony\"}");
    MEMBER("wpa_supplicant.conf", "network={\n  ssid=\"BundleNet\"\n  psk=\"bundle-psk\"\n}\n");
    MEMBER("bthid_target", SRC_BTHID_TARGET);
    MEMBER("bthid_profile", bad ? "type=bogus\n" : SRC_BTHID_PROFILE);
    MEMBER("usb_eth.conf", SRC_USB_ETH);
    MEMBER("androidtv/tvs.tsv", SRC_ATV_TVS);
    if (bad) {
        MEMBER("androidtv/client.key.der", "!!not-base64!!");
    } else {
        if (out.count++) fputc(',', f);
        json_write_string_strict(f, "androidtv/client.key.der", strlen("androidtv/client.key.der"));
        fputs(":", f);
        fputc('"', f);
        bundle_write_base64(f, ATV_KEY, sizeof(ATV_KEY));
        fputc('"', f);
    }
    MEMBER("webos/tvs.tsv", SRC_WEBOS_TVS);
    if (traversal) MEMBER("androidtv/../evil.tsv", "evil\n");
    fputs("}}", f);
#undef MEMBER
    fclose(f);
    return own_buffer(buf, size);
}

static int post_raw(const char *query, const char *body, char **reply) {
    char path[256];
    snprintf(path, sizeof(path), "/api/import%s", query);
    return request("POST", path, "application/json", body, strlen(body), reply);
}

static int json_has(const char *resp, const char *needle) { return strstr(body_of(resp), needle) != NULL; }

/* ---- Tests ------------------------------------------------------------- */

static void test_raw_path_and_size(void) {
    /* A bundle of ~1.2 MB: URL-encoded it is over the 1 MiB form limit. */
    struct sbuf devices = {NULL, 0, 0};
    char *bundle, *resp;
    char line[256];
    size_t i;
    int status;
    sbuf_append(&devices, "{\"DevicesWithFeatures\":[", 24);
    /* Escaped inside the bundle's string members, the JSON grows by about a seventh. */
    for (i = 0; devices.len < 1046 * 1000; i++) {
        snprintf(line, sizeof(line),
            "%s{\"Device\":{\"Id-\":\"%zu\",\"Name\":\"Synthetic %zu\",\"Model\":\"x\"},\"Commands\":["
            "{\"Name\":\"PowerOn\",\"KeyCode\":\"0123456789abcdef0123456789abcdef0123456789abcdef\",\"ProtocolId\":2}]}",
            i ? "," : "", i, i);
        sbuf_append(&devices, line, strlen(line));
    }
    sbuf_append(&devices, "]}", 2);
    make_target_hub("20263244");
    set_uptime_ready();
    bundle = build_bundle(3, "20263244", devices.buf, PROTOCOLS_OLD, 0);
    { char sz[64]; snprintf(sz, sizeof(sz), "%zu bytes", strlen(bundle));
      check("size: the synthetic bundle is about 1.2 MB", strlen(bundle) >= 1200 * 1000 && strlen(bundle) < 1400 * 1000, sz); }

    status = post_raw("?target=bundle", bundle, &resp);
    check("size: a ~1.2 MB bundle restores through the raw path (200)", status == 200, resp ? body_of(resp) : "no reply");
    check("size: the whole device list was written byte for byte", same_file(DEVICE_LIST, devices.buf), "");
    free(resp);

    /* The old form path: URL-encoded, the same bundle is over MAX_REQUEST_BODY. */
    {
        size_t enc_size = 0;
        char *enc = form_encode("bundle", bundle, &enc_size);
        put(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}");
        status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_size, &resp);
        check("size: the form path refuses the same bundle as too large for a form",
            strstr(body_of(resp), "too large") != NULL && same_file(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}"), body_of(resp));
        free(resp);
        free(enc);
    }
    free(bundle);

    /* ... and a small bundle still restores through it. */
    {
        char *small = build_bundle(2, "", DEVICES_HA, PROTOCOLS_HA, 0);
        size_t enc_size = 0;
        char *enc = form_encode("bundle", small, &enc_size);
        make_target_hub("20263244");
        status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_size, &resp);
        check("size: a small bundle still restores through the old form path",
            status == 200 && strstr(body_of(resp), "Backup bundle imported.") && same_file(DEVICE_LIST, DEVICES_HA), body_of(resp));
        free(resp);
        free(enc);
        free(small);
    }
    cm_free(devices.buf); /* grown by the hub's sbuf_append, so counted */

    /* Over the raw limit: refused with 413 JSON, nothing written. */
    {
        size_t big = MAX_IMPORT_BODY + 1024;
        char *junk = (char *)malloc(big + 1);
        memset(junk, ' ', big);
        junk[0] = '{';
        junk[big - 1] = '}';
        junk[big] = 0;
        status = post_raw("?target=bundle", junk, &resp);
        check("size: a body over the raw limit is refused with 413", status == 413, resp ? body_of(resp) : "");
        free(resp);
        free(junk);
    }
}

static void test_memory(void) {
    struct sbuf devices = {NULL, 0, 0};
    char *bundle, *resp, line[256];
    size_t i, peak_raw, base;
    sbuf_append(&devices, "{\"DevicesWithFeatures\":[", 24);
    for (i = 0; devices.len < 600 * 1000; i++) {
        snprintf(line, sizeof(line), "%s{\"Device\":{\"Id-\":\"%zu\",\"Name\":\"D%zu\"},\"Commands\":[{\"Name\":\"On\",\"KeyCode\":\"%048zu\",\"ProtocolId\":2}]}",
            i ? "," : "", i, i, i);
        sbuf_append(&devices, line, strlen(line));
    }
    sbuf_append(&devices, "]}", 2);
    bundle = build_bundle(3, "20263244", devices.buf, PROTOCOLS_OLD, 0);
    make_target_hub("20263244");
    set_uptime_ready();
    base = heap_now;
    heap_peak = heap_now;
    post_raw("?target=bundle", bundle, &resp);
    peak_raw = heap_peak - base;
    check("memory: a ~600 KB bundle restores", resp && json_has(resp, "\"ok\":true"), resp ? body_of(resp) : "");
    /* The form path's nine 1 MiB buffers are 9 MiB; the raw path holds the
       body (~0.6 MB) and one decoded member, well under 2.5 MiB. */
    printf("note: restore of a %zu-byte bundle peaked at %zu requested heap bytes\n", strlen(bundle), peak_raw);
    check("memory: the restore's peak heap stays under 2.5 MiB", peak_raw < 2560 * 1024, "");
    free(resp);
    free(bundle);
    cm_free(devices.buf); /* grown by the hub's sbuf_append, so counted */
}

static void test_full_backup_contents(void) {
    char *bundle;
    make_source_hub("15390924");
    bundle = export_bundle();
    check("backup: format version 3 with a format field",
        strstr(bundle, "\"format\":\"harmony-owner-bundle-v3\"") && strstr(bundle, "\"formatVersion\":3"), "");
    check("backup: records the source hub id", strstr(bundle, "\"source\":{\"hubId\":\"15390924\"}") != NULL, "");
    check("backup: time zone and NTP servers", strstr(bundle, "\"timezone.conf\":\"America/New_York\\nEST5EDT") &&
        strstr(bundle, "\"ntp_servers.conf\":\"pool.example.org\\n\""), "");
    check("backup: two-screen and multi-remote configs",
        strstr(bundle, "\"two_screen.conf\":\"1\\n\"") && strstr(bundle, "\"multi_remote.conf\":\"0\\n\""), "");
    check("backup: remote settings, favourites, capabilities and content",
        strstr(bundle, "\"resources/Settings.json\"") && strstr(bundle, "\"resources/ContentUser.json\"") &&
        strstr(bundle, "\"resources/CapabilityList.json\"") && strstr(bundle, "\"resources/CD_65521940.json\"") &&
        strstr(bundle, "\"resources/CS_11111111.json\""), "");
    check("backup: the custom background is carried as base64", strstr(bundle, "\"resources/" BG_NAME "\":\"iVBORw0KGgo") != NULL, "");
    check("backup: the resource index is carried, without the Context entry (it names the account holder)",
        strstr(bundle, "\"resources/index.json\"") && !strstr(bundle, "person@example.invalid") &&
        strstr(bundle, "13279029_5f0dd788"), "");
    check("backup: the Logitech-era account files",
        strstr(bundle, "\"account/Context.json\"") && strstr(bundle, "\"account/preferences\"") &&
        strstr(bundle, "\"account/statedigest\"") && strstr(bundle, "\"account/policymgr.json\""), "");
    check("backup: the patched hal_remotes binary is not in it", !strstr(bundle, "hal_remotes"), "");
    check("backup: the Bluetooth keyboard target and profile",
        strstr(bundle, "\"bthid_target\":\"type=btkeyboard\\nbdaddr=AA:BB:CC:DD:EE:01\\n\"") &&
        strstr(bundle, "\"bthid_profile\":\"type=btkeyboard\\n\""), "");
    check("backup: the wired Ethernet settings",
        strstr(bundle, "\"usb_eth.conf\":\"ENABLED=1\\nWIFI_OFF=0\\nIP_MODE=dhcp\\n\"") != NULL, "");
    check("backup: the paired network TVs (text members)",
        strstr(bundle, "\"androidtv/tvs.tsv\":\"androidtv1a2b3c4d\\t192.0.2.50") &&
        strstr(bundle, "\"androidtv/inputs-androidtv1a2b3c4d.tsv\":\"") &&
        strstr(bundle, "\"webos/tvs.tsv\":\"webos1a2b3c4d\\t192.0.2.51"), "");
    /* ATV_KEY base64-encodes to MIIBAAIBAPr7AP9GQUtFS0VZ...: the member is
       present and the raw bytes are not (only base64 can carry them). */
    check("backup: the TV .der files are carried as base64",
        strstr(bundle, "\"androidtv/client.key.der\":\"MIIBAAIBAPr7AP9GQUtFS0VZ\"") &&
        strstr(bundle, "\"androidtv/tv-androidtv1a2b3c4d.crt.der\":\"") &&
        !strstr(bundle, "FAKEKEY"), "");
    check("backup: an empty TV file is omitted, never an empty member", !strstr(bundle, "empty.tsv"), "");
    check("backup: a symlinked TV file is not carried as a member but named in exportSkipped",
        !strstr(bundle, "\"androidtv/link.tsv\":\"") && strstr(bundle, "\"exportSkipped\":[") &&
        strstr(bundle, "\"androidtv/link.tsv\""), "");
    /* Never backed up, whatever sign-in does (the fixture hub has both). */
    check("backup: web sign-in settings are never in a bundle",
        !strstr(bundle, "webui_auth.conf") && !strstr(bundle, "password=pw"), "");
    check("backup: key-only SSH settings are never in a bundle", !strstr(bundle, "ssh_key_only.conf"), "");
    free(bundle);
}

static void restore_all_checks(const char *tag, int same_hub, const char *query) {
    char *bundle, *resp;
    char name[160];
    int status;
    make_source_hub("15390924");
    bundle = export_bundle();
    make_target_hub(same_hub ? "15390924" : "20263244");
    /* The same hub keeps nothing from before: the files are gone (a reflash). */
    if (same_hub) {
        wipe(WPA_CONFIG);
        wipe(MQTT_CONFIG);
        put(ACCOUNT_PREFERENCES_FILE, "{}");
    }
    set_uptime_ready();
    status = post_raw(query, bundle, &resp);
    snprintf(name, sizeof(name), "%s: restores (200)", tag);
    check(name, status == 200 && json_has(resp, "\"ok\":true"), resp ? body_of(resp) : "");
    snprintf(name, sizeof(name), "%s: says which case applied", tag);
    check(name, json_has(resp, same_hub ? "\"source\":\"same-hub\"" : "\"source\":\"other-hub\""), resp ? body_of(resp) : "");
    snprintf(name, sizeof(name), "%s: lists, maps and automation are back", tag);
    check(name, same_file(DEVICE_LIST, DEVICES_HA) && same_file(PROTOCOL_LIST, PROTOCOLS_HA) &&
        same_file(FUNCTION_LIST, "{\"FunctionMaps\":[{\"Id-\":1}]}\n") &&
        same_file(ACTIVITY_LIST, "{\"Activities\":[{\"Id-\":\"5\",\"Name\":\"Watch TV\"}]}") &&
        same_file(MAP_LIST, "{\"ButtonMaps\":[{\"Id-\":\"m1\"}]}") && same_file(AUTOMATION_CONFIG, "{\"enableXMPP\":0}"), "");
    snprintf(name, sizeof(name), "%s: time zone, NTP and two-screen come back", tag);
    check(name, same_file(TIMEZONE_CONFIG, "America/New_York\nEST5EDT,M3.2.0,M11.1.0") &&
        same_file(NTP_SERVERS_CONFIG, "pool.example.org\n") && same_file(BACKUP_TWO_SCREEN_CONF, "1\n"), "");
    snprintf(name, sizeof(name), "%s: settings, favourites and the background come back", tag);
    {
        char *bg = slurp(RESOURCES_DIR "/" BG_NAME);
        int bg_ok = bg != NULL;
        if (bg_ok) {
            struct stat st;
            stat(RESOURCES_DIR "/" BG_NAME, &st);
            bg_ok = st.st_size == PNG_LEN && memcmp(bg, PNG_BYTES, PNG_LEN) == 0;
        }
        free(bg);
        check(name, same_file(RESOURCES_DIR "/Settings.json", "{\"RemoteName\":\"Harmony Touch\"}") &&
            same_file(RESOURCES_DIR "/ContentUser.json", "{\"favorites\":[1,2]}") &&
            same_file(RESOURCES_DIR "/CD_65521940.json", "{\"id\":\"cd\"}") && bg_ok, "");
    }
    snprintf(name, sizeof(name), "%s: index entries for the restored images are merged", tag);
    {
        char *idx = slurp(RESOURCES_DIR "/index.json");
        check(name, idx && strstr(idx, "13279029_5f0dd788") && strstr(idx, "\"Settings\"") && !strstr(idx, "person@example"), idx);
        free(idx);
    }
    free(resp);
    free(bundle);
}

/* The account files hold the Logitech sign-in tokens, so they are in a
   backup only when web sign-in is on; with sign-in off (the default) anyone
   on the LAN could otherwise download them. */
static void test_signin_gate(void) {
    char *bundle, *resp;
    int status;
    make_source_hub("15390924"); /* sign-in on */
    bundle = export_bundle();
    check("sign-in on: all four account files are in the backup",
        strstr(bundle, "\"account/Context.json\"") && strstr(bundle, "\"account/preferences\"") &&
        strstr(bundle, "\"account/statedigest\"") && strstr(bundle, "\"account/policymgr.json\""), "");
    check("sign-in on: no omitted marker", !strstr(bundle, "omitted-signin-off"), "");
    free(bundle);

    put(WEBUI_AUTH_CONFIG, "enabled=0\nusername=admin\npassword=pw\n");
    bundle = export_bundle();
    check("sign-in off: no account files in the backup",
        !strstr(bundle, "\"account/Context.json\"") && !strstr(bundle, "\"account/preferences\"") &&
        !strstr(bundle, "\"account/statedigest\"") && !strstr(bundle, "\"account/policymgr.json\""), "");
    check("sign-in off: the bundle records why (accountFiles marker)",
        strstr(bundle, "\"accountFiles\":\"omitted-signin-off\"") != NULL, bundle ? bundle : "");
    check("sign-in off: the rest of the backup is still there",
        strstr(bundle, "\"DeviceList.json\"") && strstr(bundle, "\"resources/Settings.json\""), "");

    /* Restoring that bundle succeeds and names the missing account files. */
    make_target_hub("15390924");
    set_uptime_ready();
    status = post_raw("?target=bundle", bundle, &resp);
    check("sign-in off bundle: restores (200)", status == 200 && json_has(resp, "\"ok\":true"), resp ? body_of(resp) : "");
    check("sign-in off bundle: the skipped list names the account files",
        json_has(resp, "Logitech account files (not in this backup)"), resp ? body_of(resp) : "");
    check("sign-in off bundle: the target's own account files are untouched",
        same_file(ACCOUNT_PREFERENCES_FILE, PREFS_DST) && !exists(ACCOUNT_POLICYMGR_FILE), "");
    free(resp);
    free(bundle);
}

static void test_same_hub_round_trip(void) {
    char *bundle, *resp;
    restore_all_checks("same hub", 1, "?target=bundle");
    check("same hub: Bluetooth devices come back",
        same_file(BT_DEVICE_STORE, "{\"version\":1,\"devices\":[{\"name\":\"Keyboard\",\"address\":\"AA:BB:CC:DD:EE:01\"}]}"), "");
    check("same hub: the account files come back as they were (policymgr first)",
        same_file(ACCOUNT_POLICYMGR_FILE, POLICY) && same_file(RESOURCES_DIR "/Context.json", "{\"AccountId-\":13279029}"), "");
    {
        char *prefs = slurp(ACCOUNT_PREFERENCES_FILE);
        check("same hub: preferences are verbatim", prefs && strcmp(prefs, PREFS_SRC) == 0, prefs);
        free(prefs);
    }
    check("same hub: the account files are owner-only (0600)",
        mode_of(ACCOUNT_PREFERENCES_FILE) == 0600 && mode_of(ACCOUNT_POLICYMGR_FILE) == 0600 &&
        mode_of(ACCOUNT_STATEDIGEST_FILE) == 0600 && mode_of(RESOURCES_DIR "/Context.json") == 0600, "");
    {
        char *digest = slurp(ACCOUNT_STATEDIGEST_FILE);
        check("same hub: the running activity is reset in the state digest",
            digest && strstr(digest, "\"activityId\":\"-1\"") && strstr(digest, "\"activityStatus\":0") &&
            strstr(digest, "\"runningZoneList\":[]") && strstr(digest, "\"stateVersion\":77"), digest);
        free(digest);
    }
    check("same hub: Wi-Fi comes back", same_file(WPA_CONFIG, "network={\n  ssid=\"SourceNet\"\n  psk=\"source-psk\"\n}\n"), "");
    (void)bundle; (void)resp;
}

static void test_other_hub_round_trip(void) {
    char *bundle, *resp, *text;
    int status;
    /* Without the account option. */
    restore_all_checks("other hub", 0, "?target=bundle");
    check("other hub: Bluetooth pairings and bt-devices.json are skipped", !exists(BT_DEVICE_STORE), "");
    check("other hub: its own Wi-Fi is kept",
        same_file(WPA_CONFIG, "network={\n  ssid=\"TargetNet\"\n  psk=\"target-psk\"\n}\n"), "");
    check("other hub: its own hub id is kept", same_file(HUB_ID_FILE, "20263244"), "");
    check("other hub: the account files are not written unless asked",
        same_file(ACCOUNT_PREFERENCES_FILE, PREFS_DST) && !exists(ACCOUNT_POLICYMGR_FILE) &&
        !exists(ACCOUNT_STATEDIGEST_FILE) && !exists(RESOURCES_DIR "/Context.json"), "");

    /* With it. */
    make_source_hub("15390924");
    bundle = export_bundle();
    make_target_hub("20263244");
    set_uptime_ready();
    status = post_raw("?target=bundle&accounts=1", bundle, &resp);
    check("other hub + accounts: restores (200)", status == 200, resp ? body_of(resp) : "");
    check("other hub + accounts: policymgr.json comes with the preferences", same_file(ACCOUNT_POLICYMGR_FILE, POLICY), "");
    text = slurp(ACCOUNT_PREFERENCES_FILE);
    check("other hub + accounts: preferences keep this hub's numeric remoteId",
        text && strstr(text, "\"remoteId\":20263244") && !strstr(text, "15390924"), text);
    check("other hub + accounts: the id inside cloudAuth, challengeSecret and reqChannel is this hub's (not the other's)",
        text && strstr(text, "\"cloudAuth\":\"20263244:abc\"") && strstr(text, "\"challengeSecret\":\"s20263244x\"") &&
        strstr(text, "\"reqChannel\":\"ch-20263244\""), text);
    check("other hub + accounts: the Logitech login fields came across",
        text && strstr(text, "\"authToken\":\"tok-MASKED\"") && strstr(text, "\"accountId\":\"13279029\""), text);
    free(text);
    check("other hub + accounts: Bluetooth and Wi-Fi are still skipped",
        !exists(BT_DEVICE_STORE) && same_file(WPA_CONFIG, "network={\n  ssid=\"TargetNet\"\n  psk=\"target-psk\"\n}\n"), "");
    text = slurp(ACCOUNT_STATEDIGEST_FILE);
    check("other hub + accounts: the state digest is reset and carries this hub's id",
        text && strstr(text, "\"activityId\":\"-1\"") && strstr(text, "\"remoteId\":20263244"), text);
    free(text);
    check("other hub + accounts: the account files are 0600",
        mode_of(ACCOUNT_PREFERENCES_FILE) == 0600 && mode_of(ACCOUNT_POLICYMGR_FILE) == 0600, "");
    free(resp);
    free(bundle);

    /* Preferences without policymgr.json (and none on the hub): not written. */
    {
        char *src_bundle;
        make_source_hub("15390924");
        unlink(ACCOUNT_POLICYMGR_FILE);
        src_bundle = export_bundle();
        make_target_hub("20263244");
        status = post_raw("?target=bundle&accounts=1", src_bundle, &resp);
        check("other hub + accounts, no policymgr.json: restores, but leaves preferences alone",
            status == 200 && same_file(ACCOUNT_PREFERENCES_FILE, PREFS_DST) &&
            json_has(resp, "policymgr.json"), resp ? body_of(resp) : "");
        free(resp);
        free(src_bundle);
    }
}

/* The four same-hub-only settings: carried by a backup, restored byte for
   byte on the same hub (0600), skipped and listed on another hub (and on a
   bundle that does not say its hub), left alone by old bundles and by
   devices-only restores, refused per member when malformed, and still bound
   by the 2 MiB raw-body limit. */
static void test_same_hub_only_settings(void) {
    char *bundle, *resp;
    int status;

    /* Same hub: all four come back, byte for byte, and are listed. */
    make_source_hub("15390924");
    bundle = export_bundle();
    make_target_hub("15390924");
    set_uptime_ready();
    status = post_raw("?target=bundle", bundle, &resp);
    check("same-hub-only: the same-hub restore succeeds", status == 200 && json_has(resp, "\"ok\":true"), resp ? body_of(resp) : "");
    check("same-hub-only: the restored list names all four",
        json_has(resp, "Bluetooth keyboard target") && json_has(resp, "Wired Ethernet settings") &&
        json_has(resp, "Android TV pairings") && json_has(resp, "webOS TV pairings"), resp ? body_of(resp) : "");
    check("same-hub-only: the keyboard target and profile are back byte for byte",
        same_file(BT_TARGET_FILE, SRC_BTHID_TARGET) && same_file(BT_PROFILE_FILE, SRC_BTHID_PROFILE), "");
    check("same-hub-only: the wired Ethernet settings are back byte for byte",
        same_file(BACKUP_USB_ETH_CONF, SRC_USB_ETH), "");
    check("same-hub-only: the Android TV files are back byte for byte (binary .der included)",
        same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", SRC_ATV_TVS) &&
        same_file(BACKUP_ANDROIDTV_DIR "/inputs-androidtv1a2b3c4d.tsv", SRC_ATV_INPUTS) &&
        same_bytes(BACKUP_ANDROIDTV_DIR "/client.key.der", ATV_KEY, sizeof(ATV_KEY)) &&
        same_bytes(BACKUP_ANDROIDTV_DIR "/tv-androidtv1a2b3c4d.crt.der", ATV_CRT, sizeof(ATV_CRT)), "");
    check("same-hub-only: the webOS TV list is back byte for byte",
        same_file(BACKUP_WEBOS_DIR "/tvs.tsv", SRC_WEBOS_TVS), "");
    check("same-hub-only: all four are written owner-only (0600), TV folders 0700",
        mode_of(BT_TARGET_FILE) == 0600 && mode_of(BT_PROFILE_FILE) == 0600 &&
        mode_of(BACKUP_USB_ETH_CONF) == 0600 && mode_of(BACKUP_ANDROIDTV_DIR "/tvs.tsv") == 0600 &&
        mode_of(BACKUP_ANDROIDTV_DIR "/client.key.der") == 0600 && mode_of(BACKUP_WEBOS_DIR "/tvs.tsv") == 0600 &&
        mode_of(BACKUP_ANDROIDTV_DIR) == 0700 && mode_of(BACKUP_WEBOS_DIR) == 0700, "");
    check("same-hub-only: the left-out symlink is named as skipped, not created",
        json_has(resp, "androidtv/link.tsv (left out of the backup when it was taken)") &&
        !exists(BACKUP_ANDROIDTV_DIR "/link.tsv"), resp ? body_of(resp) : "");
    free(resp);

    /* Another hub: all four skipped and listed, the target's own untouched. */
    make_target_hub("20263244");
    set_uptime_ready();
    status = post_raw("?target=bundle", bundle, &resp);
    check("same-hub-only: the other-hub restore succeeds", status == 200 && json_has(resp, "\"ok\":true"), resp ? body_of(resp) : "");
    check("same-hub-only: the skipped list names all four with why",
        json_has(resp, "Bluetooth keyboard target belongs to the other hub") &&
        json_has(resp, "Wired Ethernet settings belong to the other hub") &&
        json_has(resp, "Android TV pairings belong to the other hub") &&
        json_has(resp, "webOS TV pairings belong to the other hub"), resp ? body_of(resp) : "");
    check("same-hub-only: the other hub's own four settings are unchanged",
        same_file(BT_TARGET_FILE, TGT_BTHID_TARGET) && same_file(BT_PROFILE_FILE, TGT_BTHID_PROFILE) &&
        same_file(BACKUP_USB_ETH_CONF, TGT_USB_ETH) &&
        same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS) &&
        same_file(BACKUP_WEBOS_DIR "/tvs.tsv", TGT_WEBOS_TVS) &&
        !exists(BACKUP_ANDROIDTV_DIR "/client.key.der"), "");
    free(resp);

    /* Devices only: none of the four is touched. */
    make_target_hub("15390924");
    status = post_raw("?target=bundle&only=devices", bundle, &resp);
    check("same-hub-only: a devices-only restore leaves all four alone",
        status == 200 && same_file(BT_TARGET_FILE, TGT_BTHID_TARGET) &&
        same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS) &&
        same_file(BACKUP_WEBOS_DIR "/tvs.tsv", TGT_WEBOS_TVS), resp ? body_of(resp) : "");
    free(resp);
    free(bundle);

    /* An old bundle without the members restores as today: own settings kept. */
    {
        char *old = build_bundle(2, "", DEVICES_HA, PROTOCOLS_HA, 0);
        make_target_hub("20263244");
        set_uptime_ready();
        status = post_raw("?target=bundle", old, &resp);
        check("same-hub-only: an old bundle without them restores and leaves all four alone",
            status == 200 && same_file(BT_TARGET_FILE, TGT_BTHID_TARGET) &&
            same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS), resp ? body_of(resp) : "");
        free(resp);
        free(old);
    }

    /* A bundle that does not say its hub, yet carries the members: skipped. */
    {
        char *unknown = build_bundle_new_settings("", 0, 0);
        make_target_hub("20263244");
        set_uptime_ready();
        status = post_raw("?target=bundle", unknown, &resp);
        check("same-hub-only: an unknown-source bundle carrying them skips all four, listed",
            status == 200 && json_has(resp, "Bluetooth keyboard target (only restored on the hub it was taken from)") &&
            json_has(resp, "Android TV pairings (only restored on the hub it was taken from)") &&
            same_file(BT_TARGET_FILE, TGT_BTHID_TARGET) &&
            same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS), resp ? body_of(resp) : "");
        free(resp);
        free(unknown);
    }

    /* Bad shapes: refused for that member and named, the rest restores. */
    {
        char *bad = build_bundle_new_settings("15390924", 1, 1);
        make_target_hub("15390924");
        unlink(BACKUP_ANDROIDTV_DIR "/client.key.der");
        set_uptime_ready();
        status = post_raw("?target=bundle", bad, &resp);
        check("same-hub-only: bad members are refused and named without stopping the restore",
            status == 200 && json_has(resp, "bthid_profile (not restored") &&
            json_has(resp, "androidtv/client.key.der (not restored") &&
            json_has(resp, "androidtv/../evil.tsv (not restored") &&
            json_has(resp, "Bluetooth keyboard target") && json_has(resp, "Android TV pairings"), resp ? body_of(resp) : "");
        check("same-hub-only: the good members of a damaged bundle still restore byte for byte",
            same_file(BT_TARGET_FILE, SRC_BTHID_TARGET) && same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", SRC_ATV_TVS) &&
            same_file(BACKUP_WEBOS_DIR "/tvs.tsv", SRC_WEBOS_TVS), "");
        check("same-hub-only: the refused members keep the target's own files (no traversal write)",
            same_file(BT_PROFILE_FILE, TGT_BTHID_PROFILE) &&
            !exists(BACKUP_ANDROIDTV_DIR "/client.key.der") && !exists(TEST_DIR "/evil.tsv"), "");
        free(resp);
        free(bad);
    }

    /* The 2 MiB raw-body limit still holds with the new members in: refused
       over the limit, nothing written. */
    {
        struct sbuf padded = {NULL, 0, 0};
        char chunk[4096];
        const char *at;
        size_t i;
        make_source_hub("15390924");
        bundle = export_bundle();
        at = strstr(bundle, "\"webos/tvs.tsv\":\"");
        check("same-hub-only: setup found the webOS member to pad", at != NULL, "");
        if (at) {
            size_t head = (size_t)(at - bundle) + strlen("\"webos/tvs.tsv\":\"");
            sbuf_append(&padded, bundle, head);
            memset(chunk, 'x', sizeof(chunk) - 1);
            chunk[sizeof(chunk) - 1] = 0;
            for (i = 0; i < (MAX_IMPORT_BODY / (sizeof(chunk) - 1)) + 2; i++) {
                sbuf_append(&padded, chunk, sizeof(chunk) - 1);
            }
            sbuf_append(&padded, at + strlen("\"webos/tvs.tsv\":\""), strlen(at + strlen("\"webos/tvs.tsv\":\"")));
        } else {
            sbuf_append(&padded, "{}", 2); /* no member to pad: the check above already failed */
        }
        make_target_hub("15390924");
        set_uptime_ready();
        status = post_raw("?target=bundle", padded.buf, &resp);
        check("same-hub-only: a bundle over the 2 MiB limit is refused (413)",
            status == 413, resp ? body_of(resp) : "");
        check("same-hub-only: over the limit, nothing was written",
            same_file(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}") &&
            same_file(BT_TARGET_FILE, TGT_BTHID_TARGET) &&
            same_file(BACKUP_WEBOS_DIR "/tvs.tsv", TGT_WEBOS_TVS) &&
            !exists(BACKUP_ANDROIDTV_DIR "/client.key.der"), "");
        free(resp);
        cm_free(padded.buf); /* grown by the hub's sbuf_append, so counted */
        free(bundle);
        bundle = NULL;
    }

    /* The shared 128-extra-file cap: past it, TV files are left out of the
       export and named, on both sides. */
    {
        int i;
        make_source_hub("15390924");
        for (i = 0; i < 130; i++) {
            char path[256];
            snprintf(path, sizeof(path), "%s/CD_20%06d.json", RESOURCES_DIR, i);
            put(path, "{\"id\":\"cap\"}");
        }
        bundle = export_bundle();
        check("same-hub-only: past the 128 cap the TV files are not members but are named in exportSkipped",
            !strstr(bundle, "\"androidtv/tvs.tsv\":\"") && !strstr(bundle, "\"webos/tvs.tsv\":\"") &&
            strstr(bundle, "\"androidtv/tvs.tsv\"") && strstr(bundle, "\"webos/tvs.tsv\"") &&
            strstr(bundle, "\"exportSkipped\":["), "");
        make_target_hub("15390924");
        set_uptime_ready();
        status = post_raw("?target=bundle", bundle, &resp);
        check("same-hub-only: restoring names the capped-out TV files as skipped",
            status == 200 && json_has(resp, "androidtv/tvs.tsv (left out of the backup when it was taken)") &&
            json_has(resp, "webos/tvs.tsv (left out of the backup when it was taken)") &&
            same_file(BACKUP_ANDROIDTV_DIR "/tvs.tsv", TGT_ATV_TVS) &&
            !exists(BACKUP_ANDROIDTV_DIR "/client.key.der"), resp ? body_of(resp) : "");
        free(resp);
        free(bundle);
        bundle = NULL;
        for (i = 0; i < 130; i++) {
            char path[256];
            snprintf(path, sizeof(path), "%s/CD_20%06d.json", RESOURCES_DIR, i);
            unlink(path);
        }
    }
}

static void test_old_bundles(void) {
    char *resp;
    int status;
    char *v2 = build_bundle(2, "", DEVICES_HA, PROTOCOLS_HA, 1);
    char *v1 = build_bundle(1, "", DEVICES_HA, PROTOCOLS_HA, 0);
    make_target_hub("20263244");
    set_uptime_ready();
    status = post_raw("?target=bundle", v2, &resp);
    check("old bundle v2: restores", status == 200, resp ? body_of(resp) : "");
    check("old bundle v2: unchanged behaviour: lists, Wi-Fi and Bluetooth are all restored as before",
        same_file(DEVICE_LIST, DEVICES_HA) && same_file(WPA_CONFIG, "network={\n  ssid=\"BundleNet\"\n  psk=\"bundle-psk\"\n}\n") &&
        exists(BT_DEVICE_STORE), "");
    check("old bundle v2: its timezone member (not in a real v2) is also honoured", exists(TIMEZONE_CONFIG), "");
    check("old bundle v2: the source is reported as unknown", json_has(resp, "\"source\":\"unknown\""), resp ? body_of(resp) : "");
    free(resp);
    make_target_hub("20263244");
    status = post_raw("?target=bundle", v1, &resp);
    check("old bundle v1 (members at the top level): restores", status == 200 && same_file(PROTOCOL_LIST, PROTOCOLS_HA),
        resp ? body_of(resp) : "");
    free(resp);
    /* Through the old form path as well. */
    {
        size_t enc_size = 0;
        char *enc = form_encode("bundle", v2, &enc_size);
        make_target_hub("20263244");
        status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_size, &resp);
        check("old bundle v2 through the form path: restores with the legacy message",
            status == 200 && strstr(body_of(resp), "Backup bundle imported. Reboot when ready if Wi-Fi settings changed."), body_of(resp));
        free(resp);
        free(enc);
    }
    /* A damaged bundle is refused before anything is written, with the old messages. */
    make_target_hub("20263244");
    status = post_raw("?target=bundle", "{\"format\":\"harmony-owner-bundle-v2\",\"files\":{\"DeviceList.json\":\"{\\\"DevicesWithFeatures\\\":[]}\"}}", &resp);
    check("a bundle missing members is refused with the old message and writes nothing",
        status == 400 && json_has(resp, "Bundle is missing FunctionList.json.") && same_file(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}"),
        resp ? body_of(resp) : "");
    free(resp);
    free(v2);
    free(v1);
}

/* The engine's load of a resource, as harmonyengine/main.lua loadResource
   does it (re/luaworks/tasks/harmonyengine/main.lua): "all" loads every list;
   "DeviceList" loads devices and then the protocol table; "ProtocolList"
   loads the table; FunctionList is not loaded by name at all. Names are
   taken in the order the hub's reload flag lists them. */
static char engine_protocols[512];
static void engine_load(const char *flag) {
    char *list;
    int all = strstr(flag, "all") != NULL;
    if (all || strstr(flag, "DeviceList") || strstr(flag, "ProtocolList")) {
        list = slurp(PROTOCOL_LIST);
        snprintf(engine_protocols, sizeof(engine_protocols), "%s", list ? list : "");
        free(list);
    }
}

/* A Home Assistant command works when its protocol is one the engine has. */
static int ha_command_works(void) {
    return protocol_list_defines_id(engine_protocols, HA_PROTO_ID);
}

static void test_devices_only_issue_310(void) {
    char *bundle, *resp, *flag;
    int status;
    /* The engine has the hub's protocols from before the backup's HA device existed. */
    make_target_hub("20263244");
    set_uptime_ready();
    engine_load("all");
    check("#310 setup: before the restore the Home Assistant command does not work", !ha_command_works(), "");

    /* The backup is the full bundle; the owner restores devices only. */
    make_source_hub("20263244");
    bundle = export_bundle();
    make_target_hub("20263244");
    status = post_raw("?target=bundle&only=devices", bundle, &resp);
    check("#310: a devices-only restore of a bundle succeeds", status == 200, resp ? body_of(resp) : "");
    check("#310: it brings the protocols and functions with the devices",
        same_file(DEVICE_LIST, DEVICES_HA) && same_file(PROTOCOL_LIST, PROTOCOLS_HA), "");
    check("#310: and leaves everything else alone", !exists(TIMEZONE_CONFIG) && !exists(BT_DEVICE_STORE) &&
        same_file(WPA_CONFIG, "network={\n  ssid=\"TargetNet\"\n  psk=\"target-psk\"\n}\n"), "");
    flag = slurp(RESOURCE_RELOAD_FLAG);
    check("#310: the hub asks the engine for the whole, ordered load", flag && strstr(flag, "all"), flag);
    engine_load(flag ? flag : "");
    check("#310: straight after, the Home Assistant command works", ha_command_works(), "");
    free(flag);
    free(resp);
    free(bundle);

    /* The same, through the form route: DeviceList.json alone. */
    {
        size_t enc_size = 0;
        char *enc = form_encode("devices", DEVICES_HA, &enc_size);
        make_target_hub("20263244");
        set_uptime_ready();
        engine_load("all");
        status = request("POST", "/import", "application/x-www-form-urlencoded", enc, enc_size, &resp);
        flag = slurp(RESOURCE_RELOAD_FLAG);
        check("#310: a DeviceList.json import asks for the whole load too", status == 200 && flag && strstr(flag, "all"), flag);
        check("#310: and says which protocols its devices need that this hub lacks",
            strstr(body_of(resp), HA_PROTO_ID) && strstr(body_of(resp), "ProtocolList"), body_of(resp));
        free(flag);
        free(resp);
        free(enc);
    }
    /* JSON route, DeviceList.json alone, when the protocol is there: no warning. */
    make_target_hub("20263244");
    put(PROTOCOL_LIST, PROTOCOLS_HA);
    set_uptime_ready();
    status = post_raw("?target=devices", DEVICES_HA, &resp);
    check("#310: with its protocol present, no warning", status == 200 && !json_has(resp, "not on this hub"), resp ? body_of(resp) : "");
    free(resp);
}

static void test_raw_route_guards(void) {
    char *resp;
    int status;
    make_target_hub("20263244");
    set_uptime_ready();
    status = request("POST", "/api/import?target=bundle", "application/x-www-form-urlencoded", "x=1", 3, &resp);
    check("raw route: a non-JSON content type is refused (403)", status == 403, "");
    free(resp);
    status = post_raw("?target=wifi", "network={ ssid=\"x\" }", &resp);
    check("raw route: wifi goes through the form route (400)", status == 400, "");
    free(resp);
    status = post_raw("?target=bundle", "{\"nope\":1}", &resp);
    check("raw route: not a bundle (400, old message style)", status == 400 && json_has(resp, "v1, v2 or v3"), resp ? body_of(resp) : "");
    free(resp);
    /* One restore at a time: while the lock is held the body is not read. */
    {
        int fd = import_lock_take();
        status = post_raw("?target=bundle", "{}", &resp);
        check("raw route: a second restore while one runs gets 503 busy", status == 503 && json_has(resp, "busy"), resp ? body_of(resp) : "");
        free(resp);
        close(fd);
        status = post_raw("?target=bundle", "{\"nope\":1}", &resp);
        check("raw route: the lock is free again afterwards", status == 400, "");
        free(resp);
    }
}

int main(int argc, char **argv) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s' && mkdir -p '%s'", TEST_DIR, TEST_DIR);
    system(cmd);
    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && strcmp(argv[1], "export-json-round-trip") == 0) {
        char *bundle;
        make_source_hub("15390924");
        put(DEVICE_LIST, "{\n  \"DevicesWithFeatures\": [],\n"
            "  \"SourceUrl\": \"https:\\/\\/example.invalid\\/devices\"\n}\n");
        put(FUNCTION_LIST, "{ \"FunctionMaps\": [ { \"Id-\": 1, \"Path\": \"functions\\/list\" } ] }\n");
        put(PROTOCOL_LIST, "{\n  \"Protocols\": [ { \"Id-\": 2, \"Name\": \"Toshiba 32 Bit\" } ]\n}");
        put(ACTIVITY_RESTRICTIONS,
            "{\"version\":1,\"activities\":{\"5\":[{\"days\":[\"sat\",\"sun\"],\"start\":\"06:00\",\"end\":\"09:00\"}]}}");
        bundle = export_bundle();
        if (!bundle) return 1;
        put(TEST_DIR "/round-trip-export.json", bundle);
        free(bundle);
        return 0;
    }
    if (argc == 3 && strcmp(argv[1], "restore-json-round-trip") == 0) {
        char *bundle, *resp;
        int status;
        make_target_hub("15390924");
        set_uptime_ready();
        bundle = slurp(argv[2]);
        if (!bundle) return 2;
        status = post_raw("?target=bundle", bundle, &resp);
        if (status != 200) fprintf(stderr, "restore returned %d: %s\n", status, body_of(resp));
        free(resp);
        free(bundle);
        return status == 200 ? 0 : 1;
    }
    test_raw_route_guards();
    test_raw_path_and_size();
    test_memory();
    test_full_backup_contents();
    test_signin_gate();
    test_same_hub_round_trip();
    test_other_hub_round_trip();
    test_same_hub_only_settings();
    test_old_bundles();
    test_devices_only_issue_310();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
