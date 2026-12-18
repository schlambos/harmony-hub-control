/*
 * hub_ltcp_wire.c — the byte-level hal LTCP framing shared by
 * webui/hub_ltcp.c, codex_bthid_keyboard.c and usbd/melodious_usbd.c.
 *
 * The parse/frame rules are the ones each caller already used; the request
 * form keeps both shapes: contiguous (the webui, which must not pad) and
 * 64-byte-padded (the standalone keyboard helper).
 */
#include "hub_ltcp_wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

int hub_ltcp_connect_loopback(const char *addr, int port, int timeout_s,
                              int sndtimeo_s, int nodelay,
                              int *nodelay_errno, int *socket_errno) {
    struct sockaddr_in sa;
    struct timeval tv;
    int s;
    if (socket_errno) *socket_errno = 0;
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        if (socket_errno) *socket_errno = errno;
        return -errno;
    }
    if (nodelay_errno) *nodelay_errno = 0;
    if (nodelay) {
        int one = 1;
        if (setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0 &&
            nodelay_errno) {
            *nodelay_errno = errno;
        }
    }
    if (sndtimeo_s >= 0) {
        tv.tv_sec = sndtimeo_s;
        tv.tv_usec = 0;
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
    if (timeout_s >= 0) {
        tv.tv_sec = timeout_s;
        tv.tv_usec = 0;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, addr, &sa.sin_addr) != 1) {
        close(s);
        return -EINVAL;
    }
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        int saved = errno;
        close(s);
        return -saved;
    }
    {
        static const unsigned char hello = 0x06;
        size_t sent = 0;
        while (sent < 1) {
            ssize_t n = send(s, &hello + sent, 1 - sent, 0);
            if (n <= 0) {
                int saved = n < 0 ? errno : EIO;
                close(s);
                return -saved;
            }
            sent += (size_t)n;
        }
    }
    return s;
}

unsigned long hub_ltcp_read_number(const unsigned char *buf, size_t len) {
    unsigned long out = 0;
    size_t i;
    for (i = 0; i < len; i++) out = (out << 8) | buf[i];
    return out;
}

size_t hub_ltcp_skip_frame_padding(const unsigned char *buf, size_t pos, size_t len) {
    size_t next_frame = ((pos / HUB_LTCP_WIRE_FRAME_SIZE) + 1) * HUB_LTCP_WIRE_FRAME_SIZE;
    size_t i;
    if (next_frame <= pos || next_frame >= len) return pos;
    for (i = pos; i < next_frame; i++) {
        if (buf[i] != 0) return pos;
    }
    return next_frame;
}

int hub_ltcp_send(int fd, const unsigned char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) return n < 0 ? -errno : -EIO;
        sent += (size_t)n;
    }
    return 0;
}

static size_t hub_ltcp_secondary(unsigned char *secondary, size_t len) {
    secondary[0] = 0x01;
    if (len > 63) {
        secondary[1] = (unsigned char)(0x80 | 0x40 | ((len >> 8) & 0x3f));
        secondary[2] = (unsigned char)(len & 0xff);
        return 3;
    }
    secondary[1] = (unsigned char)(0x80 | len);
    return 2;
}

int hub_ltcp_build_command(unsigned char *out, size_t cap,
                           const unsigned char *payload, size_t len,
                           size_t *out_len) {
    static const unsigned char primary[6] = {0xff, 0x08, 0x00, 0x01, 0x01, 0x02};
    unsigned char secondary[3];
    size_t secondary_len = hub_ltcp_secondary(secondary, len);
    if (len > HUB_LTCP_WIRE_MAX_JSON_SIZE ||
        len + sizeof(primary) + sizeof(secondary) > cap) {
        return -E2BIG;
    }
    memcpy(out, primary, sizeof(primary));
    memcpy(out + sizeof(primary), secondary, secondary_len);
    memcpy(out + sizeof(primary) + secondary_len, payload, len);
    *out_len = sizeof(primary) + secondary_len + len;
    return 0;
}

int hub_ltcp_send_framed(int fd, const unsigned char *payload, size_t len) {
    unsigned char stream[HUB_LTCP_WIRE_MAX_JSON_SIZE + 9];
    unsigned char frame[HUB_LTCP_WIRE_FRAME_SIZE];
    size_t stream_len = 0, pos = 0;
    if (hub_ltcp_build_command(stream, sizeof(stream), payload, len, &stream_len) != 0) {
        return -E2BIG;
    }
    while (pos < stream_len) {
        size_t chunk = stream_len - pos;
        if (chunk > sizeof(frame)) chunk = sizeof(frame);
        memset(frame, 0, sizeof(frame));
        memcpy(frame, stream + pos, chunk);
        if (hub_ltcp_send(fd, frame, sizeof(frame)) != 0) return -EIO;
        pos += chunk;
    }
    return 0;
}

int hub_ltcp_decode_into(const unsigned char *buf, size_t len,
                         unsigned char *out, size_t out_cap,
                         size_t *out_len, int *have) {
    size_t pos = 0;
    unsigned int param_count, packets = 0, i;

    *out_len = 0;
    *have = 0;
    if (len < 4 || buf[0] != 0xff) return -EBADMSG;

    param_count = buf[3] & 0x3f;
    pos = 4;
    for (i = 0; i < param_count; i++) {
        unsigned int tag, plen;
        if (pos >= len) return -EBADMSG;
        tag = buf[pos++];
        plen = tag & 0x3f;
        if (plen == 0) {
            while (pos < len && buf[pos] != 0) pos++;
            if (pos >= len) return -EBADMSG;
            pos++;
        } else {
            if (pos + plen > len) return -EBADMSG;
            packets = (unsigned int)hub_ltcp_read_number(buf + pos, plen);
            pos += plen;
        }
    }
    if (packets == 0) return 0;
    packets--;

    while (packets > 0 && pos + 2 <= len) {
        unsigned int hdr, chunk_len;
        pos = hub_ltcp_skip_frame_padding(buf, pos, len);
        if (pos + 2 > len) return -EBADMSG;
        pos++;
        hdr = buf[pos++];
        if (hdr & 0x40) {
            if (pos >= len) return -EBADMSG;
            chunk_len = ((hdr & 0x3f) << 8) | buf[pos++];
        } else {
            chunk_len = hdr & 0x3f;
        }
        if (pos + chunk_len > len) return -EBADMSG;
        if (*out_len + chunk_len > out_cap) return -EBADMSG;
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

int hub_ltcp_parse_hex(const char *hex, unsigned char *out, size_t out_cap,
                       size_t *outlen) {
    const char *p = hex;
    size_t len = 0;
    int high = -1;

    *outlen = 0;
    if (!hex || !hex[0]) return 0;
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
        else return -EINVAL;
        if (high < 0) {
            high = v;
        } else {
            if (len >= out_cap) return -EINVAL;
            out[len++] = (unsigned char)((high << 4) | v);
            high = -1;
        }
        p++;
    }
    if (high >= 0) return -EINVAL;
    *outlen = len;
    return 0;
}