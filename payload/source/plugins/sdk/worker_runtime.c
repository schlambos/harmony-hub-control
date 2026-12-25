/*
 * worker_runtime.c — Shared fd-3 IPC, poll loop, broker RPC queue, and
 * state.changed coalescing for Melodious device-plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "worker_runtime.h"
#include "worker_json.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define IPC_FD 3
#define CALL_SLOTS 16
#define VWRITE_SLOTS 16
#ifndef WORKER_WATCH_SLOTS
#define WORKER_WATCH_SLOTS 24
#endif
#define WATCH_SLOTS WORKER_WATCH_SLOTS
#ifndef WORKER_PROTOCOL_MINOR
#define WORKER_PROTOCOL_MINOR 1
#endif
#define STATE_SLOTS 16
#define HEALTH_HOLD_MS 300
#define EVENT_MIN_MS 250
#define EVENT_BEAT_MS 10000
#define CALL_TIMEOUT_MS 4000
#define DEFAULT_POLL_MS 50

struct broker_call;
typedef void (*broker_finish_fn)(struct worker_ctx *ctx, struct broker_call *c,
                                 const char *res, const char *rend, int is_err);

struct broker_call {
	unsigned long id;
	int active;
	unsigned seq;
	char key[80];
	int64_t sent;
	broker_finish_fn finish;
	worker_broker_cb cb;
	void *user;
};

struct vwrite_item {
	int used;
	char key[80];
	unsigned char *data;
	size_t len;
	int del;
	unsigned seq;
	worker_broker_cb cb;
	void *user;
};

struct fd_watch {
	int used;
	int fd;
	short events;
	worker_io_cb cb;
	void *user;
};

struct state_slot {
	int used;
	char id[32];
	int dirty;
	int64_t last_event;
	char last_snap[768];
};

struct worker_ctx {
	const struct worker_ops *ops;
	void *user;
	struct w_prng prng;
	int prng_ready;
	char entropy_hex[65];

	size_t in_n;
	size_t out_n, out_off;

	int ipc_alive;
	int stopping;
	int shutdown_called;
	int minor_ver;
	int ready;
	int ready_sent;

	char health_wait_id[24];
	int64_t health_wait_until;

	struct broker_call calls[CALL_SLOTS];
	unsigned long next_call_id;

	struct vwrite_item vwrites[VWRITE_SLOTS];
	unsigned write_seq;
	int write_inflight;
	int write_tries;
	int64_t write_retry_at;

	struct fd_watch watches[WATCH_SLOTS];
	struct state_slot states[STATE_SLOTS];

	/* Large buffers placed last so all fields above stay within 32 KiB MIPS offsets. */
	unsigned char in_buf[4 + WORKER_FRAME_MAX];
	unsigned char out_buf[WORKER_OUT_CAP];
};

static int ipc_queue(struct worker_ctx *ctx, const char *json, size_t len) {
	if (!ctx->ipc_alive || len == 0 || len >= WORKER_FRAME_MAX) return -1;
	size_t pending = ctx->out_n - ctx->out_off;
	if (pending + 4 + len > WORKER_OUT_CAP) return -1;
	if (ctx->out_n + 4 + len > WORKER_OUT_CAP) {
		memmove(ctx->out_buf, ctx->out_buf + ctx->out_off, pending);
		ctx->out_n = pending;
		ctx->out_off = 0;
	}
	w_put_be32(ctx->out_buf + ctx->out_n, (uint32_t)len);
	memcpy(ctx->out_buf + ctx->out_n + 4, json, len);
	ctx->out_n += 4 + len;
	return 0;
}

static void ipc_flush(struct worker_ctx *ctx) {
	while (ctx->ipc_alive && ctx->out_off < ctx->out_n) {
		ssize_t w = send(IPC_FD, ctx->out_buf + ctx->out_off,
		                 ctx->out_n - ctx->out_off, MSG_NOSIGNAL);
		if (w > 0) {
			ctx->out_off += (size_t)w;
			continue;
		}
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		ctx->ipc_alive = 0;
		break;
	}
	if (ctx->out_off == ctx->out_n) ctx->out_off = ctx->out_n = 0;
}

int worker_reply_ok(struct worker_ctx *ctx, const char *req_id, const char *result_json) {
	if (!ctx || !req_id || !req_id[0] || !result_json) return -1;
	size_t rlen = strlen(result_json);
	size_t cap = rlen + 64;
	char *buf = malloc(cap);
	if (!buf) return -1;
	int n = snprintf(buf, cap, "{\"id\":%s,\"result\":%s}", req_id, result_json);
	int rc = (n > 0 && (size_t)n < cap) ? ipc_queue(ctx, buf, (size_t)n) : -1;
	free(buf);
	return rc;
}

int worker_reply_err(struct worker_ctx *ctx, const char *req_id, const char *code, const char *msg) {
	if (!ctx || !req_id || !req_id[0]) return -1;
	char buf[640];
	struct wbuf s;
	wbuf_init_fixed(&s, buf, sizeof buf);
	wbuf_printf(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", req_id, code ? code : "failed");
	wbuf_str(&s, msg ? msg : "");
	wbuf_printf(&s, "}}");
	if (s.over) return -1;
	return ipc_queue(ctx, buf, s.n);
}

static struct broker_call *call_start(struct worker_ctx *ctx, broker_finish_fn finish,
                                      const char *method, const char *params_json,
                                      const char *key, unsigned seq,
                                      worker_broker_cb cb, void *user) {
	if (ctx->minor_ver < 1) return NULL;
	struct broker_call *c = NULL;
	for (int i = 0; i < CALL_SLOTS; i++) {
		if (!ctx->calls[i].active) { c = &ctx->calls[i]; break; }
	}
	if (!c) return NULL;
	size_t cap = strlen(params_json) + 96;
	char *buf = malloc(cap);
	if (!buf) return NULL;
	unsigned long id = ctx->next_call_id++;
	int n = snprintf(buf, cap, "{\"id\":%lu,\"method\":\"%s\",\"params\":%s}", id, method, params_json);
	int rc = (n > 0 && (size_t)n < cap) ? ipc_queue(ctx, buf, (size_t)n) : -1;
	w_secure_zero(buf, cap);
	free(buf);
	if (rc < 0) return NULL;
	memset(c, 0, sizeof *c);
	c->id = id;
	c->active = 1;
	c->seq = seq;
	if (key) snprintf(c->key, sizeof c->key, "%s", key);
	c->sent = w_now_ms();
	c->finish = finish;
	c->cb = cb;
	c->user = user;
	return c;
}

static void finish_vault_get(struct worker_ctx *ctx, struct broker_call *c,
                             const char *res, const char *rend, int is_err) {
	if (is_err) {
		if (c->cb) c->cb(ctx, 0, c->key, NULL, 0, c->user);
		return;
	}
	int found = 0;
	wjson_bool(res, rend, "found", &found);
	if (!found) {
		if (c->cb) c->cb(ctx, 1, c->key, NULL, 0, c->user);
		return;
	}
	const char *de = NULL, *dv = wjson_find(res, rend, "data", &de);
	if (!dv || de <= dv) {
		if (c->cb) c->cb(ctx, 1, c->key, NULL, 0, c->user);
		return;
	}
	size_t blen = (size_t)(de - dv);
	char *b64 = malloc(blen + 1);
	if (!b64) {
		if (c->cb) c->cb(ctx, 0, c->key, NULL, 0, c->user);
		return;
	}
	int ok = 0;
	unsigned char *raw = NULL;
	size_t cap = 0, got = 0;
	if (wjson_decode_str(dv, de, b64, blen + 1) == 0) {
		cap = blen / 4 * 3 + 8;
		raw = malloc(cap + 1);
		if (raw && w_b64_decode(b64, strlen(b64), raw, cap, &got) == 0) {
			raw[got] = 0;
			ok = 1;
		}
	}
	w_secure_zero(b64, blen + 1);
	free(b64);
	if (c->cb) c->cb(ctx, ok, c->key, ok ? raw : NULL, ok ? got : 0, c->user);
	if (raw) {
		w_secure_zero(raw, cap + 1);
		free(raw);
	}
}

int worker_vault_get(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user) {
	if (!ctx || !key || !key[0] || ctx->minor_ver < 1) return -1;
	char params[160];
	snprintf(params, sizeof params, "{\"key\":\"%s\",\"encoding\":\"base64\"}", key);
	return call_start(ctx, finish_vault_get, "vault.get", params, key, 0, cb, user) ? 0 : -1;
}

static void finish_simple(struct worker_ctx *ctx, struct broker_call *c,
                          const char *res, const char *rend, int is_err) {
	(void)res; (void)rend;
	if (c->cb) c->cb(ctx, !is_err, c->key, NULL, 0, c->user);
}

int worker_vault_set_now(struct worker_ctx *ctx, const char *key, const void *data, size_t len,
                         worker_broker_cb cb, void *user) {
	if (!ctx || !key || !key[0] || ctx->minor_ver < 1) return -1;
	size_t b64cap = (len + 2) / 3 * 4 + 4;
	size_t pcap = b64cap + 128;
	char *b64 = malloc(b64cap);
	char *params = malloc(pcap);
	if (!b64 || !params) {
		free(b64);
		free(params);
		return -1;
	}
	w_b64_encode(b64, (const unsigned char *)data, len);
	snprintf(params, pcap, "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", key, b64);
	w_secure_zero(b64, b64cap);
	free(b64);
	struct broker_call *c = call_start(ctx, finish_simple, "vault.set", params, key, 0, cb, user);
	w_secure_zero(params, pcap);
	free(params);
	return c ? 0 : -1;
}

/* One try, like worker_vault_set_now(); worker_vault_delete() queues and retries. */
int worker_vault_delete_now(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user) {
	if (!ctx || !key || !key[0] || ctx->minor_ver < 1) return -1;
	char params[160];
	snprintf(params, sizeof params, "{\"key\":\"%s\"}", key);
	return call_start(ctx, finish_simple, "vault.delete", params, key, 0, cb, user) ? 0 : -1;
}

static void vwrite_finish(struct worker_ctx *ctx, unsigned seq, int ok,
                          const char *key, worker_broker_cb cb, void *user) {
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (ctx->vwrites[i].used && ctx->vwrites[i].seq == seq) {
			if (ctx->vwrites[i].data) {
				w_secure_zero(ctx->vwrites[i].data, ctx->vwrites[i].len);
				free(ctx->vwrites[i].data);
			}
			memset(&ctx->vwrites[i], 0, sizeof ctx->vwrites[i]);
			break;
		}
	}
	if (cb) cb(ctx, ok, key, NULL, 0, user);
}

static void kick_vwrites(struct worker_ctx *ctx);

static void finish_vwrite(struct worker_ctx *ctx, struct broker_call *c,
                          const char *res, const char *rend, int is_err) {
	(void)res; (void)rend;
	ctx->write_inflight = 0;
	if (is_err) {
		if (c->sent && w_now_ms() - c->sent < CALL_TIMEOUT_MS && ++ctx->write_tries < 3) {
			ctx->write_retry_at = w_now_ms() + 2000;
			return;
		}
		ctx->write_tries = 0;
		vwrite_finish(ctx, c->seq, 0, c->key, c->cb, c->user);
	} else {
		ctx->write_tries = 0;
		vwrite_finish(ctx, c->seq, 1, c->key, c->cb, c->user);
	}
	kick_vwrites(ctx);
}

static void kick_vwrites(struct worker_ctx *ctx) {
	if (ctx->write_inflight || ctx->minor_ver < 1 || w_now_ms() < ctx->write_retry_at) return;
	struct vwrite_item *w = NULL;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (!ctx->vwrites[i].used) continue;
		if (!w || ctx->vwrites[i].seq < w->seq) w = &ctx->vwrites[i];
	}
	if (!w) return;
	if (w->del) {
		char params[160];
		snprintf(params, sizeof params, "{\"key\":\"%s\"}", w->key);
		if (!call_start(ctx, finish_vwrite, "vault.delete", params, w->key, w->seq, w->cb, w->user)) {
			ctx->write_retry_at = w_now_ms() + 500;
			return;
		}
		ctx->write_inflight = 1;
		return;
	}
	size_t b64cap = (w->len + 2) / 3 * 4 + 4;
	size_t pcap = b64cap + 128;
	char *b64 = malloc(b64cap);
	char *params = malloc(pcap);
	if (!b64 || !params) {
		free(b64);
		free(params);
		ctx->write_retry_at = w_now_ms() + 500;
		return;
	}
	w_b64_encode(b64, w->data ? w->data : (const unsigned char *)"", w->len);
	snprintf(params, pcap, "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", w->key, b64);
	w_secure_zero(b64, b64cap);
	free(b64);
	struct broker_call *c = call_start(ctx, finish_vwrite, "vault.set", params, w->key, w->seq, w->cb, w->user);
	w_secure_zero(params, pcap);
	free(params);
	if (!c) {
		ctx->write_retry_at = w_now_ms() + 500;
		return;
	}
	ctx->write_inflight = 1;
}

unsigned worker_vault_set(struct worker_ctx *ctx, const char *key, const void *data, size_t len,
                          worker_broker_cb cb, void *user) {
	if (!ctx || !key || !key[0]) return 0;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (ctx->vwrites[i].used) continue;
		unsigned seq = ++ctx->write_seq;
		if (!seq) seq = ++ctx->write_seq;
		struct vwrite_item *w = &ctx->vwrites[i];
		memset(w, 0, sizeof *w);
		w->used = 1;
		snprintf(w->key, sizeof w->key, "%s", key);
		w->data = malloc(len ? len : 1);
		if (!w->data) {
			memset(w, 0, sizeof *w);
			return 0;
		}
		if (len) memcpy(w->data, data, len);
		w->len = len;
		w->del = 0;
		w->seq = seq;
		w->cb = cb;
		w->user = user;
		kick_vwrites(ctx);
		return seq;
	}
	return 0;
}

unsigned worker_vault_delete(struct worker_ctx *ctx, const char *key, worker_broker_cb cb, void *user) {
	if (!ctx || !key || !key[0]) return 0;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (ctx->vwrites[i].used) continue;
		unsigned seq = ++ctx->write_seq;
		if (!seq) seq = ++ctx->write_seq;
		struct vwrite_item *w = &ctx->vwrites[i];
		memset(w, 0, sizeof *w);
		w->used = 1;
		snprintf(w->key, sizeof w->key, "%s", key);
		w->del = 1;
		w->seq = seq;
		w->cb = cb;
		w->user = user;
		kick_vwrites(ctx);
		return seq;
	}
	return 0;
}

int worker_wol(struct worker_ctx *ctx, const char *mac, const char *ip_hint,
               worker_broker_cb cb, void *user) {
	(void)ip_hint;
	if (!ctx) return -1;
	char norm[18];
	if (w_normalize_mac(mac, norm) < 0 || !norm[0]) return -1;
	char params[64];
	snprintf(params, sizeof params, "{\"mac\":\"%s\"}", norm);
	return call_start(ctx, finish_simple, "system.wol", params, norm, 0, cb, user) ? 0 : -1;
}

static void finish_arp(struct worker_ctx *ctx, struct broker_call *c,
                       const char *res, const char *rend, int is_err) {
	if (is_err) {
		if (c->cb) c->cb(ctx, 0, c->key, NULL, 0, c->user);
		return;
	}
	int found = 0;
	char mac[32] = "", norm[18] = "";
	wjson_bool(res, rend, "found", &found);
	if (found && wjson_str(res, rend, "mac", mac, sizeof mac) == 0 &&
	    w_normalize_mac(mac, norm) == 0 && norm[0]) {
		if (c->cb) c->cb(ctx, 1, c->key, norm, strlen(norm), c->user);
	} else {
		if (c->cb) c->cb(ctx, 0, c->key, NULL, 0, c->user);
	}
}

int worker_arp_lookup(struct worker_ctx *ctx, const char *ip, worker_broker_cb cb, void *user) {
	if (!ctx || !w_valid_ipv4(ip)) return -1;
	char params[64];
	snprintf(params, sizeof params, "{\"ip\":\"%s\"}", ip);
	return call_start(ctx, finish_arp, "system.arp", params, ip, 0, cb, user) ? 0 : -1;
}

static void handle_call_reply(struct worker_ctx *ctx, struct broker_call *c, const char *msg, size_t len) {
	const char *end = msg + len;
	const char *rend = NULL, *res = wjson_find(msg, end, "result", &rend);
	struct broker_call copy = *c;
	memset(c, 0, sizeof *c);
	if (copy.finish) copy.finish(ctx, &copy, res, rend, res == NULL);
}

static void calls_expire(struct worker_ctx *ctx, int64_t now) {
	for (int i = 0; i < CALL_SLOTS; i++) {
		struct broker_call *c = &ctx->calls[i];
		if (!c->active || now - c->sent < CALL_TIMEOUT_MS) continue;
		struct broker_call copy = *c;
		copy.sent = 0; /* mark expired so vwrite doesn't retry */
		memset(c, 0, sizeof *c);
		if (copy.finish) copy.finish(ctx, &copy, NULL, NULL, 1);
	}
}

static struct state_slot *find_state_slot(struct worker_ctx *ctx, const char *device_id, int create) {
	struct state_slot *free_slot = NULL;
	for (int i = 0; i < STATE_SLOTS; i++) {
		if (ctx->states[i].used && !strcmp(ctx->states[i].id, device_id)) return &ctx->states[i];
		if (!ctx->states[i].used && !free_slot) free_slot = &ctx->states[i];
	}
	if (create && free_slot) {
		memset(free_slot, 0, sizeof *free_slot);
		free_slot->used = 1;
		free_slot->dirty = 1;
		snprintf(free_slot->id, sizeof free_slot->id, "%s", device_id);
		return free_slot;
	}
	return NULL;
}

void worker_state_dirty(struct worker_ctx *ctx, const char *device_id) {
	if (!ctx || !device_id || !device_id[0]) return;
	struct state_slot *s = find_state_slot(ctx, device_id, 1);
	if (s) s->dirty = 1;
}

void worker_state_forget(struct worker_ctx *ctx, const char *device_id) {
	if (!ctx || !device_id || !device_id[0]) return;
	struct state_slot *s = find_state_slot(ctx, device_id, 0);
	if (s) memset(s, 0, sizeof *s);
}

void worker_emit_state_changed(struct worker_ctx *ctx, const char *device_id, const char *state_json) {
	if (!ctx || !device_id || !device_id[0] || !state_json) return;
	if (!ctx->ready_sent || ctx->minor_ver < 1) return;
	struct state_slot *s = find_state_slot(ctx, device_id, 1);
	if (!s) return;
	int64_t now = w_now_ms();
	if (now - s->last_event < EVENT_MIN_MS) return;
	char buf[768];
	int n = snprintf(buf, sizeof buf, "{\"event\":\"state.changed\",\"params\":%s}", state_json);
	if (n <= 0 || (size_t)n >= sizeof buf) return;
	if (!s->dirty && now - s->last_event < EVENT_BEAT_MS && !strcmp(buf, s->last_snap)) return;
	if (ipc_queue(ctx, buf, (size_t)n) == 0) {
		s->last_event = now;
		s->dirty = 0;
		snprintf(s->last_snap, sizeof s->last_snap, "%s", buf);
	}
}

void worker_emit_state_changed_now(struct worker_ctx *ctx, const char *state_json) {
	if (!ctx || !state_json) return;
	size_t slen = strlen(state_json);
	size_t cap = slen + 64;
	if (cap > WORKER_FRAME_MAX) return;
	char *buf = malloc(cap);
	if (!buf) return;
	int n = snprintf(buf, cap, "{\"event\":\"state.changed\",\"params\":%s}", state_json);
	if (n > 0 && (size_t)n < cap) ipc_queue(ctx, buf, (size_t)n);
	free(buf);
}

/* Any event by name, sent as it is: pacing is the caller's. -1 when it was not queued. */
int worker_emit_event(struct worker_ctx *ctx, const char *event, const char *params_json) {
	if (!ctx || !event || !params_json) return -1;
	size_t cap = strlen(event) + strlen(params_json) + 32;
	char *buf = malloc(cap);
	if (!buf) return -1;
	int n = snprintf(buf, cap, "{\"event\":\"%s\",\"params\":%s}", event, params_json);
	int rc = (n > 0 && (size_t)n < cap) ? ipc_queue(ctx, buf, (size_t)n) : -1;
	free(buf);
	return rc;
}

static void handle_hello(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	int major = 0, max_minor = 0;
	wjson_int(params, pend, "major", &major);
	wjson_int(params, pend, "maxMinor", &max_minor);
	if (major != 1) {
		worker_reply_err(ctx, id_raw, "unsupported", "Protocol major 1 only.");
		return;
	}
#if WORKER_PROTOCOL_MINOR > 1
	/* A manifest that uses a later minor requires it: there is no older one to fall back to. */
	int min_minor = 0;
	wjson_int(params, pend, "minMinor", &min_minor);
	if (min_minor > WORKER_PROTOCOL_MINOR || max_minor < WORKER_PROTOCOL_MINOR) {
		worker_reply_err(ctx, id_raw, "unsupported", "Protocol minor not supported.");
		return;
	}
	ctx->minor_ver = WORKER_PROTOCOL_MINOR;
#else
	ctx->minor_ver = max_minor >= 1 ? 1 : 0;
#endif
	if (ctx->minor_ver >= 1) {
		wjson_str(params, pend, "entropy", ctx->entropy_hex, sizeof ctx->entropy_hex);
		if (ctx->prng_ready && ctx->entropy_hex[0]) {
			w_prng_seed_hex(&ctx->prng, ctx->entropy_hex);
			w_secure_zero(ctx->entropy_hex, sizeof ctx->entropy_hex);
		}
	}
	char res[48];
	snprintf(res, sizeof res, "{\"major\":1,\"minor\":%d}", ctx->minor_ver);
	worker_reply_ok(ctx, id_raw, res);
	if (ctx->ops && ctx->ops->on_hello) {
		ctx->ops->on_hello(ctx, params, (size_t)(pend - params));
	}
}

static void flush_health_waiter(struct worker_ctx *ctx, int64_t now) {
	if (ctx->health_wait_id[0] && (ctx->ready || now >= ctx->health_wait_until)) {
		worker_reply_ok(ctx, ctx->health_wait_id,
		                ctx->ready ? "{\"ready\":true}" : "{\"ready\":false}");
		if (ctx->ready) ctx->ready_sent = 1;
		ctx->health_wait_id[0] = 0;
	}
}

static void handle_request(struct worker_ctx *ctx, const char *id_raw, const char *method,
                           const char *msg, const char *end) {
	const char *pend = NULL;
	const char *params = wjson_find(msg, end, "params", &pend);
	if (!params) {
		params = "{}";
		pend = params + 2;
	}

	if (!strcmp(method, "hello")) {
		handle_hello(ctx, id_raw, params, pend);
		return;
	}
	if (ctx->minor_ver < 0) {
		worker_reply_err(ctx, id_raw, "unsupported", "hello must come first.");
		return;
	}
	if (!strcmp(method, "health")) {
		if (ctx->ready) {
			worker_reply_ok(ctx, id_raw, "{\"ready\":true}");
			ctx->ready_sent = 1;
		} else if (!ctx->health_wait_id[0]) {
			snprintf(ctx->health_wait_id, sizeof ctx->health_wait_id, "%s", id_raw);
			ctx->health_wait_until = w_now_ms() + HEALTH_HOLD_MS;
		} else {
			worker_reply_ok(ctx, id_raw, "{\"ready\":false}");
		}
		return;
	}
	if (!strcmp(method, "stop")) {
		worker_reply_ok(ctx, id_raw, "{}");
		worker_request_stop(ctx);
		return;
	}
	if (!strcmp(method, "send") && ctx->ops && ctx->ops->on_cmd) {
		char dev[32] = "", cmd_id[220] = "", phase[16] = "fire";
		if (wjson_param_str(params, pend, "deviceId", dev, sizeof dev) < 0 || !dev[0]) {
			if (wjson_param_str(params, pend, "id", dev, sizeof dev) < 0 || !dev[0])
				wjson_param_str(params, pend, "device", dev, sizeof dev);
		}
		wjson_str(params, pend, "commandId", cmd_id, sizeof cmd_id);
		if (!cmd_id[0]) wjson_param_str(params, pend, "command", cmd_id, sizeof cmd_id);
		wjson_str(params, pend, "phase", phase, sizeof phase);
		struct worker_cmd cmd = {
			.device_id = dev,
			.command_id = cmd_id,
			.phase = phase,
			.params_json = params,
			.params_len = (size_t)(pend - params),
		};
		if (ctx->ops->on_cmd(ctx, id_raw, &cmd) == 0) return;
	}
	if (ctx->ops && ctx->ops->on_rpc) {
		if (ctx->ops->on_rpc(ctx, id_raw, method, params, (size_t)(pend - params)) == 0) return;
	}
	worker_reply_err(ctx, id_raw, "unsupported", "Unknown method.");
}

static void handle_frame(struct worker_ctx *ctx, const char *msg, size_t len) {
	const char *end = msg + len;
	char method[40] = "", id_raw[24] = "";
	const char *ve = NULL, *iv = wjson_find(msg, end, "id", &ve);
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
		for (const char *p = id_raw; *p; p++) {
			if (*p < '0' || *p > '9') { id_raw[0] = 0; break; }
		}
	}
	if (wjson_str(msg, end, "method", method, sizeof method) == 0 && id_raw[0]) {
		handle_request(ctx, id_raw, method, msg, end);
		return;
	}
	if (id_raw[0]) {
		unsigned long id = strtoul(id_raw, NULL, 10);
		for (int i = 0; i < CALL_SLOTS; i++) {
			if (ctx->calls[i].active && ctx->calls[i].id == id) {
				handle_call_reply(ctx, &ctx->calls[i], msg, len);
				return;
			}
		}
	}
}

static int ipc_read(struct worker_ctx *ctx) {
	for (int guard = 0; guard < 64; guard++) {
		ssize_t r = recv(IPC_FD, ctx->in_buf + ctx->in_n, sizeof ctx->in_buf - ctx->in_n, 0);
		if (r > 0) ctx->in_n += (size_t)r;
		else if (r == 0) return 0;
		else if (errno == EINTR) continue;
		else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
		else return 0;
		while (ctx->in_n >= 4) {
			uint32_t flen = w_be32(ctx->in_buf);
			if (flen == 0 || flen > WORKER_FRAME_MAX) return 0;
			if (ctx->in_n < 4 + (size_t)flen) break;
			char *msg = malloc((size_t)flen + 1);
			if (msg) {
				memcpy(msg, ctx->in_buf + 4, flen);
				msg[flen] = 0;
				handle_frame(ctx, msg, flen);
				w_secure_zero(msg, flen);
				free(msg);
			}
			memmove(ctx->in_buf, ctx->in_buf + 4 + flen, ctx->in_n - 4 - flen);
			ctx->in_n -= 4 + flen;
		}
	}
	return 1;
}

int worker_watch_fd(struct worker_ctx *ctx, int fd, short events, worker_io_cb cb, void *user) {
	if (!ctx || fd < 0) return -1;
	for (int i = 0; i < WATCH_SLOTS; i++) {
		if (ctx->watches[i].used && ctx->watches[i].fd == fd) {
			ctx->watches[i].events = events;
			ctx->watches[i].cb = cb;
			ctx->watches[i].user = user;
			return 0;
		}
	}
	for (int i = 0; i < WATCH_SLOTS; i++) {
		if (!ctx->watches[i].used) {
			ctx->watches[i].used = 1;
			ctx->watches[i].fd = fd;
			ctx->watches[i].events = events;
			ctx->watches[i].cb = cb;
			ctx->watches[i].user = user;
			return 0;
		}
	}
	return -1;
}

void worker_unwatch_fd(struct worker_ctx *ctx, int fd) {
	if (!ctx || fd < 0) return;
	for (int i = 0; i < WATCH_SLOTS; i++) {
		if (ctx->watches[i].used && ctx->watches[i].fd == fd) {
			memset(&ctx->watches[i], 0, sizeof ctx->watches[i]);
			return;
		}
	}
}

void *worker_user(struct worker_ctx *ctx) { return ctx ? ctx->user : NULL; }

struct w_prng *worker_prng(struct worker_ctx *ctx) {
	if (!ctx) return NULL;
	if (!ctx->prng_ready) {
		w_prng_init(&ctx->prng);
		if (ctx->entropy_hex[0]) {
			w_prng_seed_hex(&ctx->prng, ctx->entropy_hex);
			w_secure_zero(ctx->entropy_hex, sizeof ctx->entropy_hex);
		}
		ctx->prng_ready = 1;
	}
	return &ctx->prng;
}

int worker_minor(struct worker_ctx *ctx) { return ctx ? ctx->minor_ver : -1; }
void worker_set_ready(struct worker_ctx *ctx, int ready) { if (ctx) ctx->ready = ready ? 1 : 0; }
int worker_is_ready(const struct worker_ctx *ctx) { return ctx ? ctx->ready : 0; }
int worker_ready_sent(const struct worker_ctx *ctx) { return ctx ? ctx->ready_sent : 0; }

void worker_request_stop(struct worker_ctx *ctx) {
	if (!ctx) return;
	ctx->stopping = 1;
	if (!ctx->shutdown_called && ctx->ops && ctx->ops->on_shutdown) {
		ctx->shutdown_called = 1;
		ctx->ops->on_shutdown(ctx);
	}
}

static int g_verbose;

void worker_set_verbose(int verbose) { g_verbose = verbose ? 1 : 0; }
int worker_verbose(void) { return g_verbose; }

static void ctx_init(struct worker_ctx *ctx, const struct worker_ops *ops, void *user) {
	memset(ctx, 0, sizeof *ctx);
	ctx->ops = ops;
	ctx->user = user;
	ctx->ipc_alive = 1;
	ctx->minor_ver = -1;
	ctx->next_call_id = 1000000UL;
}

int worker_run(int argc, char **argv, const struct worker_ops *ops, void *user) {
	(void)argc;
	(void)argv;
	struct worker_ctx *ctx = malloc(sizeof *ctx);
	if (!ctx) return 1;
	ctx_init(ctx, ops, user);

	signal(SIGPIPE, SIG_IGN);
	fcntl(IPC_FD, F_SETFL, fcntl(IPC_FD, F_GETFL, 0) | O_NONBLOCK);

	int64_t stop_at = 0;
	int poll_ms = (ops && ops->poll_ms > 0) ? ops->poll_ms : DEFAULT_POLL_MS;

	while (ctx->ipc_alive) {
		int64_t now = w_now_ms();
		if (ops && ops->on_tick) ops->on_tick(ctx, (uint64_t)now);
		kick_vwrites(ctx);
		flush_health_waiter(ctx, now);
		calls_expire(ctx, now);
		ipc_flush(ctx);

		if (ctx->stopping) {
			if (!stop_at) stop_at = now + 100;
			if (ctx->out_off == ctx->out_n || now >= stop_at) break;
		}

		struct pollfd pfds[1 + WATCH_SLOTS];
		int watch_idx[WATCH_SLOTS];
		int nfds = 1;

		pfds[0].fd = IPC_FD;
		pfds[0].events = POLLIN | (ctx->out_off < ctx->out_n ? POLLOUT : 0);
		pfds[0].revents = 0;

		for (int i = 0; i < WATCH_SLOTS; i++) {
			watch_idx[i] = -1;
			if (!ctx->watches[i].used || ctx->watches[i].fd < 0 || !ctx->watches[i].events) continue;
			watch_idx[i] = nfds;
			pfds[nfds].fd = ctx->watches[i].fd;
			pfds[nfds].events = ctx->watches[i].events;
			pfds[nfds].revents = 0;
			nfds++;
		}

		int pr = poll(pfds, (nfds_t)nfds, poll_ms);
		if (pr < 0) {
			if (errno == EINTR) continue;
			break;
		}

		if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (!ipc_read(ctx)) break;
		}
		if (pfds[0].revents & POLLOUT) ipc_flush(ctx);

		for (int i = 0; i < WATCH_SLOTS; i++) {
			int idx = watch_idx[i];
			if (idx < 0 || !pfds[idx].revents) continue;
			if (!ctx->watches[i].used || !ctx->watches[i].cb) continue;
			int wfd = ctx->watches[i].fd;
			worker_io_cb cb = ctx->watches[i].cb;
			void *wuser = ctx->watches[i].user;
			cb(ctx, wfd, pfds[idx].revents, wuser);
		}
	}

	ipc_flush(ctx);
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (ctx->vwrites[i].used && ctx->vwrites[i].data) {
			w_secure_zero(ctx->vwrites[i].data, ctx->vwrites[i].len);
			free(ctx->vwrites[i].data);
		}
	}
	w_secure_zero(ctx, sizeof *ctx);
	free(ctx);
	return 0;
}

/* ---- Test helpers ---- */

struct worker_ctx *worker_test_ctx_new(void) {
	struct worker_ctx *ctx = malloc(sizeof *ctx);
	if (ctx) ctx_init(ctx, NULL, NULL);
	return ctx;
}

void worker_test_ctx_free(struct worker_ctx *ctx) {
	if (!ctx) return;
	w_secure_zero(ctx, sizeof *ctx);
	free(ctx);
}

void worker_test_set_state(struct worker_ctx *ctx, int minor, int ready_sent) {
	if (!ctx) return;
	ctx->minor_ver = minor;
	ctx->ready_sent = ready_sent;
}

void worker_test_clear_out(struct worker_ctx *ctx) {
	if (!ctx) return;
	ctx->out_n = ctx->out_off = 0;
	memset(ctx->calls, 0, sizeof ctx->calls);
}

int worker_test_queued_count(const struct worker_ctx *ctx) {
	if (!ctx) return 0;
	int n = 0;
	size_t off = ctx->out_off;
	while (off + 4 <= ctx->out_n) {
		uint32_t len = w_be32(ctx->out_buf + off);
		off += 4 + len;
		n++;
	}
	return n;
}

int worker_test_queued_contains(const struct worker_ctx *ctx, const char *needle) {
	if (!ctx || !needle) return 0;
	size_t off = ctx->out_off;
	while (off + 4 <= ctx->out_n) {
		uint32_t len = w_be32(ctx->out_buf + off);
		char *frame = malloc(len + 1);
		if (!frame) return 0;
		memcpy(frame, ctx->out_buf + off + 4, len);
		frame[len] = 0;
		int hit = strstr(frame, needle) != NULL;
		free(frame);
		if (hit) return 1;
		off += 4 + len;
	}
	return 0;
}
