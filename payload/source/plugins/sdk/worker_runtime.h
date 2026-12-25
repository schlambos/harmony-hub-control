/*
 * worker_runtime.h — Shared fd-3 IPC, poll loop, hello/health/stop lifecycle,
 * brokered vault/ARP/WoL calls, and rate-limited state.changed emitter for
 * Melodious device-plugin workers (docs/PLUGINS.md).
 *
 * Worker contract summary:
 *   - Runs unprivileged inside an empty chroot (no /proc, no /dev, 8 MiB AS, 24 fds).
 *   - Talks v1.1 4-byte BE length-prefixed JSON over inherited AF_UNIX fd 3.
 *   - Seeds PRNG from `hello` entropy (chroot has no /dev/urandom).
 *   - Holds `health` briefly until ready so vault loads finish in one round trip.
 *
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_RUNTIME_H
#define WORKER_SDK_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "worker_util.h"

#define WORKER_FRAME_MAX 32768
#define WORKER_OUT_CAP (96 * 1024)

struct worker_ctx;

struct worker_cmd {
	const char *device_id;
	const char *command_id;
	const char *phase;
	const char *params_json;
	size_t params_len;
};

typedef void (*worker_io_cb)(struct worker_ctx *ctx, int fd, short revents, void *user);
typedef int (*worker_rpc_cb)(struct worker_ctx *ctx, const char *req_id,
                             const char *method, const char *params_json, size_t params_len);
typedef void (*worker_broker_cb)(struct worker_ctx *ctx, int ok, const char *key,
                                 const void *data, size_t len, void *user);

struct worker_ops {
	const char *plugin_id;
	int (*on_hello)(struct worker_ctx *ctx, const char *hello_json, size_t len);
	int (*on_cmd)(struct worker_ctx *ctx, const char *req_id, const struct worker_cmd *cmd);
	worker_rpc_cb on_rpc;
	void (*on_tick)(struct worker_ctx *ctx, uint64_t now_ms);
	void (*on_shutdown)(struct worker_ctx *ctx);
	int poll_ms;
};

void worker_set_verbose(int verbose);
int worker_verbose(void);
int worker_run(int argc, char **argv, const struct worker_ops *ops, void *user);
void *worker_user(struct worker_ctx *ctx);
struct w_prng *worker_prng(struct worker_ctx *ctx);
int worker_minor(struct worker_ctx *ctx);
void worker_set_ready(struct worker_ctx *ctx, int ready);
int worker_is_ready(const struct worker_ctx *ctx);
int worker_ready_sent(const struct worker_ctx *ctx);
void worker_request_stop(struct worker_ctx *ctx);

int worker_watch_fd(struct worker_ctx *ctx, int fd, short events, worker_io_cb cb, void *user);
void worker_unwatch_fd(struct worker_ctx *ctx, int fd);

int worker_reply_ok(struct worker_ctx *ctx, const char *req_id, const char *result_json);
int worker_reply_err(struct worker_ctx *ctx, const char *req_id, const char *code, const char *msg);
void worker_emit_state_changed(struct worker_ctx *ctx, const char *device_id, const char *state_json);
void worker_emit_state_changed_now(struct worker_ctx *ctx, const char *state_json);
int worker_emit_event(struct worker_ctx *ctx, const char *event, const char *params_json);
void worker_state_dirty(struct worker_ctx *ctx, const char *device_id);
void worker_state_forget(struct worker_ctx *ctx, const char *device_id);

/* Brokered vault / ARP / WoL with strict per-key write serialization */
int worker_vault_get(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user);
unsigned worker_vault_set(struct worker_ctx *ctx, const char *key, const void *data, size_t len,
                          worker_broker_cb cb, void *user);
unsigned worker_vault_delete(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user);
int worker_vault_set_now(struct worker_ctx *ctx, const char *key, const void *data, size_t len,
                         worker_broker_cb cb, void *user);
int worker_vault_delete_now(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user);
int worker_wol(struct worker_ctx *ctx, const char *mac, const char *ip_hint,
               worker_broker_cb cb, void *user);
int worker_arp_lookup(struct worker_ctx *ctx, const char *ip, worker_broker_cb cb, void *user);

/* Test helpers (stripped by --gc-sections from production MPKs) */
struct worker_ctx *worker_test_ctx_new(void);
void worker_test_ctx_free(struct worker_ctx *ctx);
void worker_test_set_state(struct worker_ctx *ctx, int minor, int ready_sent);
void worker_test_clear_out(struct worker_ctx *ctx);
int worker_test_queued_count(const struct worker_ctx *ctx);
int worker_test_queued_contains(const struct worker_ctx *ctx, const char *needle);

#endif
