#include "routes_ir.c"
#include "fuzz_wrappers.h"

int fuzz_safe_remotecentral_path(const char *path) {
    return safe_remotecentral_path(path);
}

void fuzz_normalize_remotecentral_path(char *path) {
    normalize_remotecentral_path(path);
}

int fuzz_hold_id_valid(const char *id) {
    return hold_id_valid(id);
}

int fuzz_hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen) {
    return hal_timings_to_raw(bytes, len, out, outlen);
}

int fuzz_split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen) {
    return split_bin_hex_reply(reply, json, jsonlen, hex, hexlen);
}

int fuzz_hold_ws_drain(const uint8_t *data, size_t size) {
    static int sigpipe_ignored = 0;
    int sv[2], fl, rc;
    struct hold_rx rx;
    char err[256];
    size_t send_len = size > 2048 ? 2048 : size;
    if (!sigpipe_ignored) {
        signal(SIGPIPE, SIG_IGN);
        sigpipe_ignored = 1;
    }
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    fl = fcntl(sv[0], F_GETFL, 0);
    if (fl >= 0) fcntl(sv[0], F_SETFL, fl | O_NONBLOCK);
    fl = fcntl(sv[1], F_GETFL, 0);
    if (fl >= 0) fcntl(sv[1], F_SETFL, fl | O_NONBLOCK);
    if (send_len > 0) {
        size_t off = 0;
        while (off < send_len) {
            ssize_t w = send(sv[1], data + off, send_len - off, 0);
            if (w <= 0) break;
            off += (size_t)w;
        }
    }
    shutdown(sv[1], SHUT_WR);
    memset(&rx, 0, sizeof(rx));
    err[0] = 0;
    rc = hold_ws_drain(sv[0], &rx, "codex-hold", err, sizeof(err));
    close(sv[0]);
    close(sv[1]);
    return rc;
}
