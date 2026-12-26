/*
 * appletv_worker — Apple TV network remote for Melodious, as a device
 * plugin worker (package com.melodious.appletv, v1.1 contract). The shared
 * SDK (plugins/sdk/) runs the hub socket, the poll loop and the vault calls.
 *
 * Route (owner decision D29): AirPlay-first. One persistent HAP AirPlay
 * pairing gives an MRP-over-AirPlay tunnel: control (RTSP over HAP-session
 * framing on TCP 7000), event channel, and the MRP data channel (stream
 * type 130). No Companion, no app launch in v1.
 *
 * Written in house from protocol facts: RFC 5054 SRP-6a on BearSSL's
 * internal i31 arithmetic, RFC 8032 Ed25519 via Monocypher, HAP TLV8 and
 * block framing, a binary-plist subset, RTSP, and a generic protobuf wire
 * codec. pyatv's documentation, .proto field numbers and observed
 * behaviour were read as facts only; no pyatv code is used.
 *
 * Credentials (ltpk, ltsk, atv_id, client_id) live in the plugin vault and
 * are never logged or returned. The hub's hello entropy seeds the PRNG.
 *
 * Build the package with Official Zig 0.16.0 and BearSSL 0.6, naming the
 * sources in this order:
 *
 *   OFFICIAL_ZIG=/path/to/zig BEARSSL_DIR=/path/to/bearssl-0.6 \
 *     sh tools/plugins/build_plugin.sh com.melodious.appletv \
 *     payload/source/appletv_worker.c --bearssl OUT.mpk \
 *     payload/source/appletv/appletv_proto.c \
 *     payload/source/appletv/appletv_crypto.c \
 *     payload/source/appletv/appletv_srp.c \
 *     payload/source/appletv/appletv_airplay.c \
 *     payload/source/appletv/appletv_mrp.c \
 *     third_party/monocypher/monocypher.c \
 *     third_party/monocypher/monocypher-ed25519.c
 *
 * Experimental. MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "bearssl.h"
#include "appletv/appletv_proto.h"
#include "appletv/appletv_airplay.h"
#include "appletv/appletv_mrp.h"
#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_util.h"

#define VERSION "1.0.0"
#define MAX_DEVS 8
#define DEV_ID_MAX 24
#define HOST_MAX 40
#define NAME_MAX 80
#define MSG_MAX 192

#define CONTROL_PORT 7000
#define PAIR_TIMEOUT_MS 15000
#define PAIR_SLICE_MS 25 /* math per tick, so health replies keep flowing */
#define PIN_WAIT_MS 300000
#define CONNECT_TIMEOUT_MS 4000
#define RTSP_TIMEOUT_MS 5000
#define MRP_STEP_TIMEOUT_MS 6000
#define FEEDBACK_MS 2000
#define MRP_PING_MS 25000
#define MRP_PING_TIMEOUT_MS 5000
#define MRP_SILENT_MS 12000
#define RECONNECT_MS 3000
#define EVENT_EMIT_MS 5000

#define VAULT_KEY "atv.tsv"
#define VAULT_TIMEOUT_MS 4000 /* how long the SDK waits for the hub */
#define VAULT_RETRY_MS 2000 /* backoff after a fast error or bad data */

#define CONTROL_SALT "Control-Salt"
#define CONTROL_OUT_INFO "Control-Write-Encryption-Key"
#define CONTROL_IN_INFO "Control-Read-Encryption-Key"
#define EVENTS_SALT "Events-Salt"
#define EVENTS_OUT_INFO "Events-Read-Encryption-Key"
#define EVENTS_IN_INFO "Events-Write-Encryption-Key"
#define DATA_OUT_INFO "DataStream-Output-Encryption-Key"
#define DATA_IN_INFO "DataStream-Input-Encryption-Key"
#define VERIFY_TIMEOUT_MS 6000

static int opt_control_port = CONTROL_PORT;
static int opt_ping_ms = MRP_PING_MS;
static int opt_verbose;
static struct worker_ctx *g_ctx;
static int stopping;
static int vault_inflight;
static int store_known;
static long long vault_asked;

/* async pairing worker state (PIN flow is user-paced) */
enum pair_state { PAIR_IDLE, PAIR_STARTING, PAIR_PIN, PAIR_FINISHING, PAIR_PAIRED, PAIR_FAILED };
static struct {
	enum pair_state state;
	char host[HOST_MAX];
	char name[NAME_MAX];
	char error[MSG_MAX];
	char pin[16];
	char dev_id[DEV_ID_MAX];
	struct atv_pair pair;
	long long deadline;
	int has_pair;
	int saving;
} pair;

static void logmsg(const char *fmt, ...) {
	va_list ap;
	if (!opt_verbose) return;
	va_start(ap, fmt);
	fputs("appletv-worker: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}
#define DBG(...) logmsg(__VA_ARGS__)

#define now_ms() w_now_ms()

/* Any length up to cap. Returns the length, or -1. */
static int hex_decode(const char *hex, unsigned char *out, size_t cap) {
	size_t n = strlen(hex) / 2;
	return n <= cap && w_hex_decode(hex, out, n) == 0 ? (int)n : -1;
}
static void make_uuid(char out[40]) {
	unsigned char b[16];
	atv_random(b, sizeof b);
	snprintf(out, 40, "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
	    b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
	    b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

/* ---------------- JSON text ----------------
 * The SDK's own reader and writer put a space in place of control characters
 * and of \u escapes outside ASCII. A TV's name can hold both, so text goes
 * through these two. */
static void json_str(struct wbuf *s, const char *v) {
	wbuf_printf(s, "\"");
	for (; *v; v++) {
		unsigned char c = (unsigned char)*v;
		if (c == '"' || c == '\\') wbuf_printf(s, "\\%c", c);
		else if (c < 0x20) wbuf_printf(s, "\\u%04x", c);
		else wbuf_printf(s, "%c", c);
	}
	wbuf_printf(s, "\"");
}
static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
	size_t n = 0;
	if (cap == 0) return -1;
	out[0] = 0;
	p = wjson_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	while (p < end && *p != '"') {
		unsigned char c = (unsigned char)*p;
		if (c == '\\' && p + 1 < end) {
			p++;
			switch (*p) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'u': {
				unsigned cp = 0;
				int i, ok = 1;
				if (p + 4 >= end) return -1;
				for (i = 1; i <= 4; i++) {
					int h = w_hex_nibble((unsigned char)p[i]);
					if (h < 0) { ok = 0; break; }
					cp = cp * 16 + (unsigned)h;
				}
				if (!ok) return -1;
				p += 4;
				if (cp < 0x80) c = (unsigned char)cp;
				else if (cp < 0x800) {
					if (n + 2 >= cap) return -1;
					out[n++] = (char)(0xC0 | (cp >> 6));
					c = (unsigned char)(0x80 | (cp & 0x3F));
				} else {
					if (n + 3 >= cap) return -1;
					out[n++] = (char)(0xE0 | (cp >> 12));
					out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
					c = (unsigned char)(0x80 | (cp & 0x3F));
				}
				break;
			}
			default: c = (unsigned char)*p; break;
			}
			p++;
		} else p++;
		if (n + 1 >= cap) return -1;
		out[n++] = (char)c;
	}
	out[n] = 0;
	return 0;
}
static int j_obj_str(const char *obj, const char *end, const char *key,
    char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_find(obj, end, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}
static int p_str(const char *params, const char *pend, const char *key,
    char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_param_find(params, pend, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}
static int p_devid(const char *params, const char *pend, char *out, size_t cap) {
	if (p_str(params, pend, "deviceId", out, cap) == 0 && out[0]) return 0;
	return p_str(params, pend, "device", out, cap);
}

/* ---------------- socket helpers ---------------- */
static int fd_nonblock(int fd) {
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl < 0) return -1;
	return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}
static int net_connect(const char *host, int port) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in sa;
	int one = 1;
	if (fd < 0) return -1;
	fd_nonblock(fd);
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((unsigned short)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) { close(fd); return -1; }
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	return fd;
}
static int net_connected(int fd) {
	int err = 0;
	socklen_t n = sizeof err;
	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n) < 0 || err) return -1;
	return 0;
}
static int net_flush(int fd, struct atv_buf *tx) {
	while (tx->len) {
		ssize_t n = send(fd, tx->data, tx->len, MSG_NOSIGNAL);
		if (n > 0) {
			memmove(tx->data, tx->data + n, tx->len - (size_t)n);
			tx->len -= (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
		return -1;
	}
	return 0;
}
static int net_read(int fd, struct atv_buf *rx, int *eof) {
	for (;;) {
		unsigned char tmp[8192];
		ssize_t n = recv(fd, tmp, sizeof tmp, 0);
		if (n > 0) { atv_buf_put(rx, tmp, (size_t)n); continue; }
		if (n == 0) { *eof = 1; return 0; }
		if (errno == EINTR) continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
		*eof = 1;
		return -1;
	}
}
static void net_close(int *fd) {
	if (*fd < 0) return;
	worker_unwatch_fd(g_ctx, *fd);
	close(*fd);
	*fd = -1;
}

/* ---------------- device store ---------------- */
struct dev {
	int used;
	char id[DEV_ID_MAX];
	char host[HOST_MAX];
	char name[NAME_MAX];
	int paired;
	struct atv_creds creds;
	char dacp[24];
	/* session */
	int fd_control, fd_event, fd_data;
	int connecting;
	int session_state;
	long long state_since;
	struct atv_verify verify;
	struct atv_rtsp rtsp;
	struct atv_buf erx, etx, drx, dtx, dplain;
	struct atv_hap_crypt ec, dc;
	int event_port, data_port;
	uint64_t data_seed;
	uint64_t data_seq;
	int event_system_info_seen;
	int mrp_stage;
	int logical_count;
	int playback_state;
	int power_known;
	char power[12];
	char app_bundle[128];
	char app_name[128];
	int app_from_client;
	int reachable;
	char error[MSG_MAX];
	long long last_inbound;
	long long last_feedback;
	long long last_ping;
	long long ping_sent;
	int ping_outstanding;
	int ping_failures;
	long long last_cmd;
	long long last_connect_try;
	long long backoff;
	long long last_emit;
	unsigned long connects;
	unsigned long keys_sent;
};
static struct dev devs[MAX_DEVS];
static unsigned cfg_revision = 1;

static struct dev *dev_by_id(const char *id) {
	int i;
	if (!id || !id[0]) return NULL;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && !strcmp(devs[i].id, id)) return &devs[i];
	return NULL;
}
static struct dev *dev_by_host(const char *host) {
	int i;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && !strcmp(devs[i].host, host)) return &devs[i];
	return NULL;
}
static int dev_count(void) {
	int i, n = 0;
	for (i = 0; i < MAX_DEVS; i++) if (devs[i].used) n++;
	return n;
}
static void dev_init(struct dev *d) {
	d->fd_control = d->fd_event = d->fd_data = -1;
	atv_verify_init(&d->verify);
	atv_rtsp_init(&d->rtsp);
	atv_buf_init(&d->erx); atv_buf_init(&d->etx);
	atv_buf_init(&d->drx); atv_buf_init(&d->dtx);
	atv_buf_init(&d->dplain);
	snprintf(d->power, sizeof d->power, "unknown");
}
static struct dev *dev_new(const char *host, const char *name) {
	struct dev *d = NULL;
	int i;
	for (i = 0; i < MAX_DEVS; i++) if (!devs[i].used) { d = &devs[i]; break; }
	if (!d) return NULL;
	memset(d, 0, sizeof *d);
	d->used = 1;
	dev_init(d);
	snprintf(d->id, sizeof d->id, "atv%08x", w_fnv1a(host));
	snprintf(d->host, sizeof d->host, "%s", host);
	snprintf(d->name, sizeof d->name, "%s",
	    name && *name ? name : "Apple TV");
	d->backoff = RECONNECT_MS;
	return d;
}
static void session_close(struct dev *d);

/* ---------------- replies ---------------- */
static void reply_result(const char *id_raw, const char *result_obj) {
	worker_reply_ok(g_ctx, id_raw, result_obj);
}
static void reply_error(const char *id_raw, const char *code, const char *message) {
	worker_reply_err(g_ctx, id_raw, code, message);
}

/* ---------------- vault ---------------- */
static void store_serialize(struct wbuf *s) {
	int i;
	wbuf_init(s, MAX_DEVS * 544); /* a line is 532 bytes at most */
	for (i = 0; i < MAX_DEVS; i++) {
		struct dev *d = &devs[i];
		char ltpk[65], ltsk[65], atv[129], client[129];
		if (!d->used || !d->paired) continue;
		w_hex_encode(ltpk, d->creds.ltpk, 32);
		w_hex_encode(ltsk, d->creds.ltsk_seed, 32);
		w_hex_encode(atv, d->creds.atv_id, d->creds.atv_id_len);
		w_hex_encode(client, d->creds.client_id, d->creds.client_id_len);
		wbuf_printf(s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", d->id, d->host,
		    d->name, ltpk, ltsk, atv, client);
	}
}
static int store_parse(const unsigned char *data, size_t len) {
	char *copy = (char *)malloc(len + 1);
	char *line, *save = NULL;
	int valid = 1;
	if (!copy) return -1;
	memcpy(copy, data, len); copy[len] = 0;
	line = strtok_r(copy, "\n", &save);
	while (line) {
		char *f[7];
		int n = 0;
		int al, cl;
		char *p, *ls = NULL;
		struct dev *d;
		p = strtok_r(line, "\t", &ls);
		while (p && n < 7) { f[n++] = p; p = strtok_r(NULL, "\t", &ls); }
		if (n < 7) { valid = 0; break; }
		d = dev_by_id(f[0]);
		if (!d) d = dev_new(f[1], f[2]);
		if (!d || hex_decode(f[3], d->creds.ltpk, 32) != 32 ||
		    hex_decode(f[4], d->creds.ltsk_seed, 32) != 32) {
			valid = 0;
			break;
		}
		al = hex_decode(f[5], d->creds.atv_id, sizeof d->creds.atv_id);
		cl = hex_decode(f[6], d->creds.client_id, sizeof d->creds.client_id);
		if (al <= 0 || cl <= 0) { valid = 0; break; }
		d->creds.atv_id_len = (size_t)al;
		d->creds.client_id_len = (size_t)cl;
		{
			unsigned char sk[64], pk[32], seed[32];
			memcpy(seed, d->creds.ltsk_seed, 32);
			atv_ed25519_key_pair(sk, pk, seed);
			atv_ed25519_expand_seed(d->creds.ltsk, d->creds.ltsk_seed, pk);
			w_secure_zero(sk, sizeof sk);
			w_secure_zero(seed, sizeof seed);
		}
		d->paired = 1;
		line = strtok_r(NULL, "\n", &save);
	}
	free(copy);
	return valid ? 0 : -1;
}
static void vault_save_all(void) {
	struct wbuf s;
	if (!store_known) return;
	store_serialize(&s);
	if (s.b) worker_vault_set_now(g_ctx, VAULT_KEY, s.b, s.n, NULL, NULL);
	wbuf_free(&s);
}
static void vault_load_start(void);
static void on_vault(struct worker_ctx *ctx, int ok, const char *key,
    const void *data, size_t len, void *user) {
	int i;
	(void)key; (void)user;
	vault_inflight = 0;
	/* Vault trouble must never turn into a health failure and a kill. */
	worker_set_ready(ctx, 1);
	/* A timeout retries now; fast errors back off in on_tick(). */
	if (!ok) {
		if (now_ms() - vault_asked >= VAULT_TIMEOUT_MS) vault_load_start();
		return;
	}
	/* Do not leave a partial store behind after a bad record or malloc. */
	if (data && store_parse(data, len) < 0) {
		w_secure_zero(devs, sizeof devs);
		return;
	}
	store_known = 1; /* data == NULL is the vault's genuine "not found". */
	/* reconnect stored devices */
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].paired) devs[i].last_connect_try = 0;
}
static void vault_load_start(void) {
	if (store_known || vault_inflight) return;
	vault_asked = now_ms();
	vault_inflight = worker_vault_get(g_ctx, VAULT_KEY, on_vault, NULL) == 0;
}

/* ---------------- state events ---------------- */
static void emit_state(struct dev *d, int force) {
	struct wbuf s;
	long long now = now_ms();
	if (!d->used) return;
	if (!force && now - d->last_emit < EVENT_EMIT_MS) return;
	d->last_emit = now;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"deviceId\":\"%s\"", d->id);
	wbuf_printf(&s, ",\"reachable\":%s,\"paired\":%s,\"connected\":%s",
	    d->reachable ? "true" : "false", d->paired ? "true" : "false",
	    d->session_state == 100 ? "true" : "false");
	wbuf_printf(&s, ",\"power\":\"%s\"", d->power);
	if (d->app_bundle[0]) {
		wbuf_printf(&s, ",\"app\":");
		json_str(&s, d->app_bundle);
	}
	if (d->app_name[0]) {
		wbuf_printf(&s, ",\"name\":");
		json_str(&s, d->app_name);
	}
	wbuf_printf(&s, ",\"host\":\"%s\",\"vendor\":\"Apple\"", d->host);
	wbuf_printf(&s, ",\"model\":\"Apple TV\",\"proto\":\"airplay-mrp\"");
	wbuf_printf(&s, ",\"keys_sent\":%lu,\"connects\":%lu", d->keys_sent, d->connects);
	wbuf_printf(&s, ",\"error\":");
	json_str(&s, d->error);
	wbuf_printf(&s, "}");
	if (!s.over && s.b) worker_emit_state_changed_now(g_ctx, s.b);
	wbuf_free(&s);
}

/* ---------------- MRP outbound ---------------- */
static int mrp_send(struct dev *d, struct atv_buf *framed_messages) {
	struct atv_buf payload, frame;
	/* The MRP connect sequence itself runs before SS_READY, so the only
	 * precondition is an open, keyed data channel. */
	if (d->fd_data < 0 || !d->dc.enabled) return -1;
	atv_buf_init(&payload);
	atv_buf_init(&frame);
	if (atv_mrp_bundle(&payload, framed_messages->data, framed_messages->len) < 0) {
		atv_buf_free(&payload); atv_buf_free(&frame); return -1;
	}
	atv_df_frame(&frame, "sync", "comm", d->data_seq++, payload.data, payload.len);
	atv_buf_free(&payload);
	/* encrypt on the data channel */
	{
		struct atv_buf enc;
		atv_buf_init(&enc);
		if (atv_hap_encrypt(&d->dc, &enc, frame.data, frame.len) < 0) {
			atv_buf_free(&enc); atv_buf_free(&frame); return -1;
		}
		atv_buf_put(&d->dtx, enc.data, enc.len);
		atv_buf_free(&enc);
	}
	atv_buf_free(&frame);
	return 0;
}
static int mrp_send_one(struct dev *d, void (*builder)(struct atv_buf *)) {
	struct atv_buf msg;
	int r;
	atv_buf_init(&msg);
	builder(&msg);
	r = mrp_send(d, &msg);
	atv_buf_free(&msg);
	return r;
}
static int mrp_send_hid_button(struct dev *d, unsigned page, unsigned usage,
    int down) {
	struct atv_buf msg;
	int r;
	atv_buf_init(&msg);
	atv_mrp_send_hid(&msg, page, usage, down);
	r = mrp_send(d, &msg);
	atv_buf_free(&msg);
	return r;
}

/* ---------------- session state machine ---------------- */
enum session_states {
	SS_IDLE = 0,
	SS_CONNECTING,       /* TCP connect to control */
	SS_VERIFY_M1,        /* M1 sent */
	SS_VERIFY_M3,        /* M3 sent */
	SS_RTSP_SETUP,       /* first SETUP (eventPort) sent */
	SS_EVENT_CONNECT,    /* connect event channel */
	SS_RECORD,           /* RECORD sent */
	SS_DATA_SETUP,       /* stream SETUP sent */
	SS_DATA_CONNECT,     /* connect data channel */
	SS_MRP_DEVICE_INFO,  /* DeviceInfo sent */
	SS_MRP_CONN_STATE,   /* SetConnectionState sent */
	SS_MRP_CONFIG,       /* ClientUpdatesConfig sent */
	SS_MRP_KEYBOARD,     /* GetKeyboardSession sent */
	SS_READY = 100
};

static void set_error(struct dev *d, const char *msg) {
	if (!msg) { d->error[0] = 0; return; }
	/* Callers pass d->error itself after a failed verify step; a
	 * self-snprintf is undefined and empties the string on musl. */
	if (msg == d->error) return;
	snprintf(d->error, sizeof d->error, "%s", msg);
}
static void session_teardown(struct dev *d, const char *why, int retry) {
	net_close(&d->fd_control);
	net_close(&d->fd_event);
	net_close(&d->fd_data);
	d->connecting = 0;
	d->session_state = SS_IDLE;
	d->mrp_stage = 0;
	d->ping_outstanding = 0;
	d->ping_failures = 0;
	d->event_system_info_seen = 0;
	atv_verify_init(&d->verify);
	atv_rtsp_init(&d->rtsp);
	atv_buf_free(&d->erx); atv_buf_init(&d->erx);
	atv_buf_free(&d->etx); atv_buf_init(&d->etx);
	atv_buf_free(&d->drx); atv_buf_init(&d->drx);
	atv_buf_free(&d->dtx); atv_buf_init(&d->dtx);
	atv_buf_free(&d->dplain); atv_buf_init(&d->dplain);
	memset(&d->ec, 0, sizeof d->ec);
	memset(&d->dc, 0, sizeof d->dc);
	d->reachable = 0;
	d->logical_count = 0;
	d->power_known = 0;
	snprintf(d->power, sizeof d->power, "unknown");
	if (why) {
		set_error(d, why);
		DBG("%s: %s", d->id, why);
	}
	if (retry) {
		d->last_connect_try = now_ms();
		d->backoff = d->backoff < 30000 ? d->backoff * 2 : 30000;
	} else {
		d->last_connect_try = 0;
	}
}

static void session_start(struct dev *d) {
	int fd;
	if (!d->paired) return;
	session_teardown(d, NULL, 0);
	fd = net_connect(d->host, opt_control_port);
	if (fd < 0) {
		set_error(d, "Could not reach the Apple TV. Is it on and on this network?");
		d->last_connect_try = now_ms();
		return;
	}
	d->fd_control = fd;
	d->connecting = 1;
	d->session_state = SS_CONNECTING;
	d->state_since = now_ms();
	d->connects++;
	set_error(d, NULL);
	DBG("%s: connecting to %s:%d", d->id, d->host, opt_control_port);
}


static int setup_remote_control(struct dev *d) {
	struct atv_plist p;
	uint32_t keys[12], vals[12], root;
	unsigned char *body = NULL;
	size_t body_len = 0;
	char uuid1[40], uuid2[40], uri[96];
	int cseq;
	make_uuid(uuid1);
	make_uuid(uuid2);
	atv_plist_init(&p);
	keys[0] = atv_plist_string(&p, "isRemoteControlOnly");
	vals[0] = atv_plist_bool(&p, 1);
	keys[1] = atv_plist_string(&p, "osName");
	vals[1] = atv_plist_string(&p, "iPhone OS");
	keys[2] = atv_plist_string(&p, "sourceVersion");
	vals[2] = atv_plist_string(&p, "550.10");
	keys[3] = atv_plist_string(&p, "timingProtocol");
	vals[3] = atv_plist_string(&p, "None");
	keys[4] = atv_plist_string(&p, "model");
	vals[4] = atv_plist_string(&p, "iPhone14,3");
	keys[5] = atv_plist_string(&p, "deviceID");
	vals[5] = atv_plist_string(&p, "AA:BB:CC:00:11:22");
	keys[6] = atv_plist_string(&p, "osVersion");
	vals[6] = atv_plist_string(&p, "17.5");
	keys[7] = atv_plist_string(&p, "osBuildVersion");
	vals[7] = atv_plist_string(&p, "21F79");
	keys[8] = atv_plist_string(&p, "macAddress");
	vals[8] = atv_plist_string(&p, "AA:BB:CC:00:11:22");
	keys[9] = atv_plist_string(&p, "sessionUUID");
	vals[9] = atv_plist_string(&p, uuid1);
	keys[10] = atv_plist_string(&p, "name");
	vals[10] = atv_plist_string(&p, "Melodious");
	root = atv_plist_dict(&p, keys, vals, 11);
	if (atv_plist_finish(&p, root, &body, &body_len) < 0) {
		atv_plist_free(&p);
		return -1;
	}
	snprintf(uri, sizeof uri, "rtsp://127.0.0.1/%s", uuid2);
	cseq = atv_rtsp_request(&d->rtsp, "SETUP", uri, d->dacp, 0x12345678,
	    "application/x-apple-binary-plist", body, body_len,
	    SS_RTSP_SETUP, RTSP_TIMEOUT_MS);
	atv_plist_free(&p);
	free(body);
	if (cseq < 0) return -1;
	d->session_state = SS_RTSP_SETUP;
	d->state_since = now_ms();
	return 0;
}

static int setup_data_channel(struct dev *d) {
	struct atv_plist p;
	uint32_t stream_keys[8], stream_vals[8], streams[1], root;
	char uuid1[40], uuid2[40], uri[96], salt[96];
	unsigned char out_key[32], in_key[32];
	unsigned char *body = NULL;
	size_t body_len = 0;
	int cseq;
	make_uuid(uuid1);
	make_uuid(uuid2);
	atv_random(&d->data_seed, sizeof d->data_seed);
	d->data_seed &= 0x7FFFFFFFFFFFFFFFULL;
	atv_plist_init(&p);
	stream_keys[0] = atv_plist_string(&p, "controlType");
	stream_vals[0] = atv_plist_int(&p, 2);
	stream_keys[1] = atv_plist_string(&p, "channelID");
	stream_vals[1] = atv_plist_string(&p, uuid1);
	stream_keys[2] = atv_plist_string(&p, "seed");
	stream_vals[2] = atv_plist_int(&p, d->data_seed);
	stream_keys[3] = atv_plist_string(&p, "clientUUID");
	stream_vals[3] = atv_plist_string(&p, uuid2);
	stream_keys[4] = atv_plist_string(&p, "type");
	stream_vals[4] = atv_plist_int(&p, 130);
	stream_keys[5] = atv_plist_string(&p, "wantsDedicatedSocket");
	stream_vals[5] = atv_plist_bool(&p, 1);
	stream_keys[6] = atv_plist_string(&p, "clientTypeUUID");
	stream_vals[6] = atv_plist_string(&p, "1910A70F-DBC0-4242-AF95-115DB30604E1");
	streams[0] = atv_plist_dict(&p, stream_keys, stream_vals, 7);
	{
		uint32_t keys[1], vals[1];
		keys[0] = atv_plist_string(&p, "streams");
		vals[0] = atv_plist_array(&p, streams, 1);
		root = atv_plist_dict(&p, keys, vals, 1);
	}
	if (atv_plist_finish(&p, root, &body, &body_len) < 0) {
		atv_plist_free(&p);
		return -1;
	}
	snprintf(salt, sizeof salt, "%s%llu", "DataStream-Salt",
	    (unsigned long long)d->data_seed);
	atv_verify_keys(&d->verify, salt, DATA_OUT_INFO, DATA_IN_INFO,
	    out_key, in_key);
	atv_hap_set_keys(&d->dc, out_key, in_key);
	snprintf(uri, sizeof uri, "rtsp://127.0.0.1/%s", d->rtsp.session);
	cseq = atv_rtsp_request(&d->rtsp, "SETUP", uri, d->dacp, 0x12345678,
	    "application/x-apple-binary-plist", body, body_len,
	    SS_DATA_SETUP, RTSP_TIMEOUT_MS);
	atv_plist_free(&p);
	free(body);
	if (cseq < 0) return -1;
	d->session_state = SS_DATA_SETUP;
	d->state_since = now_ms();
	return 0;
}

static int event_reply(struct dev *d, const unsigned char *req,
    size_t req_len, const struct atv_http_head *head) {
	struct atv_buf raw;
	char line[256];
	int n;
	atv_buf_init(&raw);
	n = snprintf(line, sizeof line, "RTSP/1.0 200 OK\r\n");
	atv_buf_put(&raw, line, (size_t)n);
	n = snprintf(line, sizeof line, "Content-Length: 0\r\nAudio-Latency: 0\r\n");
	atv_buf_put(&raw, line, (size_t)n);
	if (head->server[0]) {
		n = snprintf(line, sizeof line, "Server: %s\r\n", head->server);
		atv_buf_put(&raw, line, (size_t)n);
	}
	if (head->cseq >= 0) {
		n = snprintf(line, sizeof line, "CSeq: %d\r\n", head->cseq);
		atv_buf_put(&raw, line, (size_t)n);
	}
	atv_buf_put(&raw, "\r\n", 2);
	{
		struct atv_buf enc;
		atv_buf_init(&enc);
		atv_hap_encrypt(&d->ec, &enc, raw.data, raw.len);
		atv_buf_put(&d->etx, enc.data, enc.len);
		atv_buf_free(&enc);
	}
	atv_buf_free(&raw);
	(void)req; (void)req_len;
	return 0;
}

static int event_channel_feed(struct dev *d) {
	struct atv_buf plain;
	int r;
	atv_buf_init(&plain);
	/* Decrypt in place: a partial block stays in erx for the next feed. */
	r = atv_hap_decrypt(&d->ec, &d->erx, &plain);
	if (r < 0) { atv_buf_free(&plain); return -1; }
	/* The event channel carries RTSP requests (system-info updates); answer
	 * each with 200 OK. Ignore everything after a malformed request. */
	{
		const unsigned char *p = plain.data;
		size_t left = plain.len;
		while (left) {
			struct atv_http_head h;
			int pr = atv_http_parse_response(&h, p, left);
			/* atv_http_parse_response parses the status line generically and
			 * reports it in status; accept any request here. */
			if (pr <= 0) break;
			if (!h.has_content_length) h.content_length = 0;
			if (left < h.head_len + h.content_length) break;
			event_reply(d, p, h.head_len + h.content_length, &h);
			d->event_system_info_seen = 1;
			d->last_inbound = now_ms();
			p += h.head_len + h.content_length;
			left -= h.head_len + h.content_length;
		}
	}
	atv_buf_free(&plain);
	return 0;
}

static void process_mrp_message(struct dev *d, const unsigned char *msg,
    size_t len) {
	unsigned type = 0;
	char ident[40];
	struct atv_mrp_devinfo di;
	struct atv_mrp_state st;
	if (!atv_mrp_parse(msg, len, &type, ident, sizeof ident)) return;
	if (type == ATV_MRP_DEVICE_INFO || type == ATV_MRP_DEVICE_INFO_UPDATE) {
		if (atv_mrp_parse_devinfo(msg, len, &di)) {
			if (di.has_logical_device_count) {
				d->logical_count = di.logical_device_count;
				d->power_known = 1;
			}
			if (di.name[0] && d->name[0]) {
				/* Keep the user's name; only note the model. */
			}
			emit_state(d, 0);
		}
	} else if (type == ATV_MRP_SET_NOW_PLAYING_CLIENT ||
	    type == ATV_MRP_SET_NOW_PLAYING_PLAYER || type == ATV_MRP_SET_STATE) {
		/* Preserve the tvOS 27.2 fallback rule across messages: once a
		 * client message has named the app, playerPath must not replace it. */
		st.app_from_client = d->app_from_client;
		snprintf(st.app_bundle, sizeof st.app_bundle, "%s", d->app_bundle);
		snprintf(st.app_name, sizeof st.app_name, "%s", d->app_name);
		if (atv_mrp_parse_state(msg, len, &st)) {
			if (st.app_bundle[0]) {
				snprintf(d->app_bundle, sizeof d->app_bundle, "%s", st.app_bundle);
				if (st.app_name[0])
					snprintf(d->app_name, sizeof d->app_name, "%s", st.app_name);
				d->app_from_client = st.app_from_client;
			}
			if (st.has_playback_state) {
				d->playback_state = st.playback_state;
				/* Playing/paused is proof the TV is on, overriding a stale
				 * logicalDeviceCount=0 (HA #191332). */
				if (st.playback_state == 1 || st.playback_state == 2) {
					d->power_known = 1;
					d->logical_count = 1;
				}
			}
			emit_state(d, 0);
		}
	}
	/* power from logicalDeviceCount; playback evidence wins above. */
	if (d->power_known) {
		const char *pw = d->logical_count >= 1 ? "on" : "standby";
		if (strcmp(d->power, pw)) {
			snprintf(d->power, sizeof d->power, "%s", pw);
			emit_state(d, 1);
		}
	}
	d->last_inbound = now_ms();
}

static void data_channel_feed(struct dev *d) {
	int r;
	r = atv_hap_decrypt(&d->dc, &d->drx, &d->dplain);
	if (r < 0) {
		session_teardown(d, "The Apple TV's data channel failed.", 1);
		return;
	}
	/* dplain persists across calls: a frame split across decrypt batches
	 * simply stays buffered until the rest arrives. */
	while (d->dplain.len >= ATV_DF_HEADER) {
		const unsigned char *payload = NULL;
		size_t payload_len = 0, consumed = 0;
		uint64_t seq = 0;
		char type[5], command[5];
		int dr = atv_df_next(d->dplain.data, d->dplain.len, &consumed, &payload,
		    &payload_len, &seq, type, command);
		if (dr < 0) {
			session_teardown(d, "The Apple TV sent a malformed data frame.", 1);
			return;
		}
		if (dr == 0) break;
		/* sync is a request: answer rply (even for pings). */
		if (!strncmp(type, "sync", 4)) {
			struct atv_buf reply, enc;
			atv_buf_init(&reply);
			atv_df_frame(&reply, "rply", "\0\0\0\0", seq, NULL, 0);
			atv_buf_init(&enc);
			atv_hap_encrypt(&d->dc, &enc, reply.data, reply.len);
			atv_buf_put(&d->dtx, enc.data, enc.len);
			atv_buf_free(&enc);
			atv_buf_free(&reply);
		}
		if (payload_len) {
			const unsigned char *pb = NULL;
			size_t pb_len = 0;
			if (atv_mrp_unbundle(payload, payload_len, &pb, &pb_len)) {
				while (pb_len) {
					const unsigned char *p = pb;
					uint64_t mlen = 0;
					unsigned shift = 0;
					size_t used = 0;
					while (used < pb_len && (pb[used] & 0x80)) {
						mlen |= (uint64_t)(pb[used] & 0x7f) << shift;
						shift += 7; used++;
						if (shift > 63) break;
					}
					if (used >= pb_len) break;
					mlen |= (uint64_t)pb[used] << shift;
					used++;
					p = pb + used;
					if (mlen > pb_len - used) break;
					process_mrp_message(d, p, (size_t)mlen);
					pb = p + mlen;
					pb_len -= used + (size_t)mlen;
					d->ping_failures = 0;
					d->ping_outstanding = 0;
				}
			}
		}
		memmove(d->dplain.data, d->dplain.data + consumed,
		    d->dplain.len - consumed);
		d->dplain.len -= consumed;
	}
}

/* ---------------- session feed ---------------- */
static void handle_rtsp_response(struct dev *d) {
	struct atv_http_head head;
	const unsigned char *body = NULL;
	size_t body_len = 0;
	int r = atv_rtsp_response(&d->rtsp, &head, &body, &body_len);
	struct atv_plist_view v;
	struct atv_plist_obj obj;
	if (r < 0) {
		session_teardown(d, "The Apple TV sent a malformed session reply.", 1);
		return;
	}
	if (r == 0) return;
	if (head.status != 200) {
		session_teardown(d, "The Apple TV refused the session.", 1);
		return;
	}
	switch (d->session_state) {
	case SS_RTSP_SETUP:
		if (atv_plist_open(&v, body, body_len) == 0 &&
		    atv_plist_dict_get(&v, v.top, "eventPort", &obj) && obj.type == 0x1) {
			d->event_port = (int)obj.i;
			d->fd_event = net_connect(d->host, d->event_port);
			if (d->fd_event < 0) {
				session_teardown(d, "Could not open the Apple TV event channel.", 1);
				return;
			}
			{
				unsigned char ok[32], ik[32];
				atv_verify_keys(&d->verify, EVENTS_SALT,
				    EVENTS_OUT_INFO, EVENTS_IN_INFO, ok, ik);
				atv_hap_set_keys(&d->ec, ok, ik);
			}
			d->session_state = SS_RECORD;
			atv_rtsp_drop_response(&d->rtsp);
			d->rtsp.active_cseq = -1;
			/* RECORD immediately, then wait for event channel. */
			{
				char uri[96];
				snprintf(uri, sizeof uri, "rtsp://127.0.0.1/%s", d->rtsp.session);
				atv_rtsp_request(&d->rtsp, "RECORD", uri, d->dacp,
				    0x12345678, NULL, NULL, 0, SS_RECORD, RTSP_TIMEOUT_MS);
			}
		} else {
			session_teardown(d, "The Apple TV sent an invalid SETUP reply.", 1);
		}
		break;
	case SS_RECORD:
		d->session_state = SS_DATA_CONNECT;
		atv_rtsp_drop_response(&d->rtsp);
		d->rtsp.active_cseq = -1;
		if (setup_data_channel(d) < 0)
			session_teardown(d, "Could not set up the Apple TV data channel.", 1);
		break;
	case SS_DATA_SETUP:
		/* Locate streams[0].dataPort through the object graph. */
		{
			struct atv_plist_obj streams_obj, elem;
			uint64_t streams_ref = 0, elem_ref = 0;
			int ok = 0;
			if (atv_plist_open(&v, body, body_len) == 0 &&
			    atv_plist_dict_ref(&v, v.top, "streams", &streams_ref) &&
			    atv_plist_array_at(&v, streams_ref, 0, &elem) &&
			    atv_plist_obj_at(&v, streams_ref, &streams_obj) &&
			    streams_obj.type == 0xA) {
				uint64_t ref = 0;
				size_t k;
				for (k = 0; k < v.ref_size; k++)
					ref = (ref << 8) | streams_obj.p[k];
				elem_ref = ref;
				if (atv_plist_dict_get(&v, elem_ref, "dataPort", &elem) &&
				    elem.type == 0x1) {
					d->data_port = (int)elem.i;
					ok = 1;
				}
			}
			if (!ok) {
				session_teardown(d, "The Apple TV sent an invalid data SETUP reply.", 1);
				return;
			}
		}
		d->fd_data = net_connect(d->host, d->data_port);
		if (d->fd_data < 0) {
			session_teardown(d, "Could not open the Apple TV data channel.", 1);
			return;
		}
		d->data_seq = ((uint64_t)now_ms() << 16) & 0x1FFFFFFFFULL;
		d->session_state = SS_MRP_DEVICE_INFO;
		d->rtsp.active_cseq = -1;
		atv_rtsp_drop_response(&d->rtsp);
		break;
	default:
		break;
	}
}

static void handle_control_read(struct dev *d) {
	int eof = 0;
	int nr = net_read(d->fd_control, &d->verify.rx, &eof);
	if (nr < 0 && d->verify.rx.len == 0) {
		session_teardown(d, "The Apple TV closed the connection.", 1);
		return;
	}
	/* Process whatever arrived first (a 470 refusal followed by close must
	 * surface its plain error, not a generic disconnect). */
	if (d->verify.step < 3) {
		int vr = atv_verify_tick(&d->verify, &d->creds, d->error, sizeof d->error);
		if (vr < 0) {
			session_teardown(d, d->error, 1);
			return;
		}
		if (vr == 1) {
			unsigned char ok[32], ik[32];
			atv_verify_keys(&d->verify, CONTROL_SALT,
			    CONTROL_OUT_INFO, CONTROL_IN_INFO, ok, ik);
			atv_hap_set_keys(&d->rtsp.crypt, ok, ik);
			d->rtsp.rx.len = 0;
			/* Any bytes after M4? none expected; retain leftovers. */
			if (d->verify.rx.len) {
				atv_buf_put(&d->rtsp.rx, d->verify.rx.data, d->verify.rx.len);
				d->verify.rx.len = 0;
			}
			d->last_feedback = now_ms();
			if (setup_remote_control(d) < 0) {
				session_teardown(d, "Could not set up the Apple TV session.", 1);
				return;
			}
		}
	} else {
		/* Move newly read bytes into the RTSP ciphertext buffer. */
		atv_buf_put(&d->rtsp.rx, d->verify.rx.data, d->verify.rx.len);
		d->verify.rx.len = 0;
	}
	handle_rtsp_response(d);
	if (eof && d->fd_control >= 0) {
		session_teardown(d, "The Apple TV closed the connection.", 1);
	}
}

static void session_tick(struct dev *d, long long now) {
	if (d->fd_control >= 0 && d->connecting) {
		if (net_connected(d->fd_control) < 0) {
			session_teardown(d, "Could not reach the Apple TV. Is it on and on this network?", 1);
			return;
		}
		d->connecting = 0;
		if (atv_verify_start(&d->verify, &d->creds, d->error, sizeof d->error) < 0) {
			session_teardown(d, d->error, 1);
			return;
		}
		d->session_state = SS_VERIFY_M1;
		d->state_since = now;
	}
	if (d->fd_control >= 0 && d->verify.step == 1 && d->verify.tx.len) {
		if (net_flush(d->fd_control, &d->verify.tx) < 0) {
			session_teardown(d, "The Apple TV closed the connection.", 1);
			return;
		}
	}
	if (d->fd_control >= 0 && d->verify.step == 2 && d->verify.tx.len) {
		if (net_flush(d->fd_control, &d->verify.tx) < 0) {
			session_teardown(d, "The Apple TV closed the connection.", 1);
			return;
		}
	}
	if (d->session_state == SS_VERIFY_M1 && now - d->state_since > VERIFY_TIMEOUT_MS) {
		session_teardown(d, "The Apple TV did not answer the pairing check.", 1);
		return;
	}
	if (d->fd_control >= 0 && d->rtsp.tx.len) {
		if (net_flush(d->fd_control, &d->rtsp.tx) < 0) {
			session_teardown(d, "The Apple TV closed the connection.", 1);
			return;
		}
	}
	if (d->fd_event >= 0 && d->etx.len) {
		if (net_flush(d->fd_event, &d->etx) < 0) {
			session_teardown(d, "The Apple TV event channel failed.", 1);
			return;
		}
	}
	if (d->fd_data >= 0 && d->dtx.len) {
		if (net_flush(d->fd_data, &d->dtx) < 0) {
			session_teardown(d, "The Apple TV data channel failed.", 1);
			return;
		}
	}
	if (d->session_state >= SS_RTSP_SETUP && d->session_state < SS_READY &&
	    now - d->state_since > RTSP_TIMEOUT_MS) {
		session_teardown(d, "The Apple TV did not finish setting up the session.", 1);
		return;
	}
	if (d->session_state == SS_MRP_DEVICE_INFO) {
		struct atv_buf msg;
		char uid[40];
		atv_buf_init(&msg);
		make_uuid(uid);
		atv_mrp_device_info(&msg, "Melodious", uid);
		/* DeviceInfo must be the first message; step to conn-state. */
		if (mrp_send(d, &msg) == 0) {
			d->session_state = SS_MRP_CONN_STATE;
			d->state_since = now;
		}
		atv_buf_free(&msg);
	}
	if (d->session_state == SS_MRP_CONN_STATE) {
		if (mrp_send_one(d, atv_mrp_set_connection_state) == 0) {
			d->session_state = SS_MRP_CONFIG;
			d->state_since = now;
		}
	}
	if (d->session_state == SS_MRP_CONFIG) {
		if (mrp_send_one(d, atv_mrp_client_updates_config) == 0) {
			d->session_state = SS_MRP_KEYBOARD;
			d->state_since = now;
		}
	}
	if (d->session_state == SS_MRP_KEYBOARD) {
		if (mrp_send_one(d, atv_mrp_get_keyboard_session) == 0) {
			d->session_state = SS_READY;
			d->reachable = 1;
			d->last_inbound = now;
			d->last_feedback = now;
			d->last_ping = now;
			d->backoff = RECONNECT_MS;
			set_error(d, NULL);
			DBG("%s: MRP tunnel ready", d->id);
			emit_state(d, 1);
		}
	}
	if (d->session_state == SS_READY) {
		if (now - d->last_feedback >= FEEDBACK_MS) {
			struct atv_buf raw;
			struct atv_buf enc;
			d->last_feedback = now;
			atv_buf_init(&raw);
			atv_http_request(&raw, "POST", "/feedback", d->rtsp.cseq++, d->dacp,
			    0x12345678, NULL, NULL, NULL, 0);
			atv_buf_init(&enc);
			atv_hap_encrypt(&d->rtsp.crypt, &enc, raw.data, raw.len);
			atv_buf_put(&d->rtsp.tx, enc.data, enc.len);
			atv_buf_free(&enc);
			atv_buf_free(&raw);
		}
		/* MRP-level liveness (report §1.2): ping on the data channel; two
		 * failures, or a command timeout with no recent inbound, tears the
		 * session down and reruns the full connect sequence. */
		if (!d->ping_outstanding && now - d->last_ping >= opt_ping_ms) {
			if (mrp_send_one(d, atv_mrp_generic_ping) == 0) {
				d->last_ping = now;
				d->ping_sent = now;
				d->ping_outstanding = 1;
			}
		}
		if (d->ping_outstanding && now - d->ping_sent > MRP_PING_TIMEOUT_MS) {
			d->ping_outstanding = 0;
			d->ping_failures++;
			if (d->ping_failures >= 2) {
				session_teardown(d, "The Apple TV stopped answering. Reconnecting.", 1);
				return;
			}
			d->last_ping = 0;
		}
		if (d->last_cmd > d->last_inbound && now - d->last_cmd > MRP_STEP_TIMEOUT_MS &&
		    now - d->last_inbound > MRP_SILENT_MS) {
			session_teardown(d, "The Apple TV stopped answering. Reconnecting.", 1);
			return;
		}
	}
}

/* ---------------- commands ---------------- */
static int send_command(struct dev *d, const char *cmd, const char *phase) {
	int down;
	if (!d->paired) { set_error(d, "Pair this Apple TV first."); return -1; }
	if (d->session_state != SS_READY) {
		set_error(d, "The Apple TV is not connected yet.");
		return -1;
	}
	down = strcmp(phase, "release") != 0;
	if (!strcmp(cmd, "select")) {
		/* Select is page 1 usage 0x89; press and release are separate
		 * SendHIDEvents, which maps to the hub's phased hold/release.
		 * A bare fire (the stock engine) is a complete click. */
		if (!strcmp(phase, "fire")) {
			if (mrp_send_hid_button(d, 0x01, 0x89, 1) < 0) return -1;
			if (mrp_send_hid_button(d, 0x01, 0x89, 0) < 0) return -1;
		} else if (mrp_send_hid_button(d, 0x01, 0x89, down) < 0) return -1;
	} else if (!strcmp(cmd, "poweron")) {
		if (mrp_send_one(d, atv_mrp_wake_device) < 0) return -1;
	} else if (!strcmp(cmd, "poweroff")) {
		/* Suspend is a one-shot; release phase is ignored. */
		if (down && mrp_send_hid_button(d, 0x01, 0x82, 1) < 0) return -1;
		if (down && mrp_send_hid_button(d, 0x01, 0x82, 0) < 0) return -1;
	} else {
		set_error(d, "That command is not part of this Apple TV's command set.");
		return -1;
	}
	d->keys_sent++;
	d->last_cmd = now_ms();
	emit_state(d, 0);
	return 0;
}

/* ---------------- pairing flow (worker calls) ---------------- */
static int pair_fd = -1; /* the pairing socket the SDK's poll watches */
static void pair_drop(void) {
	if (pair_fd >= 0) { worker_unwatch_fd(g_ctx, pair_fd); pair_fd = -1; }
	if (pair.has_pair) { atv_pair_close(&pair.pair); pair.has_pair = 0; }
}
static void pair_set_failed(const char *why) {
	pair.state = PAIR_FAILED;
	snprintf(pair.error, sizeof pair.error, "%s",
	    why && *why ? why : "Pairing failed.");
	pair_drop();
}
/* One non-blocking step of the pairing: at most PAIR_SLICE_MS of math, and
 * no waiting on the TV. The SDK answers the hub between ticks. */
static void pair_tick(void) {
	long long now = now_ms();
	char err[MSG_MAX] = "";
	int r;
	if (pair.state == PAIR_STARTING && !pair.has_pair) {
		atv_pair_init(&pair.pair);
		pair.has_pair = 1;
		if (atv_pair_begin(&pair.pair, pair.host, opt_control_port,
		    pair.name[0] ? pair.name : "Melodious", err, sizeof err) < 0) {
			pair_set_failed(err);
			return;
		}
	}
	if (pair.state == PAIR_STARTING) {
		r = atv_pair_tick(&pair.pair, PAIR_SLICE_MS, err, sizeof err);
		if (r < 0) { pair_set_failed(err); return; }
		if (!r) return;
		pair.state = PAIR_PIN;
		pair.deadline = now + PIN_WAIT_MS;
		pair.error[0] = 0;
	} else if (pair.state == PAIR_FINISHING) {
		struct dev *d;
		if (pair.pin[0]) {
			if (atv_pair_finish(&pair.pair, pair.pin, pair.name, err, sizeof err) < 0) {
				w_secure_zero(pair.pin, sizeof pair.pin);
				pair_set_failed(err);
				return;
			}
			w_secure_zero(pair.pin, sizeof pair.pin);
		}
		r = atv_pair_tick(&pair.pair, PAIR_SLICE_MS, err, sizeof err);
		if (r < 0) { pair_set_failed(err); return; }
		if (!r) return;
		d = dev_by_host(pair.host);
		if (!d) d = dev_new(pair.host, pair.name);
		if (!d) { pair_set_failed("This hub already has 8 Apple TVs."); return; }
		d->creds = pair.pair.creds;
		d->paired = 1;
		snprintf(d->name, sizeof d->name, "%s",
		    pair.name[0] ? pair.name : "Apple TV");
		pair.dev_id[0] = 0;
		snprintf(pair.dev_id, sizeof pair.dev_id, "%s", d->id);
		pair.state = PAIR_PAIRED;
		pair.error[0] = 0;
		pair_drop();
		vault_save_all();
		cfg_revision++;
		d->last_connect_try = 0;
		session_start(d);
		emit_state(d, 1);
	} else if ((pair.state == PAIR_PIN || pair.state == PAIR_FINISHING) &&
	    pair.deadline && now > pair.deadline) {
		pair_set_failed("The Apple TV did not show a PIN in time. Try again.");
	} else if (pair.state == PAIR_PIN) {
		/* M2 is already in hand; the user can take their time, but the
		 * underlying TCP connection must stay alive. */
	}
}
static void pair_json(struct wbuf *s) {
	static const char *states[] = {
		"idle", "connecting", "code", "checking", "paired", "failed"
	};
	wbuf_printf(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":",
	    states[pair.state], pair.host);
	json_str(s, pair.name);
	wbuf_printf(s, ",\"error\":");
	json_str(s, pair.error);
	wbuf_printf(s, ",\"tvId\":\"%s\",\"paired\":%s}", pair.dev_id,
	    pair.state == PAIR_PAIRED ? "true" : "false");
}
static void reply_pair(const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 2048);
	pair_json(&s);
	reply_result(id_raw, s.b);
	wbuf_free(&s);
}

/* ---------------- request handlers ---------------- */
/* Health stays ready while vault reads retry; store_known gates mutations. */
static int on_hello(struct worker_ctx *ctx, const char *params, size_t len) {
	char entropy[80] = "";
	unsigned char seed[32];
	g_ctx = ctx;
	if (worker_minor(ctx) < 1) {
		store_known = 1; /* minor 0 has no vault and therefore no saved store to wipe. */
		worker_set_ready(ctx, 1);
		return 0;
	}
	if (wjson_str(params, params + len, "entropy", entropy, sizeof entropy) == 0 &&
	    w_hex_decode(entropy, seed, sizeof seed) == 0) atv_random_seed(seed);
	w_secure_zero(seed, sizeof seed);
	w_secure_zero(entropy, sizeof entropy);
	worker_prng(ctx); /* not used, but this wipes the SDK's copy of the entropy */
	worker_set_ready(ctx, 1);
	vault_load_start();
	return 0;
}
static void handle_state(const char *id_raw, const char *params, const char *pend) {
	char devid[DEV_ID_MAX] = "";
	struct dev *d;
	struct wbuf s;
	p_devid(params, pend, devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Apple TV."); return; }
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"reachable\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\"",
	    d->reachable ? "true" : "false", d->paired ? "true" : "false",
	    d->session_state == SS_READY ? "true" : "false", d->power);
	wbuf_printf(&s, ",\"app\":");
	json_str(&s, d->app_bundle);
	wbuf_printf(&s, ",\"name\":");
	json_str(&s, d->name);
	wbuf_printf(&s, ",\"host\":\"%s\",\"vendor\":\"Apple\",\"model\":\"Apple TV\"",
	    d->host);
	wbuf_printf(&s, ",\"keys_sent\":%lu,\"connects\":%lu,\"error\":",
	    d->keys_sent, d->connects);
	json_str(&s, d->error);
	wbuf_printf(&s, "}");
	if (!s.over && s.b) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The state is too large to send.");
	wbuf_free(&s);
}
static void handle_send(const char *id_raw, const char *params, const char *pend) {
	char devid[DEV_ID_MAX] = "", cmd[40] = "", phase[16] = "fire";
	struct dev *d;
	p_devid(params, pend, devid, sizeof devid);
	j_obj_str(params, pend, "commandId", cmd, sizeof cmd);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	d = dev_by_id(devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Apple TV."); return; }
	if (!cmd[0]) { reply_error(id_raw, "invalid", "Command is required."); return; }
	if (send_command(d, cmd, phase) < 0) {
		reply_error(id_raw, "failed", d->error[0] ? d->error : "The command failed.");
		return;
	}
	reply_result(id_raw, "{\"outcome\":\"sent\"}");
}
static void handle_pair_start(const char *id_raw, const char *params,
    const char *pend) {
	char host[HOST_MAX] = "", name[NAME_MAX] = "";
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "name", name, sizeof name);
	if (!w_valid_ipv4(host)) {
		reply_error(id_raw, "invalid",
		    "Enter the Apple TV's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (!dev_by_host(host) && dev_count() >= MAX_DEVS) {
		reply_error(id_raw, "conflict", "This hub already has 8 Apple TVs.");
		return;
	}
	pair_drop();
	memset(&pair, 0, sizeof pair);
	pair.state = PAIR_STARTING;
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name[0] ? name : "Apple TV");
	pair.deadline = now_ms() + PAIR_TIMEOUT_MS;
	reply_pair(id_raw);
}
static void handle_pair_submit(const char *id_raw, const char *params,
    const char *pend) {
	char code[16] = "";
	p_str(params, pend, "code", code, sizeof code);
	if (!code[0]) p_str(params, pend, "response", code, sizeof code);
	if (!code[0]) p_str(params, pend, "value", code, sizeof code);
	if (pair.state != PAIR_PIN) {
		reply_error(id_raw, "invalid", "The Apple TV is not waiting for a PIN. Start again.");
		return;
	}
	if (strlen(code) != 4) {
		reply_error(id_raw, "invalid", "Enter the four-digit PIN shown on the Apple TV.");
		return;
	}
	snprintf(pair.pin, sizeof pair.pin, "%s", code);
	pair.error[0] = 0;
	pair.state = PAIR_FINISHING;
	pair.deadline = now_ms() + PAIR_TIMEOUT_MS;
	reply_pair(id_raw);
}
static void handle_pair_cancel(const char *id_raw) {
	pair_drop();
	pair.state = PAIR_IDLE;
	pair.error[0] = 0;
	reply_pair(id_raw);
}
static void handle_unpair(const char *id_raw, const char *params, const char *pend) {
	char devid[DEV_ID_MAX] = "";
	struct dev *d;
	p_devid(params, pend, devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { reply_result(id_raw, "{\"note\":\"no such device\"}"); return; }
	session_teardown(d, "unpaired", 0);
	memset(d, 0, sizeof *d);
	cfg_revision++;
	vault_save_all();
	reply_result(id_raw, "{}");
}
static void handle_settings_get(const char *id_raw, const char *params,
    const char *pend) {
	char devid[DEV_ID_MAX] = "";
	struct dev *d;
	struct wbuf s;
	p_devid(params, pend, devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Apple TV."); return; }
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"name\":",
	    d->id, cfg_revision, d->host);
	json_str(&s, d->name);
	wbuf_printf(&s, "}}");
	reply_result(id_raw, s.b);
	wbuf_free(&s);
}
static void handle_settings_validate(const char *id_raw, const char *params,
    const char *pend) {
	char host[HOST_MAX] = "";
	p_str(params, pend, "host", host, sizeof host);
	if (host[0] && !w_valid_ipv4(host)) {
		reply_error(id_raw, "invalid",
		    "Enter the Apple TV's IPv4 address, such as 192.168.1.40.");
		return;
	}
	reply_result(id_raw, "{\"valid\":true}");
}
static void handle_settings_apply(const char *id_raw, const char *params,
    const char *pend) {
	char devid[DEV_ID_MAX] = "", host[HOST_MAX] = "", name[NAME_MAX] = "";
	struct dev *d;
	int rev = 0;
	p_devid(params, pend, devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Apple TV."); return; }
	if (wjson_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The Apple TV settings changed; reload and try again.");
		return;
	}
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "name", name, sizeof name);
	if (host[0] && !w_valid_ipv4(host)) {
		reply_error(id_raw, "invalid",
		    "Enter the Apple TV's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (host[0] && strcmp(host, d->host)) {
		snprintf(d->host, sizeof d->host, "%s", host);
		session_teardown(d, "Address changed. Reconnecting.", 1);
	}
	if (name[0]) snprintf(d->name, sizeof d->name, "%s", name);
	cfg_revision++;
	vault_save_all();
	reply_result(id_raw, "{}");
}
static void handle_discover(const char *id_raw) {
	/* Manual IP plus _airplay._tcp are declared in the manifest; the worker
	 * has no mDNS socket in v1 Part 1 (app discovery lands in Part 2). */
	reply_result(id_raw, "{\"searching\":false,\"found\":[]}");
}

static int on_rpc(struct worker_ctx *ctx, const char *id_raw, const char *method,
    const char *params, size_t len) {
	const char *pend = params + len;
	(void)ctx;
	if (!strcmp(method, "pair.status")) { reply_pair(id_raw); return 0; }
	if (!strcmp(method, "discover.status") || !strcmp(method, "discover.cancel")) {
		handle_discover(id_raw);
		return 0;
	}
	if (!store_known && (!strcmp(method, "pair.start") || !strcmp(method, "pair.submit") ||
	    !strcmp(method, "unpair") || !strcmp(method, "settings.apply"))) {
		reply_error(id_raw, "failed",
		    "Saved Apple TVs could not be read yet. Try again in a moment.");
		return 0;
	}
	if (!strcmp(method, "send")) handle_send(id_raw, params, pend);
	else if (!strcmp(method, "state.get")) handle_state(id_raw, params, pend);
	else if (!strcmp(method, "pair.start")) handle_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.submit")) handle_pair_submit(id_raw, params, pend);
	else if (!strcmp(method, "pair.cancel")) handle_pair_cancel(id_raw);
	else if (!strcmp(method, "unpair")) handle_unpair(id_raw, params, pend);
	else if (!strcmp(method, "settings.get")) handle_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) handle_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) handle_settings_apply(id_raw, params, pend);
	else if (!strcmp(method, "discover.start")) handle_discover(id_raw);
	else return -1; /* the SDK answers "Unknown method." */
	return 0;
}

/* ---------------- main loop ---------------- */
static int socket_gone(short revents) {
	return (revents & (POLLERR | POLLHUP | POLLNVAL)) && !(revents & POLLIN);
}
static void on_control(struct worker_ctx *ctx, int fd, short revents, void *user) {
	struct dev *d = user;
	(void)ctx; (void)fd;
	if (socket_gone(revents)) {
		session_teardown(d, "The Apple TV closed the connection.", 1);
		return;
	}
	if (revents & POLLIN) handle_control_read(d);
	if (revents & POLLOUT) net_flush(d->fd_control, &d->rtsp.tx);
}
static void on_event(struct worker_ctx *ctx, int fd, short revents, void *user) {
	struct dev *d = user;
	int eof = 0;
	(void)ctx; (void)fd;
	if (revents & POLLIN) net_read(d->fd_event, &d->erx, &eof);
	if (eof || socket_gone(revents)) {
		session_teardown(d, "The Apple TV event channel closed.", 1);
		return;
	}
	if ((revents & POLLIN) && event_channel_feed(d) < 0) {
		session_teardown(d, "The Apple TV event channel failed.", 1);
		return;
	}
	if (revents & POLLOUT) net_flush(d->fd_event, &d->etx);
}
static void on_data(struct worker_ctx *ctx, int fd, short revents, void *user) {
	struct dev *d = user;
	int eof = 0;
	(void)ctx; (void)fd;
	if (revents & POLLIN) net_read(d->fd_data, &d->drx, &eof);
	if (eof || socket_gone(revents)) {
		session_teardown(d, "The Apple TV data channel closed.", 1);
		return;
	}
	if (revents & POLLIN) data_channel_feed(d);
	if (revents & POLLOUT) net_flush(d->fd_data, &d->dtx);
}
/* What the SDK's poll waits for besides the hub. Sockets are only added here,
 * and net_close() takes them out, so no callback runs for a closed one. The
 * SDK's 24 slots are enough: the hub allows a worker 24 descriptors. */
static void watch_sockets(struct worker_ctx *ctx) {
	int i;
	for (i = 0; i < MAX_DEVS; i++) {
		struct dev *d = &devs[i];
		if (!d->used) continue;
		worker_watch_fd(ctx, d->fd_control,
		    POLLIN | (d->rtsp.tx.len || d->verify.tx.len ? POLLOUT : 0), on_control, d);
		worker_watch_fd(ctx, d->fd_event, POLLIN | (d->etx.len ? POLLOUT : 0), on_event, d);
		worker_watch_fd(ctx, d->fd_data, POLLIN | (d->dtx.len ? POLLOUT : 0), on_data, d);
	}
}
/* Pairing runs in short ticks (pair_tick), so the hub's requests are
 * answered while it is in progress. The pairing socket is watched only to
 * wake the poll loop; the tick does the work. */
static void on_pair(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)ctx; (void)fd; (void)revents; (void)user;
}
static void pair_run(struct worker_ctx *ctx) {
	short ev = 0;
	if (pair.state == PAIR_STARTING || pair.state == PAIR_FINISHING ||
	    pair.state == PAIR_PIN) pair_tick();
	if (pair.has_pair && (pair.state == PAIR_STARTING || pair.state == PAIR_FINISHING))
		ev = atv_pair_events(&pair.pair);
	if (!ev && pair_fd >= 0) {
		worker_unwatch_fd(ctx, pair_fd);
		pair_fd = -1;
	}
	if (ev && worker_watch_fd(ctx, pair.pair.fd, ev, on_pair, NULL) == 0)
		pair_fd = pair.pair.fd;
}
static void on_tick(struct worker_ctx *ctx, uint64_t tick_ms) {
	long long now = (long long)tick_ms;
	int i;
	g_ctx = ctx;
	if (stopping) return;
	if (worker_minor(ctx) >= 1 && !store_known && !vault_inflight &&
	    now - vault_asked >= VAULT_RETRY_MS) vault_load_start();
	for (i = 0; i < MAX_DEVS; i++) {
		struct dev *d = &devs[i];
		if (!d->used) continue;
		if (d->paired && d->fd_control < 0 && !d->connecting &&
		    d->session_state == SS_IDLE) {
			if (!d->last_connect_try || now - d->last_connect_try >= d->backoff) {
				d->last_connect_try = now;
				session_start(d);
			}
		}
		if (d->session_state != SS_IDLE)
			session_tick(d, now);
	}
	pair_run(ctx);
	watch_sockets(ctx);
}
static void on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	stopping = 1;
}
static const struct worker_ops appletv_ops = {
	.plugin_id = "com.melodious.appletv",
	.on_hello = on_hello,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.on_shutdown = on_shutdown,
	.poll_ms = 20,
};

int main(int argc, char **argv) {
	int i;
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--control-port") && i + 1 < argc)
			opt_control_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ping-ms") && i + 1 < argc)
			opt_ping_ms = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--help")) {
			fprintf(stderr, "appletv_worker: [--control-port N] [--ping-ms N] [-v]\n");
			return 0;
		}
	}
	{
		static const unsigned char default_seed[32] = {
			'a', 'p', 'p', 'l', 'e', 't', 'v', '-', 'w', 'o', 'r', 'k',
			'e', 'r', '-', 'd', 'e', 'f', 'a', 'u', 'l', 't', '-', 's',
			'e', 'e', 'd', '!', '!', '!', '!', '!'
		};
		atv_random_seed(default_seed);
	}
	{
		int i;
		for (i = 0; i < MAX_DEVS; i++) dev_init(&devs[i]);
	}
	return worker_run(argc, argv, &appletv_ops, NULL);
}
