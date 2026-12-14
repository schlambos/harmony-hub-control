#ifndef WEBUI_ENGINE_H
#define WEBUI_ENGINE_H

#include "config_paths.h"

#define OFFLINE_WRITER_NO_ANSWER (-2)
/* How long one request may queue for the writer lock, and how long it then
   waits for the plugin's answer. A queued request that gives up frees its
   web child at once; one that waited out a whole second transaction behind
   the lock held a child for two minutes and pushed the hub over its child
   cap (503 "hub busy" for everything else). Reads that only list state get
   the shorter pair: failing fast with a 503 a poller retries beats holding
   a slot for two minutes to answer a list. */
#define OFFLINE_WRITER_LOCK_WAIT_MS 20000
#define OFFLINE_WRITER_ANSWER_WAIT_MS 120000
#define OFFLINE_WRITER_READ_LOCK_WAIT_MS 5000
#define OFFLINE_WRITER_READ_ANSWER_WAIT_MS 30000
/* The size every writer reply has fitted in so far. */
#define OFFLINE_WRITER_REPLY_MAX 32768
#define SEND_OK 0
#define SEND_REFUSED 1
#define SEND_BT_FAILED 2
#define SEND_NOT_SENT 3

int is_resource_backup_name(const char *name);
void prune_resource_backups(int keep);
int is_settings_backup_name(const char *name);
void prune_settings_backups(int keep);
void request_resource_reload_names(const char *names);
void request_resource_reload(void);
void backup_resources(void);
void backup_resources_to(char *dir_out, size_t dir_out_len);
void backup_settings(void);
void activity_revision(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    char *out,
    size_t outlen
);
int offline_writer_lock(void);
int offline_writer_memory_ok(size_t request_len, char *msg, size_t msg_len);
int offline_writer_request(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
);
/* The same, for a route whose answer can be larger than the 32 KB every
   other writer reply fits in. `max_response` caps the response file this
   reads; a larger file is not read at all (it would come back truncated),
   so the caller waits for the plugin's next answer and then gives up.
   `reply_len` must be at least `max_response`. */
int offline_writer_request_sized(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len
);
/* offline_writer_request_sized with its own lock and answer budgets. */
int offline_writer_request_timed(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len,
    int lock_wait_ms,
    int answer_wait_ms
);
int offline_writer_request_locked(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
);
int offline_writer_wait_locked(
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len,
    int answer_wait_ms
);
void offline_activity_stage_cleanup(void);
int offline_activity_stage_and_submit(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    const char *base_revision,
    const char *backup_dir,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *request_id_out,
    size_t request_id_len,
    char *msg,
    size_t msg_len
);
int offline_activity_commit_locked(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    const char *base_revision,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
);
int offline_activity_commit(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
);
int engine_reply_code(const char *reply);
void write_send_problem(FILE *f, const char *device_id, const char *command, const char *reply, int bt_failed);
int engine_reply_code_or(const char *reply, int missing);
int send_result_of(const char *reply);
void send_writer_reply(int fd, int rc, const char *reply, const char *msg, const char *fallback);

#endif /* WEBUI_ENGINE_H */
