#ifndef PLUGINS_PROTO_H
#define PLUGINS_PROTO_H

#include <stddef.h>
#include <stdint.h>

/** Extract a JSON string field with safe UTF-8 unescaping (rejects NUL/control bytes). */
int plugin_json_text(const char *json, size_t len, const char *key, char *out, size_t cap);

/** Extract a JSON boolean field (returns 0 on success, -1 if missing or wrong type). */
int plugin_json_bool(const char *json, size_t len, const char *key, int *out);

/** Locate a raw JSON value slice for `key` within the top-level object (`{...}`, `[...]`, etc.). */
int plugin_json_raw_field(const char *json, size_t len, const char *key, const char **start_out, size_t *len_out);

/** Append a quoted and JSON-escaped string to `out[*pos .. cap-1]`. */
int plugin_json_append_str(char *out, size_t cap, size_t *pos, const char *s);

/** Append formatted text safely to `out[*pos .. cap-1]`, returning 0 on fit or -1 on truncation. */
int plugin_buf_printf(char *out, size_t cap, size_t *pos, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

/** RFC 4648 base64 encode `src[0..len-1]` into NUL-terminated `out`. */
int plugin_base64_encode(const unsigned char *src, size_t len, char *out, size_t cap);

/** RFC 4648 base64 decode `src[0..len-1]` into `out`, setting `*out_len`. */
int plugin_base64_decode(const char *src, size_t len, unsigned char *out, size_t cap, size_t *out_len);

/** Derive the control Unix socket path (`*-ctl.sock`) from a status socket path. */
void plugin_control_socket_path(const char *status_path, char *out, size_t cap);

/** Validate a legacy or v1.1 phase token ("", "fire", "press", "hold", "release"). */
int plugin_phase_valid(const char *phase);

/** Perform one blocking request/reply RPC over a Unix control socket. Returns 0 on transport success. */
int plugin_ctl_call(const char *ctl_path, const char *request_json, size_t req_len,
                    char *reply_buf, size_t reply_cap, size_t *reply_len, int timeout_ms);

#endif
