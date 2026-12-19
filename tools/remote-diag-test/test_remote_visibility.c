/*
 * On-demand remote visibility: real loopback LTCP exchanges against a fake
 * hal. No hub or screen remote is contacted. The fake records every verb so
 * the tests can prove the check is read-only, capped, and on demand.
 */
#include "config_paths.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "remote_diag.h"
#include "routes_remote_diag.h"
#include "routes_remotes.h"
#include "common/hub_ltcp_wire.h"
#include <pthread.h>
#include <stdarg.h>

#define TEST_HAL_PORT 26716
#define TEST_INDEX_CAP 8192
#define TEST_SMALL_CAP 4096
#define FAKE_LISTING "crashlog-ca0100007488266b.json\ncrashlog-9201000023b1186b.json\nnotes.txt\n"

static int checks, failures;
#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

/* Stubs for the older diagnostics paths linked into the same route. */
int remotes_snapshot(char *out, size_t outlen) {
    snprintf(out, outlen, "{\"code\":200,\"data\":{\"Devices\":[]}}");
    return 0;
}
void remotes_multi_remote_state(int *enabled, int *active) {
    *enabled = 0;
    *active = 0;
}
int load_cloud_blocker(void) { return 1; }

static char fake_mode[16];
static char fake_log[32768];
static size_t fake_log_len;
static int fake_hbus_count, fake_file_count;
static int fake_server_fd = -1;
static volatile sig_atomic_t fake_stop_flag;
static pthread_t fake_thread;
static char fake_remote_index[TEST_INDEX_CAP + 1];
static char fake_hub_index[TEST_INDEX_CAP + 1];
static char fake_big_index[9001];
static unsigned char fake_vbat_raw[TEST_SMALL_CAP];
static unsigned char fake_power_raw[TEST_SMALL_CAP];

static void fake_logf(const char *fmt, ...) {
    va_list ap;
    int n;
    if (fake_log_len + 256 >= sizeof(fake_log)) return;
    va_start(ap, fmt);
    n = vsnprintf(fake_log + fake_log_len, sizeof(fake_log) - fake_log_len, fmt, ap);
    va_end(ap);
    if (n > 0) fake_log_len += (size_t)n < sizeof(fake_log) - fake_log_len ?
        (size_t)n : sizeof(fake_log) - fake_log_len - 1;
}

static void fake_index_entry(char *out, size_t cap, size_t *used,
        const char *name, const char *hetag, const char *etag) {
    char nested[512];
    char *escaped;
    int n;
    snprintf(nested, sizeof(nested), "{\"hetag\":\"%s\",\"etag\":\"\\\"%s\\\"\"}", hetag, etag);
    escaped = json_escape_alloc(nested);
    if (!escaped) exit(2);
    n = snprintf(out + *used, cap - *used, "%s\"%s\":%s", *used > 1 ? "," : "", name, escaped);
    if (n < 0 || (size_t)n >= cap - *used) exit(2);
    *used += (size_t)n;
    free(escaped);
}

static void fake_index_finish(char *out, size_t cap, size_t *used) {
    int n = snprintf(out + *used, cap - *used, "}");
    if (n < 0 || (size_t)n >= cap - *used) exit(2);
    *used += (size_t)n;
}

static void fake_make_indices(void) {
    size_t used = 0;
    fake_remote_index[used++] = '{';
    fake_index_entry(fake_remote_index, sizeof(fake_remote_index), &used, "ActivityList", "1", "same");
    fake_index_entry(fake_remote_index, sizeof(fake_remote_index), &used, "MapList", "2", "remote-etag-secret");
    fake_index_entry(fake_remote_index, sizeof(fake_remote_index), &used, "Settings", "3", "settings");
    fake_index_entry(fake_remote_index, sizeof(fake_remote_index), &used, "Context", "4", "private@example.invalid ACCT-SECRET");
    fake_index_entry(fake_remote_index, sizeof(fake_remote_index), &used, "PrivateImage", "5", "remote-only-secret");
    fake_index_finish(fake_remote_index, sizeof(fake_remote_index), &used);

    used = 0;
    fake_hub_index[used++] = '{';
    fake_index_entry(fake_hub_index, sizeof(fake_hub_index), &used, "ActivityList", "1", "same");
    fake_index_entry(fake_hub_index, sizeof(fake_hub_index), &used, "MapList", "2", "hub-etag-secret");
    fake_index_entry(fake_hub_index, sizeof(fake_hub_index), &used, "Settings", "3", "settings");
    fake_index_entry(fake_hub_index, sizeof(fake_hub_index), &used, "Context", "4", "private@example.invalid ACCT-SECRET");
    fake_index_entry(fake_hub_index, sizeof(fake_hub_index), &used, "HubOnly", "6", "hub-only-secret");
    fake_index_finish(fake_hub_index, sizeof(fake_hub_index), &used);

    fake_big_index[0] = '{';
    memset(fake_big_index + 1, ' ', 8998);
    fake_big_index[8999] = '}';
    fake_big_index[9000] = 0;

    /* Sysfs reports st_size 4096 even when its text is only a few bytes.
     * Fill the unread tail with non-text bytes; only the leading token may
     * reach diagnostics. */
    memset(fake_vbat_raw, 0xff, sizeof(fake_vbat_raw));
    memcpy(fake_vbat_raw, "3.81 0x028b\n", 12);
    memset(fake_power_raw, 0xff, sizeof(fake_power_raw));
    memcpy(fake_power_raw, "usb\n", 4);
}

static ssize_t fake_read_full(int fd, void *buf, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        ssize_t n = recv(fd, (unsigned char *)buf + pos, len - pos, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        pos += (size_t)n;
    }
    return (ssize_t)pos;
}

static int fake_send_reply(int fd, const char *head, const char *content, size_t content_len) {
    size_t head_len = strlen(head), payload_len = head_len + content_len;
    size_t stream_len = 0;
    unsigned char *payload = (unsigned char *)malloc(payload_len ? payload_len : 1);
    unsigned char *stream = (unsigned char *)malloc(payload_len + 1024);
    int rc = -1;
    if (!payload || !stream) goto done;
    memcpy(payload, head, head_len);
    if (content_len) memcpy(payload + head_len, content, content_len);
    if (hub_ltcp_build_command(stream, payload_len + 1024, payload, payload_len, &stream_len) == 0)
        rc = hub_ltcp_send(fd, stream, stream_len);
done:
    free(payload);
    free(stream);
    return rc;
}

static int fake_send_code(int fd, int code) {
    char head[128];
    snprintf(head, sizeof(head), "{\"id\":1,\"code\":%d,\"data\":{}}", code);
    return fake_send_reply(fd, head, NULL, 0);
}

static const char *fake_file_content(const char *path, size_t *len) {
    static const char sync[] = "{\"syncCount\":0,\"lastSyncSuccess\":\"Fri Dec 18 16:49:19 2026\",\"syncConflictCount\":0}";
    static const char ui[] = "{\"configVersion\":752,\"contentVersion\":105,\"stateVersion\":0,\"mode\":4,\"syncStatus\":0,\"isSetupComplete\":true,\"accountId\":\"ACCT-SECRET\",\"discoveryServer\":\"https://private.invalid\"}";
    static const char engine[] = "{\"configVersion\":82,\"contentVersion\":82,\"stateVersion\":71,\"syncStatus\":0,\"isSetupComplete\":true,\"hubSwVersion\":\"4.15.330\"}";
    static const char cached[] = "{\"fw_ver\":\"4.15.600\",\"skin\":\"0x6a\",\"link_hw\":\"usb\",\"serial_number\":\"SERIAL-SECRET\",\"bt_addr\":\"02:00:5e:00:00:01\"}";
    static const char soc[] = "20.3 \n";
    static const char current[] = "0.28 0x03f7\n";
    static const char temperature[] = "34 \n";
    static const char backlight[] = "22\n";
    static const char backlight_max[] = "31\n";
    static const char led[] = "14\n";
    static const char led_max[] = "99\n";
    static const char usb0[] = "up\n";
    const char *text = NULL;
    if (strcmp(path, "/data/resources/index.json") == 0) {
        if (strcmp(fake_mode, "cap") == 0) text = fake_big_index;
        else text = fake_remote_index;
    } else if (strcmp(path, "/data/loggly/SyncCounter.json") == 0) text = sync;
    else if (strcmp(path, "/data/luadraws/statedigest.json") == 0) text = ui;
    else if (strcmp(path, "/data/luaworks/tasks/harmonywebservices/core/statedigest") == 0) text = engine;
    else if (strcmp(path, "/data/luaworks/tasks/harmonywebservices/main/hubsysinfo.json") == 0) text = cached;
    else if (strcmp(path, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/vbat") == 0) {
        *len = sizeof(fake_vbat_raw);
        return (const char *)fake_vbat_raw;
    }
    else if (strcmp(path, "/sys/bus/i2c/devices/1-0070/soc") == 0) text = soc;
    else if (strcmp(path, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/battcharge") == 0) text = current;
    else if (strcmp(path, "/sys/bus/i2c/devices/1-0070/temperature") == 0) text = temperature;
    else if (strcmp(path, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/powersource") == 0) {
        *len = sizeof(fake_power_raw);
        return (const char *)fake_power_raw;
    }
    else if (strcmp(path, "/sys/class/backlight/ap3156_backlight/actual_brightness") == 0) text = backlight;
    else if (strcmp(path, "/sys/class/backlight/ap3156_backlight/max_brightness") == 0) text = backlight_max;
    else if (strcmp(path, "/sys/class/leds/tps6507x:white/brightness") == 0) text = led;
    else if (strcmp(path, "/sys/class/leds/tps6507x:white/max_brightness") == 0) text = led_max;
    else if (strcmp(path, "/sys/class/net/usb0/operstate") == 0) text = usb0;
    if (text) *len = strlen(text);
    return text;
}

static void fake_handle_hbus(int fd, const unsigned char header[4]) {
    unsigned char raw[4096], payload[4097];
    size_t raw_len = 4, payload_len = 0;
    int have = 0;
    char cmd[96] = "", file[256] = "";
    int timeout;
    memcpy(raw, header, 4);
    while (raw_len < sizeof(raw)) {
        ssize_t n;
        payload_len = 0;
        have = 0;
        if (hub_ltcp_decode_into(raw, raw_len, payload, sizeof(payload) - 1,
                &payload_len, &have) == 0 && have) break;
        n = recv(fd, raw + raw_len, sizeof(raw) - raw_len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        raw_len += (size_t)n;
    }
    if (!have) return;
    payload[payload_len] = 0;
    json_string((char *)payload, "cmd", cmd, sizeof(cmd));
    json_string((char *)payload, "file", file, sizeof(file));
    timeout = json_top_int((char *)payload, "timeout", -1);
    fake_hbus_count++;
    fake_logf("H %s %s timeout=%d\n", cmd, file, timeout);

    if (strcmp(cmd, "hot.stats") == 0) {
        fake_send_reply(fd, "{\"id\":1,\"data\":{\"LINK LOSS\":2,\"IO ERROR\":0,\"TIMEOUT\":1,\"MSG SEQ ERROR\":3,\"RX OBJECTS\":40,\"TX OBJECTS\":35,\"S2 LINK\":1},\"code\":200}", NULL, 0);
        return;
    }
    if (strcmp(cmd, "hot.1.sys.ping") == 0) {
        if (strcmp(fake_mode, "no_answer") == 0) {
            sleep(3);
            return;
        }
        if (strcmp(fake_mode, "ping_error") == 0) fake_send_code(fd, 500);
        else fake_send_code(fd, 200);
        return;
    }
    if (strcmp(cmd, "hot.1.data.resource") == 0) {
        size_t len = 0;
        const char *content;
        if (strcmp(fake_mode, "timeout") == 0 &&
                strcmp(file, "/sys/bus/i2c/devices/1-0070/temperature") == 0) {
            sleep(3);
            return;
        }
        if (strcmp(fake_mode, "no_usb") == 0 &&
                strcmp(file, "/sys/class/net/usb0/operstate") == 0) {
            fake_send_code(fd, 500);
            return;
        }
        content = fake_file_content(file, &len);
        if (content) fake_send_reply(fd, "{\"id\":1,\"code\":200,\"data\":{}}", content, len);
        else fake_send_code(fd, 500);
        return;
    }
    fake_send_code(fd, 500);
}

static int fake_read_params(int fd, const unsigned char header[4],
        char strings[2][256], unsigned long values[2], int is_string[2]) {
    int i, count = header[3] & 0x3f;
    memset(strings, 0, 2 * 256);
    memset(values, 0, 2 * sizeof(unsigned long));
    memset(is_string, 0, 2 * sizeof(int));
    for (i = 0; i < count && i < 2; i++) {
        unsigned char tag, buf[8];
        size_t len, pos = 0;
        if (fake_read_full(fd, &tag, 1) < 0) return -1;
        len = tag & 0x3f;
        if (len == 0) {
            is_string[i] = 1;
            for (;;) {
                unsigned char c;
                if (fake_read_full(fd, &c, 1) < 0) return -1;
                if (c == 0) break;
                if (pos + 1 < 256) strings[i][pos++] = (char)c;
            }
            strings[i][pos] = 0;
        } else {
            if (len > sizeof(buf)) return -1;
            if (fake_read_full(fd, buf, len) < 0) return -1;
            values[i] = hub_ltcp_read_number(buf, len);
        }
    }
    return count;
}

static void fake_send_open(int fd) {
    unsigned char reply[11] = {0xff, 0x01, 0x80, 0x02, 0x01, 0x07, 0x04, 0, 0, 0, 0};
    size_t size = strlen(FAKE_LISTING);
    reply[7] = (unsigned char)(size >> 24);
    reply[8] = (unsigned char)(size >> 16);
    reply[9] = (unsigned char)(size >> 8);
    reply[10] = (unsigned char)size;
    hub_ltcp_send(fd, reply, sizeof(reply));
}

static void fake_send_listing(int fd) {
    static const unsigned char primary[4] = {0xff, 0x04, 0x80, 0x00};
    const char *p = FAKE_LISTING;
    size_t left = strlen(p);
    hub_ltcp_send(fd, primary, sizeof(primary));
    while (left) {
        unsigned char packet[64];
        size_t n = left > 62 ? 62 : left;
        packet[0] = 0x81;
        packet[1] = (unsigned char)n;
        memcpy(packet + 2, p, n);
        hub_ltcp_send(fd, packet, n + 2);
        p += n;
        left -= n;
    }
    {
        const unsigned char eof = 0xfe;
        hub_ltcp_send(fd, &eof, 1);
    }
}

static void fake_connection(int fd) {
    unsigned char hello, header[4];
    struct timeval tv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (fake_read_full(fd, &hello, 1) < 0 || hello != 0x06) return;
    for (;;) {
        char strings[2][256];
        unsigned long values[2];
        int is_string[2];
        if (fake_read_full(fd, header, sizeof(header)) < 0) return;
        if (header[0] != 0xff) return;
        if (header[1] == 0x08) {
            fake_handle_hbus(fd, header);
            return;
        }
        if (header[1] == 0x01) {
            if (fake_read_params(fd, header, strings, values, is_string) != 2 ||
                    !is_string[0] || !is_string[1]) return;
            fake_file_count++;
            fake_logf("F open %s %s\n", strings[0], strings[1]);
            if (strcmp(strings[0], "/rf/hot/1/proc/../cache") != 0 || strcmp(strings[1], "R") != 0) return;
            fake_send_open(fd);
            continue;
        }
        if (header[1] == 0x04) {
            if (fake_read_params(fd, header, strings, values, is_string) != 2) return;
            fake_file_count++;
            fake_logf("F read handle=%lu packets=%lu\n", values[0], values[1]);
            fake_send_listing(fd);
            continue;
        }
        if (header[1] == 0x07) {
            static const unsigned char reply[6] = {0xff, 0x07, 0x80, 0x01, 0x01, 0x00};
            if (fake_read_params(fd, header, strings, values, is_string) != 1) return;
            fake_file_count++;
            fake_logf("F close handle=%lu\n", values[0]);
            hub_ltcp_send(fd, reply, sizeof(reply));
            return;
        }
        return;
    }
}

static void *fake_server(void *unused) {
    (void)unused;
    for (;;) {
        struct pollfd pfd;
        int rc, fd;
        if (fake_stop_flag) break;
        pfd.fd = fake_server_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, 100);
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) continue;
        fd = accept(fake_server_fd, NULL, NULL);
        if (fd < 0) continue;
        fake_connection(fd);
        close(fd);
    }
    return NULL;
}

static int fake_start(const char *mode) {
    struct sockaddr_in sa;
    int one = 1;
    snprintf(fake_mode, sizeof(fake_mode), "%s", mode);
    fake_log_len = 0;
    fake_log[0] = 0;
    fake_hbus_count = fake_file_count = 0;
    fake_stop_flag = 0;
    fake_make_indices();
    fake_server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fake_server_fd < 0) return -1;
    setsockopt(fake_server_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(TEST_HAL_PORT);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fake_server_fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
            listen(fake_server_fd, 8) != 0 ||
            pthread_create(&fake_thread, NULL, fake_server, NULL) != 0) {
        close(fake_server_fd);
        fake_server_fd = -1;
        return -1;
    }
    return 0;
}

static void fake_stop(void) {
    fake_stop_flag = 1;
    if (fake_thread) pthread_join(fake_thread, NULL);
    fake_thread = 0;
    if (fake_server_fd >= 0) close(fake_server_fd);
    fake_server_fd = -1;
}

static void put_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", path);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
}

static void write_hub_records(void) {
    put_text(RESOURCES_DIR "/index.json", fake_hub_index);
    put_text(ACCOUNT_STATEDIGEST_FILE,
        "{\"configVersion\":999,\"contentVersion\":888,\"stateVersion\":777,\"mode\":3,\"syncStatus\":0,\"isSetupComplete\":true}");
}

static char *post_check(char **headers) {
    int sv[2];
    struct request req;
    pid_t pid;
    char *all = NULL, *split, *body;
    size_t len = 0, cap = 0;
    char buf[8192];
    ssize_t n;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(2);
    memset(&req, 0, sizeof(req));
    snprintf(req.method, sizeof(req.method), "POST");
    snprintf(req.path, sizeof(req.path), "/api/remotes/diagnostics");
    req.body = strdup("{\"action\":\"check_remote\"}");
    req.body_len = strlen(req.body);
    pid = fork();
    if (pid == 0) {
        close(sv[0]);
        render_remote_diag_set_json(sv[1], &req);
        close(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    while ((n = read(sv[0], buf, sizeof(buf))) > 0) {
        if (len + (size_t)n + 1 > cap) {
            cap = (len + (size_t)n + 1) * 2;
            all = (char *)realloc(all, cap);
        }
        memcpy(all + len, buf, (size_t)n);
        len += (size_t)n;
    }
    close(sv[0]);
    waitpid(pid, NULL, 0);
    free(req.body);
    if (!all) all = strdup("");
    all[len] = 0;
    split = strstr(all, "\r\n\r\n");
    if (headers) *headers = strndup(all, split ? (size_t)(split - all) : len);
    body = strdup(split ? split + 4 : all);
    free(all);
    return body;
}

static void check_json(const char *body) {
    const char *start = body, *end;
    while (*start && isspace((unsigned char)*start)) start++;
    end = find_matching_json(start, '{', '}');
    CHECK(end && validate_json_balanced(start, end), "invalid JSON: %s", body);
}

static void test_success(void) {
    char *body, *hdr = NULL;
    CHECK(fake_start("ok") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    CHECK(hdr && strstr(hdr, "200 OK"), "headers: %s", hdr ? hdr : "");
    check_json(body);
    CHECK(strstr(body, "\"action\":\"check_remote\"") && strstr(body, "\"status\":\"ok\""), "status: %s", body);
    CHECK(strstr(body, "\"match\":\"no\"") &&
        strstr(body, "\"remoteRecords\":5,\"hubRecords\":5,\"matched\":3,\"different\":1,\"remoteOnly\":1,\"hubOnly\":1,\"unknown\":0"),
        "index comparison: %s", body);
    CHECK(strstr(body, "\"name\":\"MapList\",\"status\":\"different\""), "MapList divergence: %s", body);
    CHECK(strstr(body, "remote UI copy") && strstr(body, "remote engine copy") &&
        strstr(body, "hub engine copy") && strstr(body, "cached hub record") &&
        strstr(body, "last successful sync time"), "record roles: %s", body);
    CHECK(strstr(body, "\"configVersion\":752") && strstr(body, "\"configVersion\":82") &&
        strstr(body, "\"configVersion\":999"), "digest versions: %s", body);
    CHECK(strstr(body, "Fri Dec 18 16:49:19 2026"), "last sync: %s", body);
    CHECK(strstr(body, "\"value\":\"3.81\"") && strstr(body, "\"value\":\"20.3\"") &&
        strstr(body, "\"value\":\"0.28\"") && strstr(body, "\"value\":\"34\"") &&
        strstr(body, "\"value\":\"usb\"") && strstr(body, "\"value\":\"22\"") &&
        strstr(body, "\"value\":\"31\"") && strstr(body, "\"value\":\"14\"") &&
        strstr(body, "\"value\":\"99\""), "health values: %s", body);
    CHECK(strstr(body, "crashlog-ca0100007488266b.json") &&
        strstr(body, "2026-12-19T13:36:52Z") &&
        strstr(body, "crashlog-9201000023b1186b.json") &&
        strstr(body, "2026-12-09T01:38:43Z") && strstr(body, "\"size\":null") &&
        strstr(body, "No crash log was opened or downloaded"), "crash listing: %s", body);
    CHECK(strstr(body, "\"status\":\"usb_ethernet\"") && strstr(body, "5222") &&
        strstr(body, "8088") && strstr(body, "trusted network"), "exposure: %s", body);
    CHECK(strstr(body, "\"timeMs\":2000") && strstr(body, "\"hotTimeoutMs\":1500") &&
        strstr(body, "\"indexBytes\":8192") && strstr(body, "\"smallBytes\":4096") &&
        strstr(body, "\"maxWorkspaceBytes\":21505"), "caps: %s", body);
    CHECK(!strstr(body, "\"at\":null"), "a successful read has no timestamp: %s", body);
    CHECK(!strstr(body, "private@example.invalid") && !strstr(body, "ACCT-SECRET") &&
        !strstr(body, "SERIAL-SECRET") && !strstr(body, "02:00:5e") &&
        !strstr(body, "remote-etag-secret") && !strstr(body, "hub-etag-secret") &&
        !strstr(body, "remote-only-secret") && !strstr(body, "hub-only-secret"),
        "private values leaked: %s", body);
    CHECK(fake_hbus_count == 17 && fake_file_count == 3,
        "request counts: hbus=%d file=%d\n%s", fake_hbus_count, fake_file_count, fake_log);
    CHECK(strstr(fake_log, "H hot.stats") && strstr(fake_log, "H hot.1.sys.ping") &&
        strstr(fake_log, "H hot.1.data.resource") && strstr(fake_log, "timeout=1500") &&
        !strstr(fake_log, "timeout=60") && strstr(fake_log, "F open /rf/hot/1/proc/../cache R") &&
        strstr(fake_log, "F read") && strstr(fake_log, "F close"), "verbs: %s", fake_log);
    CHECK(!strstr(fake_log, "tde.") && !strstr(fake_log, "crashlog-"),
        "a destructive verb or log open was attempted: %s", fake_log);
    free(body);
    free(hdr);
}

static void test_timeout(void) {
    char *body, *hdr = NULL;
    CHECK(fake_start("timeout") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    check_json(body);
    CHECK(strstr(body, "\"status\":\"timeout\"") && strstr(body, "The remote answered ping") &&
        strstr(body, "Remaining reads were not attempted"), "timeout status: %s", body);
    CHECK(strstr(body, "\"temperature\":{\"at\":") && strstr(body, "\"status\":\"timeout\""),
        "temperature timeout: %s", body);
    CHECK(strstr(body, "\"powerSource\":{\"at\":null,\"status\":\"skipped\"") &&
        strstr(body, "\"crashLogs\":{\"reading\":{\"at\":null,\"status\":\"skipped\""),
        "later reads were not skipped: %s", body);
    CHECK(fake_hbus_count == 11 && fake_file_count == 0,
        "timeout did not stop requests: hbus=%d file=%d\n%s", fake_hbus_count, fake_file_count, fake_log);
    CHECK(!strstr(fake_log, "powersource") && !strstr(fake_log, "F open"),
        "requests continued after timeout: %s", fake_log);
    free(body);
    free(hdr);
}

static void test_no_answer(void) {
    char *body, *hdr = NULL;
    CHECK(fake_start("no_answer") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    check_json(body);
    CHECK(strstr(body, "\"status\":\"timeout\"") && strstr(body, "did not answer") &&
        strstr(body, "no remote values were read"), "no answer: %s", body);
    CHECK(strstr(body, "\"ping\":{\"at\":") && strstr(body, "\"status\":\"timeout\"") &&
        strstr(body, "\"syncCounter\":{\"role\":\"last successful sync time (remote local time)\",\"reading\":{\"at\":null,\"status\":\"skipped\""),
        "no-answer reads were not skipped: %s", body);
    CHECK(fake_hbus_count == 2 && fake_file_count == 0,
        "no-answer request count: %d %d\n%s", fake_hbus_count, fake_file_count, fake_log);
    free(body);
    free(hdr);

    CHECK(fake_start("ping_error") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    check_json(body);
    CHECK(strstr(body, "\"status\":\"no_answer\"") && strstr(body, "returned code 500"),
        "ping error: %s", body);
    CHECK(fake_hbus_count == 2 && fake_file_count == 0,
        "ping-error request count: %d %d", fake_hbus_count, fake_file_count);
    free(body);
    free(hdr);
}

static void test_cap_and_exposure_unknown(void) {
    char *body, *hdr = NULL;
    CHECK(fake_start("cap") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    check_json(body);
    CHECK(strstr(body, "\"status\":\"partial\"") && strstr(body, "\"match\":\"unknown\""),
        "oversize index was accepted: %s", body);
    CHECK(strstr(body, "\"index\":{\"role\":\"committed resource etags; raw values withheld, comparison only\",\"remote\":{\"at\":") &&
        strstr(body, "\"status\":\"error\""), "oversize read did not fail: %s", body);
    free(body);
    free(hdr);

    CHECK(fake_start("no_usb") == 0, "fake hal start");
    write_hub_records();
    body = post_check(&hdr);
    fake_stop();
    check_json(body);
    CHECK(strstr(body, "\"status\":\"partial\"") && strstr(body, "\"exposure\":{\"reading\":") &&
        strstr(body, "\"status\":\"unknown\",\"warning\":null,\"services\":[]"),
        "failed USB-Ethernet read was guessed: %s", body);
    free(body);
    free(hdr);
}

int main(void) {
    mkdir(RESOURCES_DIR, 0700);
    test_success();
    test_timeout();
    test_no_answer();
    test_cap_and_exposure_unknown();
    printf("remote visibility: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
