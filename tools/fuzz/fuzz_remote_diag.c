/* Fuzz target 7: remote setup diagnostics (remote_diag.c): the log line
   redactor and capture filter, the saved-state parsers, the capture scanner,
   the verdict and the POST body parser. Everything here reads text from the
   hub's syslog or its files, which a remote or a neighbour on the LAN can
   shape, so none of it may read out of bounds or leave a buffer unterminated. */
#include "config_paths.h"
#include "remote_diag.h"
#include "fuzz_wrappers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *buf, *half;
    char out[RDIAG_MAX_LINE + 8], small[16];
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;
    size_t outlen, n, mid = size / 2;
    int action, restart, state;

    buf = (char *)malloc(size + 1);
    if (!buf) return 0;
    if (size > 0) memcpy(buf, data, size);
    buf[size] = 0;
    half = buf + (mid <= size ? mid : size);

    /* The redactor, with an output buffer of any size, the way a caller might get it wrong. */
    outlen = size ? 1 + (size_t)data[0] % sizeof(out) : sizeof(out);
    n = rdiag_redact(buf, out, outlen);
    if (n >= outlen || out[n] != 0) abort();
    n = rdiag_redact(half, out, sizeof(out));
    if (n > RDIAG_MAX_LINE || out[n] != 0) abort();
    n = rdiag_redact(buf, small, sizeof(small));
    if (n >= sizeof(small) || small[n] != 0) abort();
    (void)rdiag_line_wanted(buf);
    (void)rdiag_line_wanted(half);

    /* The saved state, from the first half and the second as two different files. */
    rdiag_static_init(&s);
    rdiag_prefs_parse(buf, &s);
    rdiag_digest_parse(buf, &s);
    rdiag_context_parse(buf, &s);
    rdiag_prefs_parse(half, &s);
    rdiag_digest_parse(half, &s);
    rdiag_context_parse(half, &s);
    (void)rdiag_index_has_context(buf);
    (void)rdiag_rfinfo_screen_remotes(buf);
    (void)rdiag_rfinfo_screen_remotes(half);
    (void)rdiag_discovery_kind(buf);

    /* A capture, scanned and judged in each capture state. */
    for (state = RDIAG_CAP_NONE; state <= RDIAG_CAP_DONE; state++) {
        rdiag_diagnose_text(buf, &s, state, &e, &v);
        if (!v.code || !v.title || memchr(v.detail, 0, sizeof(v.detail)) == NULL) abort();
    }

    action = restart = 0;
    (void)rdiag_parse_request(buf, &action, &restart);
    (void)rdiag_parse_request(half, &action, &restart);

    free(buf);
    return 0;
}
