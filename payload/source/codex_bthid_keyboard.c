#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "common/hub_io.h"
#include "common/hub_ltcp_wire.h"

#define HAL_PORT 16716
#define LTCP_FRAME_SIZE 64
#define MAX_JSON_SIZE 16383
#define MAX_RESPONSE_SIZE 4096
#define DEFAULT_FIFO "/tmp/bthid_input"
#define DEFAULT_STATUS "/tmp/bthid_status"
#define DEFAULT_LOG "/var/volatile/codex-bthid-keyboard.log"
#define TARGET_FILE "/data/codex/bthid_target"
#define PROFILE_FILE "/data/codex/bthid_profile"
#define PID_FILE "/var/run/codex-bthid-keyboard.pid"
#define LOG_MAX_BYTES 32768

static const unsigned char RELEASE_REPORT[10] = {0xa1, 0x01, 0, 0, 0, 0, 0, 0, 0, 0};
static int owns_pid_file = 0;
static int last_native_code = -1;

static int extract_bt_addr(const char *text, char *out, size_t outlen);

static int decode_ltcp_payload(const unsigned char *buf, size_t len,
                               unsigned char *out, size_t out_cap,
                               size_t *out_len, int *have) {
    return hub_ltcp_decode_into(buf, len, out, out_cap, out_len, have) < 0 ? -1 : 0;
}

static int json_native_code(const char *json) {
    const char *p, *colon;
    char *end;
    long value;
    if (!json) return -1;
    p = strstr(json, "\"code\"");
    if (!p) return -1;
    colon = strchr(p, ':');
    if (!colon) return -1;
    errno = 0;
    value = strtol(colon + 1, &end, 10);
    if (errno != 0 || end == colon + 1 || value < 0 || value > 999) return -1;
    return (int)value;
}

static int json_native_connected(const char *json) {
    const char *p, *colon;
    if (!json) return 0;
    p = strstr(json, "\"connected\"");
    if (!p) return 0;
    colon = strchr(p, ':');
    if (!colon) return 0;
    colon++;
    while (*colon && isspace((unsigned char)*colon)) colon++;
    return strncmp(colon, "true", 4) == 0;
}

static int json_native_string(const char *json, const char *key,
                              char *out, size_t outlen) {
    char needle[96];
    const char *p, *colon, *start, *end;
    size_t len;
    if (!json || !key || !out || outlen < 2 ||
        strlen(key) + 3 >= sizeof(needle)) {
        return 0;
    }
    out[0] = 0;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return 0;
    colon = strchr(p, ':');
    if (!colon) return 0;
    start = colon + 1;
    while (*start && isspace((unsigned char)*start)) start++;
    if (*start != '"') return 0;
    start++;
    end = strchr(start, '"');
    if (!end) return 0;
    len = (size_t)(end - start);
    if (len >= outlen) return 0;
    memcpy(out, start, len);
    out[len] = 0;
    return 1;
}

static int read_native_response(int fd, char *response, size_t response_len) {
    unsigned char raw[MAX_RESPONSE_SIZE];
    unsigned char payload[MAX_RESPONSE_SIZE + 1];
    size_t total = 0, payload_len = 0;
    int have = 0, code = -1;
    if (response && response_len) response[0] = 0;
    while (total < sizeof(raw)) {
        ssize_t n = recv(fd, raw + total, sizeof(raw) - total, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            return -1;
        }
        if (n == 0) break;
        total += (size_t)n;
        if (decode_ltcp_payload(raw, total, payload, sizeof(payload),
                                &payload_len, &have) == 0 && have) {
            break;
        }
    }
    if (!have) {
        decode_ltcp_payload(raw, total, payload, sizeof(payload),
                            &payload_len, &have);
    }
    if (have) {
        if (response && response_len) {
            size_t copy = payload_len < response_len - 1
                ? payload_len : response_len - 1;
            memcpy(response, payload, copy);
            response[copy] = 0;
        }
        code = json_native_code((const char *)payload);
    }
    return code;
}

static int run_self_test(void) {
    unsigned char frame[LTCP_FRAME_SIZE];
    const char *reply = "{\"id\":1,\"code\":200}";
    unsigned char payload[MAX_RESPONSE_SIZE + 1];
    size_t payload_len = 0;
    size_t reply_len = strlen(reply);
    char addr[32];
    int have = 0, failed = 0;

    memset(frame, 0, sizeof(frame));
    frame[0] = 0xff;
    frame[3] = 0x01;
    frame[4] = 0x01;
    frame[5] = 0x02;
    frame[6] = 0x01;
    frame[7] = (unsigned char)(0x80 | reply_len);
    memcpy(frame + 8, reply, reply_len);

    if (decode_ltcp_payload(frame, sizeof(frame), payload, sizeof(payload),
                            &payload_len, &have) != 0 ||
        !have || payload_len != reply_len ||
        memcmp(payload, reply, reply_len) != 0 ||
        json_native_code((const char *)payload) != 200) {
        fputs("FAIL LTCP native response decode\n", stderr);
        failed = 1;
    }
    if (json_native_code("{\"id\":1,\"code\":505}") != 505 ||
        json_native_code("{\"id\":1}") != -1 ||
        json_native_code("{\"code\":-1}") != -1 ||
        !json_native_connected("{\"code\":200,\"data\":{\"connected\":true}}") ||
        json_native_connected("{\"code\":200,\"data\":{\"connected\":false}}") ||
        !json_native_string(
            "{\"data\":{\"bdaddr\":\"22:22:7C:82:96:9E\"}}",
            "bdaddr", addr, sizeof(addr)
        ) ||
        strcmp(addr, "22:22:7C:82:96:9E") != 0) {
        fputs("FAIL native response code validation\n", stderr);
        failed = 1;
    }
    if (extract_bt_addr("Connections:\n< ACL 00:00:00:00:00:00 handle 0", addr, sizeof(addr)) ||
        !extract_bt_addr("Connections:\n< ACL 00:04:4B:72:67:03 handle 1", addr, sizeof(addr)) ||
        strcmp(addr, "00:04:4B:72:67:03") != 0) {
        fputs("FAIL Bluetooth placeholder address filtering\n", stderr);
        failed = 1;
    }
    if (!failed) puts("PASS Bluetooth HID native response validation");
    return failed;
}

/*
 * Stock hal frees its global Bluetooth HID instance inside
 * bt_hid_disconnect() and then sleeps ~1 s before clearing the pointer, so a
 * second bthid.* call that lands in that window reads freed memory and
 * crashes hal (seen 2026: two bthid.connect calls 0.8 s apart).  Every
 * bthid.* call from our tools takes one shared lock, and calls that follow a
 * connect/disconnect wait out a cool-down first.
 */
#define BTHID_LOCK_PATH "/var/run/codex-bthid.lock"
#define BTHID_STAMP_PATH "/var/run/codex-bthid.last"
#define BTHID_TEARDOWN_COOLDOWN_MS 1500

static long long bthid_now_ms(void) { return hub_now_ms(); }

static int bthid_guard_begin(const char *cmd) {
    int fd = -1, stamp;
    char text[32];
    ssize_t n;
    long long last = 0, wait_ms;
    if (strncmp(cmd, "bthid.", 6) != 0) return -1;
    if (hub_lock_acquire(BTHID_LOCK_PATH, &fd) != 0) return -1;
    stamp = open(BTHID_STAMP_PATH, O_RDONLY | O_CLOEXEC);
    if (stamp >= 0) {
        n = read(stamp, text, sizeof(text) - 1);
        close(stamp);
        if (n > 0) {
            text[n] = 0;
            last = strtoll(text, NULL, 10);
        }
    }
    wait_ms = last > 0 ? last + BTHID_TEARDOWN_COOLDOWN_MS - bthid_now_ms() : 0;
    if (wait_ms > BTHID_TEARDOWN_COOLDOWN_MS) wait_ms = BTHID_TEARDOWN_COOLDOWN_MS;
    if (wait_ms > 0) usleep((useconds_t)wait_ms * 1000);
    return fd;
}

static void bthid_guard_end(int fd, const char *cmd) {
    int stamp, len;
    char text[32];
    if (fd < 0) return;
    if (strcmp(cmd, "bthid.connect") == 0 || strcmp(cmd, "bthid.disconnect") == 0) {
        stamp = open(BTHID_STAMP_PATH, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
        if (stamp >= 0) {
            len = snprintf(text, sizeof(text), "%lld\n", bthid_now_ms());
            if (len > 0 && write(stamp, text, (size_t)len) < 0) {
                /* best effort: a missing stamp only skips the cool-down */
            }
            close(stamp);
        }
    }
    hub_lock_release(fd);
}

static int connect_hal(void) {
    int fd = hub_ltcp_connect_loopback("127.0.0.1", HAL_PORT, 10, 10, 0, NULL, NULL);
    return fd < 0 ? -1 : fd;
}

static int send_ltcp_command(int fd, const unsigned char *payload, size_t len) {
    return hub_ltcp_send_framed(fd, payload, len) == 0 ? 0 : -1;
}

/* One bthid.status to hal.  data_json is the command's "data" member
 * text, or NULL to ask the way the engine's isConnected does: with no
 * data hal only reports the live link; with data it connects that type,
 * which drops a live link of another type.  Returns hal's reply code, or
 * -1 when hal could not be reached or answered nothing readable; the
 * reply text is left in response. */
static int ask_bthid_status(const char *data_json, char *response, size_t response_len) {
    char json[256];
    int fd, rc, code, guard;
    if (response && response_len) response[0] = 0;
    if (data_json) {
        snprintf(json, sizeof(json),
            "{\"id\":1,\"cmd\":\"bthid.status\",\"data\":%s,\"timeout\":4}",
            data_json);
    } else {
        snprintf(json, sizeof(json),
            "{\"id\":1,\"cmd\":\"bthid.status\",\"timeout\":4}");
    }
    guard = bthid_guard_begin("bthid.status");
    fd = connect_hal();
    if (fd < 0) {
        bthid_guard_end(guard, "bthid.status");
        return -1;
    }
    rc = send_ltcp_command(fd, (const unsigned char *)json, strlen(json));
    code = rc == 0
        ? read_native_response(fd, response, response_len)
        : -1;
    close(fd);
    bthid_guard_end(guard, "bthid.status");
    return code;
}

/*
 * The gate before every press and release.  Ask hal for the live link
 * without naming a type, the way the engine's isConnected does: a typed
 * bthid.status makes stock hal bt_connect() the named type, which drops
 * a live link of another type, so asking about btkeyboard killed the
 * engine-owned (fire) link of a paired Fire TV on the first character.
 * While hal answers with a live link at the target, the report that
 * follows must speak the link's own type, which is left in live_type.
 * With no live link at the target, today's typed check runs instead: it
 * is what connects a saved Melodious keyboard pairing with its saved
 * profile.
 */
static int native_hid_ready(const char *type, const char *bdaddr,
                            char *live_type, size_t live_typelen) {
    char response[512], current_addr[32], reply_type[40], typed[64];
    int code;
    response[0] = 0;
    current_addr[0] = 0;
    snprintf(live_type, live_typelen, "%s", type);
    code = ask_bthid_status(NULL, response, sizeof(response));
    last_native_code = code;
    if (code == 200 &&
        json_native_connected(response) &&
        json_native_string(
            response, "bdaddr", current_addr, sizeof(current_addr)
        ) &&
        strcasecmp(current_addr, bdaddr) == 0) {
        if (json_native_string(
                response, "type", reply_type, sizeof(reply_type))) {
            snprintf(live_type, live_typelen, "%s", reply_type);
        }
        return 1;
    }
    if (code != 200) return 0;
    snprintf(typed, sizeof(typed), "{\"type\":\"%s\"}", type);
    code = ask_bthid_status(typed, response, sizeof(response));
    last_native_code = code;
    return code == 200 &&
        json_native_connected(response) &&
        json_native_string(
            response, "bdaddr", current_addr, sizeof(current_addr)
        ) &&
        strcasecmp(current_addr, bdaddr) == 0;
}

static int safe_bt_addr(const char *s) {
    int i;
    if (!s || strlen(s) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if ((i % 3) == 2) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return 1;
}

static int safe_bt_type(const char *s) {
    return s && (
        strcmp(s, "btkeyboard") == 0 ||
        strcmp(s, "btkeyboard-nexus") == 0 ||
        strcmp(s, "fire") == 0 ||
        strcmp(s, "ps3") == 0 ||
        strcmp(s, "wii") == 0);
}

static int send_report(const char *type, const char *bdaddr, const unsigned char *report, size_t report_len) {
    char json[256], live_type[40];
    unsigned char request[512];
    int fd, rc, guard;
    size_t json_len;
    if (!native_hid_ready(type, bdaddr, live_type, sizeof(live_type))) {
        if (last_native_code == 200) last_native_code = 409;
        return -1;
    }
    snprintf(json, sizeof(json),
        "{\"id\":1,\"cmd\":\"bthid.report\",\"data\":{\"type\":\"%s\",\"bdaddr\":\"%s\"},\"timeout\":8}",
        live_type, bdaddr);
    json_len = strlen(json);
    if (json_len + report_len > sizeof(request)) return -1;
    memcpy(request, json, json_len);
    memcpy(request + json_len, report, report_len);
    guard = bthid_guard_begin("bthid.report");
    fd = connect_hal();
    if (fd < 0) {
        bthid_guard_end(guard, "bthid.report");
        return -1;
    }
    rc = send_ltcp_command(fd, request, json_len + report_len);
    if (rc == 0) {
        last_native_code = read_native_response(fd, NULL, 0);
        if (last_native_code != 200) rc = -1;
    } else {
        last_native_code = -1;
    }
    close(fd);
    bthid_guard_end(guard, "bthid.report");
    return rc;
}

static void rotate_log_if_needed(void) {
    struct stat st;
    if (stat(DEFAULT_LOG, &st) == 0 && st.st_size > LOG_MAX_BYTES) {
        unlink(DEFAULT_LOG ".1");
        rename(DEFAULT_LOG, DEFAULT_LOG ".1");
    }
}

static void log_line(const char *fmt, ...) {
    FILE *f;
    va_list ap;
    time_t now = time(NULL);
    rotate_log_if_needed();
    f = fopen(DEFAULT_LOG, "a");
    if (!f) return;
    fprintf(f, "%ld ", (long)now);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static int acquire_pid_file(void) {
    int fd = -1;
    int rc = hub_pidfile_acquire(PID_FILE, &fd);
    if (rc == 0) owns_pid_file = 1;
    if (rc < 0) return -1;
    return rc;
}

static void release_pid_file(void) {
    if (owns_pid_file) {
        unlink(PID_FILE);
        owns_pid_file = 0;
    }
}

static void stop_signal(int signo) {
    release_pid_file();
    _exit(128 + signo);
}

static void status_json_string(FILE *f, const char *s) {
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    fputc('"', f);
    while (*p) {
        if (*p == '"' || *p == '\\') {
            fputc('\\', f);
            fputc(*p, f);
        } else if (*p == '\n') {
            fputs("\\n", f);
        } else if (*p == '\r') {
            fputs("\\r", f);
        } else if (*p == '\t') {
            fputs("\\t", f);
        } else if (*p < 32) {
            fprintf(f, "\\u%04x", (unsigned int)*p);
        } else {
            fputc(*p, f);
        }
        p++;
    }
    fputc('"', f);
}

struct status_write {
    const char *state;
    const char *target;
    unsigned long sent;
    unsigned long skipped;
    const char *error;
};

static int write_status_file(FILE *f, void *ctx) {
    struct status_write *w = ctx;
    time_t now = time(NULL);
    fprintf(f, "{\"ok\":true,\"runtime\":true,\"pid\":%ld,\"updated\":%ld,\"state\":",
        (long)getpid(), (long)now);
    status_json_string(f, w->state ? w->state : "unknown");
    fputs(",\"target\":", f);
    status_json_string(f, w->target ? w->target : "");
    fprintf(f, ",\"sent\":%lu,\"skipped\":%lu,\"error\":", w->sent, w->skipped);
    status_json_string(f, w->error ? w->error : "");
    fputs("}\n", f);
    return 0;
}

static void write_status(const char *state, const char *target, unsigned long sent, unsigned long skipped, const char *error) {
    struct status_write w;
    w.state = state;
    w.target = target;
    w.sent = sent;
    w.skipped = skipped;
    w.error = error;
    (void)hub_write_atomic_stream(DEFAULT_STATUS, -1, ".new", 0, 0, 0, 0,
                                  write_status_file, &w);
}

static int extract_bt_addr(const char *text, char *out, size_t outlen) {
    const char *p = text;
    if (!text || !out || outlen < 18) return 0;
    out[0] = 0;
    while (*p) {
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            int i;
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcmp(candidate, "00:00:00:00:00:00") != 0) {
                snprintf(out, outlen, "%s", candidate);
                return 1;
            }
        }
        p++;
    }
    return 0;
}

static int read_target_file(char *type, size_t typelen, char *addr, size_t addrlen) {
    FILE *f = fopen(TARGET_FILE, "r");
    char line[160];
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        char *v;
        while (*line && isspace((unsigned char)*line)) memmove(line, line + 1, strlen(line));
        v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        while (*v && isspace((unsigned char)*v)) v++;
        line[strcspn(line, " \t\r\n")] = 0;
        v[strcspn(v, " \t\r\n")] = 0;
        if (strcmp(line, "type") == 0 && safe_bt_type(v)) snprintf(type, typelen, "%s", v);
        else if (strcmp(line, "bdaddr") == 0 && safe_bt_addr(v)) snprintf(addr, addrlen, "%s", v);
    }
    fclose(f);
    return safe_bt_addr(addr);
}

static int read_profile_file(char *type, size_t typelen) {
    FILE *f = fopen(PROFILE_FILE, "r");
    char line[96];
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        line[strcspn(line, " \t\r\n")] = 0;
        v[strcspn(v, " \t\r\n")] = 0;
        if (strcmp(line, "type") == 0 && safe_bt_type(v)) {
            snprintf(type, typelen, "%s", v);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int text_has_bt_addr(const char *text, const char *wanted) {
    const char *p = text;
    if (!text || !safe_bt_addr(wanted)) return 0;
    while (*p) {
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            int i;
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcasecmp(candidate, wanted) == 0) return 1;
        }
        p++;
    }
    return 0;
}

static int detect_connected_target(char *type, size_t typelen, char *addr, size_t addrlen) {
    FILE *p;
    char buf[512], all[2048], profile_type[40] = "", target_type[40] = "", target_addr[32] = "";
    size_t n = 0;
    addr[0] = 0;
    read_profile_file(profile_type, sizeof(profile_type));
    read_target_file(target_type, sizeof(target_type), target_addr, sizeof(target_addr));
    if (profile_type[0]) snprintf(type, typelen, "%s", profile_type);
    else if (target_type[0]) snprintf(type, typelen, "%s", target_type);
    else if (!type[0]) snprintf(type, typelen, "%s", "btkeyboard");
    p = popen("hcitool con 2>/dev/null", "r");
    if (p) {
        all[0] = 0;
        while (fgets(buf, sizeof(buf), p)) {
            size_t len = strlen(buf);
            if (n + len + 1 < sizeof(all)) {
                memcpy(all + n, buf, len);
                n += len;
                all[n] = 0;
            }
        }
        pclose(p);
        if (safe_bt_addr(target_addr) && text_has_bt_addr(all, target_addr)) {
            snprintf(addr, addrlen, "%s", target_addr);
            return 1;
        }
        if (extract_bt_addr(all, addr, addrlen)) return 1;
    }
    addr[0] = 0;
    return 0;
}

static int map_ascii(unsigned char ch, unsigned char *mod, unsigned char *usage) {
    *mod = 0;
    *usage = 0;
    if (ch >= 'a' && ch <= 'z') {
        *usage = (unsigned char)(0x04 + (ch - 'a'));
        return 1;
    }
    if (ch >= 'A' && ch <= 'Z') {
        *mod = 0x02;
        *usage = (unsigned char)(0x04 + (ch - 'A'));
        return 1;
    }
    if (ch >= '1' && ch <= '9') {
        *usage = (unsigned char)(0x1e + (ch - '1'));
        return 1;
    }
    if (ch == '0') { *usage = 0x27; return 1; }
    if (ch == '\n' || ch == '\r') { *usage = 0x28; return 1; }
    if (ch == '\t') { *usage = 0x2b; return 1; }
    if (ch == ' ') { *usage = 0x2c; return 1; }
    if (ch == '\b') { *usage = 0x2a; return 1; }
    if (ch == 0x7f) { *usage = 0x4c; return 1; }
    switch (ch) {
    case '!': *mod = 0x02; *usage = 0x1e; return 1;
    case '@': *mod = 0x02; *usage = 0x1f; return 1;
    case '#': *mod = 0x02; *usage = 0x20; return 1;
    case '$': *mod = 0x02; *usage = 0x21; return 1;
    case '%': *mod = 0x02; *usage = 0x22; return 1;
    case '^': *mod = 0x02; *usage = 0x23; return 1;
    case '&': *mod = 0x02; *usage = 0x24; return 1;
    case '*': *mod = 0x02; *usage = 0x25; return 1;
    case '(': *mod = 0x02; *usage = 0x26; return 1;
    case ')': *mod = 0x02; *usage = 0x27; return 1;
    case '-': *usage = 0x2d; return 1;
    case '_': *mod = 0x02; *usage = 0x2d; return 1;
    case '=': *usage = 0x2e; return 1;
    case '+': *mod = 0x02; *usage = 0x2e; return 1;
    case '[': *usage = 0x2f; return 1;
    case '{': *mod = 0x02; *usage = 0x2f; return 1;
    case ']': *usage = 0x30; return 1;
    case '}': *mod = 0x02; *usage = 0x30; return 1;
    case '\\': *usage = 0x31; return 1;
    case '|': *mod = 0x02; *usage = 0x31; return 1;
    case ';': *usage = 0x33; return 1;
    case ':': *mod = 0x02; *usage = 0x33; return 1;
    case '\'': *usage = 0x34; return 1;
    case '"': *mod = 0x02; *usage = 0x34; return 1;
    case '`': *usage = 0x35; return 1;
    case '~': *mod = 0x02; *usage = 0x35; return 1;
    case ',': *usage = 0x36; return 1;
    case '<': *mod = 0x02; *usage = 0x36; return 1;
    case '.': *usage = 0x37; return 1;
    case '>': *mod = 0x02; *usage = 0x37; return 1;
    case '/': *usage = 0x38; return 1;
    case '?': *mod = 0x02; *usage = 0x38; return 1;
    default: return 0;
    }
}

static int send_ascii_char(const char *type, const char *addr, unsigned char ch, int release_ms, int gap_ms) {
    unsigned char mod, usage;
    unsigned char report[10] = {0xa1, 0x01, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!map_ascii(ch, &mod, &usage)) return 0;
    report[2] = mod;
    report[4] = usage;
    if (send_report(type, addr, report, sizeof(report)) != 0) return -1;
    usleep((useconds_t)release_ms * 1000);
    if (send_report(type, addr, RELEASE_REPORT, sizeof(RELEASE_REPORT)) != 0) return -1;
    usleep((useconds_t)gap_ms * 1000);
    return 1;
}

static void ensure_fifo(const char *fifo) {
    struct stat st;
    if (stat(fifo, &st) == 0 && !S_ISFIFO(st.st_mode)) unlink(fifo);
    if (stat(fifo, &st) != 0) mkfifo(fifo, 0666);
    chmod(fifo, 0666);
}

int main(int argc, char **argv) {
    const char *fifo = DEFAULT_FIFO;
    char type[40] = "btkeyboard";
    char addr[32] = "";
    unsigned long sent = 0, skipped = 0;
    int gap_ms = 20, release_ms = 5;
    int i, lock_rc;
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) return run_self_test();
    for (i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--fifo=", 7) == 0) fifo = argv[i] + 7;
        else if (strncmp(argv[i], "--type=", 7) == 0 && safe_bt_type(argv[i] + 7)) snprintf(type, sizeof(type), "%s", argv[i] + 7);
        else if (strncmp(argv[i], "--gap-ms=", 9) == 0) gap_ms = atoi(argv[i] + 9);
        else if (strncmp(argv[i], "--release-ms=", 13) == 0) release_ms = atoi(argv[i] + 13);
    }
    if (gap_ms < 5) gap_ms = 5;
    if (gap_ms > 1000) gap_ms = 1000;
    if (release_ms < 2) release_ms = 2;
    if (release_ms > 100) release_ms = 100;

    lock_rc = acquire_pid_file();
    if (lock_rc > 0) {
        log_line("bthid keyboard runtime already running; duplicate start ignored");
        return 0;
    }
    if (lock_rc < 0) {
        log_line("bthid keyboard runtime could not acquire %s: %s", PID_FILE, strerror(errno));
        return 1;
    }
    atexit(release_pid_file);
    signal(SIGTERM, stop_signal);
    signal(SIGINT, stop_signal);

    ensure_fifo(fifo);
    log_line("bthid keyboard runtime start fifo=%s type=%s gap=%d release=%d", fifo, type, gap_ms, release_ms);

    for (;;) {
        int fd;
        if (!detect_connected_target(type, sizeof(type), addr, sizeof(addr))) {
            write_status("no_target", "", sent, skipped, "no live Bluetooth HID connection");
            sleep(1);
            continue;
        }
        fd = open(fifo, O_RDWR | O_NONBLOCK);
        if (fd < 0) {
            write_status("fifo_error", addr, sent, skipped, strerror(errno));
            sleep(1);
            continue;
        }
        write_status("listening", addr, sent, skipped, "");
        log_line("listening target=%s type=%s", addr, type);
        while (1) {
            fd_set rfds;
            struct timeval tv;
            unsigned char buf[256];
            ssize_t n;
            char latest_type[40] = "";
            char latest_addr[32] = "";
            FD_ZERO(&rfds);
            FD_SET(fd, &rfds);
            tv.tv_sec = 2;
            tv.tv_usec = 0;
            if (select(fd + 1, &rfds, NULL, NULL, &tv) <= 0) {
                if (!detect_connected_target(latest_type, sizeof(latest_type), latest_addr, sizeof(latest_addr)) ||
                    strcmp(latest_addr, addr) != 0) {
                    close(fd);
                    break;
                }
                write_status("listening", addr, sent, skipped, "");
                continue;
            }
            n = read(fd, buf, sizeof(buf));
            if (n <= 0) continue;
            for (i = 0; i < n; i++) {
                int rc;
                if (buf[i] >= 0x80) {
                    skipped++;
                    continue;
                }
                rc = send_ascii_char(type, addr, buf[i], release_ms, gap_ms);
                if (rc > 0) sent++;
                else if (rc == 0) skipped++;
                else {
                    char send_error[96];
                    skipped++;
                    if (last_native_code >= 0) {
                        snprintf(send_error, sizeof(send_error),
                            "Harmony HAL rejected bthid.report (code %d)", last_native_code);
                    } else {
                        snprintf(send_error, sizeof(send_error),
                            "Harmony HAL did not return a valid bthid.report response");
                    }
                    write_status("send_error", addr, sent, skipped, send_error);
                    log_line("send failed target=%s byte=%u native_code=%d",
                        addr, (unsigned int)buf[i], last_native_code);
                    close(fd);
                    fd = -1;
                    break;
                }
            }
            if (fd >= 0) write_status("listening", addr, sent, skipped, "");
            if (fd < 0) break;
        }
        if (fd >= 0) close(fd);
    }
}
