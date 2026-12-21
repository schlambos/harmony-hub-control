/*
 * samsung_worker — Samsung Tizen TV network control for Melodious, as a
 * device-plugin worker (docs/PLUGINS.md, package com.melodious.samsung).
 *
 * Direct LAN control only; nothing is installed on the TV. Three of the TV's
 * own local protocols are used:
 *
 *   - The WebSocket remote (wss://<tv>:8002, falling back to ws://<tv>:8001
 *     where a TV has no secure socket): pairing is the TV's "Allow" prompt,
 *     which hands back a token kept in the plugin vault; keys are
 *     ms.remote.control messages (Cmd Click/Press/Release).
 *   - Samsung Consumer IP Control (JSON-RPC 2.0 over HTTPS, :1515 on 2019
 *     Tizen 5.0, :1516 on 2020+): createAccessToken pairing (again an "Allow"
 *     prompt), then discrete power, direct input selection (each HDMI port
 *     and the TV tuner), exact volume reads and mute. Port detection, method
 *     names and error codes (-32010/-32700 rejected token, -32001 method not
 *     supported on this model, -32601 method not found, -32002/-32003
 *     mode-locked) follow the reference integration credited in
 *     docs/SAMSUNG_TV.md (molhamalnasr/samsung-tizen-local, MIT); this worker
 *     is new C written from those protocol facts.
 *   - Plain HTTP device info on :8001 (power state, model, wifiMac — the MAC
 *     is learned from here at pairing when not configured) and Wake-on-LAN
 *     for Power On, brokered through the hub (system.wol / system.arp).
 *     UPnP RenderingControl on :9197 is a read fallback for volume/mute on
 *     TVs without IP Control.
 *
 * Worker contract: the hub starts one copy as an unprivileged user in an
 * empty chroot and talks over the inherited AF_UNIX socket on fd 3
 * (4-byte big-endian length + JSON). Credentials (WS token, IP Control
 * AccessToken) live in the plugin vault (tvs.tsv) and are read/written only
 * through brokered vault.get/vault.set; they are never logged or returned.
 * The chroot has no /dev/urandom, so the hub's `hello` entropy seeds the
 * PRNG and every BearSSL context.
 *
 * Holds: the stock engine sends `fire` only and repeats are separate POSTs,
 * so a held repeatable key is repeated Clicks. An app gesture sends
 * press/hold and the hub synthesises release on lease expiry; those phases
 * map to the WS remote's Press/Release commands for plain remote keys.
 * IP Control has no press/release, so IP-routed commands act once on press
 * and ignore release.
 *
 * TLS is BearSSL (third_party/bearssl-0.6). No other third-party code.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 *
 * Test hooks (the supervisor passes no arguments): --ws-port, --ws1-port,
 * --ip-port, --rest-port, --upnp-port, -v.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "plugins/sdk/worker_http.h"
#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_util.h"
#include "plugins/sdk/worker_ws.h"

#define VERSION "1.0.0"
#define MAX_TVS 8
#define MAX_PENDING 8
#define TV_ID_PREFIX "samsung"
#define TV_ID_MAX 24
#define TOKEN_MAX 96
#define DEFAULT_WS_PORT 8002
#define DEFAULT_WS1_PORT 8001
#define DEFAULT_REST_PORT 8001
#define DEFAULT_UPNP_PORT 9197
#define IP_PORT_2019 1515
#define IP_PORT_2020 1516
#define HTTP_RX_MAX 16384
#define WS_PING_MS 20000
#define WS_QUIET_MS 60000
#define PAIR_CONNECT_TIMEOUT_MS 12000
#define PAIR_PROMPT_TIMEOUT_MS 65000
#define IP_PAIR_TIMEOUT_MS 70000
#define HTTP_TIMEOUT_MS 5000
#define REST_TIMEOUT_MS 3000
#define POLL_MS 12000
#define WOL_WAKE_WINDOW_MS 25000
#define WOL_REPEAT_MS 4000
#define HELD_MAX_MS 4000

static int opt_ws_port = DEFAULT_WS_PORT;
static int opt_ws1_port = DEFAULT_WS1_PORT;
static int opt_ip_port = 0; /* 0 = auto-detect 1516 then 1515 */
static int opt_ip2019_port = IP_PORT_2019;
static int opt_ip2020_port = IP_PORT_2020;
static int opt_rest_port = DEFAULT_REST_PORT;
static int opt_upnp_port = DEFAULT_UPNP_PORT;
static int opt_verbose = 0;
static struct worker_ctx *g_ctx;

static void logmsg(const char *fmt, ...) {
	if (!opt_verbose) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("samsung_worker: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define DBG(...) logmsg(__VA_ARGS__)

/* Shared SDK helpers (the worker's private copies were here). */
#define now_ms() w_now_ms()
#define secure_zero(p, n) w_secure_zero((p), (n))
#define hex_encode w_hex_encode
#define b64_encode w_b64_encode
#define b64_decode w_b64_decode
#define valid_ipv4 w_valid_ipv4
#define normalize_mac w_normalize_mac
#define j_decode_str wjson_decode_str
#define j_obj_find wjson_find
#define j_obj_str wjson_str
#define j_obj_bool wjson_bool
#define j_obj_int wjson_int

/* SDK's w_valid_id requires prefix + 4 chars; Samsung has always accepted
 * prefix + 3 (TV ids carry 8 random hex chars, but the old check did not). */
static void random_bytes(unsigned char *out, size_t len) {
	if (g_ctx) {
		w_prng_bytes(worker_prng(g_ctx), out, len);
	} else {
		struct w_prng tmp;
		w_prng_init(&tmp);
		w_prng_bytes(&tmp, out, len);
	}
}

static void sanitize_name(char *s) {
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7f || *s == '"' || *s == '\\' || *s == '\t') *s = ' ';
}

static int valid_tv_id(const char *id) {
	size_t n = id ? strlen(id) : 0;
	if (n < 10 || n > TV_ID_MAX - 1 || strncmp(id, TV_ID_PREFIX, 7) != 0) return 0;
	for (size_t i = 7; i < n; i++)
		if (!isxdigit((unsigned char)id[i]) || isupper((unsigned char)id[i])) return 0;
	return 1;
}

/* Pairing tokens (WS token, IP Control AccessToken): printable, no separators. */
static int valid_token(const char *k, size_t cap) {
	if (!k || !*k) return 0;
	size_t n = strlen(k);
	if (n < 4 || n >= cap) return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)k[i] <= 0x20 || (unsigned char)k[i] >= 0x7f || k[i] == '"' || k[i] == '\\')
			return 0;
	return 1;
}

/* ================================================================== one-shot HTTP(S) requests */

/* The SDK's non-blocking HTTP client does the transport, TLS and dechunking;
 * this keeps the Samsung request bookkeeping the protocol code uses. */
enum http_purpose {
	HP_NONE = 0,
	HP_IP,        /* IP Control JSON-RPC (per-TV send/poll, or pairing) */
	HP_REST,      /* :8001 device info */
	HP_UPNP_VOL,  /* :9197 GetVolume */
	HP_UPNP_MUTE  /* :9197 GetMute */
};

struct http_req {
	struct worker_http http;
	struct tv *tv;
	int in_use;
	int purpose;
	int stage;        /* IP port try: 0 preferred, 1 other port */
	int is_pair;
	int port;
	int status;
	char host[16];
	char reply_id[24];
	char cmd[64];
	char arg[64];     /* input source / key / mute target */
	int mute_next;    /* for HP_IP mute chain stage */
};

static void tv_http_done(struct http_req *r, const struct worker_http_resp *resp);
static void pair_http_complete(const struct worker_http_resp *resp);

static void http_done_dispatch(void *owner, const struct worker_http_resp *resp) {
	struct http_req *r = owner;
	r->status = resp ? resp->status : 0;
	if (r->is_pair) pair_http_complete(resp);
	else tv_http_done(r, resp);
}

static int http_start_req(struct http_req *r, struct tv *tv, int purpose,
                          const char *host, int port, int use_tls,
                          const char *method, const char *path,
                          const struct worker_http_header *headers, size_t nheaders,
                          const char *content_type, const void *body, size_t body_len,
                          long long timeout_ms) {
	char host_hdr[32];
	snprintf(host_hdr, sizeof host_hdr, "%s:%d", host, port);
	struct worker_http_req req;
	memset(&req, 0, sizeof req);
	req.method = method;
	req.addr = host;
	req.port = port;
	req.host_hdr = host_hdr;
	req.path = path;
	req.headers = headers;
	req.nheaders = nheaders;
	req.content_type = content_type;
	req.body = body;
	req.body_len = body_len;
	req.error_on_overflow = 1;
	req.timeout_ms = (int)timeout_ms;
	req.max_resp = HTTP_RX_MAX;
	req.use_tls = use_tls;
	req.tls_mode = WORKER_TLS_SELF_SIGNED;
	r->tv = tv;
	r->purpose = purpose;
	r->stage = 0;
	r->is_pair = 0;
	r->port = port;
	r->status = 0;
	snprintf(r->host, sizeof r->host, "%s", host);
	if (worker_http_start(&r->http, g_ctx, &req, http_done_dispatch, r) < 0) {
		r->in_use = 0;
		return -1;
	}
	r->in_use = 1;
	return 0;
}

static void http_close_req(struct http_req *r) {
	worker_http_abort(&r->http);
	r->in_use = 0;
}

/* ================================================================== Wake-on-LAN, ARP (brokered) */

static void broker_arp(struct tv *t);
static int send_wol(const char *mac) {
	char norm[18];
	if (normalize_mac(mac, norm) < 0 || !norm[0]) return 0;
	if (g_ctx && worker_wol(g_ctx, norm, NULL, NULL, NULL) < 0 && worker_minor(g_ctx) >= 1)
		logmsg("Wake-on-LAN request not queued");
	return 1;
}

/* ================================================================== TV records */

enum { PWR_UNKNOWN = 0, PWR_ON = 1, PWR_STANDBY = 2, PWR_OFF = 3 };
enum { PROTO_AUTO = 0, PROTO_WSS = 1, PROTO_WS = 2 };
static const char *PROTO_NAMES[] = { "auto", "wss", "ws" };

static int proto_from_str(const char *s) {
	if (!s || !*s || !strcmp(s, "auto")) return PROTO_AUTO;
	if (!strcmp(s, "wss")) return PROTO_WSS;
	if (!strcmp(s, "ws")) return PROTO_WS;
	return -1;
}

struct tv {
	int used;
	char id[TV_ID_MAX];
	char host[16];
	char mac[18];
	char name[65];
	int proto;
	int prefer_ws;
	int ip_port;        /* learned; 0 = undecided */
	int ip_state;       /* 0 unknown, 1 supported, 2 not supported (permanent) */
	char ws_token[TOKEN_MAX];
	char ip_token[TOKEN_MAX];
	int ws_revoked;

	struct worker_ws *c;
	int ws_connected;
	int rest_power;
	long long rest_power_at;
	int ip_power;
	long long ip_power_at;
	char model[48];
	int volume;
	int muted;
	char active_input[16];
	char last_err[128];

	char pending[MAX_PENDING][64];
	int npending;

	char held_key[24];
	long long held_at;

	struct http_req ip;
	struct http_req rest;
	struct http_req upnp;
	struct http_req upnp2;

	long long next_rest_poll, next_ip_poll, next_attempt, last_wol, waking_until;
	int backoff;
	int arp_asked;
	unsigned long cmds, connects;

};

static struct tv tvs[MAX_TVS];

static void mark_dirty(struct tv *t) {
	if (g_ctx) worker_state_dirty(g_ctx, t->id);
}

static struct tv *tv_by_id(const char *id) {
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].id, id)) return &tvs[i];
	return NULL;
}

static struct tv *tv_by_host(const char *host) {
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].host, host)) return &tvs[i];
	return NULL;
}

static int tv_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_TVS; i++) n += tvs[i].used;
	return n;
}

static void make_tv_id(char out[TV_ID_MAX]) {
	for (int tries = 0; tries < 32; tries++) {
		unsigned char r[4];
		random_bytes(r, sizeof r);
		char hx[9];
		hex_encode(hx, r, 4);
		snprintf(out, TV_ID_MAX, "%s%s", TV_ID_PREFIX, hx);
		if (!tv_by_id(out)) return;
	}
}

/* tvs.tsv is the plugin vault's one record. Saving is asynchronous
 * (brokered vault.set); callers that must report the outcome wait (IPC). */
static unsigned tvs_request_save(void);
static void pair_save_done(int ok);

static size_t tvs_serialize(char *buf, size_t cap) {
	size_t n = 0;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		int w = snprintf(buf + n, cap - n, "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%d\t%d\n",
		                 t->id, t->host,
		                 t->mac[0] ? t->mac : "-",
		                 t->name[0] ? t->name : "Samsung TV",
		                 PROTO_NAMES[t->proto],
		                 t->ws_token[0] ? t->ws_token : "-",
		                 t->ip_token[0] ? t->ip_token : "-",
		                 t->ip_port, t->ip_state);
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	return n;
}

static void tvs_parse(char *text) {
	char *save = NULL;
	for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *f[9] = {0};
		int nf = 0;
		for (char *p = line; nf < 9; ) {
			f[nf++] = p;
			char *tab = strchr(p, '\t');
			if (!tab) break;
			*tab = 0;
			p = tab + 1;
		}
		if (nf < 9) continue;
		if (!valid_tv_id(f[0]) || !valid_ipv4(f[1])) continue;
		struct tv *t = NULL;
		for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
		if (!t) break;
		memset(t, 0, sizeof *t);
		snprintf(t->id, sizeof t->id, "%s", f[0]);
		snprintf(t->host, sizeof t->host, "%s", f[1]);
		if (strcmp(f[2], "-") != 0) normalize_mac(f[2], t->mac);
		snprintf(t->name, sizeof t->name, "%s", f[3]);
		sanitize_name(t->name);
		int p = proto_from_str(f[4]);
		t->proto = p >= 0 ? p : PROTO_AUTO;
		if (strcmp(f[5], "-") != 0 && valid_token(f[5], sizeof t->ws_token))
			snprintf(t->ws_token, sizeof t->ws_token, "%s", f[5]);
		if (strcmp(f[6], "-") != 0 && valid_token(f[6], sizeof t->ip_token))
			snprintf(t->ip_token, sizeof t->ip_token, "%s", f[6]);
		t->ip_port = atoi(f[7]);
		if (t->ip_port < 0 || t->ip_port > 65535) t->ip_port = 0;
		t->ip_state = atoi(f[8]);
		if (t->ip_state < 0 || t->ip_state > 2) t->ip_state = 0;
		t->used = 1;
		t->backoff = 1000;
		t->volume = -1;
		t->muted = -1;
		mark_dirty(t);
		t->next_rest_poll = now_ms() + (long long)(t - tvs) * 1500;
		logmsg("loaded TV %s (%s) at %s (paired=%s ipControl=%s)", t->id, t->name, t->host,
		       t->ws_token[0] ? "yes" : "no", t->ip_token[0] ? "yes" : "no");
	}
}

/* ================================================================== command table */

struct key_entry { const char *cmd; const char *key; };

/* Harmony command id -> Samsung KEY_* (WS remote / IP remoteKeyControl). */
static const struct key_entry KEY_MAP[] = {
	{ "powertoggle", "KEY_POWER" },
	{ "volumeup", "KEY_VOLUP" },
	{ "volumedown", "KEY_VOLDOWN" },
	{ "mute", "KEY_MUTE" },
	{ "directionup", "KEY_UP" },
	{ "directiondown", "KEY_DOWN" },
	{ "directionleft", "KEY_LEFT" },
	{ "directionright", "KEY_RIGHT" },
	{ "select", "KEY_ENTER" },
	{ "back", "KEY_RETURN" },
	{ "home", "KEY_HOME" },
	{ "menu", "KEY_MENU" },
	{ "exit", "KEY_EXIT" },
	{ "info", "KEY_INFO" },
	{ "guide", "KEY_GUIDE" },
	{ "source", "KEY_SOURCE" },
	{ "tools", "KEY_TOOLS" },
	{ "number0", "KEY_0" },
	{ "number1", "KEY_1" },
	{ "number2", "KEY_2" },
	{ "number3", "KEY_3" },
	{ "number4", "KEY_4" },
	{ "number5", "KEY_5" },
	{ "number6", "KEY_6" },
	{ "number7", "KEY_7" },
	{ "number8", "KEY_8" },
	{ "number9", "KEY_9" },
	{ "dash", "KEY_DOT" },
	{ "channelup", "KEY_CHUP" },
	{ "channeldown", "KEY_CHDOWN" },
	{ "channellist", "KEY_CH_LIST" },
	{ "previouschannel", "KEY_PRECH" },
	{ "play", "KEY_PLAY_BACK" },
	{ "pause", "KEY_PAUSE" },
	{ "playpause", "KEY_PLAY_BACK" },
	{ "stop", "KEY_STOP" },
	{ "fastforward", "KEY_FF" },
	{ "rewind", "KEY_REWIND" },
	{ "record", "KEY_REC" },
	{ "red", "KEY_RED" },
	{ "green", "KEY_GREEN" },
	{ "yellow", "KEY_YELLOW" },
	{ "blue", "KEY_BLUE" },
};

static const char *key_for(const char *cmd) {
	for (size_t i = 0; i < sizeof KEY_MAP / sizeof KEY_MAP[0]; i++)
		if (!strcasecmp(cmd, KEY_MAP[i].cmd)) return KEY_MAP[i].key;
	return NULL;
}

/* Input commands: inputhdmi1..4, inputtv. Returns IP source name ("HDMI1"/"TV") or NULL. */
static int input_source_for(const char *cmd, char out[16], const char **ws_key) {
	if (!strcasecmp(cmd, "inputtv")) { snprintf(out, 16, "TV"); *ws_key = "KEY_TV"; return 0; }
	if (!strncasecmp(cmd, "inputhdmi", 9) && cmd[9] >= '1' && cmd[9] <= '4' && !cmd[10]) {
		snprintf(out, 16, "HDMI%c", cmd[9]);
		*ws_key = cmd[9] == '1' ? "KEY_HDMI1" : cmd[9] == '2' ? "KEY_HDMI2" : cmd[9] == '3' ? "KEY_HDMI3" : "KEY_HDMI4";
		return 0;
	}
	return -1;
}

static const char *power_name(int p) {
	switch (p) {
	case PWR_ON: return "on";
	case PWR_STANDBY: return "standby";
	case PWR_OFF: return "off";
	default: return "unknown";
	}
}

static int tv_power(const struct tv *t) {
	/* Most recent direct report wins: a stale IP Control powerOff ack must
	 * not mask a later REST "on" (or vice versa) for a minute. */
	int ip_fresh = t->ip_power != PWR_UNKNOWN && now_ms() - t->ip_power_at < 60000;
	int rest_fresh = t->rest_power != PWR_UNKNOWN && now_ms() - t->rest_power_at < 60000;
	if (ip_fresh && rest_fresh) return t->ip_power_at >= t->rest_power_at ? t->ip_power : t->rest_power;
	if (ip_fresh) return t->ip_power;
	if (rest_fresh) return t->rest_power;
	if (t->ws_connected) return PWR_ON;
	return PWR_UNKNOWN;
}

static int tv_is_on(const struct tv *t) {
	return tv_power(t) == PWR_ON;
}

/* ================================================================== WebSocket remote */

static void tv_flush_pending(struct tv *t);

static void on_send(const char *id_raw, const char *params, const char *pend);

static int tv_ws_frame_key(struct tv *t, const char *key, const char *cmd) {
	if (!t->c || !t->c->ws_up || !t->ws_connected) return -1;
	char body[256];
	int n = snprintf(body, sizeof body,
	                 "{\"method\":\"ms.remote.control\",\"params\":{\"Cmd\":\"%s\",\"DataOfCmd\":\"%s\","
	                 "\"Option\":\"false\",\"TypeOfRemote\":\"SendRemoteKey\"}}", cmd, key);
	if (n <= 0 || (size_t)n >= sizeof body) return -1;
	return worker_ws_send_text(t->c, body, (size_t)n);
}

static void tv_ws_up(void *owner) {
	(void)owner;
	DBG("TV WebSocket up, waiting for connect message");
}

static void tv_ws_text(void *owner, const char *text, size_t len);

static void tv_lost(struct tv *t, const char *why);

static void tv_ws_close(void *owner, const char *why) {
	struct tv *t = owner;
	tv_lost(t, (why && why[0]) ? why : "connection closed");
}

static void tv_lost(struct tv *t, const char *why) {
	int was_tls = t->c ? t->c->use_tls : 0;
	int was_connected = t->ws_connected;
	if (t->c && t->c->fd >= 0) worker_ws_close(t->c, why);
	t->ws_connected = 0;
	t->held_key[0] = 0;
	/* A revoked-token loss already recorded the friendly message; the raw
	 * close reason ("unauthorized") must not replace it. */
	if (!t->ws_revoked)
		snprintf(t->last_err, sizeof t->last_err, "%s", why ? why : "disconnected");
	if (was_connected) logmsg("TV %s: disconnected (%s)", t->id, t->last_err);
	if (t->ws_revoked) {
		t->next_attempt = now_ms() + 30000;
		return;
	}
	if (t->proto == PROTO_AUTO && !was_connected) {
		if (!was_tls) {
			t->prefer_ws = 0;
			t->next_attempt = now_ms() + t->backoff;
			t->backoff = t->backoff < 30000 ? t->backoff * 2 : 30000;
		} else {
			t->prefer_ws = 1;
			t->next_attempt = now_ms() + 100;
		}
	} else {
		t->next_attempt = now_ms() + t->backoff;
		t->backoff = t->backoff < 30000 ? t->backoff * 2 : 30000;
	}
}

static void tv_connect(struct tv *t) {
	if (!t->used || !t->ws_token[0]) return;
	if (!t->c) {
		t->c = calloc(1, sizeof *t->c);
		if (!t->c) return;
		t->c->fd = -1;
	}
	t->ws_connected = 0;
	t->ws_revoked = 0;
	int use_tls = (t->proto == PROTO_WSS) ? 1 : (t->proto == PROTO_WS) ? 0 : !t->prefer_ws;
	int port = use_tls ? opt_ws_port : opt_ws1_port;
	char name_b64[64];
	b64_encode(name_b64, (const unsigned char *)"MelodiousHub", strlen("MelodiousHub"));
	char path[512];
	int pn = snprintf(path, sizeof path,
	                  "/api/v2/channels/samsung.remote.control?name=%s&token=%s",
	                  name_b64, t->ws_token);
	if (pn <= 0 || (size_t)pn >= sizeof path) { tv_lost(t, "pairing token too long"); return; }
	t->next_attempt = now_ms() + t->backoff;
	if (worker_ws_open(t->c, g_ctx, t->host, port, path, use_tls,
	                   tv_ws_up, tv_ws_text, tv_ws_close, t) < 0) {
		tv_lost(t, t->c->error);
		return;
	}
	t->connects++;
	mark_dirty(t);
	if (!t->mac[0] && !t->arp_asked) broker_arp(t);
}

static void tv_ws_text(void *owner, const char *text, size_t len) {
	struct tv *t = owner;
	const char *end = text + len;
	char event[64] = "";
	j_obj_str(text, end, "event", event, sizeof event);
	const char *dend = NULL;
	const char *data = j_obj_find(text, end, "data", &dend);

	if (!strcmp(event, "ms.channel.unauthorized") || !strcmp(event, "ms.channel.error")) {
		if (!t->ws_revoked) {
			logmsg("TV %s: remote token rejected (unauthorized)", t->id);
		}
		t->ws_revoked = 1;
		snprintf(t->last_err, sizeof t->last_err, "The TV rejected the saved pairing; pair it again");
		worker_ws_close(t->c, "unauthorized");
		t->ws_connected = 0;
		t->next_attempt = now_ms() + 30000;
		mark_dirty(t);
		return;
	}
	if (!strcmp(event, "ms.channel.connect")) {
		/* A rotated token may ride along; adopt it like the reference does. */
		if (data) {
			char tok[TOKEN_MAX] = "";
			if (j_obj_str(data, dend, "token", tok, sizeof tok) == 0 && valid_token(tok, sizeof tok) &&
			    strcmp(tok, t->ws_token)) {
				snprintf(t->ws_token, sizeof t->ws_token, "%s", tok);
				DBG("TV %s: remote token rotated", t->id);
				tvs_request_save();
			}
			secure_zero(tok, sizeof tok);
		}
		if (!t->ws_connected) {
			logmsg("TV %s (%s): remote connected via %s", t->id, t->name, t->c->use_tls ? "wss" : "ws");
		}
		t->ws_connected = 1;
		t->ws_revoked = 0;
		t->backoff = 1000;
		t->last_err[0] = 0;
		if (t->proto == PROTO_AUTO) t->prefer_ws = t->c->use_tls ? 0 : 1;
		mark_dirty(t);
		t->next_rest_poll = 0;
		tv_flush_pending(t);
		return;
	}
	/* Other channel events (app lists, ed.*) are not needed here. */
	DBG("TV %s: remote event %s", t->id, event[0] ? event : "(none)");
}

/* Send the commands held while the TV woke, in order. Execution is silent
 * (empty reply id): the hub was already told "queued" for each of them. */
static void tv_flush_pending(struct tv *t) {
	if (tv_power(t) == PWR_STANDBY) return;
	int n = t->npending;
	char held[MAX_PENDING][64];
	memcpy(held, t->pending, sizeof held);
	t->npending = 0;
	for (int i = 0; i < n; i++) {
		char params[160];
		snprintf(params, sizeof params,
		         "{\"deviceId\":\"%s\",\"commandId\":\"%s\",\"phase\":\"fire\"}",
		         t->id, held[i]);
		on_send("", params, params + strlen(params));
		if (t->npending > 0) {
			/* Still not ready (e.g. IP busy): stop; the rest stays queued
			 * behind the re-queued head. */
			for (int j = i + 1; j < n && t->npending < MAX_PENDING; j++)
				snprintf(t->pending[t->npending++], sizeof t->pending[0], "%s", held[j]);
			break;
		}
	}
	if (n) logmsg("TV %s: sent held command(s) after waking", t->id);
}

/* ================================================================== JSON output */

static void sb_tv(struct wbuf *s, const struct tv *t) {
	int pwr = tv_power(t);
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", t->id);
	wbuf_str(s, t->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"proto\":\"%s\",\"paired\":%s,\"ipPaired\":%s,"
	                "\"ipSupported\":%s,\"connected\":%s,\"standby\":%s,\"power\":\"%s\",\"volume\":%d,\"muted\":%s,\"activeInput\":",
	           t->host, t->mac, PROTO_NAMES[t->proto],
	           t->ws_token[0] ? "true" : "false",
	           t->ip_token[0] ? "true" : "false",
	           t->ip_state == 1 ? "true" : t->ip_state == 2 ? "false" : "null",
	           t->ws_connected && pwr != PWR_STANDBY ? "true" : "false",
	           pwr == PWR_STANDBY ? "true" : "false",
	           power_name(pwr),
	           t->volume, t->muted > 0 ? "true" : "false");
	wbuf_str(s, t->active_input);
	wbuf_printf(s, ",\"ipPort\":%d,\"cmdsSent\":%lu,\"connects\":%lu,\"error\":", t->ip_port, t->cmds, t->connects);
	wbuf_str(s, t->ws_connected ? "" : t->last_err);
	wbuf_printf(s, ",\"inputs\":[{\"id\":\"TV\",\"label\":\"TV (tuner)\"},"
	                "{\"id\":\"HDMI1\",\"label\":\"HDMI 1\"},{\"id\":\"HDMI2\",\"label\":\"HDMI 2\"},"
	                "{\"id\":\"HDMI3\",\"label\":\"HDMI 3\"},{\"id\":\"HDMI4\",\"label\":\"HDMI 4\"}]}");
}

/* ================================================================== IP Control JSON-RPC */

enum ip_outcome { IPO_OK, IPO_TRANSPORT, IPO_AUTH, IPO_UNSUPPORTED_PERM, IPO_UNSUPPORTED_TEMP, IPO_MODE_LOCKED, IPO_FAILED };

/* Parse a JSON-RPC reply body. On IPO_OK *result_out points into body. */
static enum ip_outcome ip_parse(const char *body, size_t blen, const char **result_out, const char **rend_out) {
	const char *end = body + blen;
	const char *rve = NULL;
	const char *res = j_obj_find(body, end, "result", &rve);
	const char *eve = NULL;
	const char *err = j_obj_find(body, end, "error", &eve);
	if (res && !err) {
		if (result_out) *result_out = res;
		if (rend_out) *rend_out = rve;
		return IPO_OK;
	}
	const char *eo = err ? err : body;
	const char *ee = err ? eve : end;
	int code = 0;
	j_obj_int(eo, ee, "code", &code);
	if (!err) {
		/* Some firmware answers with a bare {code,message} object. */
		const char *cve = NULL;
		if (!j_obj_find(body, end, "code", &cve)) return IPO_FAILED;
	}
	if (code == -32010 || code == -32700) return IPO_AUTH;
	if (code == -32001) return IPO_UNSUPPORTED_PERM;
	if (code == -32601) return IPO_UNSUPPORTED_TEMP;
	if (code == -32002 || code == -32003) return IPO_MODE_LOCKED;
	return IPO_FAILED;
}

static void ip_note_outcome(struct tv *t, enum ip_outcome oc, int port_used) {
	if (oc == IPO_OK) {
		t->ip_state = 1;
		if (port_used > 0) t->ip_port = port_used;
	} else if (oc == IPO_UNSUPPORTED_PERM) {
		t->ip_state = 2;
	} else if (oc == IPO_AUTH) {
		snprintf(t->last_err, sizeof t->last_err, "The TV rejected IP Control pairing; pair it again");
		mark_dirty(t);
	}
}

static int ip_preferred_port(const struct tv *t) {
	if (opt_ip_port > 0) return opt_ip_port;
	if (t && t->ip_port > 0) return t->ip_port;
	/* Model year from :8001 ("19_..." = 2019 -> :1515) when known. */
	if (t && t->model[0] >= '0' && t->model[0] <= '9' && t->model[1] >= '0' && t->model[1] <= '9' && t->model[2] == '_') {
		int year = (t->model[0] - '0') * 10 + (t->model[1] - '0');
		if (year <= 19) return opt_ip2019_port;
	}
	return opt_ip2020_port;
}

static int ip_other_port(int p) {
	return p == opt_ip2019_port ? opt_ip2020_port : opt_ip2019_port;
}

/* Build + start an IP Control request on r. method/params_json (params may be NULL for a bare get;
 * token is appended inside params when include_token). Returns 0 started, -1 not started. */
static int ip_start(struct http_req *r, struct tv *t, const char *method, const char *params_json,
                    const char *token, int include_token, int port, long long timeout_ms) {
	char body[1024];
	int n;
	if (include_token) {
		if (!token || !*token) return -1;
		if (params_json && *params_json)
			n = snprintf(body, sizeof body,
			             "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\",\"params\":{%s,\"AccessToken\":\"%s\"}}",
			             method, params_json, token);
		else
			n = snprintf(body, sizeof body,
			             "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\",\"params\":{\"AccessToken\":\"%s\"}}",
			             method, token);
	} else {
		n = snprintf(body, sizeof body, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"}", method);
	}
	if (n <= 0 || (size_t)n >= sizeof body) return -1;
	const char *host = t ? t->host : r->host;
	struct worker_http_header hdrs[1] = { { "Accept", "application/json" } };
	return http_start_req(r, t, HP_IP, host, port, 1, "POST", "/",
	                      hdrs, 1, "application/json", body, (size_t)n, timeout_ms);
}

/* Start an IP request for a TV send/poll. Keeps reply bookkeeping already stored in r by caller. */
static int tv_ip_try_start(struct tv *t, const char *method, const char *params_json, long long timeout_ms) {
	if (t->ip.in_use) return -1;
	if (!t->ip_token[0] || t->ip_state == 2) return -1;
	int port = ip_preferred_port(t);
	char reply_id[24], cmd[64], arg[64];
	snprintf(reply_id, sizeof reply_id, "%s", t->ip.reply_id);
	snprintf(cmd, sizeof cmd, "%s", t->ip.cmd);
	snprintf(arg, sizeof arg, "%s", t->ip.arg);
	int mute_next = t->ip.mute_next;
	if (ip_start(&t->ip, t, method, params_json, t->ip_token, 1, port, timeout_ms) < 0) return -1;
	snprintf(t->ip.reply_id, sizeof reply_id, "%s", reply_id);
	snprintf(t->ip.cmd, sizeof cmd, "%s", cmd);
	snprintf(t->ip.arg, sizeof arg, "%s", arg);
	t->ip.mute_next = mute_next;
	t->ip.is_pair = 0;
	return 0;
}

static void rest_parse(struct tv *t, const char *body, size_t blen);

static void tv_rest_start(struct tv *t) {
	if (t->rest.in_use || t->ip.in_use || t->upnp.in_use || t->upnp2.in_use) return;
	struct worker_http_header hdrs[1] = { { "Accept", "application/json" } };
	if (http_start_req(&t->rest, t, HP_REST, t->host, opt_rest_port, 0,
	                   "GET", "/api/v2/", hdrs, 1, NULL, NULL, 0, REST_TIMEOUT_MS) == 0) {
		t->rest.is_pair = 0;
	}
}

static void tv_ip_poll_start(struct tv *t) {
	if (t->ip.in_use || t->rest.in_use) return;
	if (!t->ip_token[0] || t->ip_state == 2) return;
	memset(&t->ip.reply_id, 0, sizeof t->ip.reply_id);
	snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", "poll");
	if (tv_ip_try_start(t, "getTVStates", NULL, HTTP_TIMEOUT_MS) == 0) {
		t->next_ip_poll = now_ms() + POLL_MS;
	}
}

static void tv_upnp_start(struct tv *t) {
	if (t->upnp.in_use || t->rest.in_use || t->ip.in_use) return;
	static const char *GETVOL =
		"<u:GetVolume xmlns:u=\"urn:schemas-upnp-org:service:RenderingControl:1\">"
		"<InstanceID>0</InstanceID><Channel>Master</Channel></u:GetVolume>";
	char inner[1024];
	snprintf(inner, sizeof inner,
	         "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	         "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	         "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	         "<s:Body>%s</s:Body></s:Envelope>", GETVOL);
	struct worker_http_header hdrs[2] = {
		{ "Content-Type", "text/xml; charset=\"utf-8\"" },
		{ "SOAPACTION", "\"urn:schemas-upnp-org:service:RenderingControl:1#GetVolume\"" }
	};
	http_start_req(&t->upnp, t, HP_UPNP_VOL, t->host, opt_upnp_port, 0,
	               "POST", "/upnp/control/RenderingControl1", hdrs, 2,
	               NULL, inner, strlen(inner), REST_TIMEOUT_MS);
}

static void tv_upnp_mute_start(struct tv *t) {
	if (t->upnp2.in_use || t->upnp.in_use) return;
	static const char *GETMUTE =
		"<u:GetMute xmlns:u=\"urn:schemas-upnp-org:service:RenderingControl:1\">"
		"<InstanceID>0</InstanceID><Channel>Master</Channel></u:GetMute>";
	char inner[1024];
	snprintf(inner, sizeof inner,
	         "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	         "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	         "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	         "<s:Body>%s</s:Body></s:Envelope>", GETMUTE);
	struct worker_http_header hdrs[2] = {
		{ "Content-Type", "text/xml; charset=\"utf-8\"" },
		{ "SOAPACTION", "\"urn:schemas-upnp-org:service:RenderingControl:1#GetMute\"" }
	};
	http_start_req(&t->upnp2, t, HP_UPNP_MUTE, t->host, opt_upnp_port, 0,
	               "POST", "/upnp/control/RenderingControl1", hdrs, 2,
	               NULL, inner, strlen(inner), REST_TIMEOUT_MS);
}

/* ================================================================== pairing (two Allow prompts) */

enum { PST_IDLE, PST_CONNECTING, PST_PROMPT_IP, PST_PROMPT_WS, PST_PAIRED, PST_DENIED, PST_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "prompt_ip", "prompt_ws", "paired", "denied", "failed" };

enum { PAIR_S_REST, PAIR_S_IP, PAIR_S_WS, PAIR_S_DONE };

static struct {
	int state;
	int stage;
	char tv_id[TV_ID_MAX];
	char host[16];
	char mac[18];
	char name[65];
	char error[192];
	long long started;
	char ip_token[TOKEN_MAX];
	int ip_port;
	int ip_supported; /* -1 unknown, 0 no, 1 yes */
	char ws_token[TOKEN_MAX];
	struct worker_ws *c;
	struct http_req http;
	int tried_fallback;
	int skip_ip;
	int saving;
	unsigned save_gen;
} pair;

static void pair_begin_ip(void);
static void pair_begin_ws(int use_tls);
static void pair_close_transports(void);

static void pair_fail(int state, const char *why) {
	pair_close_transports();
	pair.state = state;
	pair.stage = PAIR_S_DONE;
	snprintf(pair.error, sizeof pair.error, "%s", why ? why : "pairing failed");
	logmsg("pairing with %s (%s): %s", pair.host, PSTATE[state], pair.error);
}

static void pair_close_transports(void) {
	if (pair.c && pair.c->fd >= 0) worker_ws_close(pair.c, "pairing ended");
	if (pair.http.in_use) http_close_req(&pair.http);
}

static struct tv *pair_target(void) {
	if (pair.tv_id[0]) {
		struct tv *t = tv_by_id(pair.tv_id);
		if (t) return t;
	}
	return tv_by_host(pair.host);
}

/* After REST info (or its failure): learn MAC/model, then IP Control. */
static void pair_after_rest(void) {
	pair.stage = PAIR_S_IP;
	if (pair.skip_ip) {
		pair.ip_supported = 0;
		pair_begin_ws(1);
		return;
	}
	pair_begin_ip();
}

static int pair_ip_start_now(int port);

static void pair_begin_ip(void) {
	if (pair.http.in_use) http_close_req(&pair.http);
	struct tv *t = pair_target();
	int port;
	if (opt_ip_port > 0) port = opt_ip_port;
	else if (t && t->ip_port > 0) port = t->ip_port;
	else if (pair.ip_port > 0) port = pair.ip_port;
	else if (t && t->model[0] && t->model[2] == '_') {
		int year = (t->model[0] - '0') * 10 + (t->model[1] - '0');
		port = year <= 19 ? opt_ip2019_port : opt_ip2020_port;
	}
	else port = opt_ip2020_port;
	if (pair_ip_start_now(port) < 0) {
		/* Could not even start (bad host): treat as "no IP Control here". */
		pair.ip_supported = 0;
		pair_begin_ws(1);
	}
}

/* ip_start for pairing needs the host in the request struct; do it explicitly. */
static int pair_ip_start_now(int port) {
	const char *body = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"createAccessToken\"}";
	struct worker_http_header hdrs[1] = { { "Accept", "application/json" } };
	if (http_start_req(&pair.http, NULL, HP_IP, pair.host, port, 1, "POST", "/",
	                   hdrs, 1, "application/json", body, strlen(body), IP_PAIR_TIMEOUT_MS) < 0)
		return -1;
	pair.http.is_pair = 1;
	pair.http.stage = 0;
	pair.ip_port = port;
	pair.state = PST_PROMPT_IP;
	pair.started = now_ms();
	return 0;
}

static void pair_ws_close(void *owner, const char *why) {
	(void)owner;
	(void)why;
	/* worker_ws has already closed the socket. The original main loop acted
	 * on the next tick; set the same state so on_tick's fallback sees it. */
	if (pair.state == PST_PAIRED || pair.stage != PAIR_S_WS || pair.saving) return;
	if (pair.c && pair.c->use_tls && !pair.tried_fallback) return;
	char msg[192];
	snprintf(msg, sizeof msg,
	         "Could not reach the TV at %s (%s). Is it powered on and on the LAN?",
	         pair.host, pair.c && pair.c->error[0] ? pair.c->error : "connection closed");
	pair_fail(PST_FAILED, msg);
}

static void pair_ws_up(void *owner) {
	(void)owner;
	DBG("pairing with %s: WebSocket up, waiting for Allow on the TV", pair.host);
}

static void pair_ws_text(void *owner, const char *text, size_t len) {
	(void)owner;
	const char *end = text + len;
	char event[64] = "";
	j_obj_str(text, end, "event", event, sizeof event);
	const char *dend = NULL;
	const char *data = j_obj_find(text, end, "data", &dend);
	if (!strcmp(event, "ms.channel.unauthorized")) {
		pair_fail(PST_DENIED, "Pairing was declined on the TV. Try again and choose Allow on the TV.");
		return;
	}
	if (!strcmp(event, "ms.channel.connect")) {
		char tok[TOKEN_MAX] = "";
		if (data && j_obj_str(data, dend, "token", tok, sizeof tok) == 0 && valid_token(tok, sizeof tok)) {
			snprintf(pair.ws_token, sizeof pair.ws_token, "%s", tok);
			secure_zero(tok, sizeof tok);
			/* Save through pair_save_done flow. */
			struct tv *t = pair_target();
			int existed = (t != NULL);
			if (!t) {
				for (int i = 0; i < MAX_TVS && !t; i++)
					if (!tvs[i].used) t = &tvs[i];
			}
			if (!t) {
				pair_fail(PST_FAILED, "Already paired with the maximum number of Samsung TVs (8).");
				return;
			}
			if (!existed) {
				memset(t, 0, sizeof *t);
				make_tv_id(t->id);
				t->backoff = 1000;
				t->volume = -1;
				t->muted = -1;
			}
			snprintf(t->host, sizeof t->host, "%s", pair.host);
			if (pair.mac[0]) snprintf(t->mac, sizeof t->mac, "%s", pair.mac);
			snprintf(t->name, sizeof t->name, "%s",
			         pair.name[0] ? pair.name : (t->name[0] ? t->name : "Samsung TV"));
			sanitize_name(t->name);
			snprintf(t->ws_token, sizeof t->ws_token, "%s", pair.ws_token);
			t->ws_revoked = 0;
			if (pair.ip_supported == 1 && pair.ip_token[0]) {
				snprintf(t->ip_token, sizeof t->ip_token, "%s", pair.ip_token);
				t->ip_port = pair.ip_port;
				t->ip_state = 1;
			} else if (pair.ip_supported == 0) {
				t->ip_token[0] = 0;
				if (existed && !pair.skip_ip) {
					/* IP pairing was attempted and refused/unreachable: keep any old token? The TV answered
					 * without IP Control, so an old token cannot exist on this host. Clear. */
					t->ip_state = 2;
				} else if (!existed) {
					t->ip_state = 2;
				}
			}
			t->proto = PROTO_AUTO;
			t->prefer_ws = pair.c && pair.c->use_tls ? 0 : 1;
			t->used = 1;
			mark_dirty(t);
			if (t->c && t->c->fd >= 0) worker_ws_close(t->c, "re-paired");
			t->ws_connected = 0;
			snprintf(pair.tv_id, sizeof pair.tv_id, "%s", t->id);
			pair.saving = 1;
			pair.save_gen = tvs_request_save();
			if (pair.c) worker_ws_close(pair.c, "paired");
			return;
		}
		if (data) {
			/* Connected without a token (already-trusted): treat as paired with no new token. */
			struct tv *t = pair_target();
			if (t && t->ws_token[0]) {
				pair.state = PST_PAIRED;
				pair.error[0] = 0;
				if (pair.c) worker_ws_close(pair.c, "paired");
				return;
			}
		}
	}
}

static void pair_save_done(int ok) {
	if (!pair.saving) return;
	pair.saving = 0;
	if (pair.state != PST_PROMPT_WS && pair.state != PST_PROMPT_IP && pair.state != PST_CONNECTING) return;
	struct tv *t = tv_by_id(pair.tv_id);
	if (!ok || !t) {
		pair_fail(PST_FAILED, "Could not save the paired TV on the hub.");
		return;
	}
	t->backoff = 1000;
	t->next_attempt = 0;
	t->next_rest_poll = 0;
	mark_dirty(t);
	pair.state = PST_PAIRED;
	pair.stage = PAIR_S_DONE;
	pair.error[0] = 0;
	logmsg("paired TV %s (%s) at %s (ipControl=%s)", t->id, t->name, t->host,
	       t->ip_token[0] ? "yes" : "no");
}

static void pair_begin_ws(int use_tls) {
	if (pair.http.in_use) http_close_req(&pair.http);
	if (!pair.c) {
		pair.c = calloc(1, sizeof *pair.c);
		if (!pair.c) { pair_fail(PST_FAILED, "out of memory"); return; }
		pair.c->fd = -1;
	}
	int port = use_tls ? opt_ws_port : opt_ws1_port;
	pair.stage = PAIR_S_WS;
	pair.state = PST_PROMPT_WS;
	pair.started = now_ms();
	char name_b64[64];
	b64_encode(name_b64, (const unsigned char *)"MelodiousHub", strlen("MelodiousHub"));
	char path[384];
	snprintf(path, sizeof path, "/api/v2/channels/samsung.remote.control?name=%s", name_b64);
	if (worker_ws_open(pair.c, g_ctx, pair.host, port, path, use_tls,
	                   pair_ws_up, pair_ws_text, pair_ws_close, NULL) < 0) {
		if (use_tls && !pair.tried_fallback) {
			pair.tried_fallback = 1;
			pair_begin_ws(0);
			return;
		}
		char why[192];
		snprintf(why, sizeof why,
		         "Could not reach the TV at %s (%s). Is it powered on and on the LAN?",
		         pair.host, pair.c->error);
		pair_fail(PST_FAILED, why);
	}
}

static void pair_rest_start(void) {
	struct worker_http_header hdrs[1] = { { "Accept", "application/json" } };
	pair.stage = PAIR_S_REST;
	pair.state = PST_CONNECTING;
	pair.started = now_ms();
	if (http_start_req(&pair.http, NULL, HP_REST, pair.host, opt_rest_port, 0,
	                   "GET", "/api/v2/", hdrs, 1, NULL, NULL, 0, REST_TIMEOUT_MS) < 0) {
		pair_after_rest();
		return;
	}
	pair.http.is_pair = 1;
}

/* ================================================================== REST info parsing */

static void rest_parse(struct tv *t, const char *body, size_t blen) {
	const char *end = body + blen;
	const char *dend = NULL;
	const char *dev = j_obj_find(body, end, "device", &dend);
	const char *o = dev ? dev : body;
	const char *oe = dev ? dend : end;
	char ps[32] = "";
	if (j_obj_str(o, oe, "PowerState", ps, sizeof ps) == 0 && ps[0]) {
		int np = !strcasecmp(ps, "on") ? PWR_ON : !strcasecmp(ps, "standby") ? PWR_STANDBY : PWR_ON;
		if (np != t->rest_power) {
			logmsg("TV %s: power %s (REST)", t->id, power_name(np));
			mark_dirty(t);
		}
		t->rest_power = np;
		t->rest_power_at = now_ms();
		if (np == PWR_ON) t->waking_until = 0;
	}
	char mac[32] = "", norm[18] = "";
	if (j_obj_str(o, oe, "wifiMac", mac, sizeof mac) == 0 && mac[0] &&
	    normalize_mac(mac, norm) == 0 && norm[0] && !t->mac[0]) {
		snprintf(t->mac, sizeof t->mac, "%s", norm);
		logmsg("TV %s: learned MAC %s from the TV", t->id, t->mac);
		tvs_request_save();
	}
	char model[48] = "";
	if (j_obj_str(o, oe, "model", model, sizeof model) == 0 && model[0]) {
		if (strcmp(model, t->model)) {
			snprintf(t->model, sizeof t->model, "%s", model);
			mark_dirty(t);
		}
	}
	if (t->rest_power == PWR_ON) tv_flush_pending(t);
}

/* ================================================================== JSON output helpers (IPC) */

/* ================================================================== hub IPC + brokered vault (SDK) */

#define WAITERS 4
#define SAVE_WAIT_MS 3500

static void reply_result(const char *id_raw, const char *result_obj) {
	if (!id_raw || !id_raw[0]) return; /* silent execution (flushed held commands) */
	if (g_ctx) worker_reply_ok(g_ctx, id_raw, result_obj);
}

static void reply_error(const char *id_raw, const char *code, const char *message) {
	if (!id_raw || !id_raw[0]) return;
	if (g_ctx) worker_reply_err(g_ctx, id_raw, code, message);
}

static void reply_sent(const char *id_raw) { reply_result(id_raw, "{\"outcome\":\"sent\"}"); }
static void reply_queued(const char *id_raw) { reply_result(id_raw, "{\"outcome\":\"queued\"}"); }

/* ---- brokered calls (vault, ARP, Wake-on-LAN) ---- */

static void on_vault_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user);

static int vault_loaded;
static int vault_get_inflight;
static long long vault_get_retry_at;

static unsigned save_req_gen;
static unsigned save_inflight_gen;
static int save_tries;
static long long save_retry_at;

struct waiter {
	int used;
	char id_raw[24];
	int kind;
	unsigned gen;
	long long deadline;
	char tv_id[TV_ID_MAX];
	int found;
};
enum { W_SETTINGS = 1, W_UNPAIR = 2 };
static struct waiter waiters[WAITERS];
static unsigned cfg_revision = 1;

static void kick_save(void) {
	if (!g_ctx || !vault_loaded || save_inflight_gen || save_req_gen == 0 || worker_minor(g_ctx) < 1) return;
	if (now_ms() < save_retry_at) return;
	char tsv[MAX_TVS * 512];
	size_t n = tvs_serialize(tsv, sizeof tsv);
	if (worker_vault_set_now(g_ctx, "tvs.tsv", tsv, n, on_vault_saved,
	                         (void *)(uintptr_t)save_req_gen) == 0)
		save_inflight_gen = save_req_gen;
	else
		save_retry_at = now_ms() + 500;
	secure_zero(tsv, sizeof tsv);
}

static unsigned tvs_request_save(void) {
	cfg_revision++;
	++save_req_gen;
	save_tries = 0;
	save_retry_at = 0;
	kick_save();
	return save_req_gen;
}

static void waiter_finish(struct waiter *w, int ok);

static void save_done(unsigned gen, int ok) {
	if (pair.saving && gen >= pair.save_gen) pair_save_done(ok);
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && gen >= waiters[i].gen) waiter_finish(&waiters[i], ok);
}

static const char SAVE_FAIL_MSG[] = "Could not save TV configuration on the hub.";

static void waiter_finish(struct waiter *w, int ok) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	if (!ok) {
		reply_error(w->id_raw, "failed", SAVE_FAIL_MSG);
	} else if (w->kind == W_SETTINGS) {
		struct tv *t = tv_by_id(w->tv_id);
		wbuf_printf(&s, "{\"tv\":");
		if (t) sb_tv(&s, t); else wbuf_printf(&s, "null");
		wbuf_printf(&s, "}");
		if (!s.over && s.b) reply_result(w->id_raw, s.b);
		else reply_error(w->id_raw, "failed", "The TV list is too large to send.");
	} else {
		reply_result(w->id_raw, w->found ? "{}" : "{\"note\":\"no such TV\"}");
	}
	wbuf_free(&s);
	w->used = 0;
}

static struct waiter *waiter_add(const char *id_raw, int kind, unsigned gen, const char *tv_id, int found) {
	for (int i = 0; i < WAITERS; i++) {
		if (waiters[i].used) continue;
		struct waiter *w = &waiters[i];
		memset(w, 0, sizeof *w);
		w->used = 1;
		snprintf(w->id_raw, sizeof w->id_raw, "%s", id_raw);
		w->kind = kind;
		w->gen = gen;
		w->deadline = now_ms() + SAVE_WAIT_MS;
		snprintf(w->tv_id, sizeof w->tv_id, "%s", tv_id ? tv_id : "");
		w->found = found;
		return w;
	}
	return NULL;
}

static void on_vault_loaded(struct worker_ctx *ctx, int ok, const char *key,
                            const void *data, size_t len, void *user) {
	(void)key;
	(void)user;
	vault_get_inflight = 0;
	if (!ok) {
		vault_get_retry_at = now_ms() + 2000;
		return;
	}
	if (data && len) {
		char *copy = malloc(len + 1);
		if (copy) {
			memcpy(copy, data, len);
			copy[len] = 0;
			tvs_parse(copy);
			secure_zero(copy, len + 1);
			free(copy);
		}
	}
	vault_loaded = 1;
	worker_set_ready(ctx, 1);
	if (save_req_gen) kick_save();
}

static void vault_load_start(struct worker_ctx *ctx) {
	if (vault_loaded || vault_get_inflight || worker_minor(ctx) < 0) return;
	if (worker_minor(ctx) < 1) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
		return;
	}
	if (now_ms() < vault_get_retry_at) return;
	if (worker_vault_get(ctx, "tvs.tsv", on_vault_loaded, NULL) == 0)
		vault_get_inflight = 1;
	else
		vault_get_retry_at = now_ms() + 500;
}

static void on_vault_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user) {
	(void)ctx; (void)key; (void)data; (void)len;
	unsigned gen = (unsigned)(uintptr_t)user;
	save_inflight_gen = 0;
	if (!ok) {
		if (++save_tries < 3) {
			save_retry_at = now_ms() + 2000;
			return;
		}
		save_done(gen, 0);
	} else {
		save_tries = 0;
		save_done(gen, 1);
	}
	if (save_req_gen > gen) kick_save();
}

static void on_arp_done(struct worker_ctx *ctx, int ok, const char *ip,
                        const void *data, size_t len, void *user) {
	(void)ctx; (void)ip;
	const char *tv_id = user;
	if (!ok || !data || !len || !tv_id) return;
	struct tv *t = tv_by_id(tv_id);
	if (t && !t->mac[0]) {
		snprintf(t->mac, sizeof t->mac, "%.*s", (int)len, (const char *)data);
		tvs_request_save();
	}
}

static void broker_arp(struct tv *t) {
	if (worker_arp_lookup(g_ctx, t->host, on_arp_done, t->id) == 0)
		t->arp_asked = 1;
}

/* ---- hub request parameter helpers ---- */

static const char *p_find(const char *params, const char *pend, const char *key, const char **ve) {
	const char *vals = NULL, *vend = NULL;
	const char *v = j_obj_find(params, pend, key, ve);
	if (v) return v;
	vals = j_obj_find(params, pend, "values", &vend);
	return vals ? j_obj_find(vals, vend, key, ve) : NULL;
}

static int p_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}

static int p_int(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	char buf[32];
	if (!v || v >= ve || (size_t)(ve - v) >= sizeof buf) return -1;
	memcpy(buf, v, (size_t)(ve - v));
	buf[ve - v] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e) return -1;
	*out = (int)val;
	return 0;
}

static int p_bool(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	if (!v) return -1;
	if (ve - v == 4 && !memcmp(v, "true", 4)) { *out = 1; return 0; }
	if (ve - v == 5 && !memcmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}

static void p_tv_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (p_str(params, pend, "deviceId", id, cap) < 0 || !id[0]) p_str(params, pend, "id", id, cap);
}

static const char *code_for(const char *err) {
	if (strstr(err, "Unknown")) return "invalid";
	if (strstr(err, "No MAC") || strstr(err, "Invalid") || strstr(err, "required")) return "invalid";
	if (strstr(err, "not paired") || strstr(err, "not connected") || strstr(err, "standby") ||
	    strstr(err, "still waking") || strstr(err, "rejected")) return "unavailable";
	return "failed";
}

/* ================================================================== command execution */

/* WS key send with waking-queue handling. Returns 0 sent/queued, -1 error filled. */
static int ws_key_or_queue(struct tv *t, const char *cmd, const char *key, const char *ws_cmd,
                           char *err, size_t errlen) {
	if (!t->ws_token[0]) {
		snprintf(err, errlen, "TV %s is not paired yet. Pair it first.", t->name);
		return -1;
	}
	long long now = now_ms();
	if (t->waking_until > now && (!t->ws_connected || !tv_is_on(t))) {
		if (!strcasecmp(cmd, "poweroff")) {
			t->npending = 0;
		} else if (t->npending < MAX_PENDING) {
			snprintf(t->pending[t->npending++], sizeof t->pending[0], "%s", cmd);
			DBG("TV %s: holding %s until it wakes", t->id, cmd);
			return 0;
		} else {
			snprintf(err, errlen, "TV %s is still waking up.", t->name);
			return -1;
		}
	}
	if (!t->ws_connected || !t->c || t->c->fd < 0) {
		if (t->next_attempt > now + 1000) { t->backoff = 1000; t->next_attempt = now; }
		snprintf(err, errlen, "TV %s is not connected (unreachable or turned off).", t->name);
		return -1;
	}
	if (tv_power(t) == PWR_STANDBY) {
		if (!strcasecmp(cmd, "poweroff")) return 0;
		snprintf(err, errlen, "TV %s is off (standby). Power On wakes it.", t->name);
		return -1;
	}
	if (tv_ws_frame_key(t, key, ws_cmd) < 0) {
		snprintf(err, errlen, "Failed to queue %s.", cmd);
		return -1;
	}
	if (!strcmp(ws_cmd, "Press")) {
		snprintf(t->held_key, sizeof t->held_key, "%s", key);
		t->held_at = now_ms();
	}
	t->cmds++;
	return 0;
}

static void on_send(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "", cmd[128] = "", phase[16] = "fire", err[192] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	j_obj_str(params, pend, "commandId", cmd, sizeof cmd);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	struct tv *t = tv_by_id(dev);
	if (!cmd[0]) { reply_error(id_raw, "invalid", "Command is required."); return; }
	if (!t) { reply_error(id_raw, "invalid", "No such Samsung TV."); return; }

	/* Release: undo a WS Press; IP-routed presses were one-shot, nothing to undo. */
	if (!strcmp(phase, "release")) {
		if (t->held_key[0] && t->ws_connected) {
			tv_ws_frame_key(t, t->held_key, "Release");
			t->cmds++;
		}
		t->held_key[0] = 0;
		reply_sent(id_raw);
		return;
	}
	const char *ws_cmd = !strcmp(phase, "press") || !strcmp(phase, "hold") ? "Press" : "Click";

	/* PowerOn: Wake-on-LAN, repeated while waking (main loop). */
	if (!strcasecmp(cmd, "poweron")) {
		if (tv_is_on(t) && t->ws_connected) { reply_sent(id_raw); return; }
		long long now = now_ms();
		int woke = 0;
		if (t->mac[0]) { send_wol(t->mac); woke = 1; }
		t->last_wol = now;
		t->waking_until = now + WOL_WAKE_WINDOW_MS;
		t->backoff = 1000;
		t->next_attempt = now + 500;
		t->cmds++;
		if (woke) { reply_sent(id_raw); return; }
		/* No MAC: try IP Control powerOn, else a clear error. */
		if (t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use) {
			snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
			snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", "poweron");
			if (tv_ip_try_start(t, "powerControl", "\"power\":\"powerOn\"", HTTP_TIMEOUT_MS) == 0) {
				t->cmds++;
				mark_dirty(t);
				return; /* reply lands with the IP completion */
			}
		}
		snprintf(err, sizeof err, "No MAC address configured for Wake-on-LAN on %s, so Power On cannot wake it. Add the MAC address or enable Power On with Mobile.", t->name);
		reply_error(id_raw, code_for(err), err);
		return;
	}

	/* PowerToggle when disconnected: wake via WoL when a MAC is configured,
	 * required? else error. When connected: KEY_POWER. */
	if (!strcasecmp(cmd, "powertoggle") && (!t->ws_connected || !tv_is_on(t))) {
		if (!t->mac[0]) {
			snprintf(err, sizeof err, "TV %s is not connected and has no MAC address for Wake-on-LAN.", t->name);
			reply_error(id_raw, code_for(err), err);
			return;
		}
		long long now = now_ms();
		send_wol(t->mac);
		t->last_wol = now;
		t->waking_until = now + WOL_WAKE_WINDOW_MS;
		t->backoff = 1000;
		t->next_attempt = now + 500;
		t->cmds++;
		reply_sent(id_raw);
		return;
	}

	if (!t->ws_token[0] && !t->ip_token[0]) {
		snprintf(err, sizeof err, "TV %s is not paired yet. Pair it first.", t->name);
		reply_error(id_raw, code_for(err), err);
		return;
	}

	/* Hold commands during wake so an activity's input lands after PowerOn. */
	long long now = now_ms();
	int waking = t->waking_until > now && (!t->ws_connected || !tv_is_on(t));
	if (waking && strcasecmp(cmd, "poweroff")) {
		if (t->npending < MAX_PENDING) {
			snprintf(t->pending[t->npending++], sizeof t->pending[0], "%s", cmd);
			reply_queued(id_raw);
			return;
		}
		snprintf(err, sizeof err, "TV %s is still waking up.", t->name);
		reply_error(id_raw, code_for(err), err);
		return;
	}
	if (waking && !strcasecmp(cmd, "poweroff")) t->npending = 0;

	/* Discrete PowerOff: IP Control first, WS KEY_POWER fallback (in completion). */
	if (!strcasecmp(cmd, "poweroff")) {
		if (tv_power(t) == PWR_STANDBY) { reply_sent(id_raw); return; }
		if (t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use) {
			snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
			snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", "poweroff");
			if (tv_ip_try_start(t, "powerControl", "\"power\":\"powerOff\"", HTTP_TIMEOUT_MS) == 0) {
				t->cmds++;
				return;
			}
		}
		if (ws_key_or_queue(t, cmd, "KEY_POWER", "Click", err, sizeof err) == 0) {
			t->rest_power = t->rest_power == PWR_UNKNOWN ? PWR_UNKNOWN : t->rest_power;
			reply_sent(id_raw);
		} else {
			reply_error(id_raw, code_for(err), err);
		}
		return;
	}

	/* Inputs: IP inputSourceControl, WS KEY_HDMI* fallback. */
	{
		char src[16];
		const char *wskey = NULL;
		if (input_source_for(cmd, src, &wskey) == 0) {
			if (t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use) {
				char params[64];
				snprintf(params, sizeof params, "\"inputSource\":\"%s\"", src);
				snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
				snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", cmd);
				snprintf(t->ip.arg, sizeof t->ip.arg, "%s", src);
				if (tv_ip_try_start(t, "inputSourceControl", params, HTTP_TIMEOUT_MS) == 0) {
					t->cmds++;
					return;
				}
			}
			if (ws_key_or_queue(t, cmd, wskey, ws_cmd, err, sizeof err) == 0) {
				snprintf(t->active_input, sizeof t->active_input, "%s", src);
				mark_dirty(t);
				reply_sent(id_raw);
			} else {
				reply_error(id_raw, code_for(err), err);
			}
			return;
		}
	}

	/* Volume step + mute toggle: IP first, WS fallback. */
	if (!strcasecmp(cmd, "volumeup") || !strcasecmp(cmd, "volumedown")) {
		const char *ctl = !strcasecmp(cmd, "volumeup") ? "volumeUp" : "volumeDn";
		const char *wskey = !strcasecmp(cmd, "volumeup") ? "KEY_VOLUP" : "KEY_VOLDOWN";
		if (t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use) {
			char params[64];
			snprintf(params, sizeof params, "\"control\":\"%s\"", ctl);
			snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
			snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", cmd);
			if (tv_ip_try_start(t, "volumeUpDnControl", params, HTTP_TIMEOUT_MS) == 0) {
				t->cmds++;
				return;
			}
		}
		if (ws_key_or_queue(t, cmd, wskey, ws_cmd, err, sizeof err) == 0) reply_sent(id_raw);
		else reply_error(id_raw, code_for(err), err);
		return;
	}
	if (!strcasecmp(cmd, "mute")) {
		if (t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use) {
			snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
			snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", "mute");
			t->ip.mute_next = 0;
			if (tv_ip_try_start(t, "muteControl", NULL, HTTP_TIMEOUT_MS) == 0) {
				t->cmds++;
				return;
			}
		}
		if (ws_key_or_queue(t, cmd, "KEY_MUTE", ws_cmd, err, sizeof err) == 0) {
			t->muted = t->muted >= 0 ? !t->muted : 1;
			mark_dirty(t);
			reply_sent(id_raw);
		} else {
			reply_error(id_raw, code_for(err), err);
		}
		return;
	}

	/* Plain remote keys over the WS remote; IP remoteKeyControl only when the
	 * socket is down but IP Control pairing exists. */
	{
		const char *key = key_for(cmd);
		if (!key) {
			snprintf(err, sizeof err, "Unknown Samsung command: %s", cmd);
			reply_error(id_raw, code_for(err), err);
			return;
		}
		if (ws_key_or_queue(t, cmd, key, ws_cmd, err, sizeof err) == 0) {
			int queued = t->npending > 0;
			reply_result(id_raw, queued && !t->ws_connected ? "{\"outcome\":\"queued\"}" : "{\"outcome\":\"sent\"}");
			return;
		}
		/* WS unavailable: IP remoteKeyControl as a last resort (click only). */
		if (!strcmp(ws_cmd, "Click") && t->ip_token[0] && t->ip_state != 2 && !t->ip.in_use &&
		    tv_power(t) != PWR_STANDBY) {
			char params[80];
			snprintf(params, sizeof params, "\"remoteKey\":\"%s\"", key);
			snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", id_raw);
			snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", cmd);
			snprintf(t->ip.arg, sizeof t->ip.arg, "%s", key);
			if (tv_ip_try_start(t, "remoteKeyControl", params, HTTP_TIMEOUT_MS) == 0) {
				t->cmds++;
				return;
			}
		}
		reply_error(id_raw, code_for(err), err);
		return;
	}
}

/* Fallback after an IP Control send failed: WS keys, or the error to report. */
static void ip_send_fallback(struct tv *t, struct http_req *r, enum ip_outcome oc, const char *why) {
	char cmd[64], arg[64], id_raw[24];
	snprintf(cmd, sizeof cmd, "%s", r->cmd);
	snprintf(arg, sizeof arg, "%s", r->arg);
	snprintf(id_raw, sizeof id_raw, "%s", r->reply_id);
	char err[192] = "";
	if (oc == IPO_UNSUPPORTED_PERM) {
		/* Remember per-method support coarsely: input/volume/power share ip_state=2 only
		 * when the method itself is the unsupported one; recorded by caller already. */
	}
	if (!strcasecmp(cmd, "poweroff")) {
		if (ws_key_or_queue(t, cmd, "KEY_POWER", "Click", err, sizeof err) == 0) {
			reply_sent(id_raw);
			return;
		}
	} else if (!strcasecmp(cmd, "poweron")) {
		snprintf(err, sizeof err, "The TV did not answer IP Control power-on (%s).", why);
	} else if (!strcasecmp(cmd, "mute")) {
		if (ws_key_or_queue(t, cmd, "KEY_MUTE", "Click", err, sizeof err) == 0) {
			t->muted = t->muted >= 0 ? !t->muted : 1;
			mark_dirty(t);
			reply_sent(id_raw);
			return;
		}
	} else if (!strcasecmp(cmd, "volumeup") || !strcasecmp(cmd, "volumedown")) {
		const char *k = !strcasecmp(cmd, "volumeup") ? "KEY_VOLUP" : "KEY_VOLDOWN";
		if (ws_key_or_queue(t, cmd, k, "Click", err, sizeof err) == 0) {
			reply_sent(id_raw);
			return;
		}
	} else if (arg[0] && (!strncasecmp(cmd, "input", 5))) {
		const char *wk = !strcmp(arg, "TV") ? "KEY_TV" : NULL;
		char src[16];
		const char *wk2 = NULL;
		if (input_source_for(cmd, src, &wk2) == 0) wk = wk2;
		if (wk && ws_key_or_queue(t, cmd, wk, "Click", err, sizeof err) == 0) {
			snprintf(t->active_input, sizeof t->active_input, "%s", arg);
			mark_dirty(t);
			reply_sent(id_raw);
			return;
		}
	} else if (arg[0]) {
		if (ws_key_or_queue(t, cmd, arg, "Click", err, sizeof err) == 0) {
			reply_sent(id_raw);
			return;
		}
	}
	if (!err[0]) snprintf(err, sizeof err, "TV %s did not answer (%s).", t->name, why);
	reply_error(id_raw, code_for(err), err);
	(void)why;
}

static void on_state_get(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct wbuf s;
	if (dev[0]) {
		struct tv *t = tv_by_id(dev);
		if (!t) { reply_error(id_raw, "invalid", "No such Samsung TV."); return; }
		wbuf_init(&s, 4096);
		sb_tv(&s, t);
	} else {
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_printf(&s, "{\"version\":\"%s\",\"tvs\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_TVS; i++) {
			if (!tvs[i].used) continue;
			if (!first) wbuf_printf(&s, ",");
			sb_tv(&s, &tvs[i]);
			first = 0;
		}
		wbuf_printf(&s, "]}");
	}
	if (s.over || !s.b) reply_error(id_raw, "failed", "The TV list is too large to send.");
	else reply_result(id_raw, s.b);
	wbuf_free(&s);
}

static void pair_json(struct wbuf *s) {
	struct tv *t = pair.tv_id[0] ? tv_by_id(pair.tv_id) : pair_target();
	wbuf_printf(s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.tv_id, pair.host);
	wbuf_str(s, pair.name);
	wbuf_printf(s, ",\"paired\":%s,\"ipPaired\":%s,\"ipSupported\":%s,\"mac\":\"%s\",\"error\":",
	           (t && t->ws_token[0]) ? "true" : "false",
	           (t && t->ip_token[0]) ? "true" : "false",
	           pair.ip_supported == 1 ? "true" : pair.ip_supported == 0 ? "false" : "null",
	           t && t->mac[0] ? t->mac : pair.mac);
	wbuf_str(s, pair.error);
	wbuf_printf(s, "}");
}

static void reply_pair(const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	pair_json(&s);
	if (!s.over) reply_result(id_raw, s.b);
	wbuf_free(&s);
}

static const char MSG_BAD_HOST[] = "Enter the TV's IPv4 address, such as 192.168.1.40.";
static const char MSG_BAD_MAC[] = "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
static const char MSG_BAD_PROTO[] = "proto must be auto, wss, or ws.";
static const char MSG_FULL[] = "This hub already has 8 Samsung TVs.";

static void on_pair_start(const char *id_raw, const char *params, const char *pend) {
	char id[TV_ID_MAX] = "", host[32] = "", mac[32] = "", name[65] = "", proto_s[16] = "";
	int skip_ip = 0;
	p_tv_id(params, pend, id, sizeof id);
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "mac", mac, sizeof mac);
	p_str(params, pend, "name", name, sizeof name);
	p_str(params, pend, "proto", proto_s, sizeof proto_s);
	p_bool(params, pend, "skipIpControl", &skip_ip);

	struct tv *existing = id[0] ? tv_by_id(id) : NULL;
	if (existing && !host[0]) snprintf(host, sizeof host, "%s", existing->host);
	if (existing && !name[0]) snprintf(name, sizeof name, "%s", existing->name);
	if (existing && !mac[0]) snprintf(mac, sizeof mac, "%s", existing->mac);

	if (!valid_ipv4(host)) { reply_error(id_raw, "invalid", MSG_BAD_HOST); return; }
	char norm_mac[18] = "";
	if (mac[0] && normalize_mac(mac, norm_mac) < 0) { reply_error(id_raw, "invalid", MSG_BAD_MAC); return; }
	if (proto_s[0] && proto_from_str(proto_s) < 0) { reply_error(id_raw, "invalid", MSG_BAD_PROTO); return; }
	if (!existing && !tv_by_host(host) && tv_count() >= MAX_TVS) { reply_error(id_raw, "conflict", MSG_FULL); return; }

	pair_close_transports();
	memset(pair.error, 0, sizeof pair.error);
	pair.saving = 0;
	pair.ip_token[0] = 0;
	pair.ws_token[0] = 0;
	pair.ip_supported = -1;
	pair.tried_fallback = 0;
	pair.skip_ip = skip_ip;
	snprintf(pair.tv_id, sizeof pair.tv_id, "%s", existing ? existing->id : "");
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.mac, sizeof pair.mac, "%s", norm_mac);
	snprintf(pair.name, sizeof pair.name, "%s", name[0] ? name : "Samsung TV");
	sanitize_name(pair.name);
	pair_rest_start();
	reply_pair(id_raw);
}

static void on_pair_cancel(const char *id_raw) {
	pair_close_transports();
	pair.state = PST_IDLE;
	pair.stage = PAIR_S_DONE;
	pair.saving = 0;
	pair.error[0] = 0;
	reply_pair(id_raw);
}

static void on_pair_submit(const char *id_raw, const char *params, const char *pend) {
	int skip_ip = 0;
	p_bool(params, pend, "skipIpControl", &skip_ip);
	if (skip_ip && pair.stage == PAIR_S_IP) {
		if (pair.http.in_use) http_close_req(&pair.http);
		pair.ip_supported = 0;
		pair_begin_ws(1);
		reply_pair(id_raw);
		return;
	}
	reply_error(id_raw, "unsupported", "Samsung TVs are accepted on the TV; there is no code to enter.");
}

struct tv_values {
	char id[TV_ID_MAX], host[32], mac[32], name[65], proto_s[16], norm_mac[18];
	int has_mac, has_proto, proto;
};

static const char *read_values(const char *params, const char *pend, struct tv_values *v) {
	memset(v, 0, sizeof *v);
	p_tv_id(params, pend, v->id, sizeof v->id);
	p_str(params, pend, "host", v->host, sizeof v->host);
	if (p_find(params, pend, "mac", NULL)) { v->has_mac = 1; p_str(params, pend, "mac", v->mac, sizeof v->mac); }
	p_str(params, pend, "name", v->name, sizeof v->name);
	if (p_find(params, pend, "proto", NULL)) { v->has_proto = 1; p_str(params, pend, "proto", v->proto_s, sizeof v->proto_s); }
	if (v->id[0] && !valid_tv_id(v->id)) return "Invalid Samsung TV id.";
	if (!valid_ipv4(v->host)) return MSG_BAD_HOST;
	if (v->has_mac && v->mac[0] && normalize_mac(v->mac, v->norm_mac) < 0) return MSG_BAD_MAC;
	v->proto = v->has_proto ? proto_from_str(v->proto_s) : PROTO_AUTO;
	if (v->proto < 0) return MSG_BAD_PROTO;
	return NULL;
}

static void on_settings_apply(const char *id_raw, const char *params, const char *pend) {
	struct tv_values v;
	const char *bad = read_values(params, pend, &v);
	if (bad) { reply_error(id_raw, "invalid", bad); return; }
	int rev = 0;
	if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The TV settings changed; reload and try again.");
		return;
	}
	struct tv *t = v.id[0] ? tv_by_id(v.id) : NULL;
	int existed = (t != NULL);
	if (!t) for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
	if (!t) { reply_error(id_raw, "conflict", MSG_FULL); return; }
	int host_changed = existed && strcmp(t->host, v.host) != 0;
	if (!existed) {
		memset(t, 0, sizeof *t);
		if (v.id[0]) snprintf(t->id, sizeof t->id, "%s", v.id);
		else make_tv_id(t->id);
		t->backoff = 1000;
		t->volume = -1;
		t->muted = -1;
	}
	snprintf(t->host, sizeof t->host, "%s", v.host);
	if (v.has_mac) snprintf(t->mac, sizeof t->mac, "%s", v.norm_mac);
	if (v.name[0]) { snprintf(t->name, sizeof t->name, "%s", v.name); sanitize_name(t->name); }
	else if (!t->name[0]) snprintf(t->name, sizeof t->name, "Samsung TV");
	if (v.has_proto || !existed) t->proto = v.proto;
	t->used = 1;
	mark_dirty(t);
	if (host_changed) {
		if (t->c && t->c->fd >= 0) worker_ws_close(t->c, "host changed");
		if (t->ip.in_use) http_close_req(&t->ip);
		if (t->rest.in_use) http_close_req(&t->rest);
		t->ws_connected = 0;
		t->backoff = 1000;
		t->next_attempt = 0;
		t->next_rest_poll = 0;
		t->ip_port = 0;
		t->ip_state = 0;
		t->rest_power = PWR_UNKNOWN;
		t->ip_power = PWR_UNKNOWN;
	}
	unsigned gen = tvs_request_save();
	if (!waiter_add(id_raw, W_SETTINGS, gen, t->id, 1))
		reply_error(id_raw, "busy", "The hub is still saving the last change.");
}

static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	struct tv_values v;
	const char *bad = read_values(params, pend, &v);
	if (bad) reply_error(id_raw, "invalid", bad);
	else reply_result(id_raw, "{\"valid\":true}");
}

static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such Samsung TV."); return; }
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
	            t->id, cfg_revision, t->host, t->mac);
	wbuf_str(&s, t->name);
	wbuf_printf(&s, ",\"proto\":\"%s\"},\"configured\":{\"pairing\":%s,\"ipControl\":%s}}",
	            PROTO_NAMES[t->proto],
	            t->ws_token[0] ? "true" : "false", t->ip_token[0] ? "true" : "false");
	if (!s.over) reply_result(id_raw, s.b);
	wbuf_free(&s);
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_result(id_raw, "{\"note\":\"no such TV\"}"); return; }
	if (t->c) { worker_ws_close(t->c, "forgotten"); free(t->c); }
	if (t->ip.in_use) http_close_req(&t->ip);
	if (t->rest.in_use) http_close_req(&t->rest);
	if (t->upnp.in_use) http_close_req(&t->upnp);
	if (t->upnp2.in_use) http_close_req(&t->upnp2);
	logmsg("forgot TV %s (%s)", t->id, t->name);
	secure_zero(t, sizeof *t);
	worker_state_forget(g_ctx, dev);
	unsigned gen = tvs_request_save();
	if (!waiter_add(id_raw, W_UNPAIR, gen, dev, 1))
		reply_error(id_raw, "busy", "The hub is still saving the last change.");
}

static void on_action(const char *id_raw, const char *params, const char *pend) {
	char action[24] = "", dev[TV_ID_MAX] = "";
	j_obj_str(params, pend, "action", action, sizeof action);
	if (action[0] && strcmp(action, "refresh_choices") != 0) {
		reply_error(id_raw, "unsupported", "Unknown action.");
		return;
	}
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such Samsung TV."); return; }
	t->next_rest_poll = 0;
	t->next_ip_poll = 0;
	struct wbuf s;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"tv\":");
	sb_tv(&s, t);
	wbuf_printf(&s, "}");
	if (!s.over) reply_result(id_raw, s.b);
	wbuf_free(&s);
}

/* ================================================================== IP/REST/UPnP completion handling */

static void tv_http_done(struct http_req *r, const struct worker_http_resp *resp) {
	struct tv *t = r->tv;
	int transport_ok = resp && resp->err == WORKER_HTTP_OK;
	int status = resp ? resp->status : 0;
	const char *body = transport_ok ? resp->body : NULL;
	size_t blen = transport_ok ? resp->body_len : 0;
	char bodybuf[HTTP_RX_MAX];
	size_t bodylen = 0;
	int parsed = 0;
	if (transport_ok && status >= 200 && status < 300) {
		bodylen = blen < sizeof bodybuf - 1 ? blen : sizeof bodybuf - 1;
		memcpy(bodybuf, body, bodylen);
		bodybuf[bodylen] = 0;
		parsed = 1;
	}

	if (r->is_pair) {
		/* Pairing requests finish in pair_http_complete(), never here. */
		http_close_req(r);
		return;
	}

	if (!t) { http_close_req(r); return; }

	switch (r->purpose) {
	case HP_REST:
		if (parsed) {
			rest_parse(t, bodybuf, bodylen);
			t->next_rest_poll = now_ms() + POLL_MS;
		} else {
			t->rest_power = t->ws_connected ? t->rest_power : PWR_UNKNOWN;
			t->next_rest_poll = now_ms() + POLL_MS;
		}
		break;
	case HP_UPNP_VOL:
		if (parsed) {
			char *v = strstr(bodybuf, "<CurrentVolume>");
			if (v) {
				int vol = atoi(v + strlen("<CurrentVolume>"));
				if (vol >= 0 && vol <= 100 && vol != t->volume) { t->volume = vol; mark_dirty(t); }
			}
			tv_upnp_mute_start(t);
		}
		break;
	case HP_UPNP_MUTE:
		if (parsed) {
			char *m = strstr(bodybuf, "<CurrentMute>");
			if (m) {
				const char *p = m + strlen("<CurrentMute>");
				int mu = (*p == '1' || !strncasecmp(p, "true", 4)) ? 1 : 0;
				if (mu != t->muted) { t->muted = mu; mark_dirty(t); }
			}
		}
		break;
	case HP_IP: {
		char reply_id[24], cmd[64], arg[64];
		snprintf(reply_id, sizeof reply_id, "%s", r->reply_id);
		snprintf(cmd, sizeof cmd, "%s", r->cmd);
		snprintf(arg, sizeof arg, "%s", r->arg);
		int stage = r->stage;
		int mute_next = r->mute_next;
		int port_used = r->port;
		const char *res = NULL, *rend = NULL;
		enum ip_outcome oc = IPO_TRANSPORT;
		if (parsed) {
			oc = ip_parse(bodybuf, bodylen, &res, &rend);
		} else if (transport_ok && status >= 400) {
			oc = IPO_FAILED;
		}
		/* Port fallback on transport failure when the port was a guess. */
		if (oc == IPO_TRANSPORT && stage == 0 && opt_ip_port <= 0 && !t->ip_port) {
			int other = ip_other_port(port_used);
			/* Restart the same logical request on the other port. */
			char method[48] = "", params[256] = "";
			/* Rebuild from cmd/arg where possible; unknown shapes fall back below. */
			int rebuilt = 0;
			if (!strcasecmp(cmd, "poll")) { snprintf(method, sizeof method, "getTVStates"); rebuilt = 1; }
			else if (!strcasecmp(cmd, "poweroff")) { snprintf(method, sizeof method, "powerControl"); snprintf(params, sizeof params, "\"power\":\"powerOff\""); rebuilt = 1; }
			else if (!strcasecmp(cmd, "poweron")) { snprintf(method, sizeof method, "powerControl"); snprintf(params, sizeof params, "\"power\":\"powerOn\""); rebuilt = 1; }
			else if (!strcasecmp(cmd, "volumeup")) { snprintf(method, sizeof method, "volumeUpDnControl"); snprintf(params, sizeof params, "\"control\":\"volumeUp\""); rebuilt = 1; }
			else if (!strcasecmp(cmd, "volumedown")) { snprintf(method, sizeof method, "volumeUpDnControl"); snprintf(params, sizeof params, "\"control\":\"volumeDn\""); rebuilt = 1; }
			else if (!strcasecmp(cmd, "mute")) { snprintf(method, sizeof method, "muteControl"); rebuilt = 1; }
			else if (!strncasecmp(cmd, "input", 5) && arg[0]) { snprintf(method, sizeof method, "inputSourceControl"); snprintf(params, sizeof params, "\"inputSource\":\"%s\"", arg); rebuilt = 1; }
			else if (arg[0]) { snprintf(method, sizeof method, "remoteKeyControl"); snprintf(params, sizeof params, "\"remoteKey\":\"%s\"", arg); rebuilt = 1; }
			http_close_req(r);
			if (rebuilt) {
				snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", cmd);
				snprintf(t->ip.arg, sizeof t->ip.arg, "%s", arg);
				if (ip_start(&t->ip, t, method, params[0] ? params : NULL, t->ip_token, 1, other, HTTP_TIMEOUT_MS) == 0) {
					t->ip.stage = 1;
					t->ip.mute_next = mute_next;
					t->ip.is_pair = 0;
					return;
				}
				/* Could not even start: treat as failure below with a fresh req shell. */
				memset(&t->ip, 0, sizeof t->ip);
				snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", cmd);
				snprintf(t->ip.arg, sizeof t->ip.arg, "%s", arg);
				oc = IPO_TRANSPORT;
				(void)stage;
				goto ip_finish;
			}
			oc = IPO_TRANSPORT;
			goto ip_finish;
		}
	ip_finish:;
		ip_note_outcome(t, oc, port_used);
		http_close_req(r);
		if (!strcasecmp(cmd, "poll")) {
			if (oc == IPO_OK && res) {
				int vol = -1, mu = -1;
				if (j_obj_int(res, rend, "volume", &vol) == 0 && vol >= 0 && vol <= 100) {
					if (vol != t->volume) { t->volume = vol; mark_dirty(t); }
				}
				char mbuf[16] = "";
				if (j_obj_str(res, rend, "mute", mbuf, sizeof mbuf) == 0 && mbuf[0]) {
					mu = !strcmp(mbuf, "muteOn") ? 1 : !strcmp(mbuf, "muteOff") ? 0 : -1;
					if (mu >= 0 && mu != t->muted) { t->muted = mu; mark_dirty(t); }
				}
				char ibuf[24] = "";
				if (j_obj_str(res, rend, "inputSource", ibuf, sizeof ibuf) == 0 && ibuf[0]) {
					if (strcmp(ibuf, t->active_input)) {
						snprintf(t->active_input, sizeof t->active_input, "%s", ibuf);
						mark_dirty(t);
					}
				}
				t->ip_power = PWR_ON;
				t->ip_power_at = now_ms();
			} else if (oc == IPO_UNSUPPORTED_PERM) {
				tv_upnp_start(t);
			}
			t->next_ip_poll = now_ms() + POLL_MS;
			break;
		}
		if (oc == IPO_OK) {
			DBG("TV %s: IP %s ok (mute_next=%d)", t->id, cmd, mute_next);
			if (!strcasecmp(cmd, "mute") && mute_next == 0 && res) {
				/* Read done: set the opposite. Kept on this TV's ip request. */
				char mbuf[16] = "";
				j_obj_str(res, rend, "mute", mbuf, sizeof mbuf);
				const char *target = !strcmp(mbuf, "muteOn") ? "muteOff" : "muteOn";
				snprintf(t->ip.reply_id, sizeof t->ip.reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof t->ip.cmd, "%s", "mute");
				snprintf(t->ip.arg, sizeof t->ip.arg, "%s", target);
				char params[64];
				snprintf(params, sizeof params, "\"mute\":\"%s\"", target);
				if (tv_ip_try_start(t, "muteControl", params, HTTP_TIMEOUT_MS) == 0) {
					DBG("TV %s: IP mute set leg started (%s)", t->id, target);
					t->ip.mute_next = 1; /* second leg: do not loop */
					t->cmds++;
					/* Return, not break: t->ip now holds the second leg and
					 * the close at the end of this function would kill it. */
					return;
				}
				/* Fall through to WS fallback with a synthetic failure. */
				{
					struct http_req fr;
					memset(&fr, 0, sizeof fr);
					snprintf(fr.reply_id, sizeof fr.reply_id, "%s", reply_id);
					snprintf(fr.cmd, sizeof fr.cmd, "%s", "mute");
					snprintf(fr.arg, sizeof fr.arg, "%s", "KEY_MUTE");
					ip_send_fallback(t, &fr, IPO_FAILED, "could not set mute");
				}
				break;
			}
			if (res) {
				char pbuf[32] = "";
				if (!strcasecmp(cmd, "poweroff")) {
					if (j_obj_str(res, rend, "power", pbuf, sizeof pbuf) == 0 || 1) {
						t->ip_power = PWR_STANDBY;
						t->ip_power_at = now_ms();
						mark_dirty(t);
					}
				} else if (!strcasecmp(cmd, "poweron")) {
					t->ip_power = PWR_ON;
					t->ip_power_at = now_ms();
					t->waking_until = 0;
					mark_dirty(t);
				} else if (!strncasecmp(cmd, "input", 5)) {
					char ib[24] = "";
					if (j_obj_str(res, rend, "inputSource", ib, sizeof ib) == 0 && ib[0])
						snprintf(t->active_input, sizeof t->active_input, "%s", ib);
					else if (arg[0])
						snprintf(t->active_input, sizeof t->active_input, "%s", arg);
					mark_dirty(t);
				} else if (!strcasecmp(cmd, "mute")) {
					char mb[16] = "";
					if (j_obj_str(res, rend, "mute", mb, sizeof mb) == 0 && mb[0])
						t->muted = !strcmp(mb, "muteOn");
					mark_dirty(t);
				}
			}
			if (reply_id[0]) reply_sent(reply_id);
			break;
		}
		/* Failure paths. */
		{
			struct http_req fr;
			memset(&fr, 0, sizeof fr);
			snprintf(fr.reply_id, sizeof fr.reply_id, "%s", reply_id);
			snprintf(fr.cmd, sizeof fr.cmd, "%s", cmd);
			snprintf(fr.arg, sizeof fr.arg, "%s", arg);
			const char *why = oc == IPO_AUTH ? "the TV rejected the IP Control token; pair again"
			                    : oc == IPO_UNSUPPORTED_PERM || oc == IPO_UNSUPPORTED_TEMP ? "not supported on this TV"
			                    : oc == IPO_MODE_LOCKED ? "the TV refused in its current state"
			                    : "the TV did not answer";
			/* Auth errors: clear the stored IP token so polls stop hammering. */
			if (oc == IPO_AUTH) {
				t->ip_token[0] = 0;
				tvs_request_save();
			}
			ip_send_fallback(t, &fr, oc, why);
		}
		break;
	}
	default:
		break;
	}
	http_close_req(r);
}

/* A pairing HTTP request finished (REST info or IP createAccessToken). The
 * body is copied out and the request closed first; continuations here start
 * the next stage (other port, WS pairing). */
static void pair_http_complete(const struct worker_http_resp *resp) {
	int stage = pair.stage;
	int tried_stage = pair.http.stage;
	int first_port = pair.ip_port;
	int transport_ok = resp && resp->err == WORKER_HTTP_OK;
	int status = resp ? resp->status : 0;
	int have = 0;
	char bodybuf[HTTP_RX_MAX];
	size_t bl = 0;
	if (transport_ok && status >= 200 && status < 300) {
		have = 1;
		bl = resp->body_len < sizeof bodybuf - 1 ? resp->body_len : sizeof bodybuf - 1;
		memcpy(bodybuf, resp->body, bl);
		bodybuf[bl] = 0;
	}
	http_close_req(&pair.http);

	if (stage == PAIR_S_REST) {
		if (have) {
			const char *end = bodybuf + bl;
			const char *dend = NULL;
			const char *dev = j_obj_find(bodybuf, end, "device", &dend);
			const char *o = dev ? dev : bodybuf;
			const char *oe = dev ? dend : end;
			char mac[32] = "", norm[18] = "";
			if (!pair.mac[0] && j_obj_str(o, oe, "wifiMac", mac, sizeof mac) == 0 && mac[0] &&
			    normalize_mac(mac, norm) == 0 && norm[0]) {
				snprintf(pair.mac, sizeof pair.mac, "%s", norm);
			}
			char model[48] = "";
			if (j_obj_str(o, oe, "model", model, sizeof model) == 0 && model[0]) {
				struct tv *pt = pair_target();
				if (pt && !pt->model[0]) snprintf(pt->model, sizeof pt->model, "%s", model);
				if (model[2] == '_') {
					int year = (model[0] - '0') * 10 + (model[1] - '0');
					pair.ip_port = year <= 19 ? opt_ip2019_port : opt_ip2020_port;
				}
			}
		}
		pair_after_rest();
		return;
	}

	/* IP createAccessToken finished. */
	if (!have) {
		if (tried_stage == 0 && opt_ip_port <= 0) {
			int other = ip_other_port(first_port);
			if (pair_ip_start_now(other) == 0) {
				pair.http.stage = 1;
				return;
			}
		}
		pair.ip_supported = 0;
		pair_begin_ws(1);
		return;
	}
	const char *res = NULL, *rend = NULL;
	enum ip_outcome oc = ip_parse(bodybuf, bl, &res, &rend);
	if (oc == IPO_OK && res) {
		char tok[TOKEN_MAX] = "";
		if (j_obj_str(res, rend, "AccessToken", tok, sizeof tok) == 0 && valid_token(tok, sizeof tok)) {
			snprintf(pair.ip_token, sizeof pair.ip_token, "%s", tok);
			secure_zero(tok, sizeof tok);
			pair.ip_supported = 1;
			logmsg("pairing with %s: IP Control paired on port %d", pair.host, pair.ip_port);
			pair_begin_ws(1);
			return;
		}
	}
	if (oc == IPO_UNSUPPORTED_PERM || oc == IPO_UNSUPPORTED_TEMP || oc == IPO_FAILED) {
		pair.ip_supported = 0;
		pair_begin_ws(1);
		return;
	}
	/* Auth-shaped error on createAccessToken or anything else: no IP Control here. */
	pair.ip_supported = 0;
	pair_begin_ws(1);
}

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json;
	(void)len;
	g_ctx = ctx;
	vault_load_start(ctx);
	return 0;
}

static int on_cmd(struct worker_ctx *ctx, const char *id_raw, const struct worker_cmd *cmd) {
	g_ctx = ctx;
	on_send(id_raw, cmd->params_json, cmd->params_json + cmd->params_len);
	return 0;
}

static int on_rpc(struct worker_ctx *ctx, const char *id_raw, const char *method,
                  const char *params, size_t params_len) {
	g_ctx = ctx;
	if (!strcmp(method, "state.get")) on_state_get(id_raw, params, params + params_len);
	else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, params + params_len);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(id_raw);
	else if (!strcmp(method, "pair.submit")) on_pair_submit(id_raw, params, params + params_len);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, params + params_len);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, params + params_len);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, params + params_len);
	else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, params + params_len);
	else if (!strcmp(method, "action")) on_action(id_raw, params, params + params_len);
	else if (!strncmp(method, "discover.", 9))
		reply_error(id_raw, "unsupported", "Samsung TVs are added by their IPv4 address.");
	else return -1;
	return 0;
}

/* ================================================================== state.changed events */

static const char *power_of(const struct tv *t) {
	return power_name(tv_power(t));
}

static void emit_states(struct worker_ctx *ctx, long long now) {
	(void)now;
	if (!worker_ready_sent(ctx) || worker_minor(ctx) < 1) return;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		char buf[768];
		struct wbuf s;
		wbuf_init_fixed(&s, buf, sizeof buf);
		int pwr = tv_power(t);
		int connected = t->ws_connected && pwr != PWR_STANDBY;
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		                "\"on\":%s,\"mute\":%s,\"muted\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\"",
		           t->id, t->ws_connected ? "true" : "false",
		           t->ws_connected ? "true" : pwr != PWR_UNKNOWN ? "true" : "false",
		           connected ? "true" : "false", t->muted > 0 ? "true" : "false",
		           t->muted > 0 ? "true" : "false",
		           t->ws_token[0] ? "true" : "false", connected ? "true" : "false", power_of(t));
		if (t->volume >= 0) wbuf_printf(&s, ",\"volume\":%d", t->volume);
		wbuf_printf(&s, ",\"keysSent\":%lu,\"connects\":%lu,\"host\":\"%s\",\"proto\":\"%s\"",
		            t->cmds, t->connects, t->host, PROTO_NAMES[t->proto]);
		if (t->mac[0]) wbuf_printf(&s, ",\"mac\":\"%s\"", t->mac);
		if (t->active_input[0]) { wbuf_printf(&s, ",\"input\":"); wbuf_str(&s, t->active_input); }
		wbuf_printf(&s, ",\"name\":");
		wbuf_str(&s, t->name);
		wbuf_printf(&s, ",\"error\":");
		wbuf_str(&s, !t->ws_connected ? t->last_err : "");
		wbuf_printf(&s, "}");
		if (!s.over) worker_emit_state_changed(ctx, t->id, buf);
	}
}

static void on_tick(struct worker_ctx *ctx, uint64_t now_u64) {
	long long now = (long long)now_u64;
	g_ctx = ctx;

	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;

		if (t->waking_until && (!t->ws_connected || !tv_is_on(t)) && t->mac[0]) {
			if (now >= t->waking_until) {
				t->waking_until = 0;
				if (t->npending)
					logmsg("TV %s: dropped %d held command(s): it did not wake", t->id, t->npending);
				t->npending = 0;
			} else if (now - t->last_wol >= WOL_REPEAT_MS) {
				send_wol(t->mac);
				t->last_wol = now;
			}
		}

		/* Safety: never leave a key held past the hub's lease window. */
		if (t->held_key[0] && now - t->held_at >= HELD_MAX_MS) {
			if (t->ws_connected) tv_ws_frame_key(t, t->held_key, "Release");
			t->held_key[0] = 0;
		}

		if (t->ws_token[0] && !t->ws_revoked && (!t->c || t->c->fd < 0) && now >= t->next_attempt &&
		    !(pair.saving && !strcmp(pair.tv_id, t->id))) {
			tv_connect(t);
		}
		if (t->c && t->c->fd >= 0) {
			if (t->c->ws_up && now - t->c->last_ping >= WS_PING_MS) {
				worker_ws_send_ping(t->c, "ping", 4);
				t->c->last_ping = now;
			}
			if (now - t->c->last_rx >= WS_QUIET_MS && t->ws_connected) {
				tv_lost(t, "TV stopped responding");
			} else if (!t->ws_connected && now - t->c->started >= PAIR_CONNECT_TIMEOUT_MS) {
				tv_lost(t, "connect timed out");
			}
		}

		/* Polls: REST always; IP states when on; UPnP volume when no IP Control. */
		if (now >= t->next_rest_poll && !t->rest.in_use) {
			tv_rest_start(t);
			t->next_rest_poll = now + POLL_MS;
		}
		if (now >= t->next_ip_poll && !t->ip.in_use && !t->rest.in_use && !t->upnp.in_use) {
			if (t->ip_token[0] && t->ip_state != 2 && tv_power(t) == PWR_ON) {
				tv_ip_poll_start(t);
			} else if (!t->ip_token[0] && tv_power(t) == PWR_ON) {
				tv_upnp_start(t);
				t->next_ip_poll = now + POLL_MS;
			} else {
				t->next_ip_poll = now + 3000;
			}
		}
		worker_http_tick(&t->ip.http, now);
		worker_http_tick(&t->rest.http, now);
		worker_http_tick(&t->upnp.http, now);
		worker_http_tick(&t->upnp2.http, now);
	}

	/* Pairing timeouts. */
	if (pair.stage == PAIR_S_REST && now - pair.started >= REST_TIMEOUT_MS + 2000) {
		http_close_req(&pair.http);
		pair_after_rest();
	} else if (pair.stage == PAIR_S_WS && !pair.saving) {
		long long limit = PAIR_PROMPT_TIMEOUT_MS;
		if (now - pair.started >= limit) {
			if (pair.c && pair.c->use_tls && !pair.tried_fallback) {
				/* Never got a socket up on the secure port: try plain. */
				pair.tried_fallback = 1;
				pair_begin_ws(0);
			} else {
				pair_fail(PST_FAILED, "Timed out waiting for Allow on the TV.");
			}
		}
	}

	worker_http_tick(&pair.http.http, now);
	vault_load_start(ctx);
	if (save_req_gen && !save_inflight_gen) kick_save();
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && now >= waiters[i].deadline) waiter_finish(&waiters[i], 0);
	emit_states(ctx, now);
}

static const struct worker_ops samsung_ops = {
	.plugin_id = "com.melodious.samsung",
	.on_hello = on_hello,
	.on_cmd = on_cmd,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.poll_ms = 100,
};

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--ws-port") && i + 1 < argc) opt_ws_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ws1-port") && i + 1 < argc) opt_ws1_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ip-port") && i + 1 < argc) opt_ip_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ip2019-port") && i + 1 < argc) opt_ip2019_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--ip2020-port") && i + 1 < argc) opt_ip2020_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--rest-port") && i + 1 < argc) opt_rest_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--upnp-port") && i + 1 < argc) opt_upnp_port = atoi(argv[++i]);
	}
	worker_set_verbose(opt_verbose);
	for (int i = 0; i < MAX_TVS; i++) {
		tvs[i].volume = -1;
		tvs[i].muted = -1;
	}
	pair.state = PST_IDLE;
	pair.stage = PAIR_S_DONE;
	pair.ip_supported = -1;
	return worker_run(argc, argv, &samsung_ops, NULL);
}
