#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define HAL_PORT 16716
#define HAL_WAIT_SECONDS 8
#define LTCP_FRAME_SIZE 64
#define MAX_JSON_SIZE 16383
#define MAX_RESPONSE_SIZE 32768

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

static long long bthid_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int bthid_guard_begin(const char *cmd) {
    int fd, stamp;
    char text[32];
    ssize_t n;
    long long last = 0, wait_ms;
    if (strncmp(cmd, "bthid.", 6) != 0) return -1;
    fd = open(BTHID_LOCK_PATH, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            close(fd);
            return -1;
        }
    }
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
    flock(fd, LOCK_UN);
    close(fd);
}

static int send_all(int fd, const unsigned char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/*
 * hal answers rf.pairing only when its pairing window closes (up to 120 s).
 * Hang up before then and hal's pairing thread still finishes, then writes
 * its reply for a client hal has already dropped, so that one command waits
 * as long as its caller asks.  ir.cap is the same kind of wait: the reply
 * only arrives when a frame is captured (the web app gives it 15 s), so it
 * also waits as long as its caller asks.  Every other command keeps the 8 s
 * wait.
 */
static int hal_wait_seconds(const char *cmd, int timeout) {
    if ((strcmp(cmd, "rf.pairing") == 0 || strcmp(cmd, "ir.cap") == 0) &&
        timeout > HAL_WAIT_SECONDS) {
        return timeout;
    }
    return HAL_WAIT_SECONDS;
}

static int connect_hal(int wait_seconds) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    struct timeval tv;
    unsigned char hello = 0x06;

    if (fd < 0) {
        return -1;
    }

    tv.tv_sec = HAL_WAIT_SECONDS;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    tv.tv_sec = wait_seconds;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HAL_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    if (send_all(fd, &hello, 1) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static unsigned long read_number(const unsigned char *buf, size_t len) {
    unsigned long out = 0;
    size_t i;
    for (i = 0; i < len; i++) {
        out = (out << 8) | buf[i];
    }
    return out;
}

static int send_ltcp_command(int fd, const unsigned char *payload, size_t len) {
    unsigned char primary[6] = {0xff, 0x08, 0x00, 0x01, 0x01, 0x02};
    unsigned char secondary[3];
    size_t secondary_len;
    unsigned char *stream;
    size_t stream_len = 0;
    size_t pos = 0;

    if (len > MAX_JSON_SIZE) {
        fprintf(stderr, "payload too large\n");
        return -1;
    }

    secondary[0] = 0x01;
    if (len > 63) {
        secondary[1] = (unsigned char)(0x80 | 0x40 | ((len >> 8) & 0x3f));
        secondary[2] = (unsigned char)(len & 0xff);
        secondary_len = 3;
    } else {
        secondary[1] = (unsigned char)(0x80 | len);
        secondary_len = 2;
    }

    stream = (unsigned char *)malloc(sizeof(primary) + secondary_len + len);
    if (!stream) {
        return -1;
    }
    memcpy(stream + stream_len, primary, sizeof(primary));
    stream_len += sizeof(primary);
    memcpy(stream + stream_len, secondary, secondary_len);
    stream_len += secondary_len;
    memcpy(stream + stream_len, payload, len);
    stream_len += len;

    while (pos < stream_len) {
        unsigned char frame[LTCP_FRAME_SIZE];
        size_t chunk = stream_len - pos;
        if (chunk > sizeof(frame)) {
            chunk = sizeof(frame);
        }
        memset(frame, 0, sizeof(frame));
        memcpy(frame, stream + pos, chunk);
        if (send_all(fd, frame, sizeof(frame)) != 0) {
            free(stream);
            return -1;
        }
        pos += chunk;
    }
    free(stream);
    return 0;
}

static int append_payload(unsigned char **payload, size_t *payload_len,
                          const unsigned char *chunk, size_t chunk_len) {
    unsigned char *next = (unsigned char *)realloc(*payload, *payload_len + chunk_len + 1);
    if (!next) {
        return -1;
    }
    *payload = next;
    memcpy(*payload + *payload_len, chunk, chunk_len);
    *payload_len += chunk_len;
    (*payload)[*payload_len] = 0;
    return 0;
}

static size_t skip_frame_padding(const unsigned char *buf, size_t pos, size_t len) {
    size_t next_frame = ((pos / LTCP_FRAME_SIZE) + 1) * LTCP_FRAME_SIZE;
    size_t i;
    if (next_frame <= pos || next_frame >= len) {
        return pos;
    }
    for (i = pos; i < next_frame; i++) {
        if (buf[i] != 0) {
            return pos;
        }
    }
    return next_frame;
}

static int decode_ltcp_payload(const unsigned char *buf, size_t len,
                               unsigned char **payload, size_t *payload_len) {
    size_t pos = 0;
    unsigned int param_count, packets = 0, i;

    *payload = NULL;
    *payload_len = 0;

    if (len < 4 || buf[0] != 0xff) {
        return -1;
    }

    param_count = buf[3] & 0x3f;
    pos = 4;

    for (i = 0; i < param_count; i++) {
        unsigned int tag, plen;
        if (pos >= len) {
            return -1;
        }
        tag = buf[pos++];
        plen = tag & 0x3f;
        if (plen == 0) {
            while (pos < len && buf[pos] != 0) {
                pos++;
            }
            if (pos >= len) {
                return -1;
            }
            pos++;
        } else {
            if (pos + plen > len) {
                return -1;
            }
            packets = (unsigned int)read_number(buf + pos, plen);
            pos += plen;
        }
    }

    if (packets == 0) {
        return 0;
    }
    packets--;

    while (packets > 0 && pos + 2 <= len) {
        unsigned int hdr, chunk_len;
        pos = skip_frame_padding(buf, pos, len);
        if (pos + 2 > len) {
            return -1;
        }
        pos++;
        hdr = buf[pos++];
        if (hdr & 0x40) {
            if (pos >= len) {
                return -1;
            }
            chunk_len = ((hdr & 0x3f) << 8) | buf[pos++];
        } else {
            chunk_len = hdr & 0x3f;
        }
        if (pos + chunk_len > len) {
            return -1;
        }
        if (append_payload(payload, payload_len, buf + pos, chunk_len) != 0) {
            return -1;
        }
        pos += chunk_len;
        packets--;
    }
    if (packets > 0) {
        free(*payload);
        *payload = NULL;
        *payload_len = 0;
    }
    return 0;
}

static char *build_json(const char *cmd, const char *data, int timeout) {
    const char *template = "{\"id\":1,\"cmd\":\"%s\",\"data\":%s,\"timeout\":%d}";
    size_t len = strlen(template) + strlen(cmd) + strlen(data) + 32;
    char *json = (char *)malloc(len);
    if (!json) {
        return NULL;
    }
    snprintf(json, len, template, cmd, data, timeout);
    return json;
}

static char *trim_in_place(char *s) {
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

static int parse_hex_payload(const char *hex, unsigned char **out, size_t *outlen) {
    const char *p = hex;
    unsigned char *buf;
    size_t cap, len = 0;
    int high = -1;

    *out = NULL;
    *outlen = 0;
    if (!hex || !hex[0]) {
        return 0;
    }

    cap = strlen(hex) / 2 + 2;
    buf = (unsigned char *)malloc(cap);
    if (!buf) {
        return -1;
    }

    while (*p) {
        int v;
        if (*p == ' ' || *p == ':' || *p == '-' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
            continue;
        }
        if (*p == '0' && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            continue;
        }
        if (*p >= '0' && *p <= '9') v = *p - '0';
        else if (*p >= 'a' && *p <= 'f') v = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') v = *p - 'A' + 10;
        else {
            free(buf);
            return -1;
        }
        if (high < 0) {
            high = v;
        } else {
            if (len >= cap) {
                free(buf);
                return -1;
            }
            buf[len++] = (unsigned char)((high << 4) | v);
            high = -1;
        }
        p++;
    }
    if (high >= 0) {
        free(buf);
        return -1;
    }
    *out = buf;
    *outlen = len;
    return 0;
}

/* Length of the leading JSON value in a hal reply payload, starting at its
 * first '{' (strings and escapes respected). 0 when the payload has no
 * JSON head, so the whole payload is binary (ir.cap's timing array can
 * arrive this way). The bytes after the JSON head are hal's binary tail:
 * they may hold NULs, so callers must use the payload length, not strlen. */
static size_t json_prefix_len(const unsigned char *p, size_t n) {
    size_t i = 0, depth = 0;
    int in_str = 0, esc = 0, started = 0;
    while (i < n && p[i] != '{') i++;
    for (; i < n; i++) {
        unsigned char c = p[i];
        if (in_str) {
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') in_str = 1;
        else if (c == '{' || c == '[') { depth++; started = 1; }
        else if (c == '}' || c == ']') {
            if (depth == 0) return 0;
            if (--depth == 0 && started) return i + 1;
        }
    }
    return 0;
}

/* Start offset of the JSON head (its first '{'), or n when there is none. */
static size_t json_prefix_off(const unsigned char *p, size_t n) {
    size_t i = 0;
    while (i < n && p[i] != '{') i++;
    return i;
}

static void emit_payload(const unsigned char *payload, size_t payload_len,
                         int bin_hex, char *response, size_t response_len) {
    if (!bin_hex) {
        if (response && response_len) {
            size_t copy = payload_len < response_len - 1 ? payload_len : response_len - 1;
            memcpy(response, payload, copy);
            response[copy] = 0;
        } else {
            fwrite(payload, 1, payload_len, stdout);
            putchar('\n');
        }
        return;
    }
    {
        size_t off = json_prefix_off(payload, payload_len);
        size_t head = 0, bin_off, bin_len, i;
        /* json_prefix_len counts from the first '{'; add the offset. */
        if (off < payload_len) {
            size_t h = json_prefix_len(payload + off, payload_len - off);
            if (h) head = off + h;
            else head = payload_len; /* unbalanced: keep all text, no binary */
        }
        bin_off = head;
        bin_len = payload_len > bin_off ? payload_len - bin_off : 0;
        if (response && response_len) {
            size_t pos = 0;
            size_t copy = head < response_len - 1 ? head : response_len - 1;
            memcpy(response, payload, copy);
            pos = copy;
            if (pos + 8 < response_len) {
                memcpy(response + pos, "\nBINHEX:", 8);
                pos += 8;
            }
            for (i = 0; i < bin_len && pos + 2 < response_len; i++) {
                static const char *hexd = "0123456789ABCDEF";
                response[pos++] = hexd[(payload[bin_off + i] >> 4) & 15];
                response[pos++] = hexd[payload[bin_off + i] & 15];
            }
            if (pos + 1 < response_len) response[pos++] = '\n';
            response[pos < response_len ? pos : response_len - 1] = 0;
        } else {
            static const char *hexd = "0123456789ABCDEF";
            fwrite(payload, 1, head, stdout);
            fputs("\nBINHEX:", stdout);
            for (i = 0; i < bin_len; i++) {
                putchar(hexd[(payload[bin_off + i] >> 4) & 15]);
                putchar(hexd[payload[bin_off + i] & 15]);
            }
            putchar('\n');
        }
    }
}

static int run_ltcp_once_unguarded(const char *cmd, const char *data, int timeout, const char *payload_hex,
                                   char *response, size_t response_len, int bin_hex) {
    char *json;
    unsigned char *binary = NULL;
    unsigned char *request = NULL;
    int fd;
    unsigned char *buf;
    unsigned char *payload = NULL;
    size_t json_len, binary_len = 0, request_len;
    size_t total = 0, payload_len = 0;

    if (response && response_len) response[0] = 0;
    json = build_json(cmd, data, timeout);
    if (!json) {
        return 1;
    }
    json_len = strlen(json);
    if (payload_hex && payload_hex[0] && parse_hex_payload(payload_hex, &binary, &binary_len) != 0) {
        fprintf(stderr, "invalid binary payload hex\n");
        free(json);
        return 2;
    }
    request_len = json_len + binary_len;
    request = (unsigned char *)malloc(request_len ? request_len : 1);
    if (!request) {
        free(binary);
        free(json);
        return 1;
    }
    memcpy(request, json, json_len);
    if (binary_len) {
        memcpy(request + json_len, binary, binary_len);
    }

    fd = connect_hal(hal_wait_seconds(cmd, timeout));
    if (fd < 0) {
        perror("connect_hal");
        free(request);
        free(binary);
        free(json);
        return 1;
    }
    if (send_ltcp_command(fd, request, request_len) != 0) {
        perror("send_ltcp_command");
        close(fd);
        free(request);
        free(binary);
        free(json);
        return 1;
    }
    free(request);
    free(binary);
    free(json);

    buf = (unsigned char *)malloc(MAX_RESPONSE_SIZE);
    if (!buf) {
        close(fd);
        return 1;
    }

    while (total < MAX_RESPONSE_SIZE) {
        ssize_t n = recv(fd, buf + total, MAX_RESPONSE_SIZE - total, 0);
        unsigned char *complete_payload = NULL;
        size_t complete_payload_len = 0;
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            perror("recv");
            free(buf);
            close(fd);
            return 1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
        /*
         * HAL keeps LTCP sockets open after replying.  Waiting for EOF therefore
         * adds the full receive timeout to every command (twice for a key press
         * plus release).  Stop as soon as a complete LTCP payload is present.
         */
        if (decode_ltcp_payload(buf, total, &complete_payload,
                &complete_payload_len) == 0 && complete_payload) {
            payload = complete_payload;
            payload_len = complete_payload_len;
            break;
        }
        free(complete_payload);
    }
    close(fd);

    if (!payload &&
        (decode_ltcp_payload(buf, total, &payload, &payload_len) != 0 || !payload)) {
        fprintf(stderr, "decode_ltcp_payload failed (raw_len=%lu)\n", (unsigned long)total);
        free(payload);
        free(buf);
        return 2;
    }

    emit_payload(payload, payload_len, bin_hex, response, response_len);
    free(payload);
    free(buf);
    return 0;
}

static int run_ltcp_once(const char *cmd, const char *data, int timeout, const char *payload_hex,
                         char *response, size_t response_len, int bin_hex) {
    int guard = bthid_guard_begin(cmd);
    int rc = run_ltcp_once_unguarded(cmd, data, timeout, payload_hex, response, response_len, bin_hex);
    bthid_guard_end(guard, cmd);
    return rc;
}

static int json_reply_code(const char *json) {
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

static int json_reply_true(const char *json, const char *key) {
    char needle[96];
    const char *p, *colon;
    if (!json || !key || strlen(key) + 3 >= sizeof(needle)) return 0;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return 0;
    colon = strchr(p, ':');
    if (!colon) return 0;
    colon++;
    while (*colon && isspace((unsigned char)*colon)) colon++;
    return strncmp(colon, "true", 4) == 0;
}

static int json_reply_string(const char *json, const char *key,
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

static int ensure_bthid_report_ready(const char *data, int timeout) {
    char status[MAX_RESPONSE_SIZE], status_data[160];
    char type[48], expected_addr[32], current_addr[32];
    int rc, code;
    int status_timeout = timeout;
    type[0] = 0;
    expected_addr[0] = 0;
    current_addr[0] = 0;
    if (!json_reply_string(data, "type", type, sizeof(type)) ||
        !json_reply_string(data, "bdaddr", expected_addr,
            sizeof(expected_addr))) {
        fprintf(stderr, "refusing bthid.report with missing type or bdaddr\n");
        return 3;
    }
    snprintf(status_data, sizeof(status_data), "{\"type\":\"%s\"}", type);
    if (status_timeout < 1 || status_timeout > 4) status_timeout = 4;
    rc = run_ltcp_once(
        "bthid.status", status_data, status_timeout, NULL, status, sizeof(status), 0
    );
    code = rc == 0 ? json_reply_code(status) : -1;
    if (rc == 0 && code == 200 &&
        json_reply_true(status, "connected") &&
        json_reply_string(status, "bdaddr", current_addr,
            sizeof(current_addr)) &&
        strcasecmp(current_addr, expected_addr) == 0) {
        return 0;
    }
    fprintf(
        stderr,
        "refusing bthid.report while native HID state is not connected "
        "(status=%d, reply=%s)\n",
        code,
        status[0] ? status : "no response"
    );
    return 3;
}

static int run_sequence_file(const char *cmd, const char *data, int timeout, const char *path, int gap_ms,
                             char *last, size_t last_len, int *sent) {
    FILE *f = fopen(path, "r");
    char line[256];
    int rc = 0;
    if (!f) {
        perror("open sequence file");
        return 1;
    }
    if (sent) *sent = 0;
    if (last && last_len) last[0] = 0;
    if (gap_ms < 5) gap_ms = 5;
    if (gap_ms > 5000) gap_ms = 5000;
    while (fgets(line, sizeof(line), f)) {
        char *hex = trim_in_place(line);
        char *part, *save = NULL;
        int parts = 0;
        if (!hex[0] || hex[0] == '#') continue;
        part = strtok_r(hex, "|", &save);
        while (part) {
            part = trim_in_place(part);
            if (part[0]) {
                if (strcmp(cmd, "bthid.report") == 0) {
                    rc = ensure_bthid_report_ready(data, timeout);
                    if (rc != 0) break;
                }
                rc = run_ltcp_once(cmd, data, timeout, part, last, last_len, 0);
                if (rc != 0) break;
                if (sent) (*sent)++;
                parts++;
                if (save && *save) usleep(5000);
            }
            part = strtok_r(NULL, "|", &save);
        }
        if (rc != 0) break;
        if (parts <= 0) continue;
        usleep((useconds_t)gap_ms * 1000);
    }
    fclose(f);
    return rc;
}

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "sys.ping";
    const char *data = argc > 2 ? argv[2] : "{}";
    int timeout = argc > 3 ? atoi(argv[3]) : 5;
    const char *seq_file = NULL;
    int gap_ms = 20;
    int bin_hex = 0;
    int first_payload = 4;
    int i, sent = 0, rc;
    char last[MAX_RESPONSE_SIZE];

    for (i = 4; i < argc; i++) {
        if (strncmp(argv[i], "--gap-ms=", 9) == 0) {
            gap_ms = atoi(argv[i] + 9);
            first_payload = i + 1;
        } else if (strncmp(argv[i], "--seq-file=", 11) == 0) {
            seq_file = argv[i] + 11;
            first_payload = i + 1;
        } else if (strcmp(argv[i], "--bin-hex") == 0) {
            bin_hex = 1;
            first_payload = i + 1;
        } else {
            break;
        }
    }

    if (seq_file && seq_file[0]) {
        rc = run_sequence_file(cmd, data, timeout, seq_file, gap_ms, last, sizeof(last), &sent);
        if (rc != 0) return rc;
        printf("seq_sent=%d last=%s\n", sent, last[0] ? last : "no response");
        return 0;
    }

    if (first_payload < argc) {
        int multiple = (argc - first_payload) > 1;
        for (i = first_payload; i < argc; i++) {
            if (strcmp(cmd, "bthid.report") == 0) {
                rc = ensure_bthid_report_ready(data, timeout);
                if (rc != 0) return rc;
            }
            rc = run_ltcp_once(cmd, data, timeout, argv[i], last, sizeof(last), bin_hex);
            if (rc != 0) return rc;
            sent++;
            if (multiple) usleep((useconds_t)gap_ms * 1000);
        }
        if (multiple) {
            printf("seq_sent=%d last=%s\n", sent, last[0] ? last : "no response");
        } else {
            printf("%s\n", last[0] ? last : "no response");
        }
        return 0;
    }

    if (strcmp(cmd, "bthid.report") == 0) {
        rc = ensure_bthid_report_ready(data, timeout);
        if (rc != 0) return rc;
    }
    rc = run_ltcp_once(cmd, data, timeout, NULL, last, sizeof(last), bin_hex);
    if (rc != 0) return rc;
    printf("%s\n", last[0] ? last : "no response");
    return 0;
}
