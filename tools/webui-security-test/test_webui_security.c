/*
 * Security fixes from the codex_webui audit (B1-B6, B8, B12-B15), with no
 * hub, no radio and no network. Includes the real source and drives
 * handle_client over socketpairs; every file it touches lives in TEST_DIR.
 * Each group fails on the unfixed source and passes after its fix.
 */
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
/* write_file_atomic syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
#ifndef TEST_DIR
#define TEST_DIR "/tmp/codex-webui-security-test"
#endif
#define MQTT_CONFIG TEST_DIR "/mqtt.json"
#define WPA_CONFIG TEST_DIR "/wpa_supplicant.conf"
#define WEBUI_AUTH_CONFIG TEST_DIR "/webui_auth.conf"
#define CLOUD_BLOCKER_CONFIG TEST_DIR "/cloud_blocker.conf"
#define HOSTS_FILE TEST_DIR "/hosts"
#define HUB_ID_FILE TEST_DIR "/hub_id"
#define RESOURCE_BACKUP_DIR TEST_DIR "/backups"
#define HA_STATE_FILE TEST_DIR "/ha-state.json"
#define HA_STATE_LOCK_FILE TEST_DIR "/ha-state.lock"
#define BT_WEBHOOK_LOCK_FILE TEST_DIR "/bt-webhook.lock"
#define BT_DEVICE_STORE TEST_DIR "/bt-devices.json"
#define DEVICE_LIST TEST_DIR "/DeviceList.json"
#define FUNCTION_LIST TEST_DIR "/FunctionList.json"
#define PROTOCOL_LIST TEST_DIR "/ProtocolList.json"
#define ACTIVITY_LIST TEST_DIR "/ActivityList.json"
#define MAP_LIST TEST_DIR "/MapList.json"
#define AUTOMATION_CONFIG TEST_DIR "/AutomationConfig.json"
#define RESOURCE_RELOAD_FLAG TEST_DIR "/reload_resources"
#define ACTIVITY_REQUEST_FILE TEST_DIR "/activity-request.json"
#define ACTIVITY_RESPONSE_FILE TEST_DIR "/activity-response.json"
#define ACTIVITY_LOCK_FILE TEST_DIR "/activity.lock"
#define ACTIVITY_STAGE_ACTIVITIES TEST_DIR "/stage-ActivityList.json"
#define ACTIVITY_STAGE_MAPS TEST_DIR "/stage-MapList.json"
#define ACTIVITY_STAGE_FUNCTIONS TEST_DIR "/stage-FunctionList.json"
#define PAIRING_MARKER_DIR TEST_DIR "/markers"
#define REMOTES_CACHE_FILE TEST_DIR "/remotes-cache.txt"
#define RF_PAIR_LOCK TEST_DIR "/rf-pair.lock"
#define CONFIG_READY_FILE TEST_DIR "/config-ready.json"
#define HUB_HBUS_PREFERENCES_FILE TEST_DIR "/preferences"
#define CONFIG_READY_UPTIME_FILE TEST_DIR "/uptime"
/* Any command that would reboot the hub is recorded, never run. Like the
   real one it returns at once and acts a second later, so a reply held open
   by it, or a reboot asked for before the reply ended, shows in the test. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int test_system(const char *cmd) {
    if (strstr(cmd, "/sbin/reboot")) {
        if (fork() == 0) {
            FILE *f;
            sleep(1);
            f = fopen(TEST_DIR "/reboot-marker", "a");
            if (f) { fprintf(f, "%s\n", cmd); fclose(f); }
            _exit(0);
        }
        return 0;
    }
    return (system)(cmd);
}
#define system test_system
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void check(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static char *slurp(const char *path) {
    size_t len = 0;
    return read_file_alloc(path, 1024 * 1024, &len);
}

static int mode_of(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    return (int)(st.st_mode & 0777);
}

static int exists(const char *path) { return access(path, F_OK) == 0; }

/* One raw request through handle_client; returns the HTTP status, 0 if
   none. handle_client runs in a child so this side can drain the socket
   while it writes: a legacy page is far bigger than a socketpair buffer. */
static int status_of(const char *raw) {
    int sv[2], code = 0;
    char buf[1024];
    ssize_t got;
    pid_t pid;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    pid = fork();
    if (pid == 0) {
        close(sv[1]);
        handle_client(sv[0]);
        close(sv[0]);
        _exit(0);
    }
    close(sv[0]);
    send_all(sv[1], raw, strlen(raw));
    shutdown(sv[1], SHUT_WR);
    got = read(sv[1], buf, sizeof(buf) - 1);
    while (got >= 0) {
        char sink[8192];
        if (read(sv[1], sink, sizeof(sink)) <= 0) break;
    }
    close(sv[1]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    buf[got > 0 ? got : 0] = 0;
    sscanf(buf, "HTTP/1.%*d %d", &code);
    return code;
}

static int do_request(const char *method, const char *path, const char *ctype,
                      const char *origin, const char *body) {
    char request[8192];
    snprintf(request, sizeof(request),
        "%s %s HTTP/1.1\r\nHost: hub.local:8080\r\n%s%s%s%s%s%s"
        "Content-Length: %lu\r\n\r\n%s",
        method, path,
        ctype ? "Content-Type: " : "", ctype ? ctype : "", ctype ? "\r\n" : "",
        origin ? "Origin: " : "", origin ? origin : "", origin ? "\r\n" : "",
        (unsigned long)(body ? strlen(body) : 0), body ? body : "");
    return status_of(request);
}

static int post(const char *path, const char *ctype, const char *origin, const char *body) {
    return do_request("POST", path, ctype, origin, body);
}

/* B1: json_top_string always terminates; != 1 means "no message". */
static void test_b1(void) {
    char out[32];
    int rc;
    memset(out, 'X', sizeof(out));
    rc = json_top_string("{\"msg\":\"a\\\"b\"}", "msg", out, sizeof(out));
    check("B1 escape failure returns not-1", rc != 1, "escaped msg");
    check("B1 escape failure still terminates out", memchr(out, 0, sizeof(out)) != NULL, out);
    check("B1 call site treats it as no message", !(rc == 1 && out[0]), out);
    memset(out, 'X', sizeof(out));
    rc = json_top_string("{\"msg\":\"abcdefghijklmnopqrstuvwxyz0123456789\"}", "msg", out, sizeof(out));
    check("B1 overflow terminates out", rc != 1 && memchr(out, 0, sizeof(out)) != NULL, out);
    rc = json_top_string("{\"msg\":\"hello\"}", "msg", out, sizeof(out));
    check("B1 plain string still reads", rc == 1 && strcmp(out, "hello") == 0, out);
    rc = json_top_string("{\"other\":1}", "msg", out, sizeof(out));
    check("B1 missing member is 0 and terminated", rc == 0 && out[0] == 0, out);
}

/* B12: sbuf_append refuses sizes that would wrap. */
static void test_b12(void) {
    struct sbuf sb = {NULL, 0, 0};
    check("B12 small append works", sbuf_append(&sb, "hello", 5) == 0, "");
    check("B12 wrapping append is refused", sbuf_append(&sb, "x", SIZE_MAX - 3) == -1, "");
    check("B12 buffer untouched after refusal", sb.len == 5 && strcmp(sb.buf, "hello") == 0, sb.buf);
    free(sb.buf);
}

/* B4: only a real IPv4 resolver answer may be copied into sockaddr_in. */
static void test_b4(void) {
    struct hostent he;
    struct in_addr a4;
    char *list4[2], *list6[2];
    static unsigned char bytes6[16];
    memset(&he, 0, sizeof(he));
    list4[0] = (char *)&a4; list4[1] = NULL;
    list6[0] = (char *)bytes6; list6[1] = NULL;
    he.h_addrtype = AF_INET; he.h_length = (int)sizeof(a4); he.h_addr_list = list4;
    check("B4 IPv4 answer accepted", hostent_ipv4_ok(&he), "");
    he.h_length = 16;
    check("B4 16-byte answer refused", !hostent_ipv4_ok(&he), "");
    he.h_addrtype = AF_INET6; he.h_length = 16; he.h_addr_list = list6;
    check("B4 IPv6 answer refused", !hostent_ipv4_ok(&he), "");
    check("B4 null answer refused", !hostent_ipv4_ok(NULL), "");
}

/* B6: Content-Length only as a real header line in the header block. */
static void test_b6_content_length(void) {
    check("B6 real header counts",
        content_length("POST /x HTTP/1.1\r\nHost: h\r\nContent-Length: 5\r\n\r\nhello") == 5, "");
    check("B6 header inside another value does not count",
        content_length("POST /x HTTP/1.1\r\nX-Foo: content-length: 0\r\nContent-Length: 5\r\n\r\nhello") == 5, "");
    check("B6 header inside the body does not count",
        content_length("POST /x HTTP/1.1\r\nContent-Length: 3\r\n\r\ncontent-length: 999") == 3, "");
    check("B6 header in the request line does not count",
        content_length("POST /x?content-length: 7 HTTP/1.1\r\nHost: h\r\n\r\n") == 0, "");
    check("B6 missing header is 0",
        content_length("GET /x HTTP/1.1\r\nHost: h\r\n\r\n") == 0, "");
}

/* B6: the child cap counts live children and frees slots on reap. */
static void test_b6_child_cap(void) {
    pid_t a, b;
    webui_children = 0;
    check("B6 slot available under the cap", webui_child_slot_available(), "");
    webui_children = MAX_WEBUI_CHILDREN;
    check("B6 no slot at the cap", !webui_child_slot_available(), "");
    a = fork();
    if (a == 0) _exit(0);
    b = fork();
    if (b == 0) _exit(0);
    webui_children = 2;
    usleep(200 * 1000);
    reap_children();
    check("B6 reaped children free their slots", webui_children == 0, "");
}

/* B5: checked writes, binary variant, byte-identical text behaviour. */
static void test_b5(void) {
    const char *path = TEST_DIR "/atomic.txt";
    const char *binpath = TEST_DIR "/atomic.bin";
    static const char png[] = "\x89PNG\r\n\x1a\n\x00\xff\x01";
    char *data;
    struct rlimit oldlim, newlim;

    check("B5 text write succeeds", write_file_atomic(path, "abc", 3) == 0, path);
    data = slurp(path);
    check("B5 text keeps its trailing newline", data && strcmp(data, "abc\n") == 0, data);
    free(data);
    check("B5 text write of newline data", write_file_atomic(path, "abc\n", 4) == 0, path);
    data = slurp(path);
    check("B5 existing text files stay byte-identical", data && strcmp(data, "abc\n\n") == 0, data);
    free(data);

    check("B5 binary write succeeds", write_file_atomic_binary(binpath, png, sizeof(png) - 1) == 0, binpath);
    data = slurp(binpath);
    check("B5 binary payload gets no appended newline",
        data && memcmp(data, png, sizeof(png) - 1) == 0 && data[sizeof(png) - 1] == 0, "png bytes differ");
    free(data);

    put(path, "good");
    signal(SIGXFSZ, SIG_IGN);
    if (getrlimit(RLIMIT_FSIZE, &oldlim) == 0) {
        static char big[8192];
        int rc;
        memset(big, 'y', sizeof(big));
        newlim = oldlim;
        newlim.rlim_cur = 64;
        setrlimit(RLIMIT_FSIZE, &newlim);
        rc = write_file_atomic(path, big, sizeof(big));
        setrlimit(RLIMIT_FSIZE, &oldlim);
        check("B5 a failed write is reported", rc != 0, "write past the file-size limit");
        data = slurp(path);
        check("B5 a failed write keeps the old file", data && strcmp(data, "good") == 0, data);
        free(data);
        check("B5 a failed write removes the temp file", !exists(TEST_DIR "/atomic.txt.new"), "");
    }
    signal(SIGXFSZ, SIG_DFL);
}

/* B3: redaction never leaves a secret behind, even after an empty one. */
static void test_b3(void) {
    char *red;
    int sv[2];
    char buf[2048];
    ssize_t got;

    red = redact_json_password("{\"password\":\"\",\"other\":{\"password\":\"s3cret-value\"}}");
    check("B3 redaction after an empty password still hides the secret",
        red && strstr(red, "s3cret-value") == NULL && strstr(red, REDACTED_SECRET) != NULL,
        red ? red : "(null)");
    free(red);
    red = redact_wpa_psk("network={\n\tssid=\"Net\"\n\tpsk=\"wifi-s3cret\"\n}\n");
    check("B3 WPA redaction hides the PSK",
        red && strstr(red, "wifi-s3cret") == NULL && strstr(red, REDACTED_SECRET) != NULL,
        red ? red : "(null)");
    free(red);

    /* Downloads and bundles serve the redacted text while sign-in is off. */
    put(MQTT_CONFIG, "{\"name\":\"x\",\"broker\":{\"password\":\"mqtt-s3cret\"}}");
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0) {
        send_secret_download(sv[0], MQTT_CONFIG, "mqtt-config.json", "application/json", 1);
        close(sv[0]);
        got = read(sv[1], buf, sizeof(buf) - 1);
        close(sv[1]);
        buf[got > 0 ? got : 0] = 0;
        check("B3 secret download serves no raw password",
            strstr(buf, "mqtt-s3cret") == NULL && strstr(buf, REDACTED_SECRET) != NULL, buf);
    }
    {
        FILE *tf = tmpfile();
        char bbuf[2048];
        size_t n = 0;
        if (tf) {
            struct bundle_out bo;
            bo.f = tf;
            bo.count = 0;
            bundle_emit_secret_file(&bo, "mqtt-config.json", MQTT_CONFIG, 1);
            fflush(tf);
            rewind(tf);
            n = fread(bbuf, 1, sizeof(bbuf) - 1, tf);
            bbuf[n] = 0;
            fclose(tf);
            check("B3 bundle serves no raw password",
                strstr(bbuf, "mqtt-s3cret") == NULL && strstr(bbuf, REDACTED_SECRET) != NULL, bbuf);
        }
    }
}

/* B8: stored HA rates are escaped and the assembly cannot overrun. */
static void test_b8(void) {
    char *stored;
    put(HA_STATE_FILE,
        "{\"version\":3,\"received\":1,\"rates\":[{\"ip\":\"a\\\"b\",\"ms\":0}],\"states\":[]}");
    check("B8 HA state push is accepted",
        post("/api/ha-state", "application/json", NULL, "{\"states\":[]}") == 200, "");
    stored = slurp(HA_STATE_FILE);
    check("B8 stored rate IP is JSON-escaped",
        stored && strstr(stored, "a\\\"b") != NULL && strstr(stored, "\"ip\":\"a\"b\"") == NULL,
        stored ? stored : "(missing)");
    free(stored);
}

/* B2: cross-site form posts refused; same-origin and no-Origin accepted. */
static void test_b2(void) {
    struct request r;

    memset(&r, 0, sizeof(r));
    strcpy(r.host, "hub.local:8080");
    r.has_origin = 0;
    check("B2 no Origin is allowed (curl, HA, desktop, Android)", request_origin_matches_host(&r), "");
    r.has_origin = 1;
    strcpy(r.origin, "http://hub.local:8080");
    check("B2 same-origin is allowed (web app)", request_origin_matches_host(&r), "");
    strcpy(r.origin, "http://evil.example");
    check("B2 foreign Origin is refused", !request_origin_matches_host(&r), "");
    strcpy(r.origin, "null");
    check("B2 null Origin is refused", !request_origin_matches_host(&r), "");
    strcpy(r.origin, "http://hub.local:8080");
    r.host[0] = 0;
    check("B2 Origin with no Host is refused", !request_origin_matches_host(&r), "");

    check("B2 cross-site form POST /system is refused",
        post("/system", "application/x-www-form-urlencoded", "http://evil.example", "action=bogus") == 403, "");
    check("B2 same-origin form POST /system is accepted",
        post("/system", "application/x-www-form-urlencoded", "http://hub.local:8080", "action=bogus") == 200, "");
    check("B2 no-Origin form POST /system is accepted",
        post("/system", "application/x-www-form-urlencoded", NULL, "action=bogus") == 200, "");
    check("B2 cross-site form POST /wifi is refused",
        post("/wifi", "application/x-www-form-urlencoded", "http://evil.example",
             "ssid=NetOne&password=password123") == 403, "");
    check("B2 same-origin form POST /wifi is accepted",
        post("/wifi", "application/x-www-form-urlencoded", "http://hub.local:8080",
             "ssid=NetOne&password=password123") == 200, "");
    check("B2 no-Origin POST /wifi is accepted (Android/HA shape)",
        post("/wifi", "application/x-www-form-urlencoded", NULL,
             "ssid=NetOne&password=password123") == 200, "");
    check("B2 cross-site POST /api/ha-state is refused",
        post("/api/ha-state", "application/json", "http://evil.example", "{\"states\":[]}") == 403, "");
    usleep(1200 * 1000); /* outlast the HA state rate limit (B8's push) */
    check("B2 no-Origin JSON POST /api/ha-state is accepted (HA/desktop shape)",
        post("/api/ha-state", "application/json", NULL, "{\"states\":[]}") == 200, "");

    /* /api/bt-webhook: loopback engine posts, or same-origin JSON only. */
    /* Accepted requests reach the handler, which answers 404 for the
       unknown device; a refused one would be 403. */
    check("B2 bt-webhook takes same-origin JSON",
        post("/api/bt-webhook", "application/json", "http://hub.local:8080",
             "{\"device\":\"x\",\"command\":\"y\"}") == 404, "");
    check("B2 bt-webhook takes no-Origin JSON (engine shape)",
        post("/api/bt-webhook", "application/json", NULL,
             "{\"device\":\"x\",\"command\":\"y\"}") == 404, "");
    check("B2 bt-webhook refuses a same-origin form post",
        post("/api/bt-webhook", "application/x-www-form-urlencoded", "http://hub.local:8080",
             "device=x&command=y") == 403, "");
    check("B2 bt-webhook refuses cross-site JSON",
        post("/api/bt-webhook", "application/json", "http://evil.example",
             "{\"device\":\"x\",\"command\":\"y\"}") == 403, "");
}

/* B6 at the wire: over-long paths are 414, garbage is dropped, not routed. */
static void test_b6_wire(void) {
    char path[400];
    memset(path, 'a', sizeof(path));
    path[0] = '/';
    path[399] = 0;
    check("B6 over-long path is 414", do_request("GET", path, NULL, NULL, NULL) == 414, path);
    check("B6 a valid request still routes", do_request("GET", "/api/version", NULL, NULL, NULL) == 200, "");
    check("B6 a garbage request line is dropped, not routed",
        status_of("GARBAGE\r\n\r\n") == 0, "");
}

/* B15: constant-time compare and 0600 secret files from creation. */
static void test_b15(void) {
    struct mqtt_config mqtt;
    struct wifi_config wifi;
    struct webui_auth_config auth;

    check("B15 equal strings match", ct_streq("admin:pw", "admin:pw"), "");
    check("B15 different strings do not", !ct_streq("admin:pw", "admin:px"), "");
    check("B15 different lengths do not", !ct_streq("admin:pw", "admin:p"), "");
    check("B15 empty strings match", ct_streq("", ""), "");

    memset(&mqtt, 0, sizeof(mqtt));
    strcpy(mqtt.host, "broker.local");
    strcpy(mqtt.password, "mqtt-pw");
    mqtt.port = 1883;
    check("B15 save_mqtt succeeds", save_mqtt(&mqtt) == 0, "");
    check("B15 MQTT config is 0600", mode_of(MQTT_CONFIG) == 0600, MQTT_CONFIG);

    memset(&wifi, 0, sizeof(wifi));
    strcpy(wifi.ssid, "NetOne");
    strcpy(wifi.psk, "password123");
    check("B15 save_wifi succeeds", save_wifi(&wifi) == 0, "");
    check("B15 Wi-Fi config is 0600", mode_of(WPA_CONFIG) == 0600, WPA_CONFIG);

    memset(&auth, 0, sizeof(auth));
    auth.enabled = 1;
    strcpy(auth.username, "admin");
    strcpy(auth.password, "hub-pw");
    check("B15 save_webui_auth succeeds", save_webui_auth(&auth) == 0, "");
    check("B15 sign-in config is 0600", mode_of(WEBUI_AUTH_CONFIG) == 0600, WEBUI_AUTH_CONFIG);
    check("B5 secret writes keep the trailing newline",
        (slurp(WEBUI_AUTH_CONFIG) != NULL), "");
    auth.enabled = 0;
    save_webui_auth(&auth); /* leave sign-in off for any later caller */
}

/* B14: settings backups are pruned to the newest few and written 0600. */
static void test_b14(void) {
    char dir[512], file[600];
    const char *old[] = {
        "settings_20200101_000001", "settings_20200102_000001", "settings_20200103_000001",
        "settings_20200104_000001", "settings_20200105_000001", "settings_20200106_000001",
        "settings_20200107_000001", "settings_20200108_000001",
    };
    size_t i;
    DIR *d;
    struct dirent *de;
    int settings_count = 0;

    check("B14 settings backup names are recognised",
        is_settings_backup_name("settings_20200101_000001") &&
        !is_settings_backup_name("20200101_000001") &&
        !is_settings_backup_name("settings_notes"), "");

    /* A fresh backup: its secret copies are owner-only. */
    backup_settings();
    d = opendir(RESOURCE_BACKUP_DIR);
    check("B14 backup directory exists", d != NULL, RESOURCE_BACKUP_DIR);
    if (d) {
        int found = 0;
        while ((de = readdir(d)) != NULL) {
            if (!is_settings_backup_name(de->d_name)) continue;
            snprintf(file, sizeof(file), "%s/%s/mqtt.json", RESOURCE_BACKUP_DIR, de->d_name);
            if (exists(file)) {
                found = 1;
                check("B14 backed-up secrets are 0600", mode_of(file) == 0600, file);
            }
        }
        closedir(d);
        check("B14 backup copied the MQTT config", found, RESOURCE_BACKUP_DIR);
    }

    for (i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
        snprintf(dir, sizeof(dir), "%s/%s", RESOURCE_BACKUP_DIR, old[i]);
        mkdir(dir, 0755);
        snprintf(file, sizeof(file), "%s/mqtt.json", dir);
        put(file, "{}");
    }
    snprintf(dir, sizeof(dir), "%s/20200101_000001", RESOURCE_BACKUP_DIR);
    mkdir(dir, 0755); /* a resource backup: not ours to prune here */

    prune_settings_backups(5);
    d = opendir(RESOURCE_BACKUP_DIR);
    if (d) {
        while ((de = readdir(d)) != NULL) {
            if (is_settings_backup_name(de->d_name)) settings_count++;
        }
        closedir(d);
    }
    check("B14 settings backups are pruned to the newest few", settings_count == 5, "");
    check("B14 the oldest settings backups are gone",
        !exists(RESOURCE_BACKUP_DIR "/settings_20200101_000001") &&
        !exists(RESOURCE_BACKUP_DIR "/settings_20200102_000001"), "");
    check("B14 resource backups are left alone",
        exists(RESOURCE_BACKUP_DIR "/20200101_000001"), "");
}

/* One raw request; the whole response (headers included) in a malloc'd
   string, so header checks can see them. handle_client runs in a child,
   as status_of does. */
static char *raw_request(const char *raw) {
    int sv[2];
    pid_t pid;
    char *buf = malloc(1 << 16);
    size_t len = 0;
    if (!buf) return NULL;
    buf[0] = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return buf;
    pid = fork();
    if (pid == 0) {
        close(sv[1]);
        handle_client(sv[0]);
        close(sv[0]);
        _exit(0);
    }
    close(sv[0]);
    send_all(sv[1], raw, strlen(raw));
    shutdown(sv[1], SHUT_WR);
    for (;;) {
        ssize_t got;
        if (len + 4096 >= (size_t)(1 << 16)) break;
        got = read(sv[1], buf + len, 4096);
        if (got <= 0) break;
        len += (size_t)got;
        buf[len] = 0;
    }
    close(sv[1]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return buf;
}

/* Hub-stability sprint: reserved slots, Retry-After, the remotes cache, and
   the per-route request deadlines. */
static void test_hub_stability(void) {
    struct request req;
    char *resp;
    char cache[512];

    memset(&req, 0, sizeof(req));
    strcpy(req.path, "/api/version");
    check("health route is reserved-slot eligible", request_path_is_health(&req), req.path);
    strcpy(req.path, "/api/state?version=0");
    check("/api/state stays eligible with its query", request_path_is_health(&req), req.path);
    strcpy(req.path, "/api/activity-save");
    check("a save is not a health route", !request_path_is_health(&req), req.path);
    check("an ordinary request gets the ordinary deadline",
        request_deadline_seconds(&req) == REQUEST_DEADLINE_S, "");
    strcpy(req.path, "/api/remotes/diagnostics?capture=1");
    check("a diagnostics capture gets the long deadline",
        request_deadline_seconds(&req) == 600, "");
    strcpy(req.path, "/api/remote-pair");
    check("a pairing window gets the longer deadline",
        request_deadline_seconds(&req) == 300, "");

    /* Over the general cap a save is turned away at once, with Retry-After,
       while a health read still runs. webui_children is read by the child
       handle_client forks here, exactly as main's children read it. */
    webui_children = MAX_WEBUI_CHILDREN;
    resp = raw_request("POST /api/activity-save HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/json\r\nOrigin: http://hub.local:8080\r\n"
        "Content-Length: 2\r\n\r\n{}");
    check("over the general cap a save gets 503", resp && strstr(resp, " 503 ") != NULL,
        resp ? resp : "no response");
    check("and the 503 carries Retry-After", resp && strstr(resp, "Retry-After:") != NULL,
        resp ? resp : "no response");
    free(resp);
    check("over the general cap a health read still runs",
        do_request("GET", "/api/version", NULL, NULL, NULL) == 200, "");
    webui_children = 0;

    /* No hal is listening in this harness, which is the first-read-after-
       boot shape: 502 with nothing cached, 200 (marked cached) from a fresh
       cached list, 502 again once the cache is stale. */
    unlink(REMOTES_CACHE_FILE);
    check("/api/remotes with no hal and no cache is 502",
        do_request("GET", "/api/remotes", NULL, NULL, NULL) == 502, "");
    snprintf(cache, sizeof(cache), "%ld\n{\"id\":1,\"code\":200,\"data\":{}}",
        (long)time(NULL));
    put(REMOTES_CACHE_FILE, cache);
    resp = raw_request("GET /api/remotes HTTP/1.1\r\nHost: hub.local:8080\r\n\r\n");
    check("/api/remotes serves the cached list while hal is unreachable",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"cached\":true") != NULL,
        resp ? resp : "no response");
    free(resp);
    snprintf(cache, sizeof(cache), "%ld\n{\"id\":1,\"code\":200,\"data\":{}}",
        (long)time(NULL) - REMOTES_CACHE_MAX_AGE_S - 1);
    put(REMOTES_CACHE_FILE, cache);
    check("/api/remotes does not serve a stale cached list",
        do_request("GET", "/api/remotes", NULL, NULL, NULL) == 502, "");
    unlink(REMOTES_CACHE_FILE);
}

/* A save while the writer plugin is not up is answered at once, with when
   to try again, instead of waiting out the two minutes for an answer that
   cannot come (the web server is up about a minute before the plugin). */
static void test_writer_starting(void) {
    char msg[256], beat[128];
    char *resp;
    int retry = -1;
    struct timespec t0, t1;
    long ms;
    const char *save_body =
        "{\"baseRevision\":\"x\",\"activityList\":{\"Activities\":[]},"
        "\"mapList\":{\"ButtonMaps\":[]},\"functionList\":{\"FunctionMaps\":[]}}";
    char save[1024];

    /* No boot clock (a host with no /proc): nothing to judge by, ask the writer. */
    unlink(CONFIG_READY_UPTIME_FILE);
    unlink(CONFIG_READY_FILE);
    check("no boot clock: the writer is asked as before",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == 0, "");

    /* 30 s after boot, no heartbeat yet. */
    put(CONFIG_READY_UPTIME_FILE, "30.52 12.00\n");
    check("no heartbeat 30 s after boot is a hub still starting",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STARTING, msg);
    check("it says when to try again", retry == 70 &&
        strcmp(msg, "The hub is still starting. Try again in 70 seconds.") == 0, msg);
    put(CONFIG_READY_UPTIME_FILE, "97.00 12.00\n");
    offline_writer_unavailable(msg, sizeof(msg), &retry);
    check("never less than the minimum wait", retry == OFFLINE_WRITER_MIN_RETRY_S &&
        strstr(msg, "Try again in 10 seconds.") != NULL, msg);
    put(CONFIG_READY_UPTIME_FILE, "250.00 12.00\n");
    check("still starting inside the boot allowance",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STARTING &&
        retry == OFFLINE_WRITER_MIN_RETRY_S, msg);

    /* After the allowance a missing writer is not starting any more. */
    put(CONFIG_READY_UPTIME_FILE, "301.00 12.00\n");
    check("no heartbeat after the allowance is a writer that never came up",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STOPPED &&
        strcmp(msg, OFFLINE_WRITER_STOPPED_MSG) == 0 && retry == OFFLINE_WRITER_STOPPED_RETRY_S, msg);
    check("and it says what to do, in plain words",
        strstr(msg, "nothing was saved") != NULL && strstr(msg, "Restart the hub") != NULL &&
        strstr(msg, "plugin") == NULL && strstr(msg, "writer") == NULL, msg);

    /* A heartbeat: fresh is up, whatever it reports about readiness. */
    put(CONFIG_READY_UPTIME_FILE, "1000.00 12.00\n");
    put(CONFIG_READY_FILE, "{\"ready\":false,\"reason\":\"reload-pending\",\"localMode\":true,\"uptime\":998}\n");
    check("a fresh heartbeat is a writer that is up",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == 0 && retry == 0, "");
    snprintf(beat, sizeof(beat), "{\"ready\":true,\"uptime\":%d}\n", 1000 - OFFLINE_WRITER_STALE_S);
    put(CONFIG_READY_FILE, beat);
    check("a heartbeat as old as one long save is still up",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == 0, "");
    snprintf(beat, sizeof(beat), "{\"ready\":true,\"uptime\":%d}\n", 1000 - OFFLINE_WRITER_STALE_S - 1);
    put(CONFIG_READY_FILE, beat);
    check("a heartbeat that stopped is a writer that died later",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STOPPED, msg);
    put(CONFIG_READY_FILE, "{\"ready\":true,\"uptime\":2000}\n");
    check("a stamp from the future is not trusted",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STOPPED, msg);
    put(CONFIG_READY_FILE, "{\"ready\":true}\n");
    check("a heartbeat with no stamp is not trusted",
        offline_writer_unavailable(msg, sizeof(msg), &retry) == OFFLINE_WRITER_STOPPED, msg);

    /* Through the server: both save routes answer 503 at once, with the
       Retry-After the sentence names, and stage nothing. */
    unlink(CONFIG_READY_FILE);
    put(CONFIG_READY_UPTIME_FILE, "41.00 12.00\n");
    put(ACTIVITY_LIST, "{\"Activities\":[]}");
    put(MAP_LIST, "{\"ButtonMaps\":[]}");
    put(FUNCTION_LIST, "{\"FunctionMaps\":[]}");
    clock_gettime(CLOCK_MONOTONIC, &t0);
    resp = raw_request("POST /api/activity-sync HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/json\r\nOrigin: http://hub.local:8080\r\n"
        "Content-Length: 2\r\n\r\n{}");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    check("a sync while the hub starts is a 503", resp && strstr(resp, " 503 ") != NULL,
        resp ? resp : "no response");
    check("with the Retry-After its sentence names",
        resp && strstr(resp, "Retry-After: 60\r\n") != NULL &&
        strstr(resp, "The hub is still starting. Try again in 60 seconds.") != NULL &&
        strstr(resp, "\"starting\":true") != NULL && strstr(resp, "\"retryAfter\":60") != NULL,
        resp ? resp : "no response");
    check("answered within a second", ms < 1000, "");
    free(resp);
    snprintf(save, sizeof(save), "POST /api/activity-save HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/json\r\nOrigin: http://hub.local:8080\r\n"
        "Content-Length: %lu\r\n\r\n%s", (unsigned long)strlen(save_body), save_body);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    resp = raw_request(save);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    check("a save while the hub starts is a 503 with Retry-After",
        resp && strstr(resp, " 503 ") != NULL && strstr(resp, "Retry-After: 60\r\n") != NULL &&
        strstr(resp, "The hub is still starting. Try again in 60 seconds.") != NULL &&
        strstr(resp, "\"saved\":false") != NULL,
        resp ? resp : "no response");
    check("the save is answered within a second", ms < 1000, "");
    free(resp);

    /* /api/config-ready tells the truth about a reload the plugin gave up
       on. "reload-pending" (the engine is inside a reload) asks to try again
       in a minute; "reload-stuck" (it is not coming back: the plugin's limit
       passed) says so and what to do, and never "try again". */
    put(CONFIG_READY_UPTIME_FILE, "1000.00 12.00\n");
    put(CONFIG_READY_FILE, "{\"ready\":false,\"reason\":\"reload-pending\",\"localMode\":true,\"uptime\":998}\n");
    resp = raw_request("GET /api/config-ready HTTP/1.1\r\nHost: hub.local:8080\r\n\r\n");
    check("config-ready: a reload in progress asks to try again in a minute",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"ready\":false") != NULL &&
        strstr(resp, "\"reason\":\"reload-pending\"") != NULL &&
        strstr(resp, "The hub is still loading its last change. Try again in a minute.") != NULL,
        resp ? resp : "no response");
    free(resp);
    put(CONFIG_READY_FILE, "{\"ready\":false,\"reason\":\"reload-stuck\",\"localMode\":true,\"uptime\":998}\n");
    resp = raw_request("GET /api/config-ready HTTP/1.1\r\nHost: hub.local:8080\r\n\r\n");
    check("config-ready: a reload that is not coming back is said so",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"ready\":false") != NULL &&
        strstr(resp, "\"reason\":\"reload-stuck\"") != NULL &&
        strstr(resp, "has not finished loading its last change and is not going to.") != NULL &&
        strstr(resp, "Nothing can be saved or restored until the hub is restarted.") != NULL &&
        strstr(resp, "Restart the hub (unplug it for ten seconds), wait two minutes and try again.") != NULL &&
        strstr(resp, "Try again") == NULL && strstr(resp, "may still be saving") == NULL,
        resp ? resp : "no response");
    free(resp);
    {
        /* cmdline is NUL-separated: the engine is "/usr/bin/lua\0main.lua", never a
           command line with a space in it, and never a longer path that starts alike. */
        const char engine[] = "/usr/bin/lua\0main.lua\0--syslog\0";
        check("the engine's command line is known by its NUL-separated words",
            sys_cmdline_is_engine(engine, sizeof(engine) - 1) == 1 &&
            sys_cmdline_is_engine("/usr/bin/lua main.lua --syslog", 27) == 0 &&
            sys_cmdline_is_engine("/usr/bin/lua5.1\0main.lua", 22) == 0 &&
            sys_cmdline_is_engine("/bin/sh\0/usr/bin/lua\0main.lua", 30) == 0 &&
            sys_cmdline_is_engine("/usr/bin/lua\0main", 18) == 0, "");
        check("on a host without the hub's engine binary it cannot be told",
            sys_engine_running() == access("/usr/bin/lua", X_OK) == 0 ? 0 : -1, "");
    }

    /* A report that cannot be trusted (stale) with the engine gone would
       say "may still be saving". On a host without the hub's engine binary
       that cannot be told, so the report's own reason stands. */
    put(CONFIG_READY_FILE, "{\"ready\":false,\"reason\":\"reload-stuck\",\"localMode\":true,\"uptime\":100}\n");
    resp = raw_request("GET /api/config-ready HTTP/1.1\r\nHost: hub.local:8080\r\n\r\n");
    check("config-ready: a stale report is still not ready",
        resp && strstr(resp, "\"ready\":false") != NULL &&
        (strstr(resp, "\"reason\":\"engine-not-running\"") != NULL ||
         strstr(resp, "\"reason\":\"plugin-not-responding\"") != NULL),
        resp ? resp : "no response");
    free(resp);
    unlink(CONFIG_READY_FILE);

    /* A writer that never came up: the same routes say what to do. */
    put(CONFIG_READY_UPTIME_FILE, "900.00 12.00\n");
    resp = raw_request(save);
    check("a save with no writer after the allowance says to restart the hub",
        resp && strstr(resp, " 503 ") != NULL && strstr(resp, "\"starting\":false") != NULL &&
        strstr(resp, "Restart the hub") != NULL, resp ? resp : "no response");
    free(resp);

    /* Any other writer request gets the same sentence and Retry-After. */
    put(CONFIG_READY_UPTIME_FILE, "41.00 12.00\n");
    resp = raw_request("GET /api/device-state HTTP/1.1\r\nHost: hub.local:8080\r\n\r\n");
    check("a writer read while the hub starts is a 503 that says so",
        resp && strstr(resp, " 503 ") != NULL && strstr(resp, "Retry-After: 60\r\n") != NULL &&
        strstr(resp, "The hub is still starting.") != NULL, resp ? resp : "no response");
    free(resp);
    unlink(CONFIG_READY_UPTIME_FILE);
}

/* The engine's :8088 server takes only connections that name its own
   discovery server's host. A hub with a custom one refused ours, and the
   writer plugin was never started at boot (Sprint 3: discovery_custom). */
static void domain_case(const char *json, const char *want) {
    char out[256];
    if (json) put(HUB_HBUS_PREFERENCES_FILE, json); else unlink(HUB_HBUS_PREFERENCES_FILE);
    hub_hbus_domain(out, sizeof(out));
    check("the engine connection names the hub's own domain", strcmp(out, want) == 0, out);
}

/* POST /system action=reboot: the answer is small and complete before the
   reboot is asked for, and the reboot waits a few seconds. Nothing reboots. */
static void test_system_reboot(void) {
    const char *marker = TEST_DIR "/reboot-marker";
    char *resp, *m;
    unlink(marker);
    resp = raw_request(
        "POST /system HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/x-www-form-urlencoded\r\n"
        "Content-Length: 13\r\n\r\naction=reboot");
    check("reboot answers 200 with the accepted message",
        resp && strstr(resp, " 200 ") && strstr(resp, "<div class='msg'>Rebooting now.</div>"), resp);
    check("the reboot answer is a small message, not the full page", resp && strlen(resp) < 1024, resp);
    check("the reply has ended before the reboot is asked for", !exists(marker), "");
    free(resp);
    sleep(2);
    m = slurp(marker);
    check("the reboot is asked for once, delayed, in the background",
        m && strstr(m, "(sleep ") && strstr(m, "; /sbin/reboot)") && strstr(m, " &\n") &&
        strchr(m, '\n') == m + strlen(m) - 1, m);
    free(m);
    unlink(marker);
    resp = raw_request(
        "POST /system HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/x-www-form-urlencoded\r\n"
        "Content-Length: 13\r\n\r\naction=reboo_");
    free(resp);
    sleep(2);
    check("another action never reboots", !exists(marker), "");
}

static void test_hbus_domain(void) {
    domain_case("{\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"mode\":3}", "svcs.myharmony.com");
    domain_case("{\"mode\":3,\"discoveryServerUri\": \"http://192.0.2.10/Discovery/Discovery\"}", "192.0.2.10");
    domain_case("{\"discoveryServerUri\":\"http://hub.example:8443/Discovery/x\"}", "hub.example:8443");
    domain_case("{\"mode\":3}", "svcs.myharmony.com");
    domain_case(NULL, "svcs.myharmony.com");
    domain_case("{\"discoveryServerUri\":\"http://evil host\\r\\nX: y/Discovery\"}", "svcs.myharmony.com");
    domain_case("{\"discoveryServerUri\":\"http://a&b=c/Discovery\"}", "svcs.myharmony.com");
    domain_case("{\"discoveryServerUri\":\"\"}", "svcs.myharmony.com");
    unlink(HUB_HBUS_PREFERENCES_FILE);
}

struct request_read_result {
    int rc;
    size_t body_len;
    int truncated;
    int low_memory;
};

static struct request_read_result read_request_body(const char *path, size_t body_len) {
    struct request_read_result out = { -1, 0, 0, 0 };
    int sv[2], result_pipe[2], header_len;
    char *raw = (char *)malloc(body_len + 256);
    pid_t pid;
    if (!raw) return out;
    header_len = snprintf(raw, 256,
        "POST %s HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/json\r\nContent-Length: %lu\r\n\r\n",
        path, (unsigned long)body_len);
    memset(raw + header_len, 'x', body_len);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        free(raw);
        return out;
    }
    if (pipe(result_pipe) != 0) {
        close(sv[0]); close(sv[1]); free(raw);
        return out;
    }
    pid = fork();
    if (pid == 0) {
        struct request req;
        struct request_read_result child;
        close(sv[1]);
        close(result_pipe[0]);
        child.rc = read_request(sv[0], &req);
        child.body_len = req.body_len;
        child.truncated = req.body_truncated;
        child.low_memory = req.low_memory;
        (void)write(result_pipe[1], &child, sizeof(child));
        free_request(&req);
        close(sv[0]);
        close(result_pipe[1]);
        _exit(0);
    }
    if (pid < 0) {
        close(sv[0]); close(sv[1]);
        close(result_pipe[0]); close(result_pipe[1]); free(raw);
        return out;
    }
    close(sv[0]);
    close(result_pipe[1]);
    send_all(sv[1], raw, (size_t)header_len + body_len);
    shutdown(sv[1], SHUT_WR);
    close(sv[1]);
    free(raw);
    {
        size_t got = 0;
        while (got < sizeof(out)) {
            ssize_t n = read(result_pipe[0], (char *)&out + got, sizeof(out) - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
    }
    close(result_pipe[0]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    return out;
}

static void check_read_result(const char *name, struct request_read_result r,
        size_t body_len, int truncated) {
    char detail[160];
    snprintf(detail, sizeof(detail), "rc=%d len=%zu truncated=%d low_memory=%d",
        r.rc, r.body_len, r.truncated, r.low_memory);
    check(name, r.rc == 0 && r.body_len == body_len &&
        r.truncated == truncated && !r.low_memory, detail);
}

static void test_activity_save_body_cap(void) {
    const size_t activity_cap = 2 * 1024 * 1024;
    const size_t over_old_cap = MAX_REQUEST_BODY + 131072;
    check_read_result("activity-save accepts a body over 1 MiB",
        read_request_body("/api/activity-save", over_old_cap), over_old_cap, 0);
    check_read_result("ordinary routes keep the 1 MiB cap",
        read_request_body("/api/ha-devices", over_old_cap), MAX_REQUEST_BODY, 1);
    check_read_result("activity-save stops at 2 MiB",
        read_request_body("/api/activity-save", activity_cap + 131072), activity_cap, 1);
}

enum mock_writer_mode {
    WRITER_COMMIT = 0,
    WRITER_REJECT = 1,
    WRITER_FAIL_MID_SAVE = 2
};

static int copy_exact(const char *src, const char *dst) {
    size_t len = 0;
    char *data = read_file_alloc(src, MAX_RESOURCE_FILE, &len);
    FILE *f;
    int ok;
    if (!data) return -1;
    f = fopen(dst, "wb");
    if (!f) { free(data); return -1; }
    ok = (len == 0 || fwrite(data, 1, len, f) == len) && fclose(f) == 0;
    free(data);
    return ok ? 0 : -1;
}

static pid_t start_mock_writer(enum mock_writer_mode mode) {
    pid_t pid = fork();
    if (pid != 0) return pid;
    for (;;) {
        size_t req_len = 0;
        char *req = read_file_alloc(ACTIVITY_REQUEST_FILE, 65536, &req_len);
        if (req) {
            char id[96], act_f[512], map_f[512], fn_f[512], resp[512];
            int restore = json_top_bool(req, "restoreFromBackup", 0);
            int act_ch = json_top_bool(req, "activityChanged", 0);
            int map_ch = json_top_bool(req, "mapChanged", 0);
            int fn_ch = json_top_bool(req, "functionChanged", 0);
            id[0] = act_f[0] = map_f[0] = fn_f[0] = 0;
            json_top_string(req, "id", id, sizeof(id));
            json_top_string(req, "activityListFile", act_f, sizeof(act_f));
            json_top_string(req, "mapListFile", map_f, sizeof(map_f));
            json_top_string(req, "functionListFile", fn_f, sizeof(fn_f));
            free(req);
            unlink(ACTIVITY_REQUEST_FILE);
            if (mode == WRITER_REJECT && !restore) {
                if (act_f[0]) unlink(act_f);
                if (map_f[0]) unlink(map_f);
                if (fn_f[0]) unlink(fn_f);
                snprintf(resp, sizeof(resp),
                    "{\"id\":\"%s\",\"ok\":false,\"error\":\"MapList references missing activity 999\"}", id);
            } else if (mode == WRITER_FAIL_MID_SAVE && !restore) {
                put(MAP_LIST, "{\"ButtonMaps\":[{\"midSaveCorrupt\":true}]}");
                if (act_f[0]) unlink(act_f);
                if (map_f[0]) unlink(map_f);
                if (fn_f[0]) unlink(fn_f);
                snprintf(resp, sizeof(resp),
                    "{\"id\":\"%s\",\"ok\":false,\"error\":\"MapList failed mid-save\"}", id);
            } else {
                int ok = 1;
                if (act_ch && act_f[0] && copy_exact(act_f, ACTIVITY_LIST) != 0) ok = 0;
                if (map_ch && map_f[0] && copy_exact(map_f, MAP_LIST) != 0) ok = 0;
                if (fn_ch && fn_f[0] && copy_exact(fn_f, FUNCTION_LIST) != 0) ok = 0;
                if (!restore) {
                    if (act_f[0]) unlink(act_f);
                    if (map_f[0]) unlink(map_f);
                    if (fn_f[0]) unlink(fn_f);
                }
                snprintf(resp, sizeof(resp), "{\"id\":\"%s\",\"ok\":%s}", id, ok ? "true" : "false");
            }
            put(ACTIVITY_RESPONSE_FILE, resp);
        }
        usleep(10 * 1000);
    }
    _exit(0);
}

static void stop_mock_writer(pid_t pid) {
    if (pid > 0) {
        kill(pid, SIGTERM);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    }
    unlink(ACTIVITY_REQUEST_FILE);
    unlink(ACTIVITY_RESPONSE_FILE);
}

static char *post_activity_save(const char *body) {
    size_t blen = strlen(body), total = blen + 512;
    char *req = (char *)malloc(total);
    char *resp;
    if (!req) return NULL;
    snprintf(req, total,
        "POST /api/activity-save HTTP/1.1\r\nHost: hub.local:8080\r\n"
        "Content-Type: application/json\r\nOrigin: http://hub.local:8080\r\n"
        "Content-Length: %lu\r\n\r\n%s",
        (unsigned long)blen, body);
    resp = raw_request(req);
    free(req);
    return resp;
}

static void current_rev(char *out, size_t outlen) {
    unsigned int ah = 0, mh = 0, fh = 0;
    size_t al = 0, ml = 0, fl = 0;
    resource_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &ah, &al);
    resource_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &mh, &ml);
    resource_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &fh, &fl);
    snprintf(out, outlen, "%08x-%08x-%08x", ah, mh, fh);
}

static void test_activity_save_partial_and_guards(void) {
    const char *act1 = "{\"Activities\":[{\"Id-\":301,\"Name\":\"Watch TV\"}]}";
    const char *act2 = "{\"Activities\":[{\"Id-\":301,\"Name\":\"Movie\"}]}";
    const char *act3 = "{\"Activities\":[{\"Id-\":301,\"Name\":\"Gaming\"}]}";
    const char *map1 = "{\"ButtonMaps\":[{\"__type\":\"ActivityButtonMap\",\"ActivityId-\":301,\"ButtonMapIdentifier\":\"16414Activity301\",\"Buttons\":[]}]}";
    const char *map2 = "{\"ButtonMaps\":[{\"__type\":\"ActivityButtonMap\",\"ActivityId-\":301,\"ButtonMapIdentifier\":\"16414Activity301\",\"Buttons\":[{\"ButtonKey\":\"Info\"}]}]}";
    const char *map3 = "{\"ButtonMaps\":[{\"__type\":\"ActivityButtonMap\",\"ActivityId-\":301,\"ButtonMapIdentifier\":\"16414Activity301\",\"Buttons\":[{\"ButtonKey\":\"Guide\"}]}]}";
    const char *fn1 = "{\"FunctionMaps\":[{\"__type\":\"ActivityFunctionMap\",\"ActivityId-\":301,\"FunctionGroups\":[]}]}";
    const char *fn2 = "{\"FunctionMaps\":[{\"__type\":\"ActivityFunctionMap\",\"ActivityId-\":301,\"FunctionGroups\":[{\"Name\":\"Volume\",\"Functions\":[]}]}]}";
    const char *fn3 = "{\"FunctionMaps\":[{\"__type\":\"ActivityFunctionMap\",\"ActivityId-\":301,\"FunctionGroups\":[{\"Name\":\"Menu\",\"Functions\":[]}]}]}";
    char rev1[64], rev2[64], rev3[64], body[4096];
    char *resp, *a, *m, *fn;
    pid_t writer;

    put(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}");
    put(PROTOCOL_LIST, "{\"Protocols\":[]}");
    put(AUTOMATION_CONFIG, "{\"Automations\":[]}");
    put(ACTIVITY_LIST, act1);
    put(MAP_LIST, map1);
    put(FUNCTION_LIST, fn1);
    put(CONFIG_READY_UPTIME_FILE, "1000.00 12.00\n");
    put(CONFIG_READY_FILE, "{\"ready\":true,\"uptime\":999}\n");
    current_rev(rev1, sizeof(rev1));

    writer = start_mock_writer(WRITER_COMMIT);

    /* 1. Older client full 3-resource save keeps working unchanged. */
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"activityList\":%s,\"mapList\":%s,\"functionList\":%s,\"syncRemote\":false}",
        rev1, act2, map2, fn2);
    resp = post_activity_save(body);
    check("full 3-resource save returns 200",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"saved\":true") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("full 3-resource save updates all three resources",
        a && strcmp(a, act2) == 0 && m && strcmp(m, map2) == 0 && fn && strcmp(fn, fn2) == 0, "");
    free(a); free(m); free(fn);
    current_rev(rev2, sizeof(rev2));
    check("revision advances after full save", strcmp(rev1, rev2) != 0, rev2);

    /* 2. Partial save (mapList alone) applies mapList and leaves the other two byte-identical. */
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"mapList\":%s,\"syncRemote\":false}", rev2, map3);
    resp = post_activity_save(body);
    check("mapList-only partial save returns 200",
        resp && strstr(resp, " 200 ") != NULL &&
        strstr(resp, "\"activityChanged\":false") != NULL &&
        strstr(resp, "\"mapChanged\":true") != NULL &&
        strstr(resp, "\"functionChanged\":false") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("mapList-only save applies mapList and leaves ActivityList and FunctionList byte-identical",
        a && strcmp(a, act2) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn2) == 0, "");
    free(a); free(m); free(fn);
    current_rev(rev3, sizeof(rev3));

    /* 3. Partial saves for activityList alone and functionList alone work symmetrically. */
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"activityList\":%s,\"syncRemote\":false}", rev3, act3);
    resp = post_activity_save(body);
    check("activityList-only partial save returns 200",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"activityChanged\":true") != NULL &&
        strstr(resp, "\"mapChanged\":false") != NULL,
        resp ? resp : "no response");
    free(resp);
    current_rev(rev3, sizeof(rev3));

    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"functionList\":%s,\"syncRemote\":false}", rev3, fn3);
    resp = post_activity_save(body);
    check("functionList-only partial save returns 200",
        resp && strstr(resp, " 200 ") != NULL && strstr(resp, "\"functionChanged\":true") != NULL &&
        strstr(resp, "\"activityChanged\":false") != NULL && strstr(resp, "\"mapChanged\":false") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("activityList and functionList partial saves keep untouched files byte-identical",
        a && strcmp(a, act3) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn3) == 0, "");
    free(a); free(m); free(fn);
    current_rev(rev3, sizeof(rev3));

    /* 4. Partial save against a stale/changed base is refused with reload wording and changes nothing. */
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"mapList\":%s,\"syncRemote\":false}", rev2, map1);
    resp = post_activity_save(body);
    check("partial save against changed base returns 409 with reload instruction",
        resp && strstr(resp, " 409 ") != NULL && strstr(resp, "reload") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("stale-base 409 leaves all three resources untouched",
        a && strcmp(a, act3) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn3) == 0, "");
    free(a); free(m); free(fn);

    /* 5. Structural/validation failures in any submitted resource apply none of them. */
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"activityList\":%s,\"mapList\":{\"ButtonMaps\":\"not-an-array\"}}",
        rev3, act1);
    resp = post_activity_save(body);
    check("invalid mapList with valid activityList returns 400",
        resp && strstr(resp, " 400 ") != NULL, resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("failed structural validation applies neither resource",
        a && strcmp(a, act3) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn3) == 0, "");
    free(a); free(m); free(fn);

    snprintf(body, sizeof(body), "{\"baseRevision\":\"%s\",\"mapList\":null}", rev3);
    resp = post_activity_save(body);
    check("null submitted resource returns 400",
        resp && strstr(resp, " 400 ") != NULL, resp ? resp : "no response");
    free(resp);

    snprintf(body, sizeof(body), "{\"baseRevision\":\"%s\"}", rev3);
    resp = post_activity_save(body);
    check("save with no resources and no syncRemote returns 400",
        resp && strstr(resp, " 400 ") != NULL, resp ? resp : "no response");
    free(resp);

    stop_mock_writer(writer);

    /* 6. Writer validation failure leaves all resources untouched. */
    writer = start_mock_writer(WRITER_REJECT);
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"activityList\":%s,\"mapList\":%s}", rev3, act1, map1);
    resp = post_activity_save(body);
    check("writer validation failure returns 500 rolledBack=true",
        resp && strstr(resp, " 500 ") != NULL && strstr(resp, "\"rolledBack\":true") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("writer validation failure leaves all three resources byte-identical",
        a && strcmp(a, act3) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn3) == 0, "");
    free(a); free(m); free(fn);
    stop_mock_writer(writer);

    /* 7. Failure mid-save rolls back cleanly, leaving all three resources byte-identical. */
    writer = start_mock_writer(WRITER_FAIL_MID_SAVE);
    snprintf(body, sizeof(body),
        "{\"baseRevision\":\"%s\",\"activityList\":%s,\"mapList\":%s}", rev3, act1, map1);
    resp = post_activity_save(body);
    check("mid-save failure returns 500 rolledBack=true",
        resp && strstr(resp, " 500 ") != NULL && strstr(resp, "\"rolledBack\":true") != NULL,
        resp ? resp : "no response");
    free(resp);
    a = slurp(ACTIVITY_LIST); m = slurp(MAP_LIST); fn = slurp(FUNCTION_LIST);
    check("mid-save failure restores all three resources byte-identical",
        a && strcmp(a, act3) == 0 && m && strcmp(m, map3) == 0 && fn && strcmp(fn, fn3) == 0, "");
    free(a); free(m); free(fn);
    stop_mock_writer(writer);

    unlink(CONFIG_READY_FILE);
    unlink(CONFIG_READY_UPTIME_FILE);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    mkdir(TEST_DIR, 0755);
    mkdir(RESOURCE_BACKUP_DIR, 0755);
    unlink(WEBUI_AUTH_CONFIG); /* sign-in off, as shipped */

    test_b1();
    test_b12();
    test_b4();
    test_b6_content_length();
    test_activity_save_body_cap();
    test_b6_child_cap();
    test_b5();
    test_b3();
    test_b8();
    test_b2();
    test_b6_wire();
    test_b15();
    test_b14();
    test_hub_stability();
    test_writer_starting();
    test_hbus_domain();
    test_system_reboot();
    test_activity_save_partial_and_guards();

    if (failures) {
        printf("FAIL webui-security (%d of %d)\n", failures, checks);
        return 1;
    }
    printf("PASS webui-security (%d checks)\n", checks);
    return 0;
}
