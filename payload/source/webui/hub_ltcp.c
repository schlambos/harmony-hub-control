/*
 * The LTCP client codex_hal_ltcp and codex_webui share.
 *
 * Moved here from payload/source/codex_hal_ltcp.c so both binaries run the
 * same code: the helper's wire behaviour is unchanged, and the web UI calls
 * hal in-process without a shell or a helper exec (Phase A of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).
 *
 * What is new over the helper's original code:
 *   - reads are poll-bounded against an absolute deadline (#288);
 *   - buffers are fixed size, so a request never grows the heap;
 *   - a call that wrote command bytes and then lost the peer answers
 *     HUB_LTCP_UNKNOWN, so a caller can never silently re-send it;
 *   - a whole bthid.report sequence can share one connection.
 */

#include "hub_ltcp.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/*
 * Stock hal frees its global Bluetooth HID instance inside
 * bt_hid_disconnect() and then sleeps ~1 s before clearing the pointer, so a
 * second bthid.* call that lands in that window reads freed memory and
 * crashes hal (seen 2026: two bthid.connect calls 0.8 s apart).  Every
 * bthid.* call from our tools takes one shared lock, and calls that follow a
 * connect/disconnect wait out a cool-down first.
 */
#ifndef BTHID_LOCK_PATH
#define BTHID_LOCK_PATH "/var/run/codex-bthid.lock"
#endif
#ifndef BTHID_STAMP_PATH
#define BTHID_STAMP_PATH "/var/run/codex-bthid.last"
#endif
#define BTHID_TEARDOWN_COOLDOWN_MS 1500

/* Fixed buffers: one request, one read window, one decoded payload.  These
 * are the shared set every single-connection caller uses; codex_hubd's two
 * hal lanes each pass a struct hub_ltcp_bufs of their own instead, so a long
 * rf.pairing on lane 3 never shares a buffer with a short call on lane 2. */
static struct hub_ltcp_bufs shared_bufs;

static struct hub_ltcp_bufs *ltcp_bufs(struct hub_ltcp_conn *conn) {
    return conn && conn->bufs ? conn->bufs : &shared_bufs;
}

/* The live HID link's own report data, as the gate below learned it from
 * hal's status reply, with the address it was seen at.  Empty when nothing
 * is staged. */
static char bthid_live_data[96];
static char bthid_live_addr[32];

static int ltcp_json_reply_string(const char *json, const char *key,
                              char *out, size_t outlen);

long long hub_ltcp_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int hub_ltcp_guard_begin(const char *cmd, long long deadline_ms) {
    int fd, stamp;
    char text[32];
    ssize_t n;
    long long last = 0, wait_ms;
    if (strncmp(cmd, "bthid.", 6) != 0) return -1;
    fd = open(BTHID_LOCK_PATH, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    /* Bounded wait (#550): the lock is taken inside a call that already has
       a hard deadline, so waiting past it would hold the request child with
       nothing to show. Poll the lock until the deadline instead. */
    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) break;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            close(fd);
            return -1;
        }
        if (deadline_ms > 0 && hub_ltcp_now_ms() >= deadline_ms) {
            close(fd);
            return -2;
        }
        usleep(10000);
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
    wait_ms = last > 0 ? last + BTHID_TEARDOWN_COOLDOWN_MS - hub_ltcp_now_ms() : 0;
    if (wait_ms > BTHID_TEARDOWN_COOLDOWN_MS) wait_ms = BTHID_TEARDOWN_COOLDOWN_MS;
    if (wait_ms > 0) usleep((useconds_t)wait_ms * 1000);
    return fd;
}

void hub_ltcp_guard_end(int fd, const char *cmd) {
    int stamp, len;
    char text[32];
    if (fd < 0) return;
    if (strcmp(cmd, "bthid.connect") == 0 || strcmp(cmd, "bthid.disconnect") == 0) {
        stamp = open(BTHID_STAMP_PATH, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
        if (stamp >= 0) {
            len = snprintf(text, sizeof(text), "%lld\n", hub_ltcp_now_ms());
            if (len > 0 && write(stamp, text, (size_t)len) < 0) {
                /* best effort: a missing stamp only skips the cool-down */
            }
            close(stamp);
        }
    }
    flock(fd, LOCK_UN);
    close(fd);
}

static int ltcp_send_all(struct hub_ltcp_conn *conn, const unsigned char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(conn->fd, buf + sent, len - sent, 0);
        if (n <= 0) {
            return -1;
        }
        /* From the first accepted byte on, the command may be on its way. */
        conn->wrote = 1;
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
int hub_ltcp_wait_seconds(const char *cmd, int timeout) {
    if ((strcmp(cmd, "rf.pairing") == 0 || strcmp(cmd, "ir.cap") == 0) &&
        timeout > HUB_LTCP_WAIT_SECONDS) {
        return timeout;
    }
    return HUB_LTCP_WAIT_SECONDS;
}

int hub_ltcp_open(struct hub_ltcp_conn *conn, int wait_seconds) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    struct timeval tv;
    unsigned char hello = 0x06;

    conn->fd = -1;
    conn->wrote = 0;
    conn->last_raw_len = 0;
    /* The shared buffers unless the caller assigns its own set afterwards
       (codex_hubd's lanes do, once per open). */
    conn->bufs = NULL;
    if (fd < 0) {
        return -1;
    }

    tv.tv_sec = HUB_LTCP_WAIT_SECONDS;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    tv.tv_sec = wait_seconds;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HUB_LTCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    /* The hello byte is connection setup, not a command: a caller that fails
       here may still fall back without double-sending anything. */
    {
        size_t sent = 0;
        while (sent < 1) {
            ssize_t n = send(fd, &hello + sent, 1 - sent, 0);
            if (n <= 0) {
                close(fd);
                return -1;
            }
            sent += (size_t)n;
        }
    }
    conn->fd = fd;
    return 0;
}

void hub_ltcp_close(struct hub_ltcp_conn *conn) {
    if (conn->fd >= 0) close(conn->fd);
    conn->fd = -1;
}

static unsigned long ltcp_read_number(const unsigned char *buf, size_t len) {
    unsigned long out = 0;
    size_t i;
    for (i = 0; i < len; i++) {
        out = (out << 8) | buf[i];
    }
    return out;
}

/*
 * hal's LTCP server reads a request by its declared lengths: the primary
 * header plus its parameters, then one secondary packet per payload chunk
 * (libhal_parse_primary_packet / libhal_parse_secondary_packet).  It has
 * no notion of 64-byte frames on requests: the engine's own client
 * (tasks/hal/core/ltcp.lua) writes the primary and the secondary packets
 * as one contiguous byte run, and that is the only shape hal's parser is
 * specified for.
 *
 * This code used to zero-pad the request stream out to 64-byte frames.
 * hal tolerates that padding only for the FIRST request on a connection:
 * its parser skips leading zero bytes, and from that moment on it treats
 * the connection as frame-oriented -- after every primary header and
 * every secondary packet it consumes "the rest of the 64-byte frame", and
 * at the first such skip it also pads its previous reply out to a frame
 * boundary (an arithmetic that underflows once that reply was longer
 * than one frame, which a bthid.status reply always is).  With one
 * connection per command the padding was never parsed (the client hung up
 * first), so it worked.  hub_ltcp_sequence() reuses one connection for a
 * whole bthid.report sequence, and from the second request on hal
 * mangled the padding-padded stream: it ate payload bytes as frame
 * padding, could not unpack the request and the connection died -- every
 * keyboard command from the apps failed while the HID link stayed up
 * (#574, introduced with the Phase A in-process client).
 *
 * So: send exactly what hal's parser reads, contiguously, with no frame
 * padding -- the same bytes the stock engine's client sends.  Verified
 * against the decompiled parser in re/reports/hal.md and by the faithful
 * stub in tools/hub-client-test.
 */
static int ltcp_send_command(struct hub_ltcp_conn *conn, const unsigned char *payload, size_t len) {
    unsigned char primary[6] = {0xff, 0x08, 0x00, 0x01, 0x01, 0x02};
    unsigned char secondary[3];
    size_t secondary_len;
    unsigned char *stream = ltcp_bufs(conn)->stream;
    size_t stream_len = 0;

    if (len > HUB_LTCP_MAX_JSON_SIZE || len + sizeof(primary) + sizeof(secondary) > HUB_LTCP_MAX_REQUEST_SIZE) {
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

    memcpy(stream + stream_len, primary, sizeof(primary));
    stream_len += sizeof(primary);
    memcpy(stream + stream_len, secondary, secondary_len);
    stream_len += secondary_len;
    memcpy(stream + stream_len, payload, len);
    stream_len += len;

    return ltcp_send_all(conn, stream, stream_len);
}

static size_t ltcp_skip_frame_padding(const unsigned char *buf, size_t pos, size_t len) {
    size_t next_frame = ((pos / HUB_LTCP_FRAME_SIZE) + 1) * HUB_LTCP_FRAME_SIZE;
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

/* Decodes the payload of a reply stream into out.  Returns 0 when the stream
 * decodes; *have is set once a complete payload is present (it may be empty).
 * Returns -1 when more bytes are needed, or the stream is malformed. */
static int ltcp_decode_payload(const unsigned char *buf, size_t len,
                               unsigned char *out, size_t out_cap,
                               size_t *out_len, int *have) {
    size_t pos = 0;
    unsigned int param_count, packets = 0, i;

    *out_len = 0;
    *have = 0;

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
            packets = (unsigned int)ltcp_read_number(buf + pos, plen);
            pos += plen;
        }
    }

    if (packets == 0) {
        return 0;
    }
    packets--;

    while (packets > 0 && pos + 2 <= len) {
        unsigned int hdr, chunk_len;
        pos = ltcp_skip_frame_padding(buf, pos, len);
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
        if (*out_len + chunk_len > out_cap) {
            return -1;
        }
        memcpy(out + *out_len, buf + pos, chunk_len);
        *out_len += chunk_len;
        out[*out_len] = 0;
        pos += chunk_len;
        packets--;
    }
    if (packets > 0) {
        *out_len = 0;
        return 0;
    }
    *have = 1;
    return 0;
}

static int ltcp_parse_hex_payload(const char *hex, unsigned char *out, size_t out_cap, size_t *outlen) {
    const char *p = hex;
    size_t len = 0;
    int high = -1;

    *outlen = 0;
    if (!hex || !hex[0]) {
        return 0;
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
            return -1;
        }
        if (high < 0) {
            high = v;
        } else {
            if (len >= out_cap) {
                return -1;
            }
            out[len++] = (unsigned char)((high << 4) | v);
            high = -1;
        }
        p++;
    }
    if (high >= 0) {
        return -1;
    }
    *outlen = len;
    return 0;
}

/* Length of the leading JSON value in a hal reply payload, starting at its
 * first '{' (strings and escapes respected). 0 when the payload has no
 * JSON head, so the whole payload is binary (ir.cap's timing array can
 * arrive this way). The bytes after the JSON head are hal's binary tail:
 * they may hold NULs, so callers must use the payload length, not strlen. */
static size_t ltcp_json_prefix_len(const unsigned char *p, size_t n) {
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
static size_t ltcp_json_prefix_off(const unsigned char *p, size_t n) {
    size_t i = 0;
    while (i < n && p[i] != '{') i++;
    return i;
}

static void ltcp_emit_payload(const unsigned char *payload, size_t payload_len,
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
        size_t off = ltcp_json_prefix_off(payload, payload_len);
        size_t head = 0, bin_off, bin_len, i;
        /* ltcp_json_prefix_len counts from the first '{'; add the offset. */
        if (off < payload_len) {
            size_t h = ltcp_json_prefix_len(payload + off, payload_len - off);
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

/* One command on an open connection, without the bthid guard. */
static int ltcp_call_unguarded(struct hub_ltcp_conn *conn, const char *cmd, const char *data,
                          int timeout, const char *payload_hex, char *response,
                          size_t response_len, int bin_hex, long long deadline_ms) {
    struct hub_ltcp_bufs *bufs = ltcp_bufs(conn);
    char *json = bufs->json;
    unsigned char *binary = bufs->binary;
    unsigned char *request = bufs->request;
    unsigned char *read_buf = bufs->read;
    unsigned char *payload_buf = bufs->payload;
    size_t json_len, binary_len = 0, request_len;
    size_t total = 0, payload_len = 0;
    int have = 0, rc = HUB_LTCP_OK;
    int wait_seconds = hub_ltcp_wait_seconds(cmd, timeout);

    if (deadline_ms <= 0) {
        deadline_ms = hub_ltcp_now_ms() + (long long)wait_seconds * 1000;
    }
    if (response && response_len) response[0] = 0;
    conn->last_raw_len = 0;
    /* bthid.report must speak the live link's own type: stock hal routes
       the report through bt_connect(), which drops a live link of another
       type.  The gate that ran before this call staged the live link's
       data; use it while this report is for the same address. */
    if (data && bthid_live_data[0] && strcmp(cmd, "bthid.report") == 0) {
        char addr[32];
        if (ltcp_json_reply_string(data, "bdaddr", addr, sizeof(addr)) &&
            strcasecmp(addr, bthid_live_addr) == 0) {
            data = bthid_live_data;
        }
    }
    /* NULL data omits the member, the way the engine's client does: hal
       reads "data":null as data present, and a bthid.status with data
       connects that type instead of reporting the live link. */
    if (data) {
        json_len = (size_t)snprintf(json, HUB_LTCP_MAX_JSON_SIZE + 1,
            "{\"id\":1,\"cmd\":\"%s\",\"data\":%s,\"timeout\":%d}", cmd, data, timeout);
    } else {
        json_len = (size_t)snprintf(json, HUB_LTCP_MAX_JSON_SIZE + 1,
            "{\"id\":1,\"cmd\":\"%s\",\"timeout\":%d}", cmd, timeout);
    }
    if (json_len == 0 || json_len >= HUB_LTCP_MAX_JSON_SIZE + 1) {
        fprintf(stderr, "payload too large\n");
        return HUB_LTCP_TOO_LARGE;
    }
    if (payload_hex && payload_hex[0] &&
        ltcp_parse_hex_payload(payload_hex, binary, HUB_LTCP_MAX_REQUEST_SIZE, &binary_len) != 0) {
        fprintf(stderr, "invalid binary payload hex\n");
        return HUB_LTCP_BAD_REPLY;
    }
    if (json_len + binary_len > HUB_LTCP_MAX_JSON_SIZE) {
        fprintf(stderr, "payload too large\n");
        return HUB_LTCP_TOO_LARGE;
    }
    request_len = json_len + binary_len;
    memcpy(request, json, json_len);
    if (binary_len) {
        memcpy(request + json_len, binary, binary_len);
    }

    if (ltcp_send_command(conn, request, request_len) != 0) {
        perror("ltcp_send_command");
        return conn->wrote ? HUB_LTCP_SEND_FAILED : HUB_LTCP_CONNECT_FAILED;
    }

    while (total < HUB_LTCP_MAX_RESPONSE_SIZE) {
        struct pollfd pfd;
        long long remaining = deadline_ms - hub_ltcp_now_ms();
        ssize_t n;
        if (remaining <= 0) {
            rc = HUB_LTCP_TIMED_OUT;
            break;
        }
        pfd.fd = conn->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        n = poll(&pfd, 1, (int)(remaining > 1000 ? 1000 : remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("recv");
            rc = HUB_LTCP_UNKNOWN;
            break;
        }
        if (n == 0) continue;
        n = recv(conn->fd, read_buf + total, HUB_LTCP_MAX_RESPONSE_SIZE - total, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            perror("recv");
            rc = HUB_LTCP_UNKNOWN;
            break;
        }
        if (n == 0) {
            /* The peer hung up.  Anything already read still counts. */
            rc = HUB_LTCP_UNKNOWN;
            break;
        }
        total += (size_t)n;
        conn->last_raw_len = total;
        /*
         * HAL keeps LTCP sockets open after replying.  Waiting for EOF therefore
         * adds the full receive timeout to every command (twice for a key press
         * plus release).  Stop as soon as a complete LTCP payload is present.
         */
        if (ltcp_decode_payload(read_buf, total, payload_buf, HUB_LTCP_MAX_RESPONSE_SIZE,
                &payload_len, &have) == 0 && have) {
            break;
        }
    }
    if (!have && rc == HUB_LTCP_OK) {
        /* The read window filled up without a complete payload. */
        rc = HUB_LTCP_BAD_REPLY;
    }
    if (!have) {
        if (rc == HUB_LTCP_OK) rc = HUB_LTCP_BAD_REPLY;
        fprintf(stderr, "ltcp_decode_payload failed (raw_len=%lu)\n", (unsigned long)total);
        return rc;
    }

    ltcp_emit_payload(payload_buf, payload_len, bin_hex, response, response_len);
    return HUB_LTCP_OK;
}

int hub_ltcp_call(struct hub_ltcp_conn *conn, const char *cmd, const char *data,
                  int timeout, const char *payload_hex, char *response,
                  size_t response_len, int bin_hex, long long deadline_ms) {
    int guard = hub_ltcp_guard_begin(cmd, deadline_ms);
    int rc;
    if (guard == -2) return HUB_LTCP_TIMED_OUT; /* nothing was sent */
    rc = ltcp_call_unguarded(conn, cmd, data, timeout, payload_hex, response,
                            response_len, bin_hex, deadline_ms);
    hub_ltcp_guard_end(guard, cmd);
    return rc;
}

int hub_ltcp_once(const char *cmd, const char *data, int timeout,
                  const char *payload_hex, char *response, size_t response_len,
                  int bin_hex, long long deadline_ms) {
    struct hub_ltcp_conn conn;
    int rc;
    if (deadline_ms <= 0) {
        deadline_ms = hub_ltcp_now_ms() + (long long)hub_ltcp_wait_seconds(cmd, timeout) * 1000;
    }
    if (hub_ltcp_open(&conn, hub_ltcp_wait_seconds(cmd, timeout)) != 0) {
        perror("connect_hal");
        if (response && response_len) response[0] = 0;
        return HUB_LTCP_CONNECT_FAILED;
    }
    rc = hub_ltcp_call(&conn, cmd, data, timeout, payload_hex, response,
                       response_len, bin_hex, deadline_ms);
    hub_ltcp_close(&conn);
    return rc;
}

static int ltcp_json_reply_code(const char *json) {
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

static int ltcp_json_reply_true(const char *json, const char *key) {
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
    /* hal packs "connected" as a JSON boolean (json_pack "{s:b}"); accept
       the number 1 and the string "true" too, so no hal build or proxy can
       turn a live HID link into a refused press.  The bdaddr must still
       match, so this cannot wave a wrong device through. */
    if (strncmp(colon, "true", 4) == 0) return 1;
    if (colon[0] == '"') return strncmp(colon + 1, "true\"", 5) == 0;
    if (colon[0] == '1' &&
        (colon[1] == 0 || colon[1] == ',' || colon[1] == ']' ||
         colon[1] == '}' || isspace((unsigned char)colon[1]))) {
        return 1;
    }
    return 0;
}

static int ltcp_json_reply_string(const char *json, const char *key,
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

/* hal's status reply shows a live HID link at this address. */
static int ltcp_status_target_up(const char *status, const char *expected_addr) {
    char current_addr[32];
    return ltcp_json_reply_true(status, "connected") &&
        ltcp_json_reply_string(status, "bdaddr", current_addr,
            sizeof(current_addr)) &&
        strcasecmp(current_addr, expected_addr) == 0;
}

int hub_ltcp_ensure_bthid_report_ready(struct hub_ltcp_conn *conn, const char *data,
                                       int timeout, long long deadline_ms) {
    char status[HUB_LTCP_MAX_RESPONSE_SIZE], status_data[160];
    char type[48], live_type[48], expected_addr[32];
    struct hub_ltcp_conn own;
    int rc, code, ready = 0;
    int status_timeout = timeout;
    type[0] = 0;
    live_type[0] = 0;
    expected_addr[0] = 0;
    bthid_live_data[0] = 0;
    if (!ltcp_json_reply_string(data, "type", type, sizeof(type)) ||
        !ltcp_json_reply_string(data, "bdaddr", expected_addr,
            sizeof(expected_addr))) {
        fprintf(stderr, "refusing bthid.report with missing type or bdaddr\n");
        return HUB_LTCP_REFUSED;
    }
    if (status_timeout < 1 || status_timeout > 4) status_timeout = 4;
    /* conn == NULL: ask on a connection of its own, the way codex_hal_ltcp
       has always done it. */
    if (!conn) {
        if (deadline_ms <= 0) {
            deadline_ms = hub_ltcp_now_ms() +
                (long long)hub_ltcp_wait_seconds("bthid.status", status_timeout) * 1000;
        }
        if (hub_ltcp_open(&own, hub_ltcp_wait_seconds("bthid.status", status_timeout)) != 0) {
            perror("connect_hal");
            return HUB_LTCP_CONNECT_FAILED;
        }
        conn = &own;
    }
    /* Ask without data, the way the engine's isConnected does: a typed
       bthid.status makes stock hal bt_connect() the named type, which
       drops a live link of another type, so a gate typed btkeyboard
       killed the engine-owned (fire) link of a paired Fire TV before its
       report was sent.  hal's answer names the live link's own type and
       address. */
    rc = hub_ltcp_call(conn, "bthid.status", NULL, status_timeout, NULL,
                       status, sizeof(status), 0, deadline_ms);
    code = rc == HUB_LTCP_OK ? ltcp_json_reply_code(status) : -1;
    if (rc == HUB_LTCP_OK && code == 200 &&
        ltcp_status_target_up(status, expected_addr)) {
        /* The live link is up at the target: the report that follows must
           speak the link's own type, not the type the caller saved.  The
           callers hold their own copy of the request data, so stage it
           for the bthid.report call that follows. */
        if (!ltcp_json_reply_string(status, "type", live_type,
                sizeof(live_type))) {
            snprintf(live_type, sizeof(live_type), "%s", type);
        }
        snprintf(bthid_live_data, sizeof(bthid_live_data),
            "{\"type\":\"%s\",\"bdaddr\":\"%s\"}", live_type, expected_addr);
        snprintf(bthid_live_addr, sizeof(bthid_live_addr), "%s", expected_addr);
        ready = 1;
    } else if (rc == HUB_LTCP_OK && code == 200) {
        /* No live link at the target: today's typed check, which is what
           connects a saved Melodious keyboard pairing with its saved
           profile. */
        snprintf(status_data, sizeof(status_data), "{\"type\":\"%s\"}", type);
        rc = hub_ltcp_call(conn, "bthid.status", status_data, status_timeout,
                           NULL, status, sizeof(status), 0, deadline_ms);
        code = rc == HUB_LTCP_OK ? ltcp_json_reply_code(status) : -1;
        if (rc == HUB_LTCP_OK && code == 200 &&
            ltcp_status_target_up(status, expected_addr)) {
            ready = 1;
        }
    }
    if (conn == &own) hub_ltcp_close(&own);
    if (ready) return HUB_LTCP_OK;
    fprintf(
        stderr,
        "refusing bthid.report while native HID state is not connected "
        "(status=%d, reply=%s)\n",
        code,
        status[0] ? status : "no response"
    );
    return HUB_LTCP_REFUSED;
}

static char *ltcp_trim_in_place(char *s) {
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

/* One "line" of a report sequence: hex reports separated by '|'.  Shares the
 * connection when one is given, otherwise every report takes a fresh one and
 * bthid.report's status check takes another (what codex_hal_ltcp has always
 * done). */
static int ltcp_sequence_line(struct hub_ltcp_conn *shared, const char *cmd, const char *data,
                         int timeout, char *line, char *last, size_t last_len,
                         int *sent, int *parts, long long deadline_ms) {
    char *hex = ltcp_trim_in_place(line);
    char *part, *save = NULL;
    int rc = HUB_LTCP_OK;
    *parts = 0;
    if (!hex[0] || hex[0] == '#') return HUB_LTCP_OK;
    part = strtok_r(hex, "|", &save);
    while (part) {
        part = ltcp_trim_in_place(part);
        if (part[0]) {
            if (strcmp(cmd, "bthid.report") == 0) {
                rc = hub_ltcp_ensure_bthid_report_ready(shared, data, timeout, deadline_ms);
                if (rc != HUB_LTCP_OK) break;
            }
            if (shared) {
                rc = hub_ltcp_call(shared, cmd, data, timeout, part, last, last_len, 0, deadline_ms);
            } else {
                rc = hub_ltcp_once(cmd, data, timeout, part, last, last_len, 0, deadline_ms);
            }
            if (rc != HUB_LTCP_OK) break;
            if (sent) (*sent)++;
            (*parts)++;
            if (save && *save) usleep(5000);
        }
        part = strtok_r(NULL, "|", &save);
    }
    return rc;
}

int hub_ltcp_sequence_conn(struct hub_ltcp_conn *conn, const char *cmd,
                           const char *data, int timeout, const char *text,
                           int gap_ms, char *last, size_t last_len, int *sent,
                           long long deadline_ms) {
    char line[256];
    const char *p = text;
    int rc = HUB_LTCP_OK;

    if (sent) *sent = 0;
    if (last && last_len) last[0] = 0;
    if (gap_ms < 5) gap_ms = 5;
    if (gap_ms > 5000) gap_ms = 5000;
    if (!text) return HUB_LTCP_OK;

    /* Lines are cut the way fgets() cuts them into a 256-byte buffer, so the
       helper's file loop and this text loop see the same reports. */
    while (*p) {
        size_t n = 0;
        int parts = 0;
        while (n + 1 < sizeof(line) && p[n] && p[n] != '\n') n++;
        memcpy(line, p, n);
        line[n] = 0;
        p += n;
        if (*p == '\n') p++;
        rc = ltcp_sequence_line(conn, cmd, data, timeout, line, last, last_len,
                           sent, &parts, deadline_ms);
        if (rc != HUB_LTCP_OK) break;
        if (parts <= 0) continue;
        usleep((useconds_t)gap_ms * 1000);
    }
    return rc;
}

int hub_ltcp_sequence(const char *cmd, const char *data, int timeout,
                      const char *text, int gap_ms, char *last, size_t last_len,
                      int *sent, int one_connection, long long deadline_ms) {
    struct hub_ltcp_conn shared;
    int rc;

    if (sent) *sent = 0;
    if (last && last_len) last[0] = 0;
    if (!text) return HUB_LTCP_OK;

    if (!one_connection) {
        /* What codex_hal_ltcp has always done: a fresh connection per report,
           and another for bthid.report's status check. */
        return hub_ltcp_sequence_conn(NULL, cmd, data, timeout, text, gap_ms,
                                      last, last_len, sent, deadline_ms);
    }
    if (hub_ltcp_open(&shared, hub_ltcp_wait_seconds(cmd, timeout)) != 0) {
        perror("connect_hal");
        return HUB_LTCP_CONNECT_FAILED;
    }
    rc = hub_ltcp_sequence_conn(&shared, cmd, data, timeout, text, gap_ms,
                                last, last_len, sent, deadline_ms);
    hub_ltcp_close(&shared);
    return rc;
}
