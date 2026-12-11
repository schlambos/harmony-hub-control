#include "proto.h"
#include "wire.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *scan_json_string(const char *p, const char *end)
{
    if (p >= end || *p != '"') return NULL;
    p++;
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            if (p > end) return NULL;
            continue;
        }
        if (*p == '"') return p + 1;
        if ((unsigned char)*p < 0x20) return NULL;
        p++;
    }
    return NULL;
}

static const char *scan_json_value(const char *p, const char *end)
{
    int depth = 0;
    p = skip_ws(p, end);
    if (p >= end) return NULL;
    if (*p == '"') return scan_json_string(p, end);
    if (*p == '{' || *p == '[') {
        while (p < end) {
            if (*p == '"') {
                p = scan_json_string(p, end);
                if (!p) return NULL;
                continue;
            }
            if (*p == '{' || *p == '[') depth++;
            else if (*p == '}' || *p == ']') {
                depth--;
                p++;
                if (depth == 0) return p;
                continue;
            }
            p++;
        }
        return NULL;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p;
}

static int decode_json_string(const char *start, const char *end, char *out, size_t cap)
{
    const char *p = start + 1;
    const char *limit = end - 1;
    size_t n = 0;
    if (!out || cap == 0 || end < start + 2 || *start != '"' || *limit != '"') return -1;
    while (p < limit) {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            unsigned char esc;
            if (p >= limit) return -1;
            esc = (unsigned char)*p++;
            switch (esc) {
            case '"': case '\\': case '/': c = esc; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u': {
                unsigned code = 0;
                int i;
                if (p + 4 > limit) return -1;
                for (i = 0; i < 4; i++) {
                    unsigned char h = (unsigned char)p[i];
                    code <<= 4;
                    if (h >= '0' && h <= '9') code |= h - '0';
                    else if (h >= 'a' && h <= 'f') code |= h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') code |= h - 'A' + 10;
                    else return -1;
                }
                p += 4;
                if (code == 0 || (code >= 0xD800 && code <= 0xDFFF)) return -1;
                if (code < 0x80) {
                    c = (unsigned char)code;
                } else if (code < 0x800) {
                    if (n + 2 >= cap) return -1;
                    out[n++] = (char)(0xC0 | (code >> 6));
                    out[n++] = (char)(0x80 | (code & 0x3F));
                    continue;
                } else {
                    if (n + 3 >= cap) return -1;
                    out[n++] = (char)(0xE0 | (code >> 12));
                    out[n++] = (char)(0x80 | ((code >> 6) & 0x3F));
                    out[n++] = (char)(0x80 | (code & 0x3F));
                    continue;
                }
                break;
            }
            default:
                return -1;
            }
        }
        if (c < 0x20 || c == 0x7F) return -1;
        if (n + 1 >= cap) return -1;
        out[n++] = (char)c;
    }
    out[n] = '\0';
    return 0;
}

int plugin_json_raw_field(const char *json, size_t len, const char *key, const char **start_out, size_t *len_out)
{
    const char *p = json, *end = json + len;
    size_t klen;
    if (!json || !key || !start_out || !len_out) return -1;
    klen = strlen(key);
    p = skip_ws(p, end);
    if (p >= end || *p != '{') return -1;
    p = skip_ws(p + 1, end);
    while (p < end && *p != '}') {
        const char *kstart = p;
        const char *kend = scan_json_string(p, end);
        const char *vstart, *vend;
        char kbuf[128];
        if (!kend) return -1;
        p = skip_ws(kend, end);
        if (p >= end || *p != ':') return -1;
        vstart = skip_ws(p + 1, end);
        vend = scan_json_value(vstart, end);
        if (!vend) return -1;
        if (klen < sizeof(kbuf) && decode_json_string(kstart, kend, kbuf, sizeof(kbuf)) == 0 &&
            strcmp(kbuf, key) == 0) {
            *start_out = vstart;
            *len_out = (size_t)(vend - vstart);
            return 0;
        }
        p = skip_ws(vend, end);
        if (p < end && *p == ',') {
            p = skip_ws(p + 1, end);
            continue;
        }
        break;
    }
    return -1;
}

int plugin_json_text(const char *json, size_t len, const char *key, char *out, size_t cap)
{
    const char *v = NULL;
    size_t vlen = 0;
    if (plugin_json_raw_field(json, len, key, &v, &vlen) != 0) return -1;
    if (vlen < 2 || v[0] != '"') return -1;
    return decode_json_string(v, v + vlen, out, cap);
}

int plugin_json_bool(const char *json, size_t len, const char *key, int *out)
{
    const char *v = NULL;
    size_t vlen = 0;
    if (!out || plugin_json_raw_field(json, len, key, &v, &vlen) != 0) return -1;
    if (vlen == 4 && memcmp(v, "true", 4) == 0) {
        *out = 1;
        return 0;
    }
    if (vlen == 5 && memcmp(v, "false", 5) == 0) {
        *out = 0;
        return 0;
    }
    return -1;
}

int plugin_buf_printf(char *out, size_t cap, size_t *pos, const char *fmt, ...)
{
    va_list ap;
    int wrote;
    if (!out || !pos || *pos >= cap) return -1;
    va_start(ap, fmt);
    wrote = vsnprintf(out + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (wrote < 0 || (size_t)wrote >= cap - *pos) return -1;
    *pos += (size_t)wrote;
    return 0;
}

int plugin_json_append_str(char *out, size_t cap, size_t *pos, const char *s)
{
    size_t p;
    if (!out || !pos || !s || *pos + 2 >= cap) return -1;
    p = *pos;
    out[p++] = '"';
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c == '"' || c == '\\') {
            if (p + 2 >= cap) return -1;
            out[p++] = '\\';
            out[p++] = (char)c;
        } else if (c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') {
            const char esc = c == '\b' ? 'b' : c == '\f' ? 'f' : c == '\n' ? 'n' : c == '\r' ? 'r' : 't';
            if (p + 2 >= cap) return -1;
            out[p++] = '\\';
            out[p++] = esc;
        } else if (c < 0x20 || c == 0x7F) {
            if (p + 6 >= cap) return -1;
            snprintf(out + p, cap - p, "\\u%04x", (unsigned)c);
            p += 6;
        } else {
            if (p + 1 >= cap) return -1;
            out[p++] = (char)c;
        }
    }
    if (p + 1 >= cap) return -1;
    out[p++] = '"';
    out[p] = '\0';
    *pos = p;
    return 0;
}

static const char B64_ENC[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int plugin_base64_encode(const unsigned char *src, size_t len, char *out, size_t cap)
{
    size_t i = 0, o = 0;
    size_t needed = ((len + 2) / 3) * 4 + 1;
    if (!out || cap < needed) return -1;
    while (i < len) {
        uint32_t a = src[i++];
        uint32_t b = i < len ? src[i++] : 0;
        uint32_t c = i < len ? src[i++] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;
        size_t rem = len - (i - (i > len ? 0 : 0));
        (void)rem;
        out[o++] = B64_ENC[(triple >> 18) & 0x3F];
        out[o++] = B64_ENC[(triple >> 12) & 0x3F];
        out[o++] = B64_ENC[(triple >> 6) & 0x3F];
        out[o++] = B64_ENC[triple & 0x3F];
    }
    if (len % 3 == 1) {
        out[o - 2] = '=';
        out[o - 1] = '=';
    } else if (len % 3 == 2) {
        out[o - 1] = '=';
    }
    out[o] = '\0';
    return 0;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int plugin_base64_decode(const char *src, size_t len, unsigned char *out, size_t cap, size_t *out_len)
{
    size_t i = 0, o = 0;
    if (!src || !out || !out_len || (len % 4) != 0) return -1;
    while (i < len) {
        int pad = 0;
        int v[4];
        int k;
        for (k = 0; k < 4; k++) {
            unsigned char c = (unsigned char)src[i + k];
            if (c == '=') {
                if (i + 4 != len || k < 2 || (k == 2 && src[i + 3] != '=')) return -1;
                v[k] = 0;
                pad++;
            } else {
                v[k] = b64_val(c);
                if (v[k] < 0) return -1;
            }
        }
        if (o + (size_t)(3 - pad) > cap) return -1;
        out[o++] = (unsigned char)((v[0] << 2) | (v[1] >> 4));
        if (pad < 2) out[o++] = (unsigned char)(((v[1] & 0xF) << 4) | (v[2] >> 2));
        if (pad < 1) out[o++] = (unsigned char)(((v[2] & 0x3) << 6) | v[3]);
        i += 4;
    }
    *out_len = o;
    return 0;
}

void plugin_control_socket_path(const char *status_path, char *out, size_t cap)
{
    size_t n;
    if (!out || cap == 0) return;
    if (!status_path || !status_path[0]) {
        snprintf(out, cap, "%s", PLUGIN_CONTROL_SOCKET);
        return;
    }
    n = strlen(status_path);
    if (n > 5 && strcmp(status_path + n - 5, ".sock") == 0) {
        snprintf(out, cap, "%.*s-ctl.sock", (int)(n - 5), status_path);
    } else {
        snprintf(out, cap, "%s.ctl", status_path);
    }
}

int plugin_phase_valid(const char *phase)
{
    if (!phase || !phase[0]) return 1;
    return strcmp(phase, "fire") == 0 || strcmp(phase, "press") == 0 ||
        strcmp(phase, "hold") == 0 || strcmp(phase, "release") == 0;
}

static int write_exact(int fd, const void *buf, size_t len, uint64_t deadline)
{
    const char *p = buf;
    size_t left = len;
    while (left > 0) {
        struct pollfd pfd = {.fd = fd, .events = POLLOUT};
        uint64_t now = plugin_now();
        int wait = deadline > now ? (int)(deadline - now) : 1;
        int rc = poll(&pfd, 1, wait);
        ssize_t n;
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return -1;
        n = write(fd, p, left);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return -1;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static int read_exact(int fd, void *buf, size_t len, uint64_t deadline)
{
    char *p = buf;
    size_t left = len;
    while (left > 0) {
        struct pollfd pfd = {.fd = fd, .events = POLLIN};
        uint64_t now = plugin_now();
        int wait = deadline > now ? (int)(deadline - now) : 1;
        int rc = poll(&pfd, 1, wait);
        ssize_t n;
        if (rc < 0 && errno == EINTR) continue;
        if (rc <= 0) return -1;
        n = read(fd, p, left);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (n <= 0) return -1;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

int plugin_ctl_call(const char *ctl_path, const char *request_json, size_t req_len,
                    char *reply_buf, size_t reply_cap, size_t *reply_len, int timeout_ms)
{
    struct sockaddr_un addr;
    unsigned char hdr[4];
    uint64_t deadline;
    size_t rlen;
    int fd;
    if (!ctl_path || !request_json || !reply_buf || reply_cap < 2 || req_len >= PLUGIN_FRAME_MAX) {
        return -1;
    }
    if (strlen(ctl_path) >= sizeof(addr.sun_path)) return -1;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ctl_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    deadline = plugin_now() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 3000);
    hdr[0] = (unsigned char)(req_len >> 24);
    hdr[1] = (unsigned char)(req_len >> 16);
    hdr[2] = (unsigned char)(req_len >> 8);
    hdr[3] = (unsigned char)(req_len);
    if (write_exact(fd, hdr, 4, deadline) != 0 ||
        write_exact(fd, request_json, req_len, deadline) != 0 ||
        read_exact(fd, hdr, 4, deadline) != 0) {
        close(fd);
        return -1;
    }
    rlen = ((size_t)hdr[0] << 24) | ((size_t)hdr[1] << 16) | ((size_t)hdr[2] << 8) | hdr[3];
    if (rlen == 0 || rlen >= reply_cap || read_exact(fd, reply_buf, rlen, deadline) != 0) {
        close(fd);
        return -1;
    }
    reply_buf[rlen] = '\0';
    if (reply_len) *reply_len = rlen;
    close(fd);
    return 0;
}
