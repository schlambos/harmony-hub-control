/*
 * enigma2_worker — Enigma2 receiver control for Melodious, as a device-plugin
 * worker (docs/PLUGINS.md, package com.melodious.enigma2).
 *
 * Copyright (c) 2026 Josh Lukens. MIT License (see LICENSE, section 2 terms; this file is
 * contributed under the MIT License).
 *
 * Dreambox, VU+ and other Enigma2 set-top boxes carry no agent of ours: the
 * box itself serves the OpenWebif HTTP API, and this worker speaks plain
 * HTTP (or HTTPS with the hub's BearSSL, accepting the box's self-signed
 * certificate) to it on the LAN:
 *   GET /api/remotecontrol?command=<code>[&type=long]   a key press
 *   GET /api/powerstate[?newstate=N]                    power read/write
 *   GET /web/vol?set=mute                               mute toggle
 * Basic Auth (username/password) rides on every request when a username is
 * set; the password is kept in the plugin vault, never in the box list.
 * The behaviour this implements (keycode numbers, the 500 ms long press,
 * the six power states, self-signed HTTPS, Basic Auth) follows the
 * reference Home Assistant integration gomble/enigma2-remote (MIT); the
 * hub-side code here is new. See docs/ENIGMA2.md.
 *
 * Holds: OpenWebif has no key-release request. A normal press (fire or
 * press phase) is one remotecontrol request; a held button (the hub's
 * hold phase, after its ~500 ms hold threshold) is sent once as
 * &type=long, matching the reference's long press; the matching release
 * (or a lease-expiry release) then has nothing to send and is a no-op.
 * Repeated hold phases repeat the long press, like repeated fires.
 *
 * Worker contract: built on the shared plugin-worker SDK (plugins/sdk/)
 * talking v1.1 IPC on fd 3 (hello entropy seeds the PRNG BearSSL needs,
 * since the jail has no /dev/urandom; brokered vault records boxes.tsv +
 * pw-<id>). Test hooks (the supervisor passes no arguments): -v
 * --timeout-ms N.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

#include "bearssl.h"
#include "plugins/sdk/worker_http.h"
#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_tls.h"
#include "plugins/sdk/worker_util.h"

#define VERSION "1.0.0"
#define MAX_BOXES 8
#define BOX_ID_PREFIX "enigma2"
#define BOX_ID_MAX 24
#define HOST_MAX 253
#define USER_MAX 64
#define PASS_MAX 128
#define BOX_NAME_MAX 64
#define QLEN 12
#define RESP_MAX (64 * 1024)
#define DEFAULT_TIMEOUT_MS 4000
#define SAVE_WAIT_MS 3500

static int opt_timeout_ms = DEFAULT_TIMEOUT_MS;
static int opt_verbose = 0;

static void logmsg(const char *fmt, ...) {
	if (!opt_verbose) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("enigma2_worker: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

/* Host or hostname: letters, digits, dot, hyphen, underscore; each dot
 * label starts and ends alphanumerically. No scheme, port or spaces. */
static int valid_host(const char *s) {
	if (!s || !s[0] || strlen(s) > HOST_MAX) return 0;
	size_t n = strlen(s);
	if (!isalnum((unsigned char)s[0]) || !isalnum((unsigned char)s[n - 1])) return 0;
	int label_start = 1;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '.') {
			if (label_start) return 0;
			label_start = 1;
			continue;
		}
		if (!isalnum(c) && c != '-' && c != '_') return 0;
		if (c == '-' && (label_start || i + 1 == n || s[i + 1] == '.')) return 0;
		label_start = 0;
	}
	return !label_start;
}

static void sanitize(char *s) {
	for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r' || *s == '"' || *s == '\\' ||
	    (unsigned char)*s < 0x20) *s = ' ';
}

/* Fast-path IPv4 literals without DNS; resolve hostnames via getaddrinfo. */
static int resolve_ipv4(const char *host, int port, char out[INET_ADDRSTRLEN]) {
	struct in_addr in;
	if (inet_pton(AF_INET, host, &in) == 1) {
		snprintf(out, INET_ADDRSTRLEN, "%s", host);
		return 0;
	}
	struct addrinfo hints;
	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *res = NULL;
	char portstr[16];
	snprintf(portstr, sizeof portstr, "%d", port);
	if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) return -1;
	int rc = -1;
	if (res->ai_family == AF_INET) {
		const struct sockaddr_in *sa = (const struct sockaddr_in *)res->ai_addr;
		if (inet_ntop(AF_INET, &sa->sin_addr, out, INET_ADDRSTRLEN)) rc = 0;
	}
	freeaddrinfo(res);
	return rc;
}

/* ================================================================== boxes */

enum { OP_KEY, OP_POWER, OP_MUTE };
struct op { int kind, value, longpress; };

struct box {
	int used;
	char id[BOX_ID_MAX], host[HOST_MAX + 1], username[USER_MAX + 1], password[PASS_MAX + 1], name[BOX_NAME_MAX + 1];
	int port, https;
	struct op q[QLEN];
	int qhead, qcount;
	unsigned long keys, connects;
	char error[160];
	int on, power_known;
	int64_t last_ok, last_poll;
};

static struct box boxes[MAX_BOXES];
static unsigned cfg_revision = 1;

static struct box *box_by_id(const char *id) {
	for (int i = 0; i < MAX_BOXES; i++)
		if (boxes[i].used && !strcmp(boxes[i].id, id)) return &boxes[i];
	return NULL;
}

static struct box *box_by_endpoint(const char *host, int port, int https, const char *username) {
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (b->used && !strcmp(b->host, host) && b->port == port && b->https == https &&
		    !strcmp(b->username, username)) return b;
	}
	return NULL;
}

static int box_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_BOXES; i++) n += boxes[i].used;
	return n;
}

static void box_id_for(const char *host, int port, int https, const char *username, char *out, size_t cap) {
	char material[HOST_MAX + USER_MAX + 64];
	snprintf(material, sizeof material, "%s|%d|%d|%s", host, port, https, username);
	br_sha256_context sh;
	unsigned char dig[32];
	br_sha256_init(&sh);
	br_sha256_update(&sh, material, strlen(material));
	br_sha256_out(&sh, dig);
	char hex[65];
	w_hex_encode(hex, dig, sizeof dig);
	snprintf(out, cap, "%s%.8s", BOX_ID_PREFIX, hex);
}

static int box_reachable(const struct box *b) {
	return b->used && b->last_ok && w_now_ms() - b->last_ok < 30000;
}

static const char *power_of(const struct box *b) {
	if (!box_reachable(b) || !b->power_known) return "unknown";
	return b->on ? "on" : "standby";
}

static void box_set_error(struct worker_ctx *ctx, struct box *b, const char *msg) {
	snprintf(b->error, sizeof b->error, "%s", msg ? msg : "");
	worker_state_dirty(ctx, b->id);
}

static void pw_key_for(const char *id, char *out, size_t cap) {
	snprintf(out, cap, "pw-%s", id);
}

static int boxes_serialize(char *buf, size_t cap) {
	size_t n = 0;
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used) continue;
		int w = snprintf(buf + n, cap - n, "%s\t%s\t%d\t%d\t%s\t%s\n", b->id, b->host, b->port,
		                 b->https ? 1 : 0, b->username[0] ? b->username : "-",
		                 b->name[0] ? b->name : "-");
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	return (int)n;
}

static void boxes_parse(struct worker_ctx *ctx, char *text) {
	char *save = NULL;
	for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *f[6] = {0};
		int nf = 0;
		char *s2 = NULL;
		for (char *tok = strtok_r(line, "\t", &s2); tok && nf < 6; tok = strtok_r(NULL, "\t", &s2)) f[nf++] = tok;
		if (nf < 6) continue;
		struct box *b = NULL;
		for (int i = 0; i < MAX_BOXES && !b; i++) if (!boxes[i].used) b = &boxes[i];
		if (!b) break;
		memset(b, 0, sizeof *b);
		snprintf(b->id, sizeof b->id, "%s", f[0]);
		snprintf(b->host, sizeof b->host, "%s", f[1]);
		b->port = atoi(f[2]);
		b->https = atoi(f[3]) ? 1 : 0;
		if (!b->port) b->port = b->https ? 443 : 80;
		snprintf(b->username, sizeof b->username, "%s", strcmp(f[4], "-") ? f[4] : "");
		snprintf(b->name, sizeof b->name, "%s", strcmp(f[5], "-") ? f[5] : "");
		b->used = 1;
		b->error[0] = 0;
		worker_state_dirty(ctx, b->id);
		logmsg("receiver %s (%s) at %s:%d", b->id, b->name, b->host, b->port);
	}
}

/* ================================================================== pairing + vault waiter */

enum { P_IDLE, P_CONNECTING, P_CHECKING, P_PAIRED, P_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "checking", "paired", "failed" };
static struct {
	int state;
	char host[HOST_MAX + 1], name[BOX_NAME_MAX + 1], error[192], box_id[BOX_ID_MAX];
	int saving;
	int64_t started;
} pair;

static struct {
	int used;
	unsigned gen;
	char id_raw[24];
	int64_t deadline;
	int kind;	/* 1 settings, 2 unpair, 3 pair-save */
	char box_id[BOX_ID_MAX];
} waiter;
static unsigned next_waiter_gen;

static void pair_mark_idle(void) {
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
}

static void pair_fail(const char *msg) {
	pair.state = P_FAILED;
	pair.saving = 0;
	snprintf(pair.error, sizeof pair.error, "%s", msg ? msg : "Pairing failed.");
	logmsg("pairing failed: %s", pair.error);
}

static void pair_json(struct wbuf *s) {
	wbuf_printf(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.host);
	wbuf_str(s, pair.name);
	wbuf_printf(s, ",\"error\":");
	wbuf_str(s, pair.error);
	wbuf_printf(s, ",\"boxId\":\"%s\"}", pair.box_id);
}

static void reply_pair(struct worker_ctx *ctx, const char *req_id) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	pair_json(&s);
	if (!s.over) worker_reply_ok(ctx, req_id, s.b);
	wbuf_free(&s);
}

static void waiter_finish(struct worker_ctx *ctx, int ok) {
	if (!waiter.used) return;
	int kind = waiter.kind;
	char id_raw[24];
	snprintf(id_raw, sizeof id_raw, "%s", waiter.id_raw);
	waiter.used = 0;
	if (kind == 3) {
		/* pair save: paired only once the hub confirms the records are stored. */
		pair.saving = 0;
		if (pair.state == P_CHECKING) {
			if (ok) pair.state = P_PAIRED;
			else pair_fail("Couldn't save the receiver on the hub.");
		}
		return;
	}
	if (!id_raw[0]) return;
	if (!ok) worker_reply_err(ctx, id_raw, "failed", "Couldn't save the settings on the hub.");
	else worker_reply_ok(ctx, id_raw, "{}");
}

static void on_boxes_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user) {
	(void)key; (void)data; (void)len;
	unsigned gen = (unsigned)(uintptr_t)user;
	if (waiter.used && gen == waiter.gen) waiter_finish(ctx, ok);
}

static unsigned vault_save_boxes(struct worker_ctx *ctx, unsigned gen) {
	char buf[MAX_BOXES * (HOST_MAX + USER_MAX + BOX_NAME_MAX + 64)];
	int n = boxes_serialize(buf, sizeof buf);
	return worker_vault_set(ctx, "boxes.tsv", buf, (size_t)(n > 0 ? n : 0),
	                        on_boxes_saved, (void *)(uintptr_t)gen);
}

static unsigned waiter_begin(int kind, const char *req_id, const char *box_id) {
	unsigned gen = ++next_waiter_gen;
	if (!gen) gen = ++next_waiter_gen;
	waiter.used = 1;
	waiter.gen = gen;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", req_id ? req_id : "");
	waiter.kind = kind;
	waiter.deadline = w_now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.box_id, sizeof waiter.box_id, "%s", box_id ? box_id : "");
	return gen;
}

/* ---- vault load: boxes.tsv, then pw-<id> for each loaded box --- */

static int vault_loaded;
static int load_phase;	/* 0 boxes.tsv, 1 get pw-<id> records */
static int load_inflight;
static int64_t load_retry_at;
static char pw_keys[MAX_BOXES][48];
static int pw_count, pw_i;

static void load_next(struct worker_ctx *ctx);

static void on_vault_get(struct worker_ctx *ctx, int ok, const char *key,
                         const void *data, size_t len, void *user) {
	(void)user;
	load_inflight = 0;
	if (!ok) {
		load_retry_at = w_now_ms() + 2000;
		return;
	}
	if (load_phase == 0) {
		if (data && len) {
			char *copy = malloc(len + 1);
			if (copy) {
				memcpy(copy, data, len);
				copy[len] = 0;
				boxes_parse(ctx, copy);
				free(copy);
			}
		}
		pw_count = 0;
		for (int i = 0; i < MAX_BOXES; i++) {
			if (boxes[i].used) pw_key_for(boxes[i].id, pw_keys[pw_count++], sizeof pw_keys[0]);
		}
		pw_i = 0;
		load_phase = 1;
	} else {
		if (data && !strncmp(key, "pw-", 3)) {
			struct box *b = box_by_id(key + 3);
			if (b) {
				size_t n = len > PASS_MAX ? PASS_MAX : len;
				memcpy(b->password, data, n);
				b->password[n] = 0;
			}
		}
		pw_i++;
	}
	load_next(ctx);
}

static void load_next(struct worker_ctx *ctx) {
	if (load_inflight || worker_minor(ctx) < 1 || vault_loaded) return;
	if (w_now_ms() < load_retry_at) return;
	int rc;
	if (load_phase == 0) {
		rc = worker_vault_get(ctx, "boxes.tsv", on_vault_get, NULL);
	} else {
		if (pw_i >= pw_count) {
			vault_loaded = 1;
			worker_set_ready(ctx, 1);
			return;
		}
		rc = worker_vault_get(ctx, pw_keys[pw_i], on_vault_get, NULL);
	}
	if (rc < 0) {
		load_retry_at = w_now_ms() + 500;
		return;
	}
	load_inflight = 1;
}

/* ================================================================== commands */

/* Keycodes are OpenWebif's, as also used by the reference integration
 * (gomble/enigma2-remote, MIT): facts, written down here. Kinds:
 * OP_KEY   — /api/remotecontrol?command=<value>
 * OP_POWER — /api/powerstate?newstate=<value> (0 toggle, 1 deep standby,
 *            2 reboot, 3 restart GUI, 4 wake, 5 standby)
 * OP_MUTE  — /web/vol?set=mute (the reference uses the volume endpoint
 *            for mute; the mute keycode does not work on every box).
 * The manifest declares these under lowercase ids ("directionup"); the
 * extra rows are Harmony-style names and reference KEY_* names, accepted
 * so older maps and aliases keep working. Lookup ignores case, spaces,
 * underscores and hyphens. */
struct keydef { const char *id; int kind, value; };
static const struct keydef KEYS[] = {
	/* power (discrete power goes through powerstate, not the remote key) */
	{ "poweron", OP_POWER, 4 }, { "poweroff", OP_POWER, 5 },
	{ "powertoggle", OP_POWER, 0 }, { "power", OP_POWER, 0 },
	{ "deepstandby", OP_POWER, 1 }, { "reboot", OP_POWER, 2 },
	{ "restartgui", OP_POWER, 3 },
	{ "powerstate0", OP_POWER, 0 }, { "powerstate1", OP_POWER, 1 },
	{ "powerstate2", OP_POWER, 2 }, { "powerstate3", OP_POWER, 3 },
	{ "powerstate4", OP_POWER, 4 }, { "powerstate5", OP_POWER, 5 },
	/* the remote itself */
	{ "mute", OP_MUTE, 0 },
	{ "volumeup", OP_KEY, 115 }, { "volumedown", OP_KEY, 114 },
	{ "directionup", OP_KEY, 103 }, { "directiondown", OP_KEY, 108 },
	{ "directionleft", OP_KEY, 105 }, { "directionright", OP_KEY, 106 },
	{ "select", OP_KEY, 352 }, { "ok", OP_KEY, 352 },
	{ "menu", OP_KEY, 139 }, { "exit", OP_KEY, 174 },
	{ "back", OP_KEY, 158 }, { "home", OP_KEY, 102 },
	{ "red", OP_KEY, 398 }, { "green", OP_KEY, 399 },
	{ "yellow", OP_KEY, 400 }, { "blue", OP_KEY, 401 },
	{ "channelup", OP_KEY, 402 }, { "channeldown", OP_KEY, 403 },
	{ "play", OP_KEY, 207 }, { "pause", OP_KEY, 119 },
	{ "playpause", OP_KEY, 207 }, { "stop", OP_KEY, 128 },
	{ "record", OP_KEY, 167 }, { "rewind", OP_KEY, 168 },
	{ "fastforward", OP_KEY, 208 },
	{ "previous", OP_KEY, 412 }, { "next", OP_KEY, 407 },
	{ "skipback", OP_KEY, 165 }, { "skipforward", OP_KEY, 163 },
	{ "replay", OP_KEY, 165 }, { "advance", OP_KEY, 163 },
	{ "info", OP_KEY, 358 }, { "guide", OP_KEY, 365 }, { "epg", OP_KEY, 365 },
	{ "pvr", OP_KEY, 366 }, { "timer", OP_KEY, 359 },
	{ "subtitle", OP_KEY, 370 }, { "audio", OP_KEY, 392 },
	{ "teletext", OP_KEY, 388 }, { "text", OP_KEY, 388 },
	{ "aspect", OP_KEY, 373 },
	{ "tv", OP_KEY, 377 }, { "radio", OP_KEY, 385 },
	{ "list", OP_KEY, 393 }, { "favorites", OP_KEY, 364 },
	{ "favorite", OP_KEY, 364 }, { "pip", OP_KEY, 375 },
	{ "help", OP_KEY, 138 }, { "settings", OP_KEY, 141 },
	{ "setup", OP_KEY, 141 }, { "portal", OP_KEY, 156 },
	{ "sleep", OP_KEY, 142 }, { "options", OP_KEY, 357 },
	{ "contextmenu", OP_KEY, 438 }, { "context", OP_KEY, 438 },
	{ "f1", OP_KEY, 59 }, { "f2", OP_KEY, 60 }, { "vod", OP_KEY, 627 },
	{ "enter", OP_KEY, 28 },
	{ "number0", OP_KEY, 11 }, { "number1", OP_KEY, 2 },
	{ "number2", OP_KEY, 3 }, { "number3", OP_KEY, 4 },
	{ "number4", OP_KEY, 5 }, { "number5", OP_KEY, 6 },
	{ "number6", OP_KEY, 7 }, { "number7", OP_KEY, 8 },
	{ "number8", OP_KEY, 9 }, { "number9", OP_KEY, 10 },
	/* typing panel (the manifest's keyboard type) */
	{ "lettera", OP_KEY, 30 }, { "letterb", OP_KEY, 48 },
	{ "letterc", OP_KEY, 46 }, { "letterd", OP_KEY, 32 },
	{ "lettere", OP_KEY, 18 },
	{ "letterf", OP_KEY, 33 }, { "letterg", OP_KEY, 34 },
	{ "letterh", OP_KEY, 35 }, { "letteri", OP_KEY, 23 },
	{ "letterj", OP_KEY, 36 }, { "letterk", OP_KEY, 37 },
	{ "letterl", OP_KEY, 38 }, { "letterm", OP_KEY, 50 },
	{ "lettern", OP_KEY, 49 }, { "lettero", OP_KEY, 24 },
	{ "letterp", OP_KEY, 25 }, { "letterq", OP_KEY, 16 },
	{ "letterr", OP_KEY, 19 }, { "letters", OP_KEY, 31 },
	{ "lettert", OP_KEY, 20 }, { "letteru", OP_KEY, 22 },
	{ "letterv", OP_KEY, 47 }, { "letterw", OP_KEY, 17 },
	{ "letterx", OP_KEY, 45 }, { "lettery", OP_KEY, 21 },
	{ "letterz", OP_KEY, 44 },
	{ "a", OP_KEY, 30 }, { "b", OP_KEY, 48 }, { "c", OP_KEY, 46 },
	{ "d", OP_KEY, 32 }, { "e", OP_KEY, 18 }, { "f", OP_KEY, 33 },
	{ "g", OP_KEY, 34 }, { "h", OP_KEY, 35 }, { "i", OP_KEY, 23 },
	{ "j", OP_KEY, 36 }, { "k", OP_KEY, 37 }, { "l", OP_KEY, 38 },
	{ "m", OP_KEY, 50 }, { "n", OP_KEY, 49 }, { "o", OP_KEY, 24 },
	{ "p", OP_KEY, 25 }, { "q", OP_KEY, 16 }, { "r", OP_KEY, 19 },
	{ "s", OP_KEY, 31 }, { "t", OP_KEY, 20 }, { "u", OP_KEY, 22 },
	{ "v", OP_KEY, 47 }, { "w", OP_KEY, 17 }, { "x", OP_KEY, 45 },
	{ "y", OP_KEY, 21 }, { "z", OP_KEY, 44 },
	{ "space", OP_KEY, 57 }, { "backspace", OP_KEY, 14 },
	{ "shift", OP_KEY, 42 }, { "leftshift", OP_KEY, 42 },
	{ "dot", OP_KEY, 52 }, { "comma", OP_KEY, 51 },
	{ "minus", OP_KEY, 12 },
};

static void normalize_cmd(const char *in, char *out, size_t cap) {
	size_t n = 0;
	for (const char *p = in; *p && n + 1 < cap; p++) {
		unsigned char c = (unsigned char)*p;
		if (c == ' ' || c == '_' || c == '-') continue;
		out[n++] = (char)tolower(c);
	}
	out[n] = 0;
}

/* Returns 1 and fills kind/value, or 0 for an unknown command. */
static int key_lookup(const char *name, int *kind, int *value) {
	char norm[80];
	normalize_cmd(name, norm, sizeof norm);
	if (!norm[0]) return 0;
	/* A bare digit is the number row ("0".."9"). */
	if (norm[0] >= '0' && norm[0] <= '9' && !norm[1]) {
		*kind = OP_KEY;
		*value = norm[0] == '0' ? 11 : norm[0] - '0' + 1;
		return 1;
	}
	const char *cand[2] = { norm, NULL };
	char stripped[80];
	if (!strncmp(norm, "key", 3) && norm[3]) {
		/* KEY_VOLUMEUP and friends: strip the prefix, then match again.
		 * KEY_POWER is the one exception: as a power toggle it goes
		 * through powerstate 0 like our powertoggle command. */
		if (!strcmp(norm + 3, "power")) {
			*kind = OP_POWER; *value = 0; return 1;
		}
		snprintf(stripped, sizeof stripped, "%s", norm + 3);
		cand[1] = stripped;
	}
	for (int pass = 0; pass < 2; pass++) {
		const char *want = cand[pass];
		if (!want) continue;
		for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
			if (!strcmp(want, KEYS[i].id)) {
				*kind = KEYS[i].kind;
				*value = KEYS[i].value;
				return 1;
			}
		}
		if (want[0] >= '0' && want[0] <= '9' && !want[1]) {
			*kind = OP_KEY;
			*value = want[0] == '0' ? 11 : want[0] - '0' + 1;
			return 1;
		}
	}
	return 0;
}

/* ================================================================== HTTP transaction (one at a time) */

enum { TX_NONE, TX_SEND, TX_POLL, TX_PAIR };
static struct {
	int active, kind;
	struct worker_ctx *ctx;
	struct worker_http http;
	int op_kind, op_value;
	char box_id[BOX_ID_MAX];
	/* pair candidate (TX_PAIR only) */
	char p_host[HOST_MAX + 1], p_username[USER_MAX + 1], p_password[PASS_MAX + 1], p_name[BOX_NAME_MAX + 1];
	int p_port, p_https;
} txn;

/* instandby from a powerstate reply: 1 = in standby, 0 = on, -1 unreadable. */
static int parse_instandby(const char *body) {
	const char *p = strstr(body, "\"instandby\"");
	if (!p) return -1;
	p = strchr(p, ':');
	if (!p) return -1;
	p++;
	while (*p == ' ' || *p == '\t') p++;
	if (!strncmp(p, "true", 4)) return 1;
	if (!strncmp(p, "false", 5)) return 0;
	if (*p == '1') return 1;
	if (*p == '0') return 0;
	return -1;
}

static void fmt_unreachable(char *buf, size_t cap, const char *host) {
	snprintf(buf, cap,
	         "Couldn't reach the receiver at %s. It may be in deep standby, or OpenWebif may be off. Check the address, port and HTTPS setting.",
	         host);
}

static void fmt_status_err(char *buf, size_t cap, const char *host, int status) {
	if (status == 401)
		snprintf(buf, cap, "The receiver refused the username and password (HTTP 401) at %s. Check the login.", host);
	else if (status == 403)
		snprintf(buf, cap, "The receiver refused access (HTTP 403) at %s. The OpenWebif user may not have permission for this.", host);
	else if (status == 404)
		snprintf(buf, cap, "OpenWebif didn't answer at %s (HTTP 404). Check the port and that OpenWebif is on.", host);
	else if (status > 0)
		snprintf(buf, cap, "The receiver at %s answered HTTP %d instead of OK.", host, status);
	else
		snprintf(buf, cap, "The receiver at %s sent a reply we couldn't read.", host);
}

static void fmt_http_err(char *buf, size_t cap, const char *host, const struct worker_http_resp *resp) {
	switch (resp->err) {
	case WORKER_HTTP_OK:
	case WORKER_HTTP_ERR_BAD_STATUS:
		fmt_status_err(buf, cap, host, resp->status);
		break;
	case WORKER_HTTP_ERR_TIMEOUT:
		snprintf(buf, cap, "The receiver didn't answer in time. It may be in standby, or OpenWebif may be off.");
		break;
	case WORKER_HTTP_ERR_TOO_LARGE:
		snprintf(buf, cap, "The receiver sent a reply that was too large.");
		break;
	case WORKER_HTTP_ERR_TLS:
		snprintf(buf, cap, "The secure connection to the receiver failed. Check the HTTPS setting and port.");
		break;
	case WORKER_HTTP_ERR_CONNECT:
	case WORKER_HTTP_ERR_IO:
	default:
		fmt_unreachable(buf, cap, host);
		break;
	}
}

static void txn_reset(void) {
	w_secure_zero(txn.p_password, sizeof txn.p_password);
	txn.active = 0;
	txn.kind = TX_NONE;
	txn.ctx = NULL;
	txn.p_password[0] = 0;
}

static void txn_apply_outcome(struct worker_ctx *ctx, int kind, int ok, const char *err,
                              const char *box_id, int op_kind, int op_value, int instandby,
                              const char *p_host, int p_port, int p_https,
                              const char *p_username, const char *p_password, const char *p_name) {
	struct box *b = box_by_id(box_id);
	if (kind == TX_PAIR) {
		if (!ok) {
			pair_fail((err && err[0]) ? err :
			          "Couldn't reach the receiver. Check the address, port, HTTPS setting and login.");
			return;
		}
		if (instandby < 0) {
			pair_fail("The receiver answered, but its reply couldn't be read. Is this an Enigma2 box with OpenWebif on?");
			return;
		}
		b = box_by_endpoint(p_host, p_port, p_https, p_username);
		if (!b) {
			for (int i = 0; i < MAX_BOXES && !b; i++) if (!boxes[i].used) b = &boxes[i];
		}
		if (!b) {
			pair_fail("This hub already has 8 receivers.");
			return;
		}
		if (!b->used) {
			memset(b, 0, sizeof *b);
			b->used = 1;
			box_id_for(p_host, p_port, p_https, p_username, b->id, sizeof b->id);
		}
		snprintf(b->host, sizeof b->host, "%s", p_host);
		b->port = p_port;
		b->https = p_https;
		snprintf(b->username, sizeof b->username, "%s", p_username);
		snprintf(b->password, sizeof b->password, "%s", p_password);
		if (p_name[0]) snprintf(b->name, sizeof b->name, "%s", p_name);
		if (!b->name[0]) snprintf(b->name, sizeof b->name, "Enigma2 receiver");
		sanitize(b->name);
		b->last_ok = w_now_ms();
		b->last_poll = b->last_ok;
		b->power_known = 1;
		b->on = instandby == 0;
		b->error[0] = 0;
		b->connects++;
		worker_state_dirty(ctx, b->id);
		snprintf(pair.box_id, sizeof pair.box_id, "%s", b->id);
		if (worker_minor(ctx) < 1) {
			pair.state = P_PAIRED;
		} else {
			pair.state = P_CHECKING;	/* saving */
			pair.saving = 1;
			if (b->password[0]) {
				char pk[80];
				pw_key_for(b->id, pk, sizeof pk);
				worker_vault_set(ctx, pk, b->password, strlen(b->password), NULL, NULL);
			}
			unsigned gen = waiter_begin(3, "", b->id);
			if (!vault_save_boxes(ctx, gen)) waiter_finish(ctx, 0);
		}
		return;
	}
	if (!b) return;
	if (!ok) {
		box_set_error(ctx, b, (err && err[0]) ? err : "The receiver didn't answer.");
		return;
	}
	/* HTTP 200. */
	b->connects++;
	b->last_ok = w_now_ms();
	b->error[0] = 0;
	worker_state_dirty(ctx, b->id);
	if (kind == TX_SEND) {
		b->keys++;
		if (op_kind == OP_POWER) {
			if (op_value == 4) { b->on = 1; b->power_known = 1; }
			else if (op_value == 5) { b->on = 0; b->power_known = 1; }
			else if (op_value == 0) { b->power_known = 0; }
			b->last_poll = w_now_ms();
		}
	} else if (kind == TX_POLL) {
		if (instandby >= 0) {
			b->power_known = 1;
			b->on = instandby == 0;
		} else {
			snprintf(b->error, sizeof b->error, "The receiver sent a reply we couldn't read.");
		}
	}
}

static void on_http_done(void *owner, const struct worker_http_resp *resp) {
	(void)owner;
	struct worker_ctx *ctx = txn.ctx;
	int kind = txn.kind;
	int op_kind = txn.op_kind, op_value = txn.op_value;
	char box_id[BOX_ID_MAX];
	snprintf(box_id, sizeof box_id, "%s", txn.box_id);
	char p_host[HOST_MAX + 1], p_username[USER_MAX + 1], p_password[PASS_MAX + 1], p_name[BOX_NAME_MAX + 1];
	int p_port = txn.p_port, p_https = txn.p_https;
	snprintf(p_host, sizeof p_host, "%s", txn.p_host);
	snprintf(p_username, sizeof p_username, "%s", txn.p_username);
	snprintf(p_password, sizeof p_password, "%s", txn.p_password);
	snprintf(p_name, sizeof p_name, "%s", txn.p_name);
	txn_reset();

	struct box *b = box_by_id(box_id);
	const char *host = (kind == TX_PAIR) ? p_host : (b ? b->host : "");
	int ok = (resp->err == WORKER_HTTP_OK && resp->status == 200);
	int instandby = ok ? parse_instandby(resp->body) : -1;
	char err[192] = "";
	if (!ok) fmt_http_err(err, sizeof err, host, resp);

	txn_apply_outcome(ctx, kind, ok, err, box_id, op_kind, op_value, instandby,
	                  p_host, p_port, p_https, p_username, p_password, p_name);
	w_secure_zero(p_password, sizeof p_password);
}

static int txn_start(struct worker_ctx *ctx, int kind, const char *host, int port, int https,
                     const char *username, const char *password, const char *name,
                     const char *path, int op_kind, int op_value, const char *box_id) {
	if (txn.active) return -1;
	char ip[INET_ADDRSTRLEN];
	if (resolve_ipv4(host, port, ip) < 0) {
		char err[192];
		fmt_unreachable(err, sizeof err, host);
		txn_apply_outcome(ctx, kind, 0, err, box_id, op_kind, op_value, -1,
		                  host, port, https, username ? username : "", password ? password : "", name ? name : "");
		return -1;
	}
	char host_hdr[HOST_MAX + 16];
	snprintf(host_hdr, sizeof host_hdr, "%s:%d", host, port);
	char auth_val[512] = "";
	struct worker_http_header hdrs[2];
	size_t nhdrs = 0;
	hdrs[nhdrs].name = "Accept";
	hdrs[nhdrs].value = "application/json";
	nhdrs++;
	if (username && username[0]) {
		char cred[(USER_MAX + PASS_MAX + 4) * 4 / 3 + 8];
		char joined[USER_MAX + PASS_MAX + 2];
		snprintf(joined, sizeof joined, "%s:%s", username, password ? password : "");
		w_b64_encode(cred, (const unsigned char *)joined, strlen(joined));
		snprintf(auth_val, sizeof auth_val, "Basic %s", cred);
		w_secure_zero(joined, sizeof joined);
		w_secure_zero(cred, sizeof cred);
		hdrs[nhdrs].name = "Authorization";
		hdrs[nhdrs].value = auth_val;
		nhdrs++;
	}

	txn.active = 1;
	txn.kind = kind;
	txn.ctx = ctx;
	txn.op_kind = op_kind;
	txn.op_value = op_value;
	snprintf(txn.box_id, sizeof txn.box_id, "%s", box_id ? box_id : "");
	if (kind == TX_PAIR) {
		snprintf(txn.p_host, sizeof txn.p_host, "%s", host);
		snprintf(txn.p_username, sizeof txn.p_username, "%s", username ? username : "");
		snprintf(txn.p_password, sizeof txn.p_password, "%s", password ? password : "");
		snprintf(txn.p_name, sizeof txn.p_name, "%s", name ? name : "");
		txn.p_port = port;
		txn.p_https = https ? 1 : 0;
	}

	struct worker_http_req req;
	memset(&req, 0, sizeof req);
	req.method = "GET";
	req.addr = ip;
	req.port = port;
	req.host_hdr = host_hdr;
	req.path = path;
	req.headers = hdrs;
	req.nheaders = nhdrs;
	req.error_on_overflow = 1;
	req.timeout_ms = opt_timeout_ms;
	req.max_resp = RESP_MAX;
	req.use_tls = https ? 1 : 0;
	req.tls_mode = WORKER_TLS_SELF_SIGNED;
	req.tls_sni = host;

	int rc = worker_http_start(&txn.http, ctx, &req, on_http_done, NULL);
	w_secure_zero(auth_val, sizeof auth_val);
	if (rc < 0) {
		txn_reset();
		char err[192];
		fmt_unreachable(err, sizeof err, host);
		txn_apply_outcome(ctx, kind, 0, err, box_id, op_kind, op_value, -1,
		                  host, port, https, username ? username : "", password ? password : "", name ? name : "");
		return -1;
	}
	return 0;
}

static void txn_abort_pair(void) {
	if (!txn.active || txn.kind != TX_PAIR) return;
	worker_http_abort(&txn.http);
	txn_reset();
	pair_mark_idle();
}

/* Start whatever is next: a queued key for some box, else a due poll. */
static void txn_service(struct worker_ctx *ctx) {
	if (txn.active) return;
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used || !b->qcount) continue;
		struct op op = b->q[b->qhead];
		b->qhead = (b->qhead + 1) % QLEN;
		b->qcount--;
		char path[128];
		if (op.kind == OP_POWER)
			snprintf(path, sizeof path, "/api/powerstate?newstate=%d", op.value);
		else if (op.kind == OP_MUTE)
			snprintf(path, sizeof path, "/web/vol?set=mute");
		else if (op.longpress)
			snprintf(path, sizeof path, "/api/remotecontrol?command=%d&type=long", op.value);
		else
			snprintf(path, sizeof path, "/api/remotecontrol?command=%d", op.value);
		logmsg("box %s: GET %s", b->id, path);
		txn_start(ctx, TX_SEND, b->host, b->port, b->https, b->username, b->password,
		          "", path, op.kind, op.value, b->id);
		return;
	}
	int64_t now = w_now_ms();
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used || b->qcount) continue;
		if (b->last_poll && now - b->last_poll < 15000) continue;
		b->last_poll = now;
		txn_start(ctx, TX_POLL, b->host, b->port, b->https, b->username, b->password,
		          "", "/api/powerstate", OP_POWER, -1, b->id);
		return;
	}
}

/* ================================================================== hub requests */

static int p_bool(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = wjson_param_find(params, pend, key, &ve);
	if (!v) return -1;
	if (ve - v == 4 && !memcmp(v, "true", 4)) { *out = 1; return 0; }
	if (ve - v == 5 && !memcmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}

/* A secret setting arrives either as a plain string (the proxy routes)
 * or as {"secret":"…"} (the hub's private envelope); {"configured":true}
 * means "keep what is saved". Returns 1 = a new value is in out,
 * 0 = configured only, -1 = absent. */
static int p_secret(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_param_find(params, pend, key, &ve);
	if (!v) return -1;
	v = wjson_skip_ws(v, ve);
	if (v < ve && *v == '"') {
		out[0] = 0;
		return wjson_decode_str(v, ve, out, cap) == 0 ? 1 : -1;
	}
	if (v < ve && *v == '{') {
		char secret[PASS_MAX + 1] = "";
		if (wjson_str(v, ve, "secret", secret, sizeof secret) == 0) {
			snprintf(out, cap, "%s", secret);
			w_secure_zero(secret, sizeof secret);
			return 1;
		}
		int configured = 0;
		if (wjson_bool(v, ve, "configured", &configured) == 0 && configured) return 0;
		/* An empty object: treat as keep. */
		return 0;
	}
	return -1;
}

static void p_box_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (wjson_param_str(params, pend, "deviceId", id, cap) < 0 || !id[0])
		wjson_param_str(params, pend, "id", id, cap);
	if (!id[0]) wjson_param_str(params, pend, "device", id, cap);
}

static void wb_box(struct wbuf *s, const struct box *b) {
	int reach = box_reachable(b);
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", b->id);
	wbuf_str(s, b->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"port\":%d,\"https\":%s,\"username\":\"%s\","
	               "\"connected\":%s,\"reachable\":%s,\"on\":%s,\"power\":\"%s\","
	               "\"paired\":true,\"keys_sent\":%lu,\"connects\":%lu,\"error\":",
	            b->host, b->port, b->https ? "true" : "false", b->username,
	            reach ? "true" : "false", reach ? "true" : "false",
	            reach && b->power_known && b->on ? "true" : "false", power_of(b),
	            b->keys, b->connects);
	wbuf_str(s, b->error);
	wbuf_printf(s, "}");
}

static void status_json(struct wbuf *s) {
	wbuf_printf(s, "{\"version\":\"%s\",\"boxes\":[", VERSION);
	int first = 1;
	for (int i = 0; i < MAX_BOXES; i++) {
		if (!boxes[i].used) continue;
		wbuf_printf(s, "%s", first ? "" : ",");
		wb_box(s, &boxes[i]);
		first = 0;
	}
	wbuf_printf(s, "]}");
}

static int on_send(struct worker_ctx *ctx, const char *req_id, const struct worker_cmd *cmd) {
	const char *dev = cmd->device_id ? cmd->device_id : "";
	const char *name = cmd->command_id ? cmd->command_id : "";
	const char *phase = cmd->phase ? cmd->phase : "fire";
	struct box *b = box_by_id(dev);
	if (!b) { worker_reply_err(ctx, req_id, "invalid", "No such receiver."); return 0; }
	/* A ":start"/":end" suffix (app gestures) means press/hold vs release. */
	int kind = OP_KEY, value = 0;
	char base[220];
	snprintf(base, sizeof base, "%s", name);
	char *colon = strchr(base, ':');
	int dir = 0;	/* 0 fire/press, 1 hold, 2 release */
	if (colon && strncasecmp(base, "app:", 4)) {
		*colon = 0;
		dir = !strcasecmp(colon + 1, "start") ? 1 : !strcasecmp(colon + 1, "end") ? 2 : 0;
	} else if (!strcmp(phase, "hold")) {
		dir = 1;
	} else if (!strcmp(phase, "release")) {
		dir = 2;
	}
	if (!key_lookup(base, &kind, &value)) {
		logmsg("unknown command: %s %s", dev, name);
		worker_reply_err(ctx, req_id, "invalid", "unknown receiver or command");
		return 0;
	}
	/* Releases are no-ops: a press already went out as one complete
	 * request and a hold went out as one long press (see the header).
	 * Nothing is held down on the box, so there is nothing to let go. */
	if (dir == 2) {
		worker_reply_ok(ctx, req_id, "{\"outcome\":\"queued\"}");
		return 0;
	}
	if (b->qcount >= QLEN) {
		worker_reply_err(ctx, req_id, "busy", "The receiver is still working on the last keys.");
		return 0;
	}
	struct op *op = &b->q[(b->qhead + b->qcount) % QLEN];
	op->kind = kind;
	op->value = value;
	op->longpress = (dir == 1 && kind == OP_KEY) ? 1 : 0;
	b->qcount++;
	worker_reply_ok(ctx, req_id, "{\"outcome\":\"queued\"}");
	return 0;
}

static void on_state_get(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct wbuf s;
	wbuf_init(&s, 8192);
	if (dev[0]) {
		struct box *b = box_by_id(dev);
		if (!b) { wbuf_free(&s); worker_reply_err(ctx, req_id, "invalid", "No such receiver."); return; }
		wb_box(&s, b);
	} else {
		status_json(&s);
	}
	if (s.over || !s.b) worker_reply_err(ctx, req_id, "failed", "The receiver list is too large to send.");
	else worker_reply_ok(ctx, req_id, s.b);
	wbuf_free(&s);
}

static void reply_discover(struct worker_ctx *ctx, const char *req_id) {
	/* Receivers don't announce themselves usefully here; the paired set
	 * is the answer, and manual address entry covers the rest. */
	struct wbuf s;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"searching\":false,\"found\":[");
	int first = 1;
	for (int i = 0; i < MAX_BOXES; i++) {
		if (!boxes[i].used) continue;
		wbuf_printf(&s, "%s{\"name\":", first ? "" : ",");
		wbuf_str(&s, boxes[i].name);
		wbuf_printf(&s, ",\"host\":\"%s\",\"paired\":\"%s\"}", boxes[i].host, boxes[i].id);
		first = 0;
	}
	wbuf_printf(&s, "]}");
	if (!s.over) worker_reply_ok(ctx, req_id, s.b);
	else worker_reply_err(ctx, req_id, "failed", "The receiver list is too large to send.");
	wbuf_free(&s);
}

static int default_port(int https) { return https ? 443 : 80; }

static void on_pair_start(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char host[HOST_MAX + 1] = "", username[USER_MAX + 1] = "", name[BOX_NAME_MAX + 1] = "";
	char password[PASS_MAX + 1] = "";
	wjson_param_str(params, pend, "host", host, sizeof host);
	wjson_param_str(params, pend, "username", username, sizeof username);
	wjson_param_str(params, pend, "name", name, sizeof name);
	int have_pw = p_secret(params, pend, "password", password, sizeof password);
	if (have_pw < 0) password[0] = 0;
	int port = 0, https = 0;
	wjson_param_int(params, pend, "port", &port);
	p_bool(params, pend, "https", &https);
	if (!valid_host(host)) {
		worker_reply_err(ctx, req_id, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (port < 0 || port > 65535) {
		worker_reply_err(ctx, req_id, "invalid", "The port must be between 1 and 65535.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (!port) port = default_port(https);
	sanitize(host);
	sanitize(username);
	sanitize(name);
	for (char *p = password; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
	struct box *known = box_by_endpoint(host, port, https, username);
	if (!known && box_count() >= MAX_BOXES) {
		worker_reply_err(ctx, req_id, "conflict", "This hub already has 8 receivers.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (txn.active && txn.kind == TX_PAIR) {
		worker_reply_err(ctx, req_id, "busy", "A connection test is already running.");
		w_secure_zero(password, sizeof password);
		return;
	}
	memset(&pair, 0, sizeof pair);
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name);
	if (known && known->name[0] && !pair.name[0]) snprintf(pair.name, sizeof pair.name, "%s", known->name);
	pair.started = w_now_ms();
	pair.state = P_CONNECTING;
	/* Test the connection: GET /api/powerstate with the login. Only a
	 * readable instandby answer saves the box (in txn_apply_outcome). */
	int rc = txn_start(ctx, TX_PAIR, host, port, https, username, password, name,
	                   "/api/powerstate", OP_POWER, -1, "");
	w_secure_zero(password, sizeof password);
	if (rc < 0 && pair.state == P_CONNECTING && !pair.error[0])
		pair_fail("Couldn't reach the receiver.");
	reply_pair(ctx, req_id);
}

static void on_pair_cancel(struct worker_ctx *ctx, const char *req_id) {
	if (txn.active && txn.kind == TX_PAIR) txn_abort_pair();
	else pair_mark_idle();
	reply_pair(ctx, req_id);
}

static void on_settings_get(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { worker_reply_err(ctx, req_id, "invalid", "No such receiver."); return; }
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"port\":%d,\"https\":%s,\"username\":\"%s\",\"name\":",
	            b->id, cfg_revision, b->host, b->port, b->https ? "true" : "false", b->username);
	wbuf_str(&s, b->name);
	if (b->password[0]) wbuf_printf(&s, ",\"password\":{\"configured\":true}");
	wbuf_printf(&s, "}}");
	if (!s.over) worker_reply_ok(ctx, req_id, s.b);
	wbuf_free(&s);
}

static void on_settings_validate(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char host[HOST_MAX + 1] = "";
	if (wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !valid_host(host)) {
		worker_reply_err(ctx, req_id, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		return;
	}
	int port;
	if (wjson_param_int(params, pend, "port", &port) == 0 && (port < 0 || port > 65535)) {
		worker_reply_err(ctx, req_id, "invalid", "The port must be between 1 and 65535.");
		return;
	}
	worker_reply_ok(ctx, req_id, "{\"valid\":true}");
}

static void on_settings_apply(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "", host[HOST_MAX + 1] = "", username[USER_MAX + 1] = "", name[BOX_NAME_MAX + 1] = "";
	char password[PASS_MAX + 1] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { worker_reply_err(ctx, req_id, "invalid", "No such receiver."); return; }
	int rev = 0;
	if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		worker_reply_err(ctx, req_id, "conflict", "The receiver settings changed; reload and try again.");
		return;
	}
	int has_host = wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	int has_user = wjson_param_str(params, pend, "username", username, sizeof username) == 0;
	int has_name = wjson_param_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	int port = 0, https = 0, has_port = wjson_param_int(params, pend, "port", &port) == 0;
	int has_https = p_bool(params, pend, "https", &https) == 0;
	int pw = p_secret(params, pend, "password", password, sizeof password);	/* 1 new, 0 keep, -1 absent */
	if (has_host && !valid_host(host)) {
		worker_reply_err(ctx, req_id, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (has_port && (port < 0 || port > 65535)) {
		worker_reply_err(ctx, req_id, "invalid", "The port must be between 1 and 65535.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (waiter.used) {
		worker_reply_err(ctx, req_id, "busy", "The hub is still saving the last change.");
		w_secure_zero(password, sizeof password);
		return;
	}
	if (has_host) { snprintf(b->host, sizeof b->host, "%s", host); sanitize(b->host); b->last_ok = 0; b->power_known = 0; }
	if (has_port) b->port = port ? port : default_port(has_https ? https : b->https);
	if (has_https) { b->https = https ? 1 : 0; if (!has_port) b->port = default_port(b->https); }
	if (has_user) { snprintf(b->username, sizeof b->username, "%s", username); sanitize(b->username); }
	if (has_name) { snprintf(b->name, sizeof b->name, "%s", name); sanitize(b->name); }
	worker_state_dirty(ctx, b->id);
	cfg_revision++;
	if (pw == 1) {
		for (char *p = password; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
		char pk[80];
		pw_key_for(b->id, pk, sizeof pk);
		if (password[0]) {
			if (worker_minor(ctx) >= 1) worker_vault_set(ctx, pk, password, strlen(password), NULL, NULL);
			snprintf(b->password, sizeof b->password, "%s", password);
		} else {
			if (worker_minor(ctx) >= 1) worker_vault_delete(ctx, pk, NULL, NULL);
			b->password[0] = 0;
		}
	}
	w_secure_zero(password, sizeof password);
	if (worker_minor(ctx) < 1) { worker_reply_ok(ctx, req_id, "{}"); return; }
	unsigned gen = waiter_begin(1, req_id, dev);
	if (!vault_save_boxes(ctx, gen)) waiter_finish(ctx, 0);
}

static void on_unpair(struct worker_ctx *ctx, const char *req_id, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { worker_reply_ok(ctx, req_id, "{\"note\":\"no such receiver\"}"); return; }
	if (waiter.used) { worker_reply_err(ctx, req_id, "busy", "The hub is still saving the last change."); return; }
	logmsg("forgot receiver %s (%s)", b->id, b->name);
	char pk[80];
	pw_key_for(b->id, pk, sizeof pk);
	w_secure_zero(b->password, sizeof b->password);
	memset(b, 0, sizeof *b);
	worker_state_forget(ctx, dev);
	if (worker_minor(ctx) < 1) { worker_reply_ok(ctx, req_id, "{}"); return; }
	worker_vault_delete(ctx, pk, NULL, NULL);
	unsigned gen = waiter_begin(2, req_id, dev);
	if (!vault_save_boxes(ctx, gen)) waiter_finish(ctx, 0);
}

/* ================================================================== state.changed events */

static void emit_states(struct worker_ctx *ctx) {
	if (!worker_ready_sent(ctx) || worker_minor(ctx) < 1) return;
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used) continue;
		int reach = box_reachable(b);
		char buf[732];
		struct wbuf s;
		wbuf_init_fixed(&s, buf, sizeof buf);
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		                "\"on\":%s,\"paired\":true,\"connected\":%s,\"power\":\"%s\",\"keys_sent\":%lu,\"connects\":%lu,\"host\":\"%s\"",
		            b->id, reach ? "true" : "false", reach ? "true" : "false",
		            reach && b->power_known && b->on ? "true" : "false",
		            reach ? "true" : "false",
		            power_of(b), b->keys, b->connects, b->host);
		wbuf_printf(&s, ",\"name\":");
		wbuf_str(&s, b->name);
		wbuf_printf(&s, ",\"error\":");
		wbuf_str(&s, b->error);
		wbuf_printf(&s, "}");
		if (!s.over) worker_emit_state_changed(ctx, b->id, buf);
	}
}

/* ================================================================== worker_ops + main */

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	if (worker_minor(ctx) >= 1) {
		load_phase = 0;
		load_inflight = 0;
		load_retry_at = 0;
		load_next(ctx);
	} else {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
	}
	return 0;
}

static int on_rpc(struct worker_ctx *ctx, const char *req_id, const char *method,
                  const char *params_json, size_t params_len) {
	const char *pend = params_json + params_len;
	if (!strcmp(method, "state.get")) on_state_get(ctx, req_id, params_json, pend);
	else if (!strcmp(method, "discover.start") || !strcmp(method, "discover.status") ||
	         !strcmp(method, "discover.cancel")) reply_discover(ctx, req_id);
	else if (!strcmp(method, "pair.start")) on_pair_start(ctx, req_id, params_json, pend);
	else if (!strcmp(method, "pair.status") || !strcmp(method, "pair.submit")) reply_pair(ctx, req_id);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(ctx, req_id);
	else if (!strcmp(method, "settings.get")) on_settings_get(ctx, req_id, params_json, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(ctx, req_id, params_json, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(ctx, req_id, params_json, pend);
	else if (!strcmp(method, "unpair")) on_unpair(ctx, req_id, params_json, pend);
	else return -1;
	return 0;
}

static void on_tick(struct worker_ctx *ctx, uint64_t now_u) {
	int64_t now = (int64_t)now_u;
	load_next(ctx);
	txn_service(ctx);
	worker_http_tick(&txn.http, now);
	if (waiter.used && now >= waiter.deadline) waiter_finish(ctx, 0);
	emit_states(ctx);
}

static void on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	worker_http_abort(&txn.http);
	txn_reset();
}

static const struct worker_ops ENIGMA2_OPS = {
	.plugin_id = "com.melodious.enigma2",
	.on_hello = on_hello,
	.on_cmd = on_send,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.on_shutdown = on_shutdown,
	.poll_ms = 50,
};

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) {
			opt_verbose = 1;
			worker_set_verbose(1);
		} else if (!strcmp(argv[i], "--timeout-ms") && i + 1 < argc) {
			int v = atoi(argv[++i]);
			if (v >= 200 && v <= 30000) opt_timeout_ms = v;
		}
	}
	return worker_run(argc, argv, &ENIGMA2_OPS, NULL);
}
