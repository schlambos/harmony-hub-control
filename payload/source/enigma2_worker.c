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
 * Worker contract: the same v1.1 IPC on fd 3 as the other first-party
 * workers (hello entropy seeds the PRNG BearSSL needs, since the jail has
 * no /dev/urandom; brokered vault records boxes.tsv + pw-<id>). Test hooks
 * (the supervisor passes no arguments): -v --timeout-ms N.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "bearssl.h"
#include "inner.h"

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
#define DBG(...) logmsg(__VA_ARGS__)

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void secure_zero(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--) *v++ = 0;
}

static void hex_encode(char *out, const unsigned char *in, size_t len) {
	static const char hx[] = "0123456789abcdef";
	for (size_t i = 0; i < len; i++) { out[2 * i] = hx[in[i] >> 4]; out[2 * i + 1] = hx[in[i] & 15]; }
	out[2 * len] = 0;
}

static int hex_nibble(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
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

/* ================================================================== base64 */

static size_t b64_encode(char *out, const unsigned char *in, size_t len) {
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		unsigned v = (unsigned)in[i] << 16;
		if (i + 1 < len) v |= (unsigned)in[i + 1] << 8;
		if (i + 2 < len) v |= in[i + 2];
		out[o++] = b64[v >> 18];
		out[o++] = b64[(v >> 12) & 63];
		out[o++] = i + 1 < len ? b64[(v >> 6) & 63] : '=';
		out[o++] = i + 2 < len ? b64[v & 63] : '=';
	}
	out[o] = 0;
	return o;
}

static int b64_val(int c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}

static int b64_decode(const char *in, size_t len, unsigned char *out, size_t cap, size_t *outlen) {
	size_t o = 0;
	unsigned acc = 0;
	int bits = 0;
	for (size_t i = 0; i < len; i++) {
		if (in[i] == '=') break;
		int v = b64_val((unsigned char)in[i]);
		if (v < 0) return -1;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (o >= cap) return -1;
			out[o++] = (unsigned char)((acc >> bits) & 0xff);
		}
	}
	*outlen = o;
	return 0;
}

/* ================================================================== lightweight JSON scanner */

static const char *j_skip_ws(const char *p, const char *end) {
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
	return p;
}

static const char *j_skip_str(const char *p, const char *end) {
	if (p >= end || *p != '"') return p;
	p++;
	while (p < end) {
		if (*p == '\\' && p + 1 < end) { p += 2; continue; }
		if (*p == '"') return p + 1;
		p++;
	}
	return end;
}

static const char *j_skip_val(const char *p, const char *end) {
	p = j_skip_ws(p, end);
	if (p >= end) return end;
	if (*p == '"') return j_skip_str(p, end);
	if (*p == '{' || *p == '[') {
		int depth = 0;
		while (p < end) {
			if (*p == '"') { p = j_skip_str(p, end); continue; }
			if (*p == '{' || *p == '[') depth++;
			else if (*p == '}' || *p == ']') { if (--depth <= 0) return p + 1; }
			p++;
		}
		return end;
	}
	while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		p++;
	return p;
}

static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
	p = j_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	size_t o = 0;
	while (p < end && *p != '"') {
		char ch = *p++;
		if (ch == '\\' && p < end) {
			char esc = *p++;
			switch (esc) {
			case '"': ch = '"'; break;
			case '\\': ch = '\\'; break;
			case '/': ch = '/'; break;
			case 'n': ch = '\n'; break;
			case 'r': ch = '\r'; break;
			case 't': ch = '\t'; break;
			case 'u':
				if (p + 4 <= end) {
					unsigned v = 0;
					int ok = 1;
					for (int i = 0; i < 4; i++) {
						int h = hex_nibble((unsigned char)p[i]);
						if (h < 0) ok = 0;
						else v = (v << 4) | (unsigned)h;
					}
					p += 4;
					ch = (ok && v >= 0x20 && v < 0x7f) ? (char)v : ' ';
				} else ch = ' ';
				break;
			default: ch = esc; break;
			}
		}
		if (o + 1 < cap) out[o++] = ch;
	}
	if (cap) out[o] = 0;
	return (p < end && *p == '"') ? 0 : -1;
}

static const char *j_obj_find(const char *obj, const char *end, const char *key, const char **val_end_out) {
	const char *p = j_skip_ws(obj, end);
	if (p >= end || *p != '{') return NULL;
	p++;
	while (p < end) {
		p = j_skip_ws(p, end);
		if (p >= end || *p == '}') return NULL;
		if (*p == ',') { p++; continue; }
		if (*p != '"') return NULL;
		char kbuf[64];
		if (j_decode_str(p, end, kbuf, sizeof kbuf) < 0) return NULL;
		p = j_skip_str(p, end);
		p = j_skip_ws(p, end);
		if (p >= end || *p != ':') return NULL;
		p = j_skip_ws(p + 1, end);
		const char *ve = j_skip_val(p, end);
		if (!strcmp(kbuf, key)) {
			if (val_end_out) *val_end_out = ve;
			return p;
		}
		p = ve;
	}
	return NULL;
}

static int j_obj_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v) return -1;
	return j_decode_str(v, ve, out, cap);
}

static int j_obj_bool(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v) return -1;
	if (ve - v == 4 && !memcmp(v, "true", 4)) { *out = 1; return 0; }
	if (ve - v == 5 && !memcmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}

static int j_obj_int(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v || v >= ve) return -1;
	char buf[32];
	size_t n = (size_t)(ve - v);
	if (n >= sizeof buf) return -1;
	memcpy(buf, v, n);
	buf[n] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e != 0) return -1;
	*out = (int)val;
	return 0;
}

/* ================================================================== random */

static br_hmac_drbg_context global_rng;
static int rng_ready = 0;

static void rng_init(void) {
	if (rng_ready) return;
	br_hmac_drbg_init(&global_rng, &br_sha256_vtable, NULL, 0);
	struct timeval tv;
	gettimeofday(&tv, NULL);
	pid_t pid = getpid();
	br_hmac_drbg_update(&global_rng, &tv, sizeof tv);
	br_hmac_drbg_update(&global_rng, &pid, sizeof pid);
	rng_ready = 1;
}

static void random_bytes(unsigned char *out, size_t len) {
	rng_init();
	global_rng.vtable->generate(&global_rng.vtable, out, len);
}

/* ================================================================== JSON output + hub IPC */

struct sbuf { char *b; size_t n, cap; int over; };

static void sb_init(struct sbuf *s, size_t cap) {
	s->b = malloc(cap);
	s->n = 0;
	s->over = 0;
	s->cap = s->b ? cap : 0;
	if (s->b) s->b[0] = 0;
}

static void sb_free(struct sbuf *s) { free(s->b); s->b = NULL; s->n = s->cap = 0; }

static void sb(struct sbuf *s, const char *fmt, ...) {
	if (!s->b || s->over) return;
	va_list ap;
	va_start(ap, fmt);
	int w = vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap);
	va_end(ap);
	if (w < 0 || (size_t)w >= s->cap - s->n) { s->over = 1; return; }
	s->n += (size_t)w;
}

static void sb_str(struct sbuf *s, const char *v) {
	sb(s, "\"");
	for (; *v; v++) {
		if (*v == '"' || *v == '\\') sb(s, "\\%c", *v);
		else if ((unsigned char)*v < 0x20) sb(s, "%c", *v);
		else sb(s, "%c", *v);
	}
	sb(s, "\"");
}

#define IPC_FD 3
#define FRAME_MAX 32768
#define OUT_CAP (96 * 1024)
#define CALL_SLOTS 16
#define VWRITE_SLOTS 16
#define EVENT_MIN_MS 250
#define EVENT_BEAT_MS 10000
#define SAVE_WAIT_MS 3500

static unsigned char in_buf[4 + FRAME_MAX];
static size_t in_n;
static unsigned char out_buf[OUT_CAP];
static size_t out_n, out_off;
static int ipc_alive = 1;
static int stopping;
static int minor_ver = -1;
static int ready_sent;

static void be32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

static int ipc_queue(const char *json, size_t len) {
	if (!ipc_alive || len == 0 || len >= FRAME_MAX) return -1;
	size_t pending = out_n - out_off;
	if (pending + 4 + len > OUT_CAP) return -1;
	if (out_n + 4 + len > OUT_CAP) {
		memmove(out_buf, out_buf + out_off, pending);
		out_n = pending;
		out_off = 0;
	}
	be32(out_buf + out_n, (uint32_t)len);
	memcpy(out_buf + out_n + 4, json, len);
	out_n += 4 + len;
	return 0;
}

static void ipc_flush(void) {
	while (ipc_alive && out_off < out_n) {
		ssize_t w = send(IPC_FD, out_buf + out_off, out_n - out_off, MSG_NOSIGNAL);
		if (w > 0) { out_off += (size_t)w; continue; }
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		ipc_alive = 0;
		break;
	}
	if (out_off == out_n) out_off = out_n = 0;
}

static void reply_result(const char *id_raw, const char *result_obj) {
	char *buf = malloc(strlen(result_obj) + 64);
	if (!buf) return;
	int n = snprintf(buf, strlen(result_obj) + 64, "{\"id\":%s,\"result\":%s}", id_raw, result_obj);
	if (n > 0) ipc_queue(buf, (size_t)n);
	free(buf);
}

static void reply_error(const char *id_raw, const char *code, const char *message) {
	char buf[640];
	struct sbuf s = { buf, 0, sizeof buf, 0 };
	sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
	sb_str(&s, message ? message : "");
	sb(&s, "}}");
	if (!s.over) ipc_queue(buf, s.n);
}

/* ================================================================== BearSSL X.509 (self-signed) */

/* Accepts a receiver's self-signed TLS certificate (RSA or ECDSA): the
 * reference accepts self-signed certificates, and OpenWebif's is one.
 * Application-layer authentication is Basic Auth over the settings. */
struct any_x509 {
	const br_x509_class *vtable;
	int index;
	br_x509_decoder_context dc;
	br_x509_pkey pkey;
	unsigned char n[512], e[8];
	unsigned char q[256];
};

static void any_start_chain(const br_x509_class **ctx, const char *server_name) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	(void)server_name;
	c->index = 0;
	memset(&c->pkey, 0, sizeof c->pkey);
}
static void any_start_cert(const br_x509_class **ctx, uint32_t length) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	(void)length;
	if (c->index == 0) br_x509_decoder_init(&c->dc, NULL, NULL);
}
static void any_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	if (c->index == 0) br_x509_decoder_push(&c->dc, buf, len);
}
static void any_end_cert(const br_x509_class **ctx) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	c->index++;
}
static unsigned any_end_chain(const br_x509_class **ctx) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	const br_x509_pkey *pk = br_x509_decoder_get_pkey(&c->dc);
	if (!pk) return BR_ERR_X509_UNSUPPORTED;
	if (pk->key_type == BR_KEYTYPE_RSA) {
		if (pk->key.rsa.nlen > sizeof c->n || pk->key.rsa.elen > sizeof c->e)
			return BR_ERR_X509_UNSUPPORTED;
		memcpy(c->n, pk->key.rsa.n, pk->key.rsa.nlen);
		memcpy(c->e, pk->key.rsa.e, pk->key.rsa.elen);
		c->pkey.key_type = BR_KEYTYPE_RSA;
		c->pkey.key.rsa.n = c->n;
		c->pkey.key.rsa.nlen = pk->key.rsa.nlen;
		c->pkey.key.rsa.e = c->e;
		c->pkey.key.rsa.elen = pk->key.rsa.elen;
		return 0;
	}
	if (pk->key_type == BR_KEYTYPE_EC) {
		if (pk->key.ec.qlen > sizeof c->q)
			return BR_ERR_X509_UNSUPPORTED;
		memcpy(c->q, pk->key.ec.q, pk->key.ec.qlen);
		c->pkey.key_type = BR_KEYTYPE_EC;
		c->pkey.key.ec.curve = pk->key.ec.curve;
		c->pkey.key.ec.q = c->q;
		c->pkey.key.ec.qlen = pk->key.ec.qlen;
		return 0;
	}
	return BR_ERR_X509_UNSUPPORTED;
}
static const br_x509_pkey *any_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
	struct any_x509 *c = (struct any_x509 *)ctx;
	if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
	return &c->pkey;
}
static const br_x509_class any_x509_vtable = {
	sizeof(struct any_x509), any_start_chain, any_start_cert, any_append,
	any_end_cert, any_end_chain, any_get_pkey
};

static void ssl_profile(br_ssl_client_context *c) {
	static const uint16_t suites[] = {
		BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
		BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
		BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA,
		BR_TLS_RSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_RSA_WITH_AES_256_GCM_SHA384,
		BR_TLS_RSA_WITH_AES_128_CBC_SHA256,
		BR_TLS_RSA_WITH_AES_128_CBC_SHA,
	};
	br_ssl_client_zero(c);
	br_ssl_engine_set_versions(&c->eng, BR_TLS12, BR_TLS12);
	br_ssl_engine_set_suites(&c->eng, suites, sizeof suites / sizeof suites[0]);
	br_ssl_engine_set_default_ec(&c->eng);
	br_ssl_client_set_default_rsapub(c);
	br_ssl_engine_set_default_rsavrfy(&c->eng);
	br_ssl_engine_set_default_ecdsa(&c->eng);
	br_ssl_engine_set_hash(&c->eng, br_sha256_ID, &br_sha256_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha384_ID, &br_sha384_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha512_ID, &br_sha512_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha1_ID, &br_sha1_vtable);
	br_ssl_engine_set_prf_sha256(&c->eng, &br_tls12_sha256_prf);
	br_ssl_engine_set_prf_sha384(&c->eng, &br_tls12_sha384_prf);
	br_ssl_engine_set_default_aes_gcm(&c->eng);
	br_ssl_engine_set_default_aes_cbc(&c->eng);
	br_ssl_engine_set_default_chapol(&c->eng);
}

/* ================================================================== brokered calls + vault */

enum { K_NONE, K_VAULT_GET, K_VAULT_SET, K_VAULT_DELETE, K_VAULT_LIST };
struct call {
	unsigned long id;
	int kind;
	unsigned gen;
	char key[80];
	long long sent;
};
static struct call calls[CALL_SLOTS];
static unsigned long next_call_id = 1000000UL;
static int vault_loaded;

struct call *call_start_sized(int kind, const char *method, const char *params) {
	if (minor_ver < 1) return NULL;
	struct call *c = NULL;
	for (int i = 0; i < CALL_SLOTS && !c; i++) if (calls[i].kind == K_NONE) c = &calls[i];
	if (!c) return NULL;
	size_t cap = strlen(params) + 96;
	char *buf = malloc(cap);
	if (!buf) return NULL;
	unsigned long id = next_call_id++;
	int n = snprintf(buf, cap, "{\"id\":%lu,\"method\":\"%s\",\"params\":%s}", id, method, params);
	int rc = (n > 0 && (size_t)n < cap) ? ipc_queue(buf, (size_t)n) : -1;
	free(buf);
	if (rc < 0) return NULL;
	memset(c, 0, sizeof *c);
	c->id = id;
	c->kind = kind;
	c->sent = now_ms();
	return c;
}

static struct call *call_start(int kind, const char *method, const char *params) {
	return call_start_sized(kind, method, params);
}

/* ---- vault writes: one at a time, in order --- */

struct vwrite {
	int used;
	char key[80];
	unsigned char *data;
	size_t len;
	int del;
	unsigned seq;
};
static struct vwrite vwrites[VWRITE_SLOTS];
static unsigned write_seq, acked_seq;
static int write_inflight, write_tries;
static long long write_retry_at;

/* the one waiter (settings/unpair/pair save) */
static struct {
	int used;
	char id_raw[24];
	unsigned seq;
	long long deadline;
	int kind;	/* 1 settings, 2 unpair, 3 pair-save */
	char box_id[BOX_ID_MAX];
} waiter;

static void waiter_finish(int ok);

static unsigned vault_write(const char *key, const void *data, size_t len) {
	write_seq++;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (vwrites[i].used) continue;
		vwrites[i].used = 1;
		snprintf(vwrites[i].key, sizeof vwrites[i].key, "%s", key);
		vwrites[i].data = malloc(len ? len : 1);
		if (vwrites[i].data) memcpy(vwrites[i].data, data, len);
		vwrites[i].len = len;
		vwrites[i].del = 0;
		vwrites[i].seq = write_seq;
		return write_seq;
	}
	return write_seq;
}

static unsigned vault_delete(const char *key) {
	write_seq++;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (vwrites[i].used) continue;
		vwrites[i].used = 1;
		snprintf(vwrites[i].key, sizeof vwrites[i].key, "%s", key);
		vwrites[i].data = NULL;
		vwrites[i].len = 0;
		vwrites[i].del = 1;
		vwrites[i].seq = write_seq;
		return write_seq;
	}
	return write_seq;
}

static void kick_write(void) {
	if (write_inflight || minor_ver < 1 || now_ms() < write_retry_at) return;
	struct vwrite *w = NULL;
	for (int i = 0; i < VWRITE_SLOTS && !w; i++)
		if (vwrites[i].used && (!w || vwrites[i].seq < w->seq)) w = &vwrites[i];
	if (!w) return;
	if (w->del) {
		char params[160];
		snprintf(params, sizeof params, "{\"key\":\"%s\"}", w->key);
		struct call *c = call_start(K_VAULT_DELETE, "vault.delete", params);
		if (!c) { write_retry_at = now_ms() + 500; return; }
		snprintf(c->key, sizeof c->key, "%s", w->key);
		c->gen = w->seq;
		write_inflight = 1;
		return;
	}
	size_t b64cap = (w->len + 2) / 3 * 4 + 4;
	size_t pcap = b64cap + 160;
	char *b64 = malloc(b64cap), *params = malloc(pcap);
	if (!b64 || !params) { free(b64); free(params); write_retry_at = now_ms() + 500; return; }
	b64_encode(b64, w->data, w->len);
	snprintf(params, pcap, "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", w->key, b64);
	struct call *c = call_start(K_VAULT_SET, "vault.set", params);
	free(b64);
	free(params);
	if (!c) { write_retry_at = now_ms() + 500; return; }
	snprintf(c->key, sizeof c->key, "%s", w->key);
	c->gen = w->seq;
	write_inflight = 1;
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
	long long last_ok, last_poll, last_event;
	int dirty;
	char last_snap[640];
};

static struct box boxes[MAX_BOXES];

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
	hex_encode(hex, dig, sizeof dig);
	snprintf(out, cap, "%s%.8s", BOX_ID_PREFIX, hex);
}

static int box_reachable(const struct box *b) {
	return b->used && b->last_ok && now_ms() - b->last_ok < 30000;
}

static const char *power_of(const struct box *b) {
	if (!box_reachable(b) || !b->power_known) return "unknown";
	return b->on ? "on" : "standby";
}

static void box_set_error(struct box *b, const char *msg) {
	snprintf(b->error, sizeof b->error, "%s", msg ? msg : "");
	b->dirty = 1;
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

static unsigned vault_save_boxes(void) {
	char buf[MAX_BOXES * (HOST_MAX + USER_MAX + BOX_NAME_MAX + 64)];
	int n = boxes_serialize(buf, sizeof buf);
	return vault_write("boxes.tsv", buf, (size_t)(n > 0 ? n : 0));
}

static void pw_key_for(const char *id, char *out, size_t cap) {
	snprintf(out, cap, "pw-%s", id);
}

static void boxes_parse(char *text) {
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
		b->dirty = 1;
		b->error[0] = 0;
		logmsg("receiver %s (%s) at %s:%d", b->id, b->name, b->host, b->port);
	}
}

/* ---- vault load: boxes.tsv, then the pw-* password records --- */

static int load_phase;	/* 0 boxes.tsv, 1 list pw-*, 2 get pw records */
static int load_inflight;
static long long load_retry_at;
static char pw_keys[32][48];
static int pw_count, pw_i;

static void load_next(void) {
	if (load_inflight || minor_ver < 1 || vault_loaded) return;
	if (now_ms() < load_retry_at) return;
	struct call *c = NULL;
	if (load_phase == 0) {
		c = call_start(K_VAULT_GET, "vault.get", "{\"key\":\"boxes.tsv\",\"encoding\":\"base64\"}");
		if (c) snprintf(c->key, sizeof c->key, "%s", "boxes.tsv");
	} else if (load_phase == 1) {
		c = call_start(K_VAULT_LIST, "vault.list", "{\"prefix\":\"pw-\"}");
	} else {
		if (pw_i >= pw_count) { vault_loaded = 1; return; }
		char params[160];
		snprintf(params, sizeof params, "{\"key\":\"%s\",\"encoding\":\"base64\"}", pw_keys[pw_i]);
		c = call_start(K_VAULT_GET, "vault.get", params);
		if (c) snprintf(c->key, sizeof c->key, "%s", pw_keys[pw_i]);
	}
	if (!c) { load_retry_at = now_ms() + 500; return; }
	load_inflight = 1;
}

static void load_record(const char *key, unsigned char *data, size_t len) {
	if (!strcmp(key, "boxes.tsv")) {
		data[len] = 0;
		boxes_parse((char *)data);
		free(data);
		return;
	}
	if (!strncmp(key, "pw-", 3)) {
		struct box *b = box_by_id(key + 3);
		if (b) {
			if (len > PASS_MAX) len = PASS_MAX;
			memcpy(b->password, data, len);
			b->password[len] = 0;
		}
	}
	free(data);
}

static void write_done(unsigned seq, int ok) {
	for (int i = 0; i < VWRITE_SLOTS; i++)
		if (vwrites[i].used && vwrites[i].seq == seq) {
			if (vwrites[i].data) {
				secure_zero(vwrites[i].data, vwrites[i].len);
				free(vwrites[i].data);
			}
			memset(&vwrites[i], 0, sizeof vwrites[i]);
		}
	if (ok) acked_seq = seq;
	if (waiter.used && seq >= waiter.seq) waiter_finish(ok);
}

static void parse_pw_keys(const char *res, const char *rend) {
	pw_count = 0;
	const char *arr = NULL, *aend = NULL;
	arr = j_obj_find(res, rend, "keys", &aend);
	if (!arr) return;
	const char *p = arr;
	while (p < aend && pw_count < 32) {
		p = j_skip_ws(p, aend);
		if (p >= aend || *p == ']') break;
		if (*p == ',') { p++; continue; }
		if (*p == '"') {
			char k[48];
			if (j_decode_str(p, aend, k, sizeof k) == 0 && !strncmp(k, "pw-", 3))
				snprintf(pw_keys[pw_count++], sizeof pw_keys[0], "%s", k);
			p = j_skip_str(p, aend);
			continue;
		}
		p++;
	}
}

static void handle_call_reply(struct call *c, const char *msg, size_t len) {
	const char *end = msg + len;
	const char *rend = NULL, *res = j_obj_find(msg, end, "result", &rend);
	int is_err = (res == NULL);
	int kind = c->kind;
	unsigned gen = c->gen;
	char key[80];
	snprintf(key, sizeof key, "%s", c->key);
	memset(c, 0, sizeof *c);

	if (kind == K_VAULT_GET) {
		load_inflight = 0;
		if (is_err) { load_retry_at = now_ms() + 2000; return; }
		int found = 0;
		j_obj_bool(res, rend, "found", &found);
		if (found) {
			const char *dv = NULL, *de = NULL;
			dv = j_obj_find(res, rend, "data", &de);
			if (dv && de > dv) {
				size_t blen = (size_t)(de - dv);
				char *b64 = malloc(blen + 1);
				if (b64 && j_decode_str(dv, de, b64, blen + 1) == 0) {
					size_t cap = blen / 4 * 3 + 8, got = 0;
					unsigned char *raw = malloc(cap + 1);
					if (raw && b64_decode(b64, strlen(b64), raw, cap, &got) == 0) {
						raw[got] = 0;
						load_record(key, raw, got);
						raw = NULL;
					}
					if (raw) free(raw);
				}
				if (b64) { secure_zero(b64, blen + 1); free(b64); }
			}
		}
		if (load_phase == 0) load_phase = 1;
		else if (load_phase == 2) pw_i++;
		return;
	}
	if (kind == K_VAULT_LIST) {
		load_inflight = 0;
		if (is_err) { load_retry_at = now_ms() + 2000; return; }
		parse_pw_keys(res, rend);
		load_phase = 2;
		pw_i = 0;
		return;
	}
	if (kind == K_VAULT_SET || kind == K_VAULT_DELETE) {
		write_inflight = 0;
		if (is_err) {
			if (++write_tries < 3) { write_retry_at = now_ms() + 2000; return; }
			write_tries = 0;
			write_done(gen, 0);
		} else {
			write_tries = 0;
			write_done(gen, 1);
		}
		return;
	}
}

static void calls_expire(long long now) {
	for (int i = 0; i < CALL_SLOTS; i++) {
		struct call *c = &calls[i];
		if (c->kind == K_NONE || now - c->sent < 4000) continue;
		int kind = c->kind;
		unsigned gen = c->gen;
		memset(c, 0, sizeof *c);
		if (kind == K_VAULT_GET || kind == K_VAULT_LIST) { load_inflight = 0; load_retry_at = now + 2000; }
		if (kind == K_VAULT_SET || kind == K_VAULT_DELETE) { write_inflight = 0; write_done(gen, 0); }
	}
	if (waiter.used && now >= waiter.deadline) waiter_finish(0);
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
	int active, kind, fd, connecting, use_tls, tls_up, sent_app;
	int op_kind, op_value, op_long;
	char box_id[BOX_ID_MAX];
	/* pair candidate (TX_PAIR only) */
	char p_host[HOST_MAX + 1], p_username[USER_MAX + 1], p_password[PASS_MAX + 1], p_name[BOX_NAME_MAX + 1];
	int p_port, p_https;
	char sni[HOST_MAX + 1];
	br_ssl_client_context cc;
	struct any_x509 x509;
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
	char req[1536];
	size_t req_len, req_off;
	char *resp;
	size_t resp_len, resp_cap;
	int status, clen, headers_done, chunked, eof;
	long long deadline;
	char err[192];
	int err_is_tls;
} txn;

static void txn_clear_resp(void) { free(txn.resp); txn.resp = NULL; txn.resp_len = txn.resp_cap = 0; }

static void txn_reset_state(void) {
	if (txn.fd >= 0) close(txn.fd);
	txn.fd = -1;
	txn.active = 0;
	txn.kind = TX_NONE;
	txn.connecting = txn.use_tls = txn.tls_up = txn.sent_app = 0;
	txn.req_len = txn.req_off = 0;
	txn.status = txn.clen = txn.headers_done = txn.chunked = txn.eof = 0;
	txn.resp_len = 0;
	if (txn.resp) txn.resp[0] = 0;
	secure_zero(txn.p_password, sizeof txn.p_password);
	txn.p_password[0] = 0;
}

static int txn_resp_append(const unsigned char *buf, size_t len) {
	if (txn.resp_len + len > RESP_MAX) return -1;
	if (txn.resp_len + len + 1 > txn.resp_cap) {
		size_t cap = txn.resp_cap ? txn.resp_cap : 4096;
		while (cap < txn.resp_len + len + 1) cap *= 2;
		char *nb = realloc(txn.resp, cap);
		if (!nb) return -1;
		txn.resp = nb;
		txn.resp_cap = cap;
	}
	memcpy(txn.resp + txn.resp_len, buf, len);
	txn.resp_len += len;
	txn.resp[txn.resp_len] = 0;
	return 0;
}

/* Parse the status line and the headers we care about, once. */
static void txn_parse_headers(void) {
	if (txn.headers_done || !txn.resp || txn.resp_len < 4) return;
	char *he = strstr(txn.resp, "\r\n\r\n");
	if (!he) {
		/* Tolerate bare-LF servers. */
		he = strstr(txn.resp, "\n\n");
		if (!he) return;
	}
	txn.headers_done = 1;
	int status = 0;
	if (!strncmp(txn.resp, "HTTP/", 5) && sscanf(txn.resp, "%*[^ ] %d", &status) == 1)
		txn.status = status;
	size_t hlen = (size_t)(he - txn.resp);
	char *hdrs = malloc(hlen + 1);
	if (!hdrs) return;
	memcpy(hdrs, txn.resp, hlen);
	hdrs[hlen] = 0;
	char *cl = strcasestr(hdrs, "\nContent-Length:");
	if (cl) txn.clen = atoi(cl + strlen("\nContent-Length:"));
	if (strcasestr(hdrs, "\nTransfer-Encoding:") && strcasestr(hdrs, "chunked"))
		txn.chunked = 1;
	free(hdrs);
}

static int txn_body_len(void) {
	if (!txn.headers_done || !txn.resp) return 0;
	const char *b = strstr(txn.resp, "\r\n\r\n");
	size_t off;
	if (b) off = (size_t)(b - txn.resp) + 4;
	else {
		b = strstr(txn.resp, "\n\n");
		if (!b) return 0;
		off = (size_t)(b - txn.resp) + 2;
	}
	return txn.resp_len > off ? (int)(txn.resp_len - off) : 0;
}

static const char *txn_body(void) {
	if (!txn.resp) return "";
	const char *b = strstr(txn.resp, "\r\n\r\n");
	if (b) return b + 4;
	b = strstr(txn.resp, "\n\n");
	return b ? b + 2 : "";
}

static int txn_complete(void) {
	txn_parse_headers();
	if (!txn.headers_done) return 0;
	if (txn.clen > 0) return txn_body_len() >= txn.clen;
	if (txn.clen == 0) return 1;
	return txn.eof;	/* no length: Connection: close ends it (chunked too) */
}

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

static void txn_fail(const char *msg, int is_tls) {
	if (txn.err[0]) return;
	snprintf(txn.err, sizeof txn.err, "%s", msg ? msg : "The receiver didn't answer.");
	txn.err_is_tls = is_tls;
}

static void txn_fail_unreachable(const char *host) {
	char buf[192];
	snprintf(buf, sizeof buf,
	         "Couldn't reach the receiver at %s. It may be in deep standby, or OpenWebif may be off. Check the address, port and HTTPS setting.", host);
	txn_fail(buf, 0);
}

static void txn_fail_status(void) {
	char buf[192];
	const char *host = txn.kind == TX_PAIR ? txn.p_host : "";
	struct box *b = box_by_id(txn.box_id);
	if (!host[0] && b) host = b->host;
	if (txn.status == 401)
		snprintf(buf, sizeof buf, "The receiver refused the username and password (HTTP 401) at %s. Check the login.", host);
	else if (txn.status == 403)
		snprintf(buf, sizeof buf, "The receiver refused access (HTTP 403) at %s. The OpenWebif user may not have permission for this.", host);
	else if (txn.status == 404)
		snprintf(buf, sizeof buf, "OpenWebif didn't answer at %s (HTTP 404). Check the port and that OpenWebif is on.", host);
	else if (txn.status > 0)
		snprintf(buf, sizeof buf, "The receiver at %s answered HTTP %d instead of OK.", host, txn.status);
	else
		snprintf(buf, sizeof buf, "The receiver at %s sent a reply we couldn't read.", host);
	txn_fail(buf, 0);
}

/* Finish the active transaction: apply the outcome, then free the slot. */
static void txn_finish(int ok);
static void txn_abort_internal(void);

static int txn_start(int kind, const char *host, int port, int https,
		     const char *username, const char *password, const char *path,
		     int op_kind, int op_value, int op_long, const char *box_id) {
	if (txn.active) return -1;
	/* The pair candidate was staged in txn.p_* by on_pair_start; keep it
	 * across the reset below. */
	char keep_host[HOST_MAX + 1], keep_user[USER_MAX + 1], keep_pass[PASS_MAX + 1], keep_name[BOX_NAME_MAX + 1];
	int keep_port = txn.p_port, keep_https = txn.p_https;
	snprintf(keep_host, sizeof keep_host, "%s", txn.p_host);
	snprintf(keep_user, sizeof keep_user, "%s", txn.p_username);
	snprintf(keep_pass, sizeof keep_pass, "%s", txn.p_password);
	snprintf(keep_name, sizeof keep_name, "%s", txn.p_name);
	memset(&txn, 0, sizeof txn);
	if (kind == TX_PAIR) {
		snprintf(txn.p_host, sizeof txn.p_host, "%s", keep_host);
		snprintf(txn.p_username, sizeof txn.p_username, "%s", keep_user);
		snprintf(txn.p_password, sizeof txn.p_password, "%s", keep_pass);
		snprintf(txn.p_name, sizeof txn.p_name, "%s", keep_name);
		txn.p_port = keep_port;
		txn.p_https = keep_https;
	}
	secure_zero(keep_pass, sizeof keep_pass);
	txn.kind = kind;
	txn.fd = -1;
	txn.use_tls = https ? 1 : 0;
	txn.op_kind = op_kind;
	txn.op_value = op_value;
	txn.op_long = op_long;
	snprintf(txn.box_id, sizeof txn.box_id, "%s", box_id ? box_id : "");
	snprintf(txn.sni, sizeof txn.sni, "%s", host);
	/* Resolve (an IP literal never touches DNS). */
	struct addrinfo hints;
	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	struct addrinfo *res = NULL;
	char portstr[16];
	snprintf(portstr, sizeof portstr, "%d", port);
	if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) {
		txn_fail_unreachable(host);
		txn.active = 1;	/* so txn_finish applies the error */
		txn_finish(0);
		return -1;
	}
	struct sockaddr_in sa;
	memcpy(&sa, res->ai_addr, sizeof sa);
	freeaddrinfo(res);
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
		txn_fail_unreachable(host);
		txn.active = 1;
		txn_finish(0);
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		close(fd);
		txn_fail_unreachable(host);
		txn.active = 1;
		txn_finish(0);
		return -1;
	}
	txn.fd = fd;
	txn.connecting = 1;
	/* Build the request. */
	char auth[512] = "";
	if (username && username[0]) {
		char cred[(USER_MAX + PASS_MAX + 4) * 4 / 3 + 8];
		char joined[USER_MAX + PASS_MAX + 2];
		snprintf(joined, sizeof joined, "%s:%s", username, password ? password : "");
		b64_encode(cred, (const unsigned char *)joined, strlen(joined));
		snprintf(auth, sizeof auth, "Authorization: Basic %s\r\n", cred);
		secure_zero(joined, sizeof joined);
		secure_zero(cred, sizeof cred);
	}
	int n = snprintf(txn.req, sizeof txn.req,
	                 "GET %s HTTP/1.1\r\n"
	                 "Host: %s:%d\r\n"
	                 "%s"
	                 "Accept: application/json\r\n"
	                 "Connection: close\r\n\r\n",
	                 path, host, port, auth);
	secure_zero(auth, sizeof auth);
	if (n <= 0 || (size_t)n >= sizeof txn.req) {
		close(txn.fd);
		txn.fd = -1;
		txn_fail("The receiver address is too long.", 0);
		txn.active = 1;
		txn_finish(0);
		return -1;
	}
	txn.req_len = (size_t)n;
	txn.deadline = now_ms() + opt_timeout_ms;
	txn.active = 1;
	if (txn.use_tls) {
		ssl_profile(&txn.cc);
		unsigned char entropy[32];
		random_bytes(entropy, sizeof entropy);
		br_ssl_engine_inject_entropy(&txn.cc.eng, entropy, sizeof entropy);
		secure_zero(entropy, sizeof entropy);
		memset(&txn.x509, 0, sizeof txn.x509);
		txn.x509.vtable = &any_x509_vtable;
		br_ssl_engine_set_x509(&txn.cc.eng, &txn.x509.vtable);
		br_ssl_engine_set_buffer(&txn.cc.eng, txn.iobuf, sizeof txn.iobuf, 1);
		/* SNI is optional here (any certificate is accepted); very long
		 * names simply ride without it. */
		const char *sni = strlen(txn.sni) < 120 ? txn.sni : NULL;
		if (!br_ssl_client_reset(&txn.cc, sni, 0)) {
			txn_fail("The secure connection to the receiver failed. Check the HTTPS setting and port.", 1);
			txn_finish(0);
			return -1;
		}
	}
	return 0;
}

/* Drive the socket/TLS one step. Returns 1 when the reply is complete.
 * TLS is up once the engine offers SENDAPP (the handshake is done). */
static int txn_step(long long now) {
	if (!txn.active) return 0;
	if (now >= txn.deadline && !txn_complete()) {
		txn_fail("The receiver didn't answer in time. It may be in standby, or OpenWebif may be off.", 0);
		txn_finish(0);
		return 1;
	}
	if (txn.connecting) {
		struct pollfd p = { .fd = txn.fd, .events = POLLOUT };
		if (poll(&p, 1, 0) != 1) return 0;
		int err = 0;
		socklen_t el = sizeof err;
		getsockopt(txn.fd, SOL_SOCKET, SO_ERROR, &err, &el);
		txn.connecting = 0;
		if (err) {
			struct box *b = box_by_id(txn.box_id);
			txn_fail_unreachable(txn.kind == TX_PAIR ? txn.p_host : (b ? b->host : txn.sni));
			txn_finish(0);
			return 1;
		}
		if (!txn.use_tls) txn.tls_up = 1;
	}
	if (!txn.use_tls) {
		for (int guard = 0; guard < 64; guard++) {
			int did = 0;
			if (txn.req_off < txn.req_len) {
				ssize_t w = send(txn.fd, txn.req + txn.req_off, txn.req_len - txn.req_off, MSG_NOSIGNAL);
				if (w > 0) { txn.req_off += (size_t)w; did = 1; }
				else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					txn_fail_unreachable(txn.sni);
					txn_finish(0);
					return 1;
				}
			}
			unsigned char tmp[4096];
			ssize_t r = recv(txn.fd, tmp, sizeof tmp, 0);
			if (r > 0) {
				if (txn_resp_append(tmp, (size_t)r) < 0) {
					txn_fail("The receiver sent a reply that was too large.", 0);
					txn_finish(0);
					return 1;
				}
				did = 1;
				if (txn_complete()) { txn_finish(txn.status == 200); return 1; }
			} else if (r == 0) {
				txn.eof = 1;
				txn_parse_headers();
				if (txn_complete()) { txn_finish(txn.status == 200); return 1; }
				if (!txn.headers_done) txn_fail_unreachable(txn.sni);
				else txn_fail_status();
				txn_finish(0);
				return 1;
			} else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				txn_fail_unreachable(txn.sni);
				txn_finish(0);
				return 1;
			}
			if (!did) break;
		}
		return 0;
	}
	/* BearSSL TLS path. */
	br_ssl_engine_context *eng = &txn.cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			txn.eof = 1;
			txn_parse_headers();
			if (txn.tls_up && txn_complete()) { txn_finish(txn.status == 200); return 1; }
			if (!txn.tls_up || e)
				txn_fail("The secure connection to the receiver failed. Check the HTTPS setting and port.", 1);
			else if (!txn.headers_done)
				txn_fail_unreachable(txn.sni);
			else
				txn_fail_status();
			txn_finish(0);
			return 1;
		}
		if (!txn.tls_up && (st & BR_SSL_SENDAPP)) txn.tls_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(txn.fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
			txn_fail_unreachable(txn.sni);
			txn_finish(0);
			return 1;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			if (txn_resp_append(buf, len) < 0) {
				txn_fail("The receiver sent a reply that was too large.", 0);
				txn_finish(0);
				return 1;
			}
			br_ssl_engine_recvapp_ack(eng, len);
			if (txn_complete()) { txn_finish(txn.status == 200); return 1; }
			continue;
		}
		if (txn.tls_up && (st & BR_SSL_SENDAPP) && txn.req_off < txn.req_len) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			size_t remaining = txn.req_len - txn.req_off;
			if (len > remaining) len = remaining;
			memcpy(buf, txn.req + txn.req_off, len);
			txn.req_off += len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			if (txn.req_off >= txn.req_len) txn.sent_app = 1;
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t r = recv(txn.fd, buf, len, 0);
			if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); continue; }
			if (r == 0) {
				/* Peer closed without close_notify: treat as EOF. */
				txn.eof = 1;
				txn_parse_headers();
				if (txn.tls_up && txn_complete()) { txn_finish(txn.status == 200); return 1; }
				if (txn.tls_up && txn.headers_done) txn_fail_status();
				else txn_fail_unreachable(txn.sni);
				txn_finish(0);
				return 1;
			}
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
			txn_fail_unreachable(txn.sni);
			txn_finish(0);
			return 1;
		}
		return 0;
	}
	return 0;
}

static short txn_events(void) {
	if (!txn.active || txn.fd < 0) return 0;
	if (txn.connecting) return POLLOUT;
	short ev = POLLIN;
	if (!txn.use_tls) {
		if (txn.req_off < txn.req_len) ev |= POLLOUT;
		return ev;
	}
	unsigned st = br_ssl_engine_current_state(&txn.cc.eng);
	if (st & BR_SSL_SENDREC) ev |= POLLOUT;
	if (txn.tls_up && (st & BR_SSL_SENDAPP) && txn.req_off < txn.req_len) ev |= POLLOUT;
	return ev;
}

static void txn_abort_internal(void) {
	/* Pair cancel: drop the transaction without applying an outcome. */
	if (!txn.active) return;
	int was_pair = txn.kind == TX_PAIR;
	if (txn.resp) secure_zero(txn.resp, txn.resp_len);
	txn_clear_resp();
	txn_reset_state();
	if (was_pair) {
		extern void pair_mark_idle(void);
		pair_mark_idle();
	}
}

/* ================================================================== pairing (test connection, then save) */

enum { P_IDLE, P_CONNECTING, P_CHECKING, P_PAIRED, P_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "checking", "paired", "failed" };
static struct {
	int state;
	char host[HOST_MAX + 1], name[BOX_NAME_MAX + 1], error[192], box_id[BOX_ID_MAX];
	int saving;
	long long started;
} pair;

void pair_mark_idle(void) {
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
}

static void pair_json(struct sbuf *s) {
	sb(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.host);
	sb_str(s, pair.name);
	sb(s, ",\"error\":");
	sb_str(s, pair.error);
	sb(s, ",\"boxId\":\"%s\"}", pair.box_id);
}

static void pair_fail(const char *msg) {
	pair.state = P_FAILED;
	pair.saving = 0;
	snprintf(pair.error, sizeof pair.error, "%s", msg ? msg : "Pairing failed.");
	logmsg("pairing failed: %s", pair.error);
}

static void reply_pair(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 1024);
	pair_json(&s);
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

/* ================================================================== transaction outcomes */

static void txn_finish(int ok) {
	int kind = txn.kind;
	int status = txn.status;
	char err[192];
	snprintf(err, sizeof err, "%s", txn.err);
	int is_tls = txn.err_is_tls;
	char box_id[BOX_ID_MAX];
	snprintf(box_id, sizeof box_id, "%s", txn.box_id);
	int op_kind = txn.op_kind, op_value = txn.op_value;
	/* Pair candidate copies (TX_PAIR). */
	char p_host[HOST_MAX + 1], p_username[USER_MAX + 1], p_password[PASS_MAX + 1], p_name[BOX_NAME_MAX + 1];
	int p_port = txn.p_port, p_https = txn.p_https;
	snprintf(p_host, sizeof p_host, "%s", txn.p_host);
	snprintf(p_username, sizeof p_username, "%s", txn.p_username);
	snprintf(p_password, sizeof p_password, "%s", txn.p_password);
	snprintf(p_name, sizeof p_name, "%s", txn.p_name);
	int instandby = -1;
	if (ok) instandby = parse_instandby(txn_body());
	if (txn.resp) secure_zero(txn.resp, txn.resp_len);
	txn_clear_resp();
	txn_reset_state();

	struct box *b = box_by_id(box_id);
	if (kind == TX_PAIR) {
		if (!ok) {
			if (!err[0] && status == 401)
				snprintf(err, sizeof err,
				         "The receiver refused the username and password (HTTP 401) at %s. Check the login.", p_host);
			else if (!err[0] && status == 403)
				snprintf(err, sizeof err,
				         "The receiver refused access (HTTP 403) at %s. The OpenWebif user may not have permission for this.", p_host);
			else if (!err[0] && status == 404)
				snprintf(err, sizeof err,
				         "OpenWebif didn't answer at %s (HTTP 404). Check the port and that OpenWebif is on.", p_host);
			else if (!err[0] && status > 0)
				snprintf(err, sizeof err,
				         "The receiver at %s answered HTTP %d instead of OK.", p_host, status);
			pair_fail(err[0] ? err :
				  "Couldn't reach the receiver. Check the address, port, HTTPS setting and login.");
			secure_zero(p_password, sizeof p_password);
			return;
		}
		if (instandby < 0) {
			pair_fail("The receiver answered, but its reply couldn't be read. Is this an Enigma2 box with OpenWebif on?");
			secure_zero(p_password, sizeof p_password);
			return;
		}
		b = box_by_endpoint(p_host, p_port, p_https, p_username);
		if (!b) {
			for (int i = 0; i < MAX_BOXES && !b; i++) if (!boxes[i].used) b = &boxes[i];
		}
		if (!b) {
			pair_fail("This hub already has 8 receivers.");
			secure_zero(p_password, sizeof p_password);
			return;
		}
		int fresh = !b->used;
		if (fresh) {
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
		b->last_ok = now_ms();
		b->last_poll = now_ms();
		b->power_known = 1;
		b->on = instandby == 0;
		b->error[0] = 0;
		b->dirty = 1;
		b->connects++;
		snprintf(pair.box_id, sizeof pair.box_id, "%s", b->id);
		pair.state = P_CHECKING;	/* saving */
		unsigned seq = 0;
		if (b->password[0]) {
			char pk[80];
			pw_key_for(b->id, pk, sizeof pk);
			seq = vault_write(pk, b->password, strlen(b->password));
		}
		seq = vault_save_boxes();
		if (minor_ver < 1) {
			pair.state = P_PAIRED;
		} else {
			pair.saving = 1;
			waiter.used = 1;
			waiter.id_raw[0] = 0;
			waiter.kind = 3;
			waiter.seq = seq;
			waiter.deadline = now_ms() + SAVE_WAIT_MS;
			snprintf(waiter.box_id, sizeof waiter.box_id, "%s", b->id);
		}
		secure_zero(p_password, sizeof p_password);
		return;
	}
	if (!b) return;
	if (!ok) {
		/* A non-200 we saw ourselves gets the status wording. */
		if (!err[0] && status != 200) {
			char host[HOST_MAX + 1];
			snprintf(host, sizeof host, "%s", b->host);
			int save_status = status;
			(void)save_status;
			/* Rebuild the plain message from the status. */
			if (status == 401)
				snprintf(b->error, sizeof b->error,
				         "The receiver refused the username and password (HTTP 401) at %s. Check the login.", host);
			else if (status == 403)
				snprintf(b->error, sizeof b->error,
				         "The receiver refused access (HTTP 403) at %s. The OpenWebif user may not have permission for this.", host);
			else if (status == 404)
				snprintf(b->error, sizeof b->error,
				         "OpenWebif didn't answer at %s (HTTP 404). Check the port and that OpenWebif is on.", host);
			else if (status > 0)
				snprintf(b->error, sizeof b->error,
				         "The receiver at %s answered HTTP %d instead of OK.", host, status);
			else
				snprintf(b->error, sizeof b->error, "The receiver sent a reply we couldn't read.");
			b->dirty = 1;
		} else {
			box_set_error(b, err[0] ? err : "The receiver didn't answer.");
		}
		(void)is_tls;
		return;
	}
	/* HTTP 200. */
	b->connects++;
	b->last_ok = now_ms();
	b->error[0] = 0;
	b->dirty = 1;
	if (kind == TX_SEND) {
		b->keys++;
		if (op_kind == OP_POWER) {
			if (op_value == 4) { b->on = 1; b->power_known = 1; }
			else if (op_value == 5) { b->on = 0; b->power_known = 1; }
			else if (op_value == 0) { b->power_known = 0; }
			b->last_poll = now_ms();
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

/* Start whatever is next: a queued key for some box, else a due poll. */
static void txn_service(void) {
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
		txn_start(TX_SEND, b->host, b->port, b->https, b->username, b->password,
			  path, op.kind, op.value, op.longpress, b->id);
		return;
	}
	long long now = now_ms();
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used || b->qcount) continue;
		if (b->last_poll && now - b->last_poll < 15000) continue;
		b->last_poll = now;
		txn_start(TX_POLL, b->host, b->port, b->https, b->username, b->password,
			  "/api/powerstate", OP_POWER, -1, 0, b->id);
		return;
	}
}

/* ================================================================== hub requests */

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

/* A secret setting arrives either as a plain string (the proxy routes)
 * or as {"secret":"…"} (the hub's private envelope); {"configured":true}
 * means "keep what is saved". Returns 1 = a new value is in out,
 * 0 = configured only, -1 = absent. */
static int p_secret(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	if (!v) return -1;
	v = j_skip_ws(v, ve);
	if (v < ve && *v == '"') {
		out[0] = 0;
		return j_decode_str(v, ve, out, cap) == 0 ? 1 : -1;
	}
	if (v < ve && *v == '{') {
		char secret[PASS_MAX + 1] = "";
		if (j_obj_str(v, ve, "secret", secret, sizeof secret) == 0) {
			snprintf(out, cap, "%s", secret);
			secure_zero(secret, sizeof secret);
			return 1;
		}
		int configured = 0;
		if (j_obj_bool(v, ve, "configured", &configured) == 0 && configured) return 0;
		/* An empty object: treat as keep. */
		return 0;
	}
	return -1;
}

static void p_box_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (p_str(params, pend, "deviceId", id, cap) < 0 || !id[0]) p_str(params, pend, "id", id, cap);
	if (!id[0]) p_str(params, pend, "device", id, cap);
}

static unsigned cfg_revision = 1;

static void sb_box(struct sbuf *s, const struct box *b) {
	sb(s, "{\"id\":\"%s\",\"name\":", b->id);
	sb_str(s, b->name);
	sb(s, ",\"host\":\"%s\",\"port\":%d,\"https\":%s,\"username\":\"%s\","
	       "\"connected\":%s,\"reachable\":%s,\"on\":%s,\"power\":\"%s\","
	       "\"paired\":true,\"keys_sent\":%lu,\"connects\":%lu,\"error\":",
	   b->host, b->port, b->https ? "true" : "false", b->username,
	   box_reachable(b) ? "true" : "false", box_reachable(b) ? "true" : "false",
	   box_reachable(b) && b->power_known && b->on ? "true" : "false", power_of(b),
	   b->keys, b->connects);
	sb_str(s, b->error);
	sb(s, "}");
}

static void status_json(struct sbuf *s) {
	sb(s, "{\"version\":\"%s\",\"boxes\":[", VERSION);
	int first = 1;
	for (int i = 0; i < MAX_BOXES; i++) {
		if (!boxes[i].used) continue;
		sb(s, "%s", first ? "" : ",");
		sb_box(s, &boxes[i]);
		first = 0;
	}
	sb(s, "]}");
}

static void on_send(const char *id_raw, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "", name[220] = "", phase[16] = "fire";
	p_box_id(params, pend, dev, sizeof dev);
	j_obj_str(params, pend, "commandId", name, sizeof name);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	if (!name[0]) p_str(params, pend, "command", name, sizeof name);
	struct box *b = box_by_id(dev);
	if (!b) { reply_error(id_raw, "invalid", "No such receiver."); return; }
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
		reply_error(id_raw, "invalid", "unknown receiver or command");
		return;
	}
	/* Releases are no-ops: a press already went out as one complete
	 * request and a hold went out as one long press (see the header).
	 * Nothing is held down on the box, so there is nothing to let go. */
	if (dir == 2) {
		reply_result(id_raw, "{\"outcome\":\"queued\"}");
		return;
	}
	if (b->qcount >= QLEN) {
		reply_error(id_raw, "busy", "The receiver is still working on the last keys.");
		return;
	}
	struct op *op = &b->q[(b->qhead + b->qcount) % QLEN];
	op->kind = kind;
	op->value = value;
	op->longpress = (dir == 1 && kind == OP_KEY) ? 1 : 0;
	b->qcount++;
	reply_result(id_raw, "{\"outcome\":\"queued\"}");
}

static void on_state_get(const char *id_raw, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct sbuf s;
	sb_init(&s, 8192);
	if (dev[0]) {
		struct box *b = box_by_id(dev);
		if (!b) { sb_free(&s); reply_error(id_raw, "invalid", "No such receiver."); return; }
		sb_box(&s, b);
	} else {
		status_json(&s);
	}
	if (s.over || !s.b) reply_error(id_raw, "failed", "The receiver list is too large to send.");
	else reply_result(id_raw, s.b);
	sb_free(&s);
}

static void reply_discover(const char *id_raw) {
	/* Receivers don't announce themselves usefully here; the paired set
	 * is the answer, and manual address entry covers the rest. */
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "{\"searching\":false,\"found\":[");
	int first = 1;
	for (int i = 0; i < MAX_BOXES; i++) {
		if (!boxes[i].used) continue;
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, boxes[i].name);
		sb(&s, ",\"host\":\"%s\",\"paired\":\"%s\"}", boxes[i].host, boxes[i].id);
		first = 0;
	}
	sb(&s, "]}");
	if (!s.over) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The receiver list is too large to send.");
	sb_free(&s);
}

static int default_port(int https) { return https ? 443 : 80; }

static void on_pair_start(const char *id_raw, const char *params, const char *pend) {
	char host[HOST_MAX + 1] = "", username[USER_MAX + 1] = "", name[BOX_NAME_MAX + 1] = "";
	char password[PASS_MAX + 1] = "";
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "username", username, sizeof username);
	p_str(params, pend, "name", name, sizeof name);
	int have_pw = p_secret(params, pend, "password", password, sizeof password);
	if (have_pw < 0) password[0] = 0;
	int port = 0, https = 0;
	p_int(params, pend, "port", &port);
	p_bool(params, pend, "https", &https);
	if (!valid_host(host)) {
		reply_error(id_raw, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		secure_zero(password, sizeof password);
		return;
	}
	if (port < 0 || port > 65535) {
		reply_error(id_raw, "invalid", "The port must be between 1 and 65535.");
		secure_zero(password, sizeof password);
		return;
	}
	if (!port) port = default_port(https);
	sanitize(host);
	sanitize(username);
	sanitize(name);
	for (char *p = password; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
	struct box *known = box_by_endpoint(host, port, https, username);
	if (!known && box_count() >= MAX_BOXES) {
		reply_error(id_raw, "conflict", "This hub already has 8 receivers.");
		secure_zero(password, sizeof password);
		return;
	}
	if (txn.active && txn.kind == TX_PAIR) {
		reply_error(id_raw, "busy", "A connection test is already running.");
		secure_zero(password, sizeof password);
		return;
	}
	memset(&pair, 0, sizeof pair);
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name);
	if (known && known->name[0] && !pair.name[0]) snprintf(pair.name, sizeof pair.name, "%s", known->name);
	pair.started = now_ms();
	pair.state = P_CONNECTING;
	/* Stage the candidate in the transaction, then test the connection:
	 * GET /api/powerstate with the login. Only a readable instandby
	 * answer saves the box (in txn_finish). */
	snprintf(txn.p_host, sizeof txn.p_host, "%s", host);
	snprintf(txn.p_username, sizeof txn.p_username, "%s", username);
	snprintf(txn.p_password, sizeof txn.p_password, "%s", password);
	snprintf(txn.p_name, sizeof txn.p_name, "%s", name);
	txn.p_port = port;
	txn.p_https = https;
	int rc = txn_start(TX_PAIR, host, port, https, username, password,
	                   "/api/powerstate", OP_POWER, -1, 0, "");
	secure_zero(password, sizeof password);
	if (rc < 0 && pair.state == P_CONNECTING && !pair.error[0]) {
		/* txn_start already ran txn_finish, which set the pair state. */
		if (pair.state == P_CONNECTING) pair_fail("Couldn't reach the receiver.");
	}
	reply_pair(id_raw);
}

static void on_pair_cancel(const char *id_raw) {
	if (txn.active && txn.kind == TX_PAIR) txn_abort_internal();
	else {
		pair.state = P_IDLE;
		pair.saving = 0;
		pair.error[0] = 0;
	}
	reply_pair(id_raw);
}

static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { reply_error(id_raw, "invalid", "No such receiver."); return; }
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"port\":%d,\"https\":%s,\"username\":\"%s\",\"name\":",
	   b->id, cfg_revision, b->host, b->port, b->https ? "true" : "false", b->username);
	sb_str(&s, b->name);
	if (b->password[0]) sb(&s, ",\"password\":{\"configured\":true}");
	sb(&s, "}}");
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	char host[HOST_MAX + 1] = "";
	if (p_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !valid_host(host)) {
		reply_error(id_raw, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		return;
	}
	int port;
	if (p_int(params, pend, "port", &port) == 0 && (port < 0 || port > 65535)) {
		reply_error(id_raw, "invalid", "The port must be between 1 and 65535.");
		return;
	}
	reply_result(id_raw, "{\"valid\":true}");
}

static void on_settings_apply(const char *id_raw, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "", host[HOST_MAX + 1] = "", username[USER_MAX + 1] = "", name[BOX_NAME_MAX + 1] = "";
	char password[PASS_MAX + 1] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { reply_error(id_raw, "invalid", "No such receiver."); return; }
	int rev = 0;
	if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The receiver settings changed; reload and try again.");
		return;
	}
	int has_host = p_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	int has_user = p_str(params, pend, "username", username, sizeof username) == 0;
	int has_name = p_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	int port = 0, https = 0, has_port = p_int(params, pend, "port", &port) == 0;
	int has_https = p_bool(params, pend, "https", &https) == 0;
	int pw = p_secret(params, pend, "password", password, sizeof password);	/* 1 new, 0 keep, -1 absent */
	if (has_host && !valid_host(host)) {
		reply_error(id_raw, "invalid", "Enter the receiver's address or hostname, such as 192.168.1.40 or dreambox.lan.");
		secure_zero(password, sizeof password);
		return;
	}
	if (has_port && (port < 0 || port > 65535)) {
		reply_error(id_raw, "invalid", "The port must be between 1 and 65535.");
		secure_zero(password, sizeof password);
		return;
	}
	if (waiter.used) {
		reply_error(id_raw, "busy", "The hub is still saving the last change.");
		secure_zero(password, sizeof password);
		return;
	}
	if (has_host) { snprintf(b->host, sizeof b->host, "%s", host); sanitize(b->host); b->last_ok = 0; b->power_known = 0; }
	if (has_port) b->port = port ? port : default_port(has_https ? https : b->https);
	if (has_https) { b->https = https ? 1 : 0; if (!has_port) b->port = default_port(b->https); }
	if (has_user) { snprintf(b->username, sizeof b->username, "%s", username); sanitize(b->username); }
	if (has_name) { snprintf(b->name, sizeof b->name, "%s", name); sanitize(b->name); }
	b->dirty = 1;
	cfg_revision++;
	unsigned seq = 0;
	if (pw == 1) {
		for (char *p = password; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
		if (password[0]) {
			char pk[80];
			pw_key_for(b->id, pk, sizeof pk);
			seq = vault_write(pk, password, strlen(password));
			snprintf(b->password, sizeof b->password, "%s", password);
		} else {
			char pk[80];
			pw_key_for(b->id, pk, sizeof pk);
			seq = vault_delete(pk);
			b->password[0] = 0;
		}
	}
	secure_zero(password, sizeof password);
	seq = vault_save_boxes();
	if (minor_ver < 1) { reply_result(id_raw, "{}"); return; }
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 1;
	waiter.seq = seq;
	waiter.deadline = now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.box_id, sizeof waiter.box_id, "%s", dev);
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
	char dev[BOX_ID_MAX] = "";
	p_box_id(params, pend, dev, sizeof dev);
	struct box *b = box_by_id(dev);
	if (!b) { reply_result(id_raw, "{\"note\":\"no such receiver\"}"); return; }
	if (waiter.used) { reply_error(id_raw, "busy", "The hub is still saving the last change."); return; }
	logmsg("forgot receiver %s (%s)", b->id, b->name);
	char pk[80];
	pw_key_for(b->id, pk, sizeof pk);
	memset(b, 0, sizeof *b);
	unsigned seq = 0;
	if (minor_ver >= 1) seq = vault_delete(pk);
	seq = vault_save_boxes();
	if (minor_ver < 1) { reply_result(id_raw, "{}"); return; }
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 2;
	waiter.seq = seq;
	waiter.deadline = now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.box_id, sizeof waiter.box_id, "%s", dev);
}

static void waiter_finish(int ok) {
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
	if (!ok) reply_error(id_raw, "failed", "Couldn't save the settings on the hub.");
	else reply_result(id_raw, "{}");
}

static int hex_decode32(const char *hex, unsigned char out[32]) {
	if (strlen(hex) != 64) return -1;
	for (int i = 0; i < 32; i++) {
		int hi = hex_nibble((unsigned char)hex[2 * i]), lo = hex_nibble((unsigned char)hex[2 * i + 1]);
		if (hi < 0 || lo < 0) return -1;
		out[i] = (unsigned char)((hi << 4) | lo);
	}
	return 0;
}

static void on_hello(const char *id_raw, const char *params, const char *pend) {
	int major = 0, max_minor = 0;
	char entropy[80] = "";
	j_obj_int(params, pend, "major", &major);
	j_obj_int(params, pend, "maxMinor", &max_minor);
	if (major != 1) { reply_error(id_raw, "unsupported", "Protocol major 1 only."); return; }
	minor_ver = max_minor >= 1 ? 1 : 0;
	if (minor_ver >= 1 && j_obj_str(params, pend, "entropy", entropy, sizeof entropy) == 0) {
		unsigned char seed[32];
		if (hex_decode32(entropy, seed) == 0) {
			rng_init();
			br_hmac_drbg_update(&global_rng, seed, sizeof seed);
		}
		secure_zero(seed, sizeof seed);
		secure_zero(entropy, sizeof entropy);
	}
	char res[48];
	snprintf(res, sizeof res, "{\"major\":1,\"minor\":%d}", minor_ver);
	reply_result(id_raw, res);
	if (minor_ver >= 1) {
		load_phase = 0;
		load_next();
	} else {
		vault_loaded = 1;
	}
}

#define HEALTH_HOLD_MS 300
static char health_wait_id[24];
static long long health_wait_until;

static void handle_request(const char *id_raw, const char *method, const char *msg, const char *end) {
	const char *pend = NULL;
	const char *params = j_obj_find(msg, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }

	if (!strcmp(method, "hello")) { on_hello(id_raw, params, pend); return; }
	if (minor_ver < 0) { reply_error(id_raw, "unsupported", "hello must come first."); return; }
	if (!strcmp(method, "health")) {
		if (vault_loaded) {
			reply_result(id_raw, "{\"ready\":true}");
			ready_sent = 1;
		} else if (!health_wait_id[0]) {
			snprintf(health_wait_id, sizeof health_wait_id, "%s", id_raw);
			health_wait_until = now_ms() + HEALTH_HOLD_MS;
		} else {
			reply_result(id_raw, "{\"ready\":false}");
		}
	} else if (!strcmp(method, "stop")) {
		reply_result(id_raw, "{}");
		stopping = 1;
	} else if (!strcmp(method, "send")) on_send(id_raw, params, pend);
	else if (!strcmp(method, "state.get")) on_state_get(id_raw, params, pend);
	else if (!strcmp(method, "discover.start") || !strcmp(method, "discover.status")) {
		reply_discover(id_raw);
	} else if (!strcmp(method, "discover.cancel")) {
		reply_discover(id_raw);
	} else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(id_raw);
	else if (!strcmp(method, "pair.submit")) reply_pair(id_raw);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, pend);
	else reply_error(id_raw, "unsupported", "Unknown method.");
}

static void handle_frame(const char *msg, size_t len) {
	const char *end = msg + len;
	char method[40] = "", id_raw[24] = "";
	const char *ve = NULL, *iv = j_obj_find(msg, end, "id", &ve);
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
		for (const char *p = id_raw; *p; p++) if (*p < '0' || *p > '9') { id_raw[0] = 0; break; }
	}
	if (j_obj_str(msg, end, "method", method, sizeof method) == 0 && id_raw[0]) {
		handle_request(id_raw, method, msg, end);
		return;
	}
	if (id_raw[0]) {
		unsigned long id = strtoul(id_raw, NULL, 10);
		for (int i = 0; i < CALL_SLOTS; i++)
			if (calls[i].kind != K_NONE && calls[i].id == id) { handle_call_reply(&calls[i], msg, len); return; }
	}
}

static int ipc_read(void) {
	for (int guard = 0; guard < 64; guard++) {
		ssize_t r = recv(IPC_FD, in_buf + in_n, sizeof in_buf - in_n, 0);
		if (r > 0) in_n += (size_t)r;
		else if (r == 0) return 0;
		else if (errno == EINTR) continue;
		else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
		else return 0;
		while (in_n >= 4) {
			uint32_t flen = ((uint32_t)in_buf[0] << 24) | ((uint32_t)in_buf[1] << 16) |
			                ((uint32_t)in_buf[2] << 8) | in_buf[3];
			if (flen == 0 || flen > FRAME_MAX) return 0;
			if (in_n < 4 + (size_t)flen) break;
			char *msg = malloc((size_t)flen + 1);
			if (msg) {
				memcpy(msg, in_buf + 4, flen);
				msg[flen] = 0;
				handle_frame(msg, flen);
				secure_zero(msg, flen);
				free(msg);
			}
			memmove(in_buf, in_buf + 4 + flen, in_n - 4 - flen);
			in_n -= 4 + flen;
		}
	}
	return 1;
}

/* ================================================================== state.changed events */

static void emit_states(long long now) {
	if (!ready_sent || minor_ver < 1) return;
	for (int i = 0; i < MAX_BOXES; i++) {
		struct box *b = &boxes[i];
		if (!b->used) continue;
		if (now - b->last_event < EVENT_MIN_MS) continue;
		char buf[768];
		struct sbuf s = { buf, 0, sizeof buf, 0 };
		sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		       "\"on\":%s,\"paired\":true,\"connected\":%s,\"power\":\"%s\",\"keys_sent\":%lu,\"connects\":%lu,\"host\":\"%s\"",
		   b->id, box_reachable(b) ? "true" : "false", box_reachable(b) ? "true" : "false",
		   box_reachable(b) && b->power_known && b->on ? "true" : "false",
		   box_reachable(b) ? "true" : "false",
		   power_of(b), b->keys, b->connects, b->host);
		sb(&s, ",\"name\":");
		sb_str(&s, b->name);
		sb(&s, ",\"error\":");
		sb_str(&s, b->error);
		sb(&s, "}}");
		if (s.over) continue;
		if (!b->dirty && now - b->last_event < EVENT_BEAT_MS && !strcmp(buf, b->last_snap)) continue;
		if (ipc_queue(buf, s.n) == 0) {
			b->last_event = now;
			b->dirty = 0;
			snprintf(b->last_snap, sizeof b->last_snap, "%s", buf);
		}
	}
}

/* ================================================================== main loop */

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--timeout-ms") && i + 1 < argc) {
			int v = atoi(argv[++i]);
			if (v >= 200 && v <= 30000) opt_timeout_ms = v;
		}
	}
	signal(SIGPIPE, SIG_IGN);
	fcntl(IPC_FD, F_SETFL, fcntl(IPC_FD, F_GETFL, 0) | O_NONBLOCK);
	rng_init();
	memset(&txn, 0, sizeof txn);
	txn.fd = -1;
	long long stop_at = 0;

	while (ipc_alive) {
		long long now = now_ms();

		load_next();
		kick_write();
		txn_service();
		if (txn.active) txn_step(now);
		if (health_wait_id[0] && (vault_loaded || now >= health_wait_until)) {
			reply_result(health_wait_id, vault_loaded ? "{\"ready\":true}" : "{\"ready\":false}");
			if (vault_loaded) ready_sent = 1;
			health_wait_id[0] = 0;
		}
		calls_expire(now);
		emit_states(now);
		ipc_flush();
		if (stopping) {
			if (!stop_at) stop_at = now + 100;
			if (out_off == out_n || now >= stop_at) break;
		}

		struct pollfd pfds[2];
		int nfds = 0;
		pfds[nfds].fd = IPC_FD;
		pfds[nfds].events = POLLIN | (out_off < out_n ? POLLOUT : 0);
		pfds[nfds].revents = 0;
		nfds++;
		int txn_index = -1;
		if (txn.active && txn.fd >= 0) {
			txn_index = nfds;
			pfds[nfds].fd = txn.fd;
			pfds[nfds].events = txn_events();
			pfds[nfds].revents = 0;
			nfds++;
		}
		int timeout = 50;
		if (txn.active) {
			long long remain = txn.deadline - now;
			if (remain < timeout) timeout = remain > 0 ? (int)remain : 0;
		}
		if (poll(pfds, nfds, timeout) < 0 && errno != EINTR) { logmsg("poll: %s", strerror(errno)); continue; }
		if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (!ipc_read()) break;	/* the hub is gone: so are we */
		}
		if (pfds[0].revents & POLLOUT) ipc_flush();
		if (txn_index >= 0 && (pfds[txn_index].revents & (POLLIN | POLLOUT | POLLHUP | POLLERR))) {
			if (txn.active) txn_step(now_ms());
		}
	}
	ipc_flush();
	if (txn.resp) secure_zero(txn.resp, txn.resp_len);
	txn_clear_resp();
	return 0;
}
