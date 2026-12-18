/* Generic private-IPv4 HTTP device plugin worker (com.melodious.http).
 *
 * Behaviour and limits follow drpauldixon's PR #558, adapted to the plugin
 * framework's row-backed commands. The HTTP client and worker are new C.
 * There is no DNS, TLS, authentication, redirect handling, retry or polling.
 *
 * The supervisor allows one outstanding send per plugin. Valid commands are
 * therefore acknowledged as "queued" immediately. Each device has one active
 * request and four waiting commands; different devices progress concurrently
 * in this nonblocking poll loop. Final outcomes arrive in state.changed.
 *
 * Test hook: tools/http-devices-test/probe.c includes this file with connect
 * and poll substituted. Production builds use the real sockets below.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <ifaddrs.h>
#endif

#define VERSION "1.0.0"
#define IPC_FD 3
#define FRAME_MAX 32768
#define OUT_CAP (128 * 1024)
#define MAX_DEVICES 16
#define QUEUE_WAITING 4
#define QUEUE_SLOTS (QUEUE_WAITING + 1)
#define VALUES_MAX 8192
#define SET_MAX (64 * 1024)
#define ID_MAX 49
#define COMMAND_MAX 16
#define HTTP_PATH_MAX 1024
#define HEADER_VALUE_MAX 1024
#define BODY_MAX 2048
#define WIRE_MAX 4608
#define RESPONSE_MAX 4096
#define CONNECT_MS 1000
#define TOTAL_MS 2000

#ifndef HTTP_CONNECT
#define HTTP_CONNECT connect
#endif
#ifndef HTTP_POLL
#define HTTP_POLL poll
#endif

static int minor_ver = -1;
static int ipc_alive = 1;
static int stopping;
static long long stop_at;
static unsigned char in_buf[4 + FRAME_MAX];
static size_t in_n;
static unsigned char out_buf[OUT_CAP];
static size_t out_n, out_off;

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void secure_zero(void *ptr, size_t len) {
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len--) *p++ = 0;
}

static void logmsg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("http: ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

/* ---- bounded JSON reader ---- */
static const char *j_skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *j_skip_str(const char *p, const char *end) {
    if (p >= end || *p != '"') return p;
    p++;
    while (p < end) {
        if (*p == '\\' && p + 1 < end) { p += 2; continue; }
        if (*p == '"') return p + 1;
        p++;
    }
    return end;
}

static const char *j_skip_val(const char *p, const char *end) {
    p = j_skip_ws(p, end);
    if (p >= end) return end;
    if (*p == '"') return j_skip_str(p, end);
    if (*p == '{' || *p == '[') {
        char stack[16];
        int depth = 0;
        while (p < end) {
            if (*p == '"') { p = j_skip_str(p, end); continue; }
            if (*p == '{' || *p == '[') {
                if (depth >= (int)sizeof(stack)) return end;
                stack[depth++] = *p++;
                continue;
            }
            if (*p == '}' || *p == ']') {
                if (!depth || (stack[depth - 1] == '{' && *p != '}') ||
                    (stack[depth - 1] == '[' && *p != ']')) return end;
                depth--;
                p++;
                if (!depth) return p;
                continue;
            }
            p++;
        }
        return end;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static const char *j_obj_find(const char *obj, const char *end, const char *key,
                              const char **value_end) {
    const char *p = j_skip_ws(obj, end);
    size_t key_len = strlen(key);
    if (p >= end || *p != '{') return NULL;
    p++;
    for (;;) {
        p = j_skip_ws(p, end);
        if (p >= end || *p == '}') return NULL;
        if (*p != '"') return NULL;
        const char *key_end = j_skip_str(p, end);
        const char *colon = j_skip_ws(key_end, end);
        if (colon >= end || *colon != ':') return NULL;
        const char *value = j_skip_ws(colon + 1, end);
        const char *vend = j_skip_val(value, end);
        if (vend == end && value < end && *value != '"' && *value != '{' && *value != '[') return NULL;
        if ((size_t)(key_end - p - 2) == key_len && !memcmp(p + 1, key, key_len)) {
            if (value_end) *value_end = vend;
            return value;
        }
        p = j_skip_ws(vend, end);
        if (p < end && *p == ',') { p++; continue; }
        return NULL;
    }
}

static int hex_nibble(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex4(const char *p, const char *end, unsigned *value) {
    if (p + 4 > end) return -1;
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hex_nibble((unsigned char)p[i]);
        if (h < 0) return -1;
        v = (v << 4) | (unsigned)h;
    }
    *value = v;
    return 0;
}

static int put_utf8(unsigned cp, char *out, size_t cap, size_t *used) {
    unsigned char bytes[4];
    size_t n;
    if (!cp || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return -1;
    if (cp < 0x80) { bytes[0] = (unsigned char)cp; n = 1; }
    else if (cp < 0x800) {
        bytes[0] = 0xc0 | (cp >> 6); bytes[1] = 0x80 | (cp & 63); n = 2;
    } else if (cp < 0x10000) {
        bytes[0] = 0xe0 | (cp >> 12); bytes[1] = 0x80 | ((cp >> 6) & 63);
        bytes[2] = 0x80 | (cp & 63); n = 3;
    } else {
        bytes[0] = 0xf0 | (cp >> 18); bytes[1] = 0x80 | ((cp >> 12) & 63);
        bytes[2] = 0x80 | ((cp >> 6) & 63); bytes[3] = 0x80 | (cp & 63); n = 4;
    }
    if (*used + n + 1 > cap) return -1;
    memcpy(out + *used, bytes, n);
    *used += n;
    return 0;
}

static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
    size_t used = 0;
    if (!cap) return -1;
    out[0] = 0;
#define J_STRING_FAIL() do { out[0] = 0; return -1; } while (0)
    p = j_skip_ws(p, end);
    if (p >= end || *p != '"') J_STRING_FAIL();
    p++;
    while (p < end && *p != '"') {
        unsigned cp = (unsigned char)*p++;
        if (cp < 0x20) J_STRING_FAIL();
        /* Literal UTF-8 is already encoded; only Unicode escapes need encoding. */
        if (cp >= 0x80) {
            if (used + 2 > cap) J_STRING_FAIL();
            out[used++] = (char)cp;
            continue;
        }
        if (cp == '\\') {
            if (p >= end) J_STRING_FAIL();
            char escape = *p++;
            switch (escape) {
                case '"': cp = '"'; break;
                case '\\': cp = '\\'; break;
                case '/': cp = '/'; break;
                case 'b': cp = '\b'; break;
                case 'f': cp = '\f'; break;
                case 'n': cp = '\n'; break;
                case 'r': cp = '\r'; break;
                case 't': cp = '\t'; break;
                case 'u': {
                    unsigned first;
                    if (hex4(p, end, &first) < 0) J_STRING_FAIL();
                    p += 4;
                    cp = first;
                    if (first >= 0xd800 && first <= 0xdbff) {
                        unsigned second;
                        if (p + 6 > end || p[0] != '\\' || p[1] != 'u' ||
                            hex4(p + 2, end, &second) < 0 ||
                            second < 0xdc00 || second > 0xdfff) J_STRING_FAIL();
                        p += 6;
                        cp = 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
                    } else if (first >= 0xdc00 && first <= 0xdfff) J_STRING_FAIL();
                    if (put_utf8(cp, out, cap, &used) < 0) J_STRING_FAIL();
                    continue;
                }
                default: J_STRING_FAIL();
            }
        }
        if (put_utf8(cp, out, cap, &used) < 0) J_STRING_FAIL();
    }
    if (p >= end || *p != '"') J_STRING_FAIL();
    out[used] = 0;
#undef J_STRING_FAIL
    return 0;
}

static int j_obj_str(const char *obj, const char *end, const char *key,
                     char *out, size_t cap) {
    const char *vend = NULL;
    const char *value = j_obj_find(obj, end, key, &vend);
    if (!value) { if (cap) out[0] = 0; return -1; }
    return j_decode_str(value, vend, out, cap);
}

static int j_obj_int(const char *obj, const char *end, const char *key, int *out) {
    const char *vend = NULL;
    const char *value = j_obj_find(obj, end, key, &vend);
    if (!value || value >= vend || (size_t)(vend - value) >= 32) return -1;
    char buf[32];
    memcpy(buf, value, (size_t)(vend - value));
    buf[vend - value] = 0;
    char *after = NULL;
    errno = 0;
    double number = strtod(buf, &after);
    if (after == buf || !after || *after || errno == ERANGE || !isfinite(number) ||
        number < INT_MIN || number > INT_MAX || number != (double)(int)number) return -1;
    *out = (int)number;
    return 0;
}

static int optional_str(const char *obj, const char *end, const char *key,
                        char *out, size_t cap, int *present) {
    const char *vend = NULL;
    const char *value = j_obj_find(obj, end, key, &vend);
    *present = value != NULL;
    if (!value) { out[0] = 0; return 0; }
    return j_decode_str(value, vend, out, cap);
}

/* ---- bounded JSON output and hub IPC ---- */
struct sbuf { char *buf; size_t len, cap; int over; };

static void sb_init(struct sbuf *s, size_t cap) {
    memset(s, 0, sizeof(*s));
    s->buf = (char *)malloc(cap ? cap : 64);
    if (s->buf) { s->cap = cap; s->buf[0] = 0; } else s->over = 1;
}

static void sb_free(struct sbuf *s) { free(s->buf); memset(s, 0, sizeof(*s)); }

static void sb_raw(struct sbuf *s, const char *raw, size_t len) {
    if (s->over || !s->buf || len > s->cap - s->len - 1) { s->over = 1; return; }
    memcpy(s->buf + s->len, raw, len);
    s->len += len;
    s->buf[s->len] = 0;
}

static void sb(struct sbuf *s, const char *fmt, ...) {
    if (s->over || !s->buf) { s->over = 1; return; }
    va_list ap;
    va_start(ap, fmt);
    int wanted = vsnprintf(s->buf + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (wanted < 0 || (size_t)wanted >= s->cap - s->len) { s->over = 1; return; }
    s->len += (size_t)wanted;
}

static void sb_str(struct sbuf *s, const char *text) {
    sb(s, "\"");
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
        if (*p == '"' || *p == '\\') sb(s, "\\%c", *p);
        else if (*p == '\n') sb(s, "\\n");
        else if (*p == '\r') sb(s, "\\r");
        else if (*p == '\t') sb(s, "\\t");
        else if (*p < 0x20) sb(s, "\\u%04x", *p);
        else sb(s, "%c", *p);
    }
    sb(s, "\"");
}

static void put_be32(unsigned char *p, uint32_t value) {
    p[0] = (unsigned char)(value >> 24); p[1] = (unsigned char)(value >> 16);
    p[2] = (unsigned char)(value >> 8); p[3] = (unsigned char)value;
}

static int ipc_queue(const char *json, size_t len) {
    if (!ipc_alive || !len || len >= FRAME_MAX) return -1;
    size_t pending = out_n - out_off;
    if (pending + 4 + len > OUT_CAP) return -1;
    if (out_n + 4 + len > OUT_CAP) {
        memmove(out_buf, out_buf + out_off, pending);
        out_n = pending;
        out_off = 0;
    }
    put_be32(out_buf + out_n, (uint32_t)len);
    memcpy(out_buf + out_n + 4, json, len);
    out_n += 4 + len;
    return 0;
}

static void ipc_flush(void) {
    while (ipc_alive && out_off < out_n) {
        ssize_t written = send(IPC_FD, out_buf + out_off, out_n - out_off, 0);
        if (written > 0) { out_off += (size_t)written; continue; }
        if (written < 0 && errno == EINTR) continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        ipc_alive = 0;
        break;
    }
    if (out_off == out_n) out_off = out_n = 0;
}

static void reply_result(const char *id_raw, const char *result) {
    size_t cap = strlen(result) + 64;
    char *frame = (char *)malloc(cap);
    if (!frame) return;
    int len = snprintf(frame, cap, "{\"id\":%s,\"result\":%s}", id_raw, result);
    if (len > 0 && (size_t)len < cap) ipc_queue(frame, (size_t)len);
    free(frame);
}

static void reply_error(const char *id_raw, const char *code, const char *message) {
    struct sbuf s;
    sb_init(&s, 640);
    sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
    sb_str(&s, message ? message : "");
    sb(&s, "}}");
    if (!s.over) ipc_queue(s.buf, s.len);
    sb_free(&s);
}

/* ---- destination and command validation ---- */
static int ascii_alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static int valid_id(const char *id) {
    if (!id || !id[0] || strlen(id) >= ID_MAX ||
        !((id[0] >= 'a' && id[0] <= 'z') || (id[0] >= '0' && id[0] <= '9'))) return 0;
    for (const unsigned char *p = (const unsigned char *)id; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return 0;
    return 1;
}

static int valid_slot(const char *command) {
    if (!strcmp(command, "poweron") || !strcmp(command, "poweroff")) return 1;
    if (strncmp(command, "cmd", 3)) return 0;
    char *after = NULL;
    long slot = strtol(command + 3, &after, 10);
    char canonical[COMMAND_MAX];
    snprintf(canonical, sizeof(canonical), "cmd%ld", slot);
    return after && *after == 0 && after != command + 3 && slot >= 1 && slot <= 30 &&
           !strcmp(command, canonical);
}

static int valid_label(const char *label) {
    size_t len = strlen(label);
    if (!len || len > 48 || !ascii_alnum((unsigned char)label[0])) return 0;
    for (size_t i = 1; i < len; i++)
        if (!ascii_alnum((unsigned char)label[i]) && !strchr(" _.+-", label[i])) return 0;
    return 1;
}

static int private_destination(struct in_addr address) {
    uint32_t ip = ntohl(address.s_addr);
    return (ip >> 24) == 10 || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8;
}

/* SIOCGIFCONF uses the kernel's interface list, not /proc or DNS, and works
 * in the plugin jail. macOS uses getifaddrs for the host-side test build. */
static int hub_address(struct in_addr address) {
    if (address.s_addr == htonl(INADDR_LOOPBACK)) return 1;
#ifdef __APPLE__
    struct ifaddrs *list = NULL, *item;
    if (getifaddrs(&list) != 0) return 1;
    int local = 0;
    for (item = list; item; item = item->ifa_next) {
        if (item->ifa_addr && item->ifa_addr->sa_family == AF_INET &&
            ((struct sockaddr_in *)item->ifa_addr)->sin_addr.s_addr == address.s_addr) {
            local = 1;
            break;
        }
    }
    freeifaddrs(list);
    return local;
#else
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 1;
    char buffer[16384];
    struct ifconf config;
    memset(&config, 0, sizeof(config));
    config.ifc_len = sizeof(buffer);
    config.ifc_buf = buffer;
    int local = 1;
    if (ioctl(fd, SIOCGIFCONF, &config) == 0 && config.ifc_len >= 0 &&
        (size_t)config.ifc_len < sizeof(buffer)) {
        local = 0;
        for (int offset = 0; offset + (int)sizeof(struct ifreq) <= config.ifc_len;
             offset += (int)sizeof(struct ifreq)) {
            struct ifreq *request = (struct ifreq *)(buffer + offset);
            if (request->ifr_addr.sa_family == AF_INET &&
                ((struct sockaddr_in *)&request->ifr_addr)->sin_addr.s_addr == address.s_addr) {
                local = 1;
                break;
            }
        }
    }
    close(fd);
    return local;
#endif
}

static int parse_destination(const char *values, const char *end,
                             struct in_addr *address, unsigned *port,
                             char *host_header, size_t host_cap) {
    char host[16];
    if (j_obj_str(values, end, "host", host, sizeof(host)) < 0) {
        return -1;
    }
    char canonical[16];
    if (inet_pton(AF_INET, host, address) != 1 ||
        !inet_ntop(AF_INET, address, canonical, sizeof(canonical)) ||
        strcmp(canonical, host) || !private_destination(*address)) return -1;
    *port = 80;
    const char *port_end = NULL;
    if (j_obj_find(values, end, "port", &port_end)) {
        int number;
        if (j_obj_int(values, end, "port", &number) < 0 || number < 1 || number > 65535) return -1;
        *port = (unsigned)number;
    }
    if (*port == 80) snprintf(host_header, host_cap, "%s", host);
    else snprintf(host_header, host_cap, "%s:%u", host, *port);
    return 0;
}

struct command_fields {
    char method[5];
    char path[HTTP_PATH_MAX + 1];
    char content_type[HEADER_VALUE_MAX + 1];
    char accept[HEADER_VALUE_MAX + 1];
    char body[BODY_MAX + 1];
};

static int header_value_valid(const char *value) {
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if ((*p < 0x20 && *p != '\t') || *p == 0x7f) return 0;
    return 1;
}

static int parse_command_fields(const char *object, const char *end,
                                const char *method_key, const char *path_key,
                                const char *content_key, const char *accept_key,
                                const char *body_key, struct command_fields *fields) {
    memset(fields, 0, sizeof(*fields));
    snprintf(fields->method, sizeof(fields->method), "get");
    int present = 0;
    char method[5];
    if (optional_str(object, end, method_key, method, sizeof(method), &present) < 0)
        return -1;
    if (present) {
        if (!strcasecmp(method, "get")) snprintf(fields->method, sizeof(fields->method), "GET");
        else if (!strcasecmp(method, "post")) snprintf(fields->method, sizeof(fields->method), "POST");
        else return -1;
    } else snprintf(fields->method, sizeof(fields->method), "GET");

    if (j_obj_str(object, end, path_key, fields->path, sizeof(fields->path)) < 0 ||
        !fields->path[0] || strlen(fields->path) > HTTP_PATH_MAX) return -1;
    if (fields->path[0] == '?') {
        size_t len = strlen(fields->path);
        if (len + 2 > sizeof(fields->path)) return -1;
        memmove(fields->path + 1, fields->path, len + 1);
        fields->path[0] = '/';
    }
    if (fields->path[0] != '/') return -1;
    for (const unsigned char *p = (const unsigned char *)fields->path; *p; p++)
        if (*p <= 0x20 || *p >= 0x7f || *p == '#' || *p == '\\') return -1;

    if (optional_str(object, end, content_key, fields->content_type,
                     sizeof(fields->content_type), &present) < 0) return -1;
    if (optional_str(object, end, accept_key, fields->accept,
                     sizeof(fields->accept), &present) < 0) return -1;
    if (!header_value_valid(fields->content_type) || !header_value_valid(fields->accept)) return -1;
    size_t headers_len = 0;
    if (fields->content_type[0]) headers_len += strlen("Content-Type: \r\n") + strlen(fields->content_type);
    if (fields->accept[0]) headers_len += strlen("Accept: \r\n") + strlen(fields->accept);
    if (headers_len > HEADER_VALUE_MAX) return -1;

    if (optional_str(object, end, body_key, fields->body, sizeof(fields->body), &present) < 0)
        return -1;
    if (present && fields->body[0] && strcmp(fields->method, "POST")) return -1;
    return 0;
}

/* Find a used custom row. Empty-label rows are omitted just as they are by
 * the framework projection. The returned row remains in the IPC frame. */
static const char *custom_row(const char *values, const char *end, const char *wanted,
                              const char **row_end, const char **error) {
    const char *rows_end = NULL;
    const char *rows = j_obj_find(values, end, "commands", &rows_end);
    *row_end = NULL;
    *error = NULL;
    if (!rows) return NULL;
    const char *p = j_skip_ws(rows, rows_end);
    if (p >= rows_end || *p != '[') { *error = "Custom commands must be a table."; return NULL; }
    p++;
    const char *found = NULL;
    while (p < rows_end) {
        p = j_skip_ws(p, rows_end);
        if (p < rows_end && *p == ']') break;
        const char *current_end = j_skip_val(p, rows_end);
        if (current_end == rows_end) { *error = "Invalid custom command table."; return NULL; }
        char label[49];
        const char *label_end = NULL;
        const char *label_value = j_obj_find(p, current_end, "label", &label_end);
        if (label_value) {
            if (j_decode_str(label_value, label_end, label, sizeof(label)) < 0) {
                *error = "Invalid command label.";
                return NULL;
            }
        } else label[0] = 0;
        if (label[0]) {
            char slot[COMMAND_MAX];
            if (!valid_label(label) || j_obj_str(p, current_end, "slot", slot, sizeof(slot)) < 0 ||
                !valid_slot(slot) || strcmp(slot, "poweron") == 0 || strcmp(slot, "poweroff") == 0) {
                *error = "Invalid custom command label or slot.";
                return NULL;
            }
            if (!strcmp(slot, wanted)) {
                if (found) { *error = "Each custom command slot may be used only once."; return NULL; }
                found = p;
                *row_end = current_end;
            }
        }
        p = j_skip_ws(current_end, rows_end);
        if (p < rows_end && *p == ',') { p++; continue; }
        if (p < rows_end && *p == ']') break;
        *error = "Invalid custom command table.";
        return NULL;
    }
    return found;
}

static const char *build_request(const char *values, const char *end, const char *command,
                                 struct in_addr *address, unsigned *port,
                                 char *wire, size_t wire_cap, size_t *wire_len) {
    char host_header[24];
    if (parse_destination(values, end, address, port, host_header, sizeof(host_header)) < 0)
        return "Use a canonical private IPv4 address and a valid port.";
    struct command_fields fields;
    if (!strcmp(command, "poweron") || !strcmp(command, "poweroff")) {
        char method_key[32], path_key[32], content_key[32], accept_key[32], body_key[32];
        snprintf(method_key, sizeof(method_key), "%smethod", command);
        snprintf(path_key, sizeof(path_key), "%spath", command);
        snprintf(content_key, sizeof(content_key), "%scontenttype", command);
        snprintf(accept_key, sizeof(accept_key), "%saccept", command);
        snprintf(body_key, sizeof(body_key), "%sbody", command);
        if (parse_command_fields(values, end, method_key, path_key, content_key,
                                 accept_key, body_key, &fields) < 0)
            return "Check the power command method, path, headers and body.";
    } else {
        const char *row_end = NULL, *error = NULL;
        const char *row = custom_row(values, end, command, &row_end, &error);
        if (error) return error;
        if (!row) return "Unknown HTTP command.";
        if (parse_command_fields(row, row_end, "method", "path", "contenttype",
                                 "accept", "body", &fields) < 0)
            return "Check the command method, path, headers and body.";
    }
    char headers[HEADER_VALUE_MAX + 1] = "";
    if (fields.content_type[0]) {
        int n = snprintf(headers, sizeof(headers), "Content-Type: %s\r\n", fields.content_type);
        if (n < 0 || (size_t)n >= sizeof(headers)) return "Headers exceed 1024 bytes.";
    }
    if (fields.accept[0]) {
        size_t used = strlen(headers);
        int n = snprintf(headers + used, sizeof(headers) - used, "Accept: %s\r\n", fields.accept);
        if (n < 0 || (size_t)n >= sizeof(headers) - used) return "Headers exceed 1024 bytes.";
    }
    int length = snprintf(wire, wire_cap,
        "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n%sContent-Length: %zu\r\n\r\n%s",
        fields.method, fields.path, host_header, headers, strlen(fields.body), fields.body);
    if (length < 0 || (size_t)length >= wire_cap) return "Request too long.";
    *wire_len = (size_t)length;
    return NULL;
}

/* ---- device records and final outcomes ---- */
struct pending_command {
    char command[COMMAND_MAX];
    struct in_addr address;
    unsigned port;
    size_t wire_len;
    char wire[WIRE_MAX];
};

struct device {
    int used;
    char id[ID_MAX];
    char values[VALUES_MAX + 1];
    size_t values_len;
    char revision[ID_MAX];
    int reachable;
    unsigned long keys_sent;
    unsigned long connects;
    char error[192];
    int active;
    int fd;
    int connecting;
    size_t wire_sent;
    long long deadline;
    long long connect_deadline;
    size_t response_len;
    char response[RESPONSE_MAX + 1];
    struct pending_command queue[QUEUE_SLOTS];
    unsigned count;
};

static struct device devices[MAX_DEVICES];

static struct device *device_by_id(const char *id, int create) {
    struct device *free_device = NULL;
    unsigned used = 0;
    for (unsigned i = 0; i < MAX_DEVICES; i++) {
        struct device *d = &devices[i];
        if (d->used && !strcmp(d->id, id)) return d;
        if (d->used) used++;
        else if (!free_device) free_device = d;
    }
    if (!create || !free_device || used >= MAX_DEVICES) return NULL;
    memset(free_device, 0, sizeof(*free_device));
    free_device->used = 1;
    free_device->fd = -1;
    snprintf(free_device->id, sizeof(free_device->id), "%s", id);
    snprintf(free_device->error, sizeof(free_device->error), "No command has been sent.");
    return free_device;
}

static void device_clear(struct device *d) {
    if (d->fd >= 0) close(d->fd);
    secure_zero(d, sizeof(*d));
    d->fd = -1;
}

static void device_state_json(struct sbuf *s, const struct device *d, int with_id) {
    if (with_id) { sb(s, "\"deviceId\":"); sb_str(s, d->id); sb(s, ","); }
    sb(s, "\"reachable\":%s,\"keys_sent\":%lu,\"connects\":%lu,\"error\":",
       d->reachable ? "true" : "false", d->keys_sent, d->connects);
    sb_str(s, d->error);
}

static void emit_state(struct device *d) {
    struct sbuf s;
    sb_init(&s, 1024);
    sb(&s, "{\"event\":\"state.changed\",\"params\":{");
    device_state_json(&s, d, 1);
    sb(&s, "}}");
    if (!s.over) ipc_queue(s.buf, s.len);
    sb_free(&s);
}

static void reject_command(struct device *d, const char *command, const char *message) {
    if (!d) return;
    snprintf(d->error, sizeof(d->error), "%s: HTTP 0; failed (%s)", command, message);
    logmsg("device %s command %s: HTTP 0; failed (%s)", d->id, command, message);
    emit_state(d);
}

static void finish_active(struct device *d, const char *error, int status, int reachable) {
    if (!d->active) return;
    char command[COMMAND_MAX];
    snprintf(command, sizeof(command), "%s", d->queue[0].command);
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
    d->active = 0;
    d->connecting = 0;
    int success = !error && status >= 200 && status < 300;
    if (reachable >= 0) d->reachable = reachable;
    if (success) d->keys_sent++;
    if (status > 0) {
        snprintf(d->error, sizeof(d->error), "%s: HTTP %d; %s",
                 command, status, success ? "success" : "failed");
        logmsg("device %s command %s: HTTP %d; %s", d->id, command, status,
               success ? "success" : "failed");
    } else {
        snprintf(d->error, sizeof(d->error), "%s: HTTP 0; failed (%s)",
                 command, error ? error : "Request failed.");
        logmsg("device %s command %s: HTTP 0; failed (%s)", d->id, command,
               error ? error : "Request failed.");
    }
    emit_state(d);
    if (d->count) {
        d->count--;
        if (d->count) memmove(&d->queue[0], &d->queue[1], d->count * sizeof(d->queue[0]));
        secure_zero(&d->queue[d->count], sizeof(d->queue[0]));
    }
    d->wire_sent = 0;
    d->response_len = 0;
}

static int store_values(struct device *target, const char *values, size_t len) {
    if (len > VALUES_MAX) return -1;
    size_t total = 0;
    for (unsigned i = 0; i < MAX_DEVICES; i++) {
        struct device *d = &devices[i];
        if (!d->used) continue;
        size_t current = d == target ? len : d->values_len;
        if (current) total += current + strlen(d->id) + 64;
    }
    if (total > SET_MAX) return -1;
    if (len) memcpy(target->values, values, len);
    target->values[len] = 0;
    target->values_len = len;
    return 0;
}

/* ---- nonblocking HTTP/1.1 transactions ---- */
static void start_device(struct device *d) {
    if (d->active || !d->count) return;
    d->active = 1;
    d->wire_sent = 0;
    d->response_len = 0;
    d->deadline = now_ms() + TOTAL_MS;
    d->connect_deadline = d->deadline - TOTAL_MS + CONNECT_MS;
    struct pending_command *pending = &d->queue[0];
    if (!private_destination(pending->address) || hub_address(pending->address)) {
        finish_active(d, "Destination is not allowed.", 0, -1);
        return;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { finish_active(d, "Could not open socket.", 0, 0); return; }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        finish_active(d, "Socket setup failed.", 0, 0);
        return;
    }
    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_port = htons((uint16_t)pending->port);
    target.sin_addr = pending->address;
    d->fd = fd;
    if (HTTP_CONNECT(fd, (struct sockaddr *)&target, sizeof(target)) == 0) {
        d->connecting = 0;
        d->connects++;
    } else if (errno == EINPROGRESS) d->connecting = 1;
    else finish_active(d, "Connection failed.", 0, 0);
}

static int response_header_end(const char *buffer, size_t len) {
    for (size_t i = 0; i + 3 < len; i++)
        if (buffer[i] == '\r' && buffer[i + 1] == '\n' &&
            buffer[i + 2] == '\r' && buffer[i + 3] == '\n') return (int)i + 4;
    return 0;
}

static int response_status(const char *buffer, size_t len) {
    if (len < 13 || (memcmp(buffer, "HTTP/1.1 ", 9) && memcmp(buffer, "HTTP/1.0 ", 9))) return -1;
    if (buffer[9] < '0' || buffer[9] > '9' || buffer[10] < '0' || buffer[10] > '9' ||
        buffer[11] < '0' || buffer[11] > '9' || (buffer[12] != ' ' && buffer[12] != '\r')) return -1;
    return (buffer[9] - '0') * 100 + (buffer[10] - '0') * 10 + buffer[11] - '0';
}

static void poll_device(struct device *d, short events, long long now) {
    if (!d->active) return;
    if (d->connecting && now >= d->connect_deadline) {
        finish_active(d, "Connection timed out.", 0, 0);
        return;
    }
    if (now >= d->deadline) {
        finish_active(d, d->wire_sent < d->queue[0].wire_len ? "Send timed out." : "Response timed out.", 0, 0);
        return;
    }
    if (events & POLLNVAL) { finish_active(d, "Socket failed.", 0, 0); return; }
    if (d->connecting) {
        if (!(events & (POLLOUT | POLLERR | POLLHUP))) return;
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(d->fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error) {
            finish_active(d, "Connection failed.", 0, 0);
            return;
        }
        d->connecting = 0;
        d->connects++;
    }
    struct pending_command *pending = &d->queue[0];
    while (d->wire_sent < pending->wire_len) {
        if (!(events & POLLOUT) && d->wire_sent) break;
        ssize_t written = send(d->fd, pending->wire + d->wire_sent,
                               pending->wire_len - d->wire_sent, 0);
        if (written > 0) { d->wire_sent += (size_t)written; events |= POLLOUT; continue; }
        if (written < 0 && errno == EINTR) continue;
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        finish_active(d, "Send failed.", 0, 0);
        return;
    }
    if (d->wire_sent < pending->wire_len) return;
    for (;;) {
        if (d->response_len >= RESPONSE_MAX) {
            finish_active(d, "Response headers too large.", 0, d->response_len ? 1 : 0);
            return;
        }
        ssize_t got = recv(d->fd, d->response + d->response_len,
                           RESPONSE_MAX - d->response_len, 0);
        if (got > 0) {
            d->response_len += (size_t)got;
            d->response[d->response_len] = 0;
            if (response_header_end(d->response, d->response_len)) {
                int status = response_status(d->response, d->response_len);
                if (status < 0) { finish_active(d, "Invalid HTTP response.", 0, 1); return; }
                /* Headers are enough. Bodies and Location are never read or followed. */
                finish_active(d, status >= 200 && status < 300 ? NULL : "Device returned an HTTP error.",
                              status, 1);
                return;
            }
            continue;
        }
        if (got == 0) { finish_active(d, "Incomplete response.", 0, d->response_len ? 1 : 0); return; }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        finish_active(d, "Response failed.", 0, d->response_len ? 1 : 0);
        return;
    }
}

/* ---- request handlers ---- */
static int configuration_values(const char *params, const char *pend,
                                const char **values, const char **values_end,
                                size_t *configuration_len, int require_configuration) {
    const char *configuration_end = NULL;
    const char *configuration = j_obj_find(params, pend, "configuration", &configuration_end);
    if (configuration) {
        *configuration_len = (size_t)(configuration_end - configuration);
        *values = j_obj_find(configuration, configuration_end, "values", values_end);
        return *values != NULL ? 0 : -1;
    }
    if (require_configuration) return -1;
    *configuration_len = 0;
    *values = j_obj_find(params, pend, "values", values_end);
    if (!*values) { *values = params; *values_end = pend; }
    return 0;
}

static void on_send(const char *id_raw, const char *params, const char *pend) {
    char id[ID_MAX] = "", command[COMMAND_MAX] = "", phase[16] = "fire";
    j_obj_str(params, pend, "deviceId", id, sizeof(id));
    j_obj_str(params, pend, "commandId", command, sizeof(command));
    if (!command[0]) j_obj_str(params, pend, "command", command, sizeof(command));
    j_obj_str(params, pend, "phase", phase, sizeof(phase));
    if (!valid_id(id) || !valid_slot(command) || strcmp(phase, "fire")) {
        reply_error(id_raw, "invalid", "Choose a saved HTTP device and a one-shot command.");
        return;
    }
    const char *values = NULL, *values_end = NULL;
    size_t configuration_len = 0;
    if (configuration_values(params, pend, &values, &values_end, &configuration_len, 1) < 0 ||
        configuration_len > VALUES_MAX || (size_t)(values_end - values) > VALUES_MAX) {
        reply_error(id_raw, "invalid", "The HTTP device settings are invalid or too large.");
        return;
    }
    struct pending_command pending;
    memset(&pending, 0, sizeof(pending));
    snprintf(pending.command, sizeof(pending.command), "%s", command);
    const char *error = build_request(values, values_end, command, &pending.address,
                                      &pending.port, pending.wire, sizeof(pending.wire),
                                      &pending.wire_len);
    if (!error && hub_address(pending.address)) error = "The hub cannot be the target.";
    struct device *d = device_by_id(id, 0);
    if (error) {
        if (d) reject_command(d, command, error);
        else logmsg("device %s command %s: HTTP 0; failed (%s)", id, command, error);
        reply_error(id_raw, "invalid", error);
        return;
    }
    int created = 0;
    if (!d) { d = device_by_id(id, 1); created = 1; }
    if (!d) {
        logmsg("device %s command %s: HTTP 0; failed (device limit)", id, command);
        reply_error(id_raw, "conflict", "This hub already has 16 HTTP devices.");
        return;
    }
    if (d->count >= QUEUE_SLOTS) {
        reject_command(d, command, "Queue full; command dropped.");
        reply_error(id_raw, "busy", "This HTTP device has four commands waiting; try again later.");
        return;
    }
    if (store_values(d, values, (size_t)(values_end - values)) < 0) {
        logmsg("device %s command %s: HTTP 0; failed (set limit)", id, command);
        if (created) device_clear(d);
        reply_error(id_raw, "conflict", "The HTTP device set exceeds 64 KiB.");
        return;
    }
    d->queue[d->count++] = pending;
    secure_zero(&pending, sizeof(pending));
    reply_result(id_raw, "{\"outcome\":\"queued\"}");
    logmsg("device %s command %s: queued", d->id, command);
    start_device(d);
}

static void on_state_get(const char *id_raw, const char *params, const char *pend) {
    char id[ID_MAX] = "";
    j_obj_str(params, pend, "deviceId", id, sizeof(id));
    struct sbuf s;
    sb_init(&s, VALUES_MAX + 1024);
    if (id[0]) {
        if (!valid_id(id)) { sb_free(&s); reply_error(id_raw, "invalid", "No such HTTP device."); return; }
        struct device *d = device_by_id(id, 1);
        if (!d) { sb_free(&s); reply_error(id_raw, "conflict", "This hub already has 16 HTTP devices."); return; }
        sb(&s, "{");
        device_state_json(&s, d, 0);
        sb(&s, "}");
    } else {
        sb(&s, "{\"devices\":[");
        const char *comma = "";
        for (unsigned i = 0; i < MAX_DEVICES; i++) {
            struct device *d = &devices[i];
            if (!d->used) continue;
            sb(&s, "%s{", comma);
            device_state_json(&s, d, 1);
            sb(&s, "}");
            comma = ",";
        }
        sb(&s, "]}");
    }
    if (s.over) reply_error(id_raw, "failed", "The HTTP state list is too large.");
    else reply_result(id_raw, s.buf);
    sb_free(&s);
}

static int validate_all(const char *values, const char *end) {
    struct in_addr address;
    unsigned port;
    char host[24];
    if (parse_destination(values, end, &address, &port, host, sizeof(host)) < 0) return -1;
    char wire[WIRE_MAX];
    size_t wire_len;
    for (unsigned slot = 0; slot <= 31; slot++) {
        char command[COMMAND_MAX];
        if (!slot) snprintf(command, sizeof(command), "poweron");
        else if (slot == 1) snprintf(command, sizeof(command), "poweroff");
        else snprintf(command, sizeof(command), "cmd%u", slot - 1);
        const char *row_end = NULL, *row_error = NULL;
        if (slot >= 2 && !custom_row(values, end, command, &row_end, &row_error)) {
            if (row_error) return -1;
            continue;
        }
        if (build_request(values, end, command, &address, &port, wire, sizeof(wire), &wire_len)) return -1;
    }
    /* Labels are unique case-insensitively, including the two fixed labels. */
    for (unsigned one = 1; one <= 30; one++) {
        char first_id[COMMAND_MAX];
        snprintf(first_id, sizeof(first_id), "cmd%u", one);
        const char *first_end = NULL, *error = NULL;
        const char *first = custom_row(values, end, first_id, &first_end, &error);
        if (error) return -1;
        if (!first) continue;
        char first_label[49], first_slot[COMMAND_MAX];
        if (j_obj_str(first, first_end, "label", first_label, sizeof(first_label)) < 0 ||
            j_obj_str(first, first_end, "slot", first_slot, sizeof(first_slot)) < 0) return -1;
        if (!strcasecmp(first_label, "Power On") || !strcasecmp(first_label, "Power Off")) return -1;
        for (unsigned two = one + 1; two <= 30; two++) {
            char second_id[COMMAND_MAX];
            snprintf(second_id, sizeof(second_id), "cmd%u", two);
            const char *second_end = NULL;
            const char *second = custom_row(values, end, second_id, &second_end, &error);
            if (error) return -1;
            if (!second) continue;
            char second_label[49], second_slot[COMMAND_MAX];
            if (j_obj_str(second, second_end, "label", second_label, sizeof(second_label)) < 0 ||
                j_obj_str(second, second_end, "slot", second_slot, sizeof(second_slot)) < 0) return -1;
            if (!strcasecmp(first_label, second_label) || !strcmp(first_slot, second_slot)) return -1;
        }
    }
    return 0;
}

static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
    const char *values = NULL, *values_end = NULL;
    size_t configuration_len = 0;
    if (configuration_values(params, pend, &values, &values_end, &configuration_len, 0) < 0 ||
        configuration_len > VALUES_MAX || (size_t)(values_end - values) > VALUES_MAX ||
        validate_all(values, values_end) < 0)
        reply_error(id_raw, "invalid", "Check the address, port, power commands and custom command table.");
    else reply_result(id_raw, "{\"valid\":true}");
}

static void on_settings_apply(const char *id_raw, const char *params, const char *pend) {
    char id[ID_MAX] = "";
    j_obj_str(params, pend, "deviceId", id, sizeof(id));
    if (!valid_id(id)) { reply_error(id_raw, "invalid", "No such HTTP device."); return; }
    const char *values = NULL, *values_end = NULL;
    size_t configuration_len = 0;
    if (configuration_values(params, pend, &values, &values_end, &configuration_len, 0) < 0 ||
        configuration_len > VALUES_MAX || (size_t)(values_end - values) > VALUES_MAX ||
        validate_all(values, values_end) < 0) {
        reply_error(id_raw, "invalid", "Check the address, port, power commands and custom command table.");
        return;
    }
    struct device *d = device_by_id(id, 0);
    int created = 0;
    if (!d) { d = device_by_id(id, 1); created = 1; }
    if (!d) { reply_error(id_raw, "conflict", "This hub already has 16 HTTP devices."); return; }
    if (store_values(d, values, (size_t)(values_end - values)) < 0) {
        if (created) device_clear(d);
        reply_error(id_raw, "conflict", "The HTTP device set exceeds 64 KiB.");
        return;
    }
    char revision[ID_MAX] = "";
    if (j_obj_str(params, pend, "revision", revision, sizeof(revision)) == 0)
        snprintf(d->revision, sizeof(d->revision), "%s", revision);
    reply_result(id_raw, "{}");
    logmsg("device %s: settings applied", d->id);
}

static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
    char id[ID_MAX] = "";
    j_obj_str(params, pend, "deviceId", id, sizeof(id));
    struct device *d = device_by_id(id, 0);
    if (!d || !d->values_len) { reply_error(id_raw, "invalid", "No saved HTTP device settings."); return; }
    struct sbuf s;
    sb_init(&s, VALUES_MAX + 1024);
    sb(&s, "{\"deviceId\":");
    sb_str(&s, d->id);
    sb(&s, ",\"revision\":");
    sb_str(&s, d->revision);
    sb(&s, ",\"values\":");
    sb_raw(&s, d->values, d->values_len);
    sb(&s, "}");
    if (s.over) reply_error(id_raw, "failed", "The HTTP settings are too large.");
    else reply_result(id_raw, s.buf);
    sb_free(&s);
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
    char id[ID_MAX] = "";
    j_obj_str(params, pend, "deviceId", id, sizeof(id));
    struct device *d = device_by_id(id, 0);
    if (d) {
        logmsg("device %s: forgotten", d->id);
        device_clear(d);
    }
    reply_result(id_raw, "{}");
}

static void on_hello(const char *id_raw, const char *params, const char *pend) {
    int major = 0, min_minor = 0, max_minor = 0;
    j_obj_int(params, pend, "major", &major);
    j_obj_int(params, pend, "minMinor", &min_minor);
    j_obj_int(params, pend, "maxMinor", &max_minor);
    if (major != 1 || min_minor > 2 || max_minor < 2) {
        reply_error(id_raw, "unsupported", "HTTP row commands require plugin protocol 1.2.");
        return;
    }
    minor_ver = 2;
    reply_result(id_raw, "{\"major\":1,\"minor\":2}");
}

static void handle_request(const char *id_raw, const char *method,
                           const char *params, const char *pend) {
    if (!strcmp(method, "hello")) {
        if (minor_ver >= 0) reply_error(id_raw, "conflict", "Hello was already negotiated.");
        else on_hello(id_raw, params, pend);
        return;
    }
    if (minor_ver < 0) { reply_error(id_raw, "unsupported", "Hello must come first."); return; }
    if (!strcmp(method, "health")) reply_result(id_raw, "{\"ready\":true}");
    else if (!strcmp(method, "stop")) {
        reply_result(id_raw, "{}");
        stopping = 1;
        stop_at = now_ms() + 250;
    } else if (!strcmp(method, "send")) on_send(id_raw, params, pend);
    else if (!strcmp(method, "state.get")) on_state_get(id_raw, params, pend);
    else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
    else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, pend);
    else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
    else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, pend);
    else if (!strcmp(method, "discover.start") || !strcmp(method, "discover.status") ||
             !strcmp(method, "discover.cancel"))
        reply_result(id_raw, "{\"searching\":false,\"found\":[]}");
    else if (!strcmp(method, "pair.status")) reply_result(id_raw, "{\"state\":\"idle\"}");
    else if (!strcmp(method, "pair.cancel")) reply_result(id_raw, "{}");
    else reply_error(id_raw, "unsupported", "HTTP devices have no pairing, discovery or custom actions.");
}

static void handle_frame(const char *message, size_t len) {
    const char *end = message + len;
    const char *id_end = NULL;
    const char *id_value = j_obj_find(message, end, "id", &id_end);
    char id_raw[24] = "";
    if (id_value && id_end > id_value && (size_t)(id_end - id_value) < sizeof(id_raw)) {
        memcpy(id_raw, id_value, (size_t)(id_end - id_value));
        id_raw[id_end - id_value] = 0;
        for (const char *p = id_raw; *p; p++) {
            if (!isdigit((unsigned char)*p)) { id_raw[0] = 0; break; }
        }
    }
    char method[40] = "";
    if (!id_raw[0] || j_obj_str(message, end, "method", method, sizeof(method)) < 0) return;
    const char *params_end = NULL;
    const char *params = j_obj_find(message, end, "params", &params_end);
    if (!params) { params = "{}"; params_end = params + 2; }
    handle_request(id_raw, method, params, params_end);
}

static int ipc_read(void) {
    for (unsigned guard = 0; guard < 64; guard++) {
        if (in_n >= sizeof(in_buf)) return 0;
        ssize_t got = recv(IPC_FD, in_buf + in_n, sizeof(in_buf) - in_n, 0);
        if (got > 0) in_n += (size_t)got;
        else if (!got) return 0;
        else if (errno == EINTR) continue;
        else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        else return 0;
        while (in_n >= 4) {
            uint32_t len = (uint32_t)in_buf[0] << 24 | (uint32_t)in_buf[1] << 16 |
                           (uint32_t)in_buf[2] << 8 | in_buf[3];
            if (!len || len > FRAME_MAX) return 0;
            if (in_n < 4 + (size_t)len) break;
            char *message = (char *)malloc((size_t)len + 1);
            if (!message) return 0;
            memcpy(message, in_buf + 4, len);
            message[len] = 0;
            handle_frame(message, len);
            secure_zero(message, len);
            free(message);
            memmove(in_buf, in_buf + 4 + len, in_n - 4 - len);
            in_n -= 4 + len;
        }
    }
    return 1;
}

#ifndef HTTP_WORKER_NO_MAIN
int main(void) {
    signal(SIGPIPE, SIG_IGN);
    for (unsigned i = 0; i < MAX_DEVICES; i++) devices[i].fd = -1;
    int flags = fcntl(IPC_FD, F_GETFL, 0);
    if (flags >= 0) fcntl(IPC_FD, F_SETFL, flags | O_NONBLOCK);
    while (ipc_alive) {
        struct pollfd fds[1 + MAX_DEVICES];
        struct device *map[1 + MAX_DEVICES];
        nfds_t count = 0;
        fds[count].fd = IPC_FD;
        fds[count].events = POLLIN | (out_off < out_n ? POLLOUT : 0);
        fds[count].revents = 0;
        map[count] = NULL;
        count++;
        long long now = now_ms();
        int timeout = 100;
        for (unsigned i = 0; i < MAX_DEVICES; i++) {
            struct device *d = &devices[i];
            if (!d->used || !d->active || d->fd < 0) continue;
            long long left = (d->connecting ? d->connect_deadline : d->deadline) - now;
            if (left < timeout) timeout = left > 0 ? (int)left : 0;
            fds[count].fd = d->fd;
            fds[count].events = d->connecting || d->wire_sent < d->queue[0].wire_len ? POLLOUT : POLLIN;
            fds[count].revents = 0;
            map[count] = d;
            count++;
        }
        int ready = HTTP_POLL(fds, count, timeout);
        now = now_ms();
        if (ready < 0 && errno != EINTR) break;
        if (ready > 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            if (!ipc_read()) ipc_alive = 0;
        }
        if (ready > 0 && (fds[0].revents & POLLOUT)) ipc_flush();
        if (ready > 0) {
            for (nfds_t i = 1; i < count; i++)
                if (map[i] && map[i]->active) poll_device(map[i], fds[i].revents, now);
        } else {
            for (unsigned i = 0; i < MAX_DEVICES; i++)
                if (devices[i].used && devices[i].active) poll_device(&devices[i], 0, now);
        }
        if (!stopping)
            for (unsigned i = 0; i < MAX_DEVICES; i++)
                if (devices[i].used && !devices[i].active && devices[i].count) start_device(&devices[i]);
        ipc_flush();
        if (stopping && ((out_off == out_n) || now_ms() >= stop_at)) break;
    }
    for (unsigned i = 0; i < MAX_DEVICES; i++)
        if (devices[i].used) device_clear(&devices[i]);
    return 0;
}
#endif
