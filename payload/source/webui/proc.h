#ifndef WEBUI_PROC_H
#define WEBUI_PROC_H

#include "config_paths.h"

#define RUN_CMD_TIMED_OUT (-2)
#define RUN_CMD_REFUSED (-3)
#define BT_CMD_TIMEOUT_MS 6000
#define BT_SCAN_TIMEOUT_MS 20000
#define BT_HAL_SLACK_MS 5000

void shell_escape_single(const char *s, char *out, size_t outlen);
int run_cmd(const char *cmd, char *out, size_t outlen);
int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms);
int load_hub_id(char *hub_id, size_t hub_id_len);
int harmony_hbus_call(
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
);
/* One engine call: in-process over HBus, falling back to the helper exec only
   when nothing was sent.  An answer that may or may not have been applied
   comes back as -1 with "outcome unknown" in reply, and is never re-sent. */
int hub_engine_call(
    const char *hub_id,
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
);
/* Today's /bin/sh + codex_hbus path, kept as the fallback. */
int hub_engine_call_helper(
    const char *hub_id,
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
);
int spawn_detached(const char *cmd);
int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen);
int run_hal_json_binary_sequence(const char *cmd_name, const char *params_json, const char *sequence, int timeout, int gap_ms, int press_ms, char *out, size_t outlen);
/* A long hal call (rf.pairing, ir.cap): the broker's lane 3 first, then
   Phase A's in-process client, then the helper exec.  Keeps the caller's own
   timeout; a timeout is never a success. */
int run_hal_long_call(const char *cmd_name, const char *params_json,
                      int timeout_seconds, int bin_hex, char *out, size_t outlen);
int file_md5(const char *path, char *out, size_t outlen);

#endif /* WEBUI_PROC_H */
