/*
 * The engine (HBus) WebSocket client codex_hbus and codex_webui share.
 *
 * Moved here from payload/source/codex_hbus.c so both binaries run the same
 * code: the helper's wire behaviour is unchanged, and the web UI calls the
 * engine in-process without a shell or a helper exec (Phase A of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).
 *
 * What is new over the helper's original code:
 *   - reads are poll-bounded against an absolute deadline (#288);
 *   - a request that went out and never got its reply answers
 *     HUB_HBUS_UNKNOWN, so a caller can never silently re-send it;
 *   - frames are reassembled in one fixed window, so a request never grows
 *     the heap;
 *   - the reply can be handed back in a caller's buffer instead of stdout.
 */

#include "hub_hbus.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef CODEX_HBUS_DEBUG
#define HBUS_DEBUG(...) fprintf(stderr, __VA_ARGS__)
#else
#define HBUS_DEBUG(...) ((void)0)
#endif

/* Control frames (ping/pong/close) are small; anything larger is refused. */
#define HUB_HBUS_CONTROL_BYTES 65536

static unsigned char ctrl_buf[HUB_HBUS_CONTROL_BYTES];

/* The one reassembly window, allocated once per process and never per
   request: a reply and a drain share it. */
static unsigned char *hbus_message;
static size_t hbus_message_cap;

static unsigned char *hbus_message_buf(void) {
    if (!hbus_message) {
        hbus_message = (unsigned char *)malloc(HUB_HBUS_MAX_RESPONSE_BYTES + 1);
        if (!hbus_message) return NULL;
        hbus_message_cap = HUB_HBUS_MAX_RESPONSE_BYTES;
    }
    return hbus_message;
}

long long hub_hbus_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + (long long)tv.tv_usec / 1000LL;
}

static int hbus_send_all(struct hub_hbus_conn *conn, const unsigned char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(conn->fd, data + sent, len - sent, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        conn->wrote = 1;
        sent += (size_t)n;
    }
    return 0;
}

/* Reads exactly len bytes, never past the deadline. */
static int hbus_read_exact(struct hub_hbus_conn *conn, unsigned char *buf, size_t len,
                      long long deadline_ms) {
    size_t got = 0;
    while (got < len) {
        struct pollfd pfd;
        long long remaining = deadline_ms - hub_hbus_now_ms();
        ssize_t n;
        if (remaining <= 0) return -1;
        pfd.fd = conn->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        n = poll(&pfd, 1, (int)(remaining > 1000 ? 1000 : remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) continue;
        n = recv(conn->fd, buf + got, len - got, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

#ifndef HUB_HBUS_PREFERENCES_FILE
#define HUB_HBUS_PREFERENCES_FILE "/data/luaworks/provision/preferences"
#endif
#define HUB_HBUS_DEFAULT_DOMAIN "svcs.myharmony.com"

/* The domain the engine's :8088 server accepts: its own discovery server's
   host, worked out the way the engine does (preferencemanager.lua:
   environment = discoveryServerUri without "<scheme>://" and from
   "/Discovery" on). A hub given a custom discovery server refused every
   connection that named svcs.myharmony.com ("401 Wrong domain"), so the
   boot-time plugin start never reached the engine. Only plain host
   characters are sent; anything else, or no preferences, keeps the stock
   domain. */
void hub_hbus_domain(char *out, size_t out_len) {
    char text[8192], uri[512];
    const char *key, *p, *start, *end, *scheme;
    size_t i, n = 0;
    FILE *f;
    snprintf(out, out_len, "%s", HUB_HBUS_DEFAULT_DOMAIN);
    f = fopen(HUB_HBUS_PREFERENCES_FILE, "r");
    if (!f) return;
    n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = 0;
    key = strstr(text, "\"discoveryServerUri\"");
    if (!key) return;
    p = strchr(key + 20, ':');
    if (!p) return;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return;
    start = ++p;
    end = strchr(start, '"');
    if (!end || (size_t)(end - start) >= sizeof(uri)) return;
    memcpy(uri, start, (size_t)(end - start));
    uri[end - start] = 0;
    start = uri;
    for (scheme = strstr(uri, "://"); scheme; scheme = strstr(scheme + 3, "://")) start = scheme + 3;
    end = strstr(start, "/Discovery");
    n = end ? (size_t)(end - start) : strlen(start);
    if (n == 0 || n >= out_len) return;
    for (i = 0; i < n; i++) {
        char c = start[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '-' || c == ':' || c == '_' || c == '/')) return;
    }
    memcpy(out, start, n);
    out[n] = 0;
}

int hub_hbus_open(struct hub_hbus_conn *conn, const char *hub_id) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    struct timeval tv;
    char req[1024], domain[256];
    unsigned char resp[2048];
    size_t got = 0;

    conn->fd = -1;
    conn->wrote = 0;
    if (fd < 0) {
        return -1;
    }
    tv.tv_sec = 95;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec = 8;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HUB_HBUS_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    conn->fd = fd;


    hub_hbus_domain(domain, sizeof(domain));
    snprintf(req, sizeof(req),
        "GET /?domain=%s&hubId=%s HTTP/1.1\r\n"
        "Host: 127.0.0.1:8088\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n", domain, hub_id);
    {
        /* The upgrade is connection setup, not a request: a caller that fails
           here may still fall back without double-sending anything. */
        size_t sent = 0, len = strlen(req);
        while (sent < len) {
            ssize_t n = send(fd, (const unsigned char *)req + sent, len - sent, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                hub_hbus_close(conn);
                return -2;
            }
            sent += (size_t)n;
        }
    }
    while (got + 1 < sizeof(resp)) {
        ssize_t n = recv(fd, resp + got, 1, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            hub_hbus_close(conn);
            return -2;
        }
        got += (size_t)n;
        if (got >= 4 && memcmp(resp + got - 4, "\r\n\r\n", 4) == 0) {
            break;
        }
    }
    if (got < 4 || memcmp(resp + got - 4, "\r\n\r\n", 4) != 0) {
        hub_hbus_close(conn);
        return -2;
    }
    resp[got] = 0;
    if (!strstr((char *)resp, "101 Switching Protocols")) {
        fprintf(stderr, "%s\n", resp);
        hub_hbus_close(conn);
        return -2;
    }
    return 0;
}

void hub_hbus_close(struct hub_hbus_conn *conn) {
    if (conn->fd >= 0) close(conn->fd);
    conn->fd = -1;
}

static int hbus_send_ws_frame(struct hub_hbus_conn *conn, unsigned char opcode,
                         const unsigned char *payload, size_t len) {
    unsigned char hdr[14];
    unsigned char mask[4] = {0x13, 0x37, 0x42, 0x99};
    unsigned long long wire_len = (unsigned long long)len;
    size_t hlen = 0;
    size_t i;
    hdr[hlen++] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (len < 126) {
        hdr[hlen++] = 0x80 | (unsigned char)len;
    } else if (len <= 65535) {
        hdr[hlen++] = 0x80 | 126;
        hdr[hlen++] = (unsigned char)((len >> 8) & 0xff);
        hdr[hlen++] = (unsigned char)(len & 0xff);
    } else {
        hdr[hlen++] = 0x80 | 127;
        for (i = 0; i < 8; i++) {
            hdr[hlen++] = (unsigned char)((wire_len >> (56 - 8 * i)) & 0xff);
        }
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    if (hbus_send_all(conn, hdr, hlen) != 0) {
        return -1;
    }
    for (i = 0; i < len; i += 1024) {
        unsigned char out[1024];
        size_t j;
        size_t chunk = len - i > sizeof(out) ? sizeof(out) : len - i;
        for (j = 0; j < chunk; j++) {
            out[j] = payload[i + j] ^ mask[(i + j) & 3];
        }
        if (hbus_send_all(conn, out, chunk) != 0) {
            return -1;
        }
    }
    return 0;
}

int hub_hbus_send_text(struct hub_hbus_conn *conn, const char *payload) {
    return hbus_send_ws_frame(conn, 0x1, (const unsigned char *)payload, strlen(payload));
}

void hub_hbus_make_request_id(char *out, size_t out_len) {
    struct timeval request_time;
    gettimeofday(&request_time, NULL);
    snprintf(out, out_len, "codex-%ld-%ld-%ld",
        (long)request_time.tv_sec, (long)request_time.tv_usec, (long)getpid());
}

int hub_hbus_build_payload(char *out, size_t out_len, const char *hub_id,
                           const char *cmd, const char *params,
                           const char *request_id) {
    int written = snprintf(out, out_len,
        "{\"hubId\":\"%s\",\"timeout\":%d,\"hbus\":{\"id\":\"%s\",\"cmd\":\"%s\",\"params\":%s}}",
        hub_id, HUB_HBUS_REQUEST_TIMEOUT_SECONDS, request_id, cmd, params);
    if (written < 0 || (size_t)written >= out_len) return -1;
    return 0;
}

/* A frame header: fin, opcode and the payload length. */
static int hbus_recv_ws_header(struct hub_hbus_conn *conn, int *fin, unsigned char *opcode,
                          size_t *len_out, int *masked, unsigned char *mask,
                          long long deadline_ms) {
    unsigned char hdr[2];
    unsigned long long wire_len;
    size_t i;
    *len_out = 0;
    *masked = 0;
    if (hbus_read_exact(conn, hdr, 2, deadline_ms) != 0) {
        return -1;
    }
    if ((hdr[0] & 0x70) != 0) {
        return -1;
    }
    *fin = (hdr[0] & 0x80) != 0;
    *opcode = hdr[0] & 0x0f;
    *masked = (hdr[1] & 0x80) != 0;
    wire_len = hdr[1] & 0x7f;
    if (wire_len == 126) {
        unsigned char ext[2];
        if (hbus_read_exact(conn, ext, 2, deadline_ms) != 0) return -1;
        wire_len = ((unsigned long long)ext[0] << 8) | ext[1];
    } else if (wire_len == 127) {
        unsigned char ext[8];
        if (hbus_read_exact(conn, ext, 8, deadline_ms) != 0) return -1;
        wire_len = 0;
        for (i = 0; i < 8; i++) {
            wire_len = (wire_len << 8) | ext[i];
        }
    }
    if (wire_len > HUB_HBUS_MAX_RESPONSE_BYTES || wire_len > (unsigned long long)((size_t)-1)) {
        return -1;
    }
    if (*masked && hbus_read_exact(conn, mask, 4, deadline_ms) != 0) {
        return -1;
    }
    *len_out = (size_t)wire_len;
    return 0;
}

/* The payload of a frame whose header was already read, into buf. */
static int hbus_recv_ws_payload(struct hub_hbus_conn *conn, unsigned char *buf, size_t len,
                           int masked, const unsigned char *mask, long long deadline_ms) {
    size_t i;
    if (hbus_read_exact(conn, buf, len, deadline_ms) != 0) {
        return -1;
    }
    if (masked) {
        for (i = 0; i < len; i++) {
            buf[i] ^= mask[i & 3];
        }
    }
    buf[len] = 0;
    return 0;
}

static int hbus_response_id_matches(const unsigned char *payload, size_t len,
                               const char *request_id) {
    static const char key[] = "\"id\"";
    size_t id_len = strlen(request_id);
    size_t i;
    for (i = 0; i + sizeof(key) - 1 < len; i++) {
        size_t p;
        if (memcmp(payload + i, key, sizeof(key) - 1) != 0) {
            continue;
        }
        p = i + sizeof(key) - 1;
        while (p < len && (payload[p] == ' ' || payload[p] == '\t' ||
                payload[p] == '\r' || payload[p] == '\n')) {
            p++;
        }
        if (p >= len || payload[p++] != ':') continue;
        while (p < len && (payload[p] == ' ' || payload[p] == '\t' ||
                payload[p] == '\r' || payload[p] == '\n')) {
            p++;
        }
        if (p >= len || payload[p++] != '"') continue;
        if (p + id_len < len &&
            memcmp(payload + p, request_id, id_len) == 0 &&
            payload[p + id_len] == '"') {
            return 1;
        }
    }
    return 0;
}

int hub_hbus_recv_reply(struct hub_hbus_conn *conn, const char *request_id,
                        char *out, size_t out_len, long long deadline_ms) {
    /* One reassembly window for the whole call: allocated once per process,
       never per request, and capped at the size codex_hbus always allowed. */
    unsigned char *message;
    size_t message_cap;
    size_t message_len = 0;
    int message_open = 0;
    int frame_count;

    if (out && out_len) out[0] = 0;
    if (deadline_ms <= 0) deadline_ms = hub_hbus_now_ms() + HUB_HBUS_RESPONSE_TIMEOUT_MS;
    message = hbus_message_buf();
    if (!message) return HUB_HBUS_UNKNOWN;
    message_cap = hbus_message_cap;

    for (frame_count = 0; frame_count < HUB_HBUS_MAX_RESPONSE_FRAMES; frame_count++) {
        unsigned char opcode, mask[4];
        size_t frame_len = 0;
        unsigned char *target;
        size_t target_cap;
        int fin = 0, masked = 0;

        if (hbus_recv_ws_header(conn, &fin, &opcode, &frame_len, &masked, mask,
                deadline_ms) != 0) {
            break;
        }
        /* Text and continuation frames extend the message window; everything
           else (ping, pong, close, unknown) goes to the control buffer. */
        if (opcode == 0x1 || (opcode == 0x0 && message_open)) {
            target = message + (opcode == 0x1 ? 0 : message_len);
            target_cap = message_cap - (opcode == 0x1 ? 0 : message_len);
        } else {
            target = ctrl_buf;
            target_cap = sizeof(ctrl_buf) - 1;
        }
        if (frame_len > target_cap) {
            break;
        }
        if (hbus_recv_ws_payload(conn, target, frame_len, masked, mask, deadline_ms) != 0) {
            break;
        }
        HBUS_DEBUG("frame=%d opcode=%u fin=%d bytes=%lu\n",
            frame_count + 1, (unsigned int)opcode, fin,
            (unsigned long)frame_len);
        if (opcode == 0x8) {
            break;
        }
        if (opcode == 0x9) {
            if (hbus_send_ws_frame(conn, 0xA, target, frame_len) != 0) break;
            continue;
        }
        if (opcode == 0xA) {
            continue;
        }
        if (opcode == 0x1) {
            message_len = frame_len;
            message_open = !fin;
        } else if (opcode == 0x0 && message_open) {
            message_len += frame_len;
            message_open = !fin;
        } else {
            continue;
        }
        message[message_len] = 0;
        if (!fin) {
            continue;
        }
        if (hbus_response_id_matches(message, message_len, request_id)) {
            HBUS_DEBUG("matched response id after %d frames\n", frame_count + 1);
            if (out && out_len) {
                size_t copy = message_len < out_len - 1 ? message_len : out_len - 1;
                memcpy(out, message, copy);
                out[copy] = 0;
            } else if (fwrite(message, 1, message_len, stdout) != message_len ||
                fputc('\n', stdout) == EOF) {
                return HUB_HBUS_UNKNOWN;
            }
            return HUB_HBUS_OK;
        }
        HBUS_DEBUG("ignored text message bytes=%lu without matching id\n",
            (unsigned long)message_len);
        message_len = 0;
        message_open = 0;
    }
    fprintf(stderr, "timed out waiting for HBus response id %s\n", request_id);
    return HUB_HBUS_UNKNOWN;
}

int hub_hbus_drain(struct hub_hbus_conn *conn, long long deadline_ms) {
    unsigned char *scratch;
    int discarded = 0;

    if (conn->fd < 0) return -1;
    scratch = hbus_message_buf();
    if (!scratch) return -1;

    for (;;) {
        struct pollfd pfd;
        long long remaining = deadline_ms - hub_hbus_now_ms();
        long long frame_deadline;
        unsigned char opcode, mask[4];
        size_t frame_len = 0;
        int fin = 0, masked = 0;
        int n;

        if (remaining <= 0) return discarded;
        pfd.fd = conn->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        n = poll(&pfd, 1, (int)(remaining > 200 ? 200 : remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) continue;
        /* Bytes are here: take the whole frame with a short bound, so a
           half-sent frame cannot park the drain past its deadline. */
        frame_deadline = hub_hbus_now_ms() + 1000;
        if (hbus_recv_ws_header(conn, &fin, &opcode, &frame_len, &masked, mask,
                frame_deadline) != 0) {
            return -1;
        }
        if (frame_len > hbus_message_cap) return -1;
        if (hbus_recv_ws_payload(conn, scratch, frame_len, masked, mask,
                frame_deadline) != 0) {
            return -1;
        }
        if (opcode == 0x8) return -1; /* the engine is closing */
        if (opcode == 0x9) {
            if (hbus_send_ws_frame(conn, 0xA, scratch, frame_len) != 0) return -1;
        }
        discarded++;
    }
}

