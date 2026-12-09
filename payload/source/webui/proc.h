#ifndef WEBUI_PROC_H
#define WEBUI_PROC_H

#include "config_paths.h"

#define RUN_CMD_TIMED_OUT (-2)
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
int spawn_detached(const char *cmd);
int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen);
int run_hal_json_binary_sequence(const char *cmd_name, const char *params_json, const char *sequence, int timeout, int gap_ms, char *out, size_t outlen);
int file_md5(const char *path, char *out, size_t outlen);

#endif /* WEBUI_PROC_H */
