/* Fuzz target 1: raw HTTP request parsing, framing, origin/CSRF, and Basic auth. */
#include "config_paths.h"
#include "auth.h"
#include "http.h"
#include "io.h"

static void fuzz_read_request_socketpair(const uint8_t *data, size_t size) {
    static int sigpipe_ignored = 0;
    int sv[2], fl;
    struct request req;
    size_t split;
    if (size == 0 || size > 4096) return;
    if (!sigpipe_ignored) {
        signal(SIGPIPE, SIG_IGN);
        sigpipe_ignored = 1;
    }
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return;
    fl = fcntl(sv[1], F_GETFL, 0);
    if (fl >= 0) fcntl(sv[1], F_SETFL, fl | O_NONBLOCK);
    split = size > 1 ? (size_t)data[0] % size : size;
    if (split > 0) {
        ssize_t w = send(sv[1], data, split, 0);
        if (w > 0 && (size_t)w < size) {
            (void)send(sv[1], data + w, size - (size_t)w, 0);
        }
    } else {
        (void)send(sv[1], data, size, 0);
    }
    shutdown(sv[1], SHUT_WR);
    if (read_request(sv[0], &req) == 0) {
        (void)request_is_import_route(&req);
        (void)request_same_origin_json(&req);
        (void)request_origin_matches_host(&req);
        if (req.auth[0]) (void)webui_auth_ok(&req);
    }
    free_request(&req);
    close(sv[0]);
    close(sv[1]);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    size_t hdr_n = size < (size_t)(MAX_REQUEST_HEADER - 1) ? size : (size_t)(MAX_REQUEST_HEADER - 1);
    char *buf = (char *)malloc(hdr_n + 1);
    struct request req;
    int header_len = 0, orig_clen = 0, parsed;
    char hdr_copy[64], b64_dec[256], b64_enc[384];
    if (!buf) return 0;
    if (hdr_n > 0) memcpy(buf, data, hdr_n);
    buf[hdr_n] = 0;

    (void)content_length(buf);
    request_header_copy(hdr_copy, sizeof(hdr_copy), buf, buf + hdr_n);
    if (base64_decode_text(buf, b64_dec, sizeof(b64_dec)) >= 0) {
        base64_encode_text(b64_dec, b64_enc, sizeof(b64_enc));
    }

    memset(&req, 0, sizeof(req));
    parsed = parse_http_request(buf, (int)hdr_n, &req, &header_len, &orig_clen);
    if (parsed == 0) {
        size_t body_cap = request_is_import_route(&req) ? MAX_IMPORT_BODY : MAX_REQUEST_BODY;
        size_t have = (size_t)(size > (size_t)header_len ? size - (size_t)header_len : 0);
        if (orig_clen > 0 && (size_t)orig_clen > body_cap) {
            req.body_truncated = 1;
        }
        (void)have;
        (void)request_same_origin_json(&req);
        (void)request_origin_matches_host(&req);
        if (req.auth[0]) (void)webui_auth_ok(&req);
    }
    free(buf);

    /* Also fuzz chunked recv() + body framing via socketpair on bounded inputs. */
    if (size > 0 && size <= 4096) {
        fuzz_read_request_socketpair(data, size);
    }
    return 0;
}
