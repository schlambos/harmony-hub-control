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
#include <errno.h>
#include <fcntl.h>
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
#define WS_RX_INIT 16384
#define WS_RX_MAX (128 * 1024)
#define WS_RX_BUF_MAX (WS_RX_MAX * 2)
#define WS_TX_MAX 16384
#define HTTP_TX_MAX 8192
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

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void secure_zero(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--) *v++ = 0;
}

/* ================================================================== random, base64, hex */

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
	br_hmac_drbg_generate(&global_rng, out, len);
}

static void hex_encode(char *out, const unsigned char *in, size_t len) {
	static const char hx[] = "0123456789abcdef";
	for (size_t i = 0; i < len; i++) { out[2 * i] = hx[in[i] >> 4]; out[2 * i + 1] = hx[in[i] & 15]; }
	out[2 * len] = 0;
}

static size_t b64_encode(char *out, const unsigned char *in, size_t len) {
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		unsigned v = (unsigned)in[i] << 16;
		if (i + 1 < len) v |= (unsigned)in[i + 1] << 8;
		if (i + 2 < len) v |= in[i + 2];
		out[o++] = T[(v >> 18) & 63];
		out[o++] = T[(v >> 12) & 63];
		out[o++] = (i + 1 < len) ? T[(v >> 6) & 63] : '=';
		out[o++] = (i + 2 < len) ? T[v & 63] : '=';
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

/* ================================================================== validation helpers */

static int valid_ipv4(const char *s) {
	if (!s || !*s || strlen(s) > 15) return 0;
	struct in_addr a;
	return inet_pton(AF_INET, s, &a) == 1;
}

static int valid_tv_id(const char *id) {
	size_t n = id ? strlen(id) : 0;
	if (n < 10 || n > TV_ID_MAX - 1 || strncmp(id, TV_ID_PREFIX, 7) != 0) return 0;
	for (size_t i = 7; i < n; i++)
		if (!isxdigit((unsigned char)id[i]) || isupper((unsigned char)id[i])) return 0;
	return 1;
}

static int hex_nibble(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int normalize_mac(const char *in, char out[18]) {
	if (!in) return -1;
	while (*in == ' ' || *in == '\t') in++;
	size_t len = strlen(in);
	while (len && (in[len - 1] == ' ' || in[len - 1] == '\t')) len--;
	if (len == 0) { out[0] = 0; return 0; }
	unsigned char b[6];
	char sep = 0;
	if (len == 17) {
		sep = in[2];
		if (sep != ':' && sep != '-') return -1;
		for (int i = 0; i < 6; i++) {
			int hi = hex_nibble((unsigned char)in[i * 3]);
			int lo = hex_nibble((unsigned char)in[i * 3 + 1]);
			if (hi < 0 || lo < 0) return -1;
			if (i < 5 && in[i * 3 + 2] != sep) return -1;
			b[i] = (unsigned char)((hi << 4) | lo);
		}
	} else if (len == 12) {
		for (int i = 0; i < 6; i++) {
			int hi = hex_nibble((unsigned char)in[i * 2]);
			int lo = hex_nibble((unsigned char)in[i * 2 + 1]);
			if (hi < 0 || lo < 0) return -1;
			b[i] = (unsigned char)((hi << 4) | lo);
		}
	} else {
		return -1;
	}
	int all0 = 1, allff = 1;
	for (int i = 0; i < 6; i++) {
		if (b[i] != 0x00) all0 = 0;
		if (b[i] != 0xff) allff = 0;
	}
	if (all0 || allff) return -1;
	snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
	return 0;
}

static void sanitize_name(char *s) {
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7f || *s == '"' || *s == '\\' || *s == '\t') *s = ' ';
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

/* ================================================================== BearSSL X.509 (self-signed RSA/EC) */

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

static void tls_init(br_ssl_client_context *cc, struct any_x509 *x509, unsigned char *iobuf) {
	unsigned char entropy[32];
	ssl_profile(cc);
	random_bytes(entropy, sizeof entropy);
	br_ssl_engine_inject_entropy(&cc->eng, entropy, sizeof entropy);
	secure_zero(entropy, sizeof entropy);
	memset(x509, 0, sizeof *x509);
	x509->vtable = &any_x509_vtable;
	br_ssl_engine_set_x509(&cc->eng, &x509->vtable);
	br_ssl_engine_set_buffer(&cc->eng, iobuf, BR_SSL_BUFSIZE_BIDI, 1);
}

/* ================================================================== WebSocket client (ws & wss) */

struct ws_conn {
	int fd;
	int use_tls;
	int connecting;
	int transport_up;
	int ws_up;
	long long started, last_rx, last_ping;
	br_ssl_client_context cc;
	struct any_x509 x509;
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
	char expected_accept[32];
	unsigned char tx[WS_TX_MAX];
	size_t txn;
	unsigned char *rx;
	size_t rxn, rxcap;
	unsigned char *frag;
	size_t fragn, fragcap;
	int frag_op;
	uint64_t skip;
	char error[128];
};

typedef void (*ws_text_cb)(void *owner, const char *text, size_t len);
typedef void (*ws_up_cb)(void *owner);

static void ws_close(struct ws_conn *c, const char *why) {
	if (!c) return;
	if (c->fd >= 0) close(c->fd);
	c->fd = -1;
	c->connecting = c->transport_up = c->ws_up = 0;
	c->txn = c->rxn = c->fragn = 0;
	c->frag_op = 0;
	c->skip = 0;
	free(c->rx); c->rx = NULL; c->rxcap = 0;
	free(c->frag); c->frag = NULL; c->fragcap = 0;
	snprintf(c->error, sizeof c->error, "%s", why ? why : "");
}

static int ws_tx_append(struct ws_conn *c, const void *data, size_t len) {
	if (!c || c->fd < 0 || c->txn + len > sizeof c->tx) return -1;
	memcpy(c->tx + c->txn, data, len);
	c->txn += len;
	return 0;
}

static int ws_send_frame(struct ws_conn *c, unsigned char opcode, const void *payload, size_t len) {
	if (!c || !c->ws_up || c->fd < 0) return -1;
	unsigned char hdr[14];
	size_t hn = 0;
	hdr[hn++] = (unsigned char)(0x80 | (opcode & 0x0f));
	if (len < 126) {
		hdr[hn++] = (unsigned char)(0x80 | len);
	} else if (len < 65536) {
		hdr[hn++] = 0x80 | 126;
		hdr[hn++] = (unsigned char)(len >> 8);
		hdr[hn++] = (unsigned char)(len & 0xff);
	} else {
		return -1;
	}
	unsigned char mask[4];
	random_bytes(mask, sizeof mask);
	memcpy(hdr + hn, mask, 4);
	hn += 4;
	if (c->txn + hn + len > sizeof c->tx) return -1;
	memcpy(c->tx + c->txn, hdr, hn);
	const unsigned char *src = payload;
	unsigned char *dst = c->tx + c->txn + hn;
	for (size_t i = 0; i < len; i++) dst[i] = src[i] ^ mask[i & 3];
	c->txn += hn + len;
	return 0;
}

static int ws_send_text(struct ws_conn *c, const char *text, size_t len) {
	return ws_send_frame(c, 0x1, text, len);
}

static int ws_open(struct ws_conn *c, const char *host, int port, const char *path, int use_tls) {
	ws_close(c, "");
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) { ws_close(c, "invalid IPv4 address"); return -1; }
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) { ws_close(c, "socket failed"); return -1; }
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		char why[96];
		snprintf(why, sizeof why, "connect: %s", strerror(errno));
		close(fd);
		ws_close(c, why);
		return -1;
	}
	c->rx = malloc(WS_RX_INIT);
	if (!c->rx) { close(fd); ws_close(c, "out of memory"); return -1; }
	c->rxcap = WS_RX_INIT;
	c->rxn = 0;
	c->skip = 0;
	c->fd = fd;
	c->use_tls = use_tls;
	c->connecting = 1;
	c->transport_up = 0;
	c->ws_up = 0;
	c->started = c->last_rx = c->last_ping = now_ms();

	unsigned char nonce[16];
	char key_b64[32], concat[80];
	unsigned char sha1[20];
	random_bytes(nonce, sizeof nonce);
	b64_encode(key_b64, nonce, sizeof nonce);
	snprintf(concat, sizeof concat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key_b64);
	br_sha1_context s1;
	br_sha1_init(&s1);
	br_sha1_update(&s1, concat, strlen(concat));
	br_sha1_out(&s1, sha1);
	b64_encode(c->expected_accept, sha1, sizeof sha1);

	char req[640];
	int rlen = snprintf(req, sizeof req,
	                    "GET %s HTTP/1.1\r\n"
	                    "Host: %s:%d\r\n"
	                    "Upgrade: websocket\r\n"
	                    "Connection: Upgrade\r\n"
	                    "Sec-WebSocket-Key: %s\r\n"
	                    "Sec-WebSocket-Version: 13\r\n\r\n",
	                    path && path[0] ? path : "/", host, port, key_b64);
	if (rlen <= 0 || (size_t)rlen >= sizeof req || ws_tx_append(c, req, (size_t)rlen) < 0) {
		ws_close(c, "upgrade request too large");
		return -1;
	}

	if (use_tls) {
		tls_init(&c->cc, &c->x509, c->iobuf);
		if (!br_ssl_client_reset(&c->cc, NULL, 0)) {
			ws_close(c, "TLS reset failed");
			return -1;
		}
	}
	return 0;
}

static int ws_rx_ensure(struct ws_conn *c, size_t extra) {
	if (c->rxn + extra <= c->rxcap) return 0;
	size_t ncap = c->rxcap ? c->rxcap * 2 : WS_RX_INIT;
	while (ncap < c->rxn + extra) ncap *= 2;
	if (ncap > WS_RX_BUF_MAX) return -1;
	unsigned char *nb = realloc(c->rx, ncap);
	if (!nb) return -1;
	c->rx = nb;
	c->rxcap = ncap;
	return 0;
}

static int ws_process_rx(struct ws_conn *c, ws_up_cb on_up, ws_text_cb on_text, void *owner) {
	if (!c->ws_up) {
		unsigned char *he = NULL;
		for (size_t i = 0; i + 4 <= c->rxn; i++) {
			if (c->rx[i] == '\r' && c->rx[i + 1] == '\n' && c->rx[i + 2] == '\r' && c->rx[i + 3] == '\n') {
				he = c->rx + i;
				break;
			}
		}
		if (!he) {
			if (c->rxn > 4096) { ws_close(c, "oversized WebSocket upgrade response"); return -1; }
			return 0;
		}
		size_t hlen = (size_t)(he - c->rx);
		char *hdrs = malloc(hlen + 1);
		if (!hdrs) { ws_close(c, "out of memory"); return -1; }
		memcpy(hdrs, c->rx, hlen);
		hdrs[hlen] = 0;
		int status_ok = (strncmp(hdrs, "HTTP/1.", 7) == 0 && strstr(hdrs, " 101 ") != NULL);
		int accept_ok = 0;
		char *acc = strcasestr(hdrs, "\r\nSec-WebSocket-Accept:");
		if (acc) {
			acc += 23;
			while (*acc == ' ' || *acc == '\t') acc++;
			char *eol = strstr(acc, "\r\n");
			size_t alen = eol ? (size_t)(eol - acc) : strlen(acc);
			while (alen && (acc[alen - 1] == ' ' || acc[alen - 1] == '\t')) alen--;
			if (alen == strlen(c->expected_accept) && !memcmp(acc, c->expected_accept, alen))
				accept_ok = 1;
		}
		free(hdrs);
		if (!status_ok || !accept_ok) {
			ws_close(c, status_ok ? "WebSocket accept mismatch" : "WebSocket upgrade refused");
			return -1;
		}
		size_t used = hlen + 4;
		memmove(c->rx, c->rx + used, c->rxn - used);
		c->rxn -= used;
		c->ws_up = 1;
		c->last_ping = now_ms();
		if (on_up) {
			on_up(owner);
			if (c->fd < 0) return -1;
		}
	}

	for (;;) {
		if (c->skip) {
			size_t drop = (uint64_t)c->rxn < c->skip ? c->rxn : (size_t)c->skip;
			memmove(c->rx, c->rx + drop, c->rxn - drop);
			c->rxn -= drop;
			c->skip -= drop;
			if (c->skip) return 0;
		}
		if (c->rxn < 2) return 0;
		unsigned char b0 = c->rx[0], b1 = c->rx[1];
		int fin = (b0 & 0x80) != 0;
		int opcode = b0 & 0x0f;
		int masked = (b1 & 0x80) != 0;
		uint64_t plen = b1 & 0x7f;
		size_t hlen = 2;
		if (plen == 126) {
			if (c->rxn < 4) return 0;
			plen = ((uint64_t)c->rx[2] << 8) | c->rx[3];
			hlen = 4;
		} else if (plen == 127) {
			if (c->rxn < 10) return 0;
			plen = 0;
			for (int i = 0; i < 8; i++) plen = (plen << 8) | c->rx[2 + i];
			hlen = 10;
		}
		if (masked) hlen += 4;
		if (plen > WS_RX_MAX) {
			logmsg("dropped an oversized WebSocket frame (%llu bytes, opcode %d)", (unsigned long long)plen, opcode);
			if (opcode == 0x0 || (opcode == 0x1 && !fin)) { c->fragn = 0; c->frag_op = 0; }
			c->skip = (uint64_t)hlen + plen;
			continue;
		}
		if (c->rxn < hlen + (size_t)plen) return 0;

		unsigned char *payload = malloc((size_t)plen + 1);
		if (!payload) { ws_close(c, "out of memory"); return -1; }
		if (plen) memcpy(payload, c->rx + hlen, (size_t)plen);
		if (masked) {
			const unsigned char *mk = c->rx + hlen - 4;
			for (size_t i = 0; i < (size_t)plen; i++) payload[i] ^= mk[i & 3];
		}
		payload[plen] = 0;
		size_t total = hlen + (size_t)plen;
		memmove(c->rx, c->rx + total, c->rxn - total);
		c->rxn -= total;

		if (opcode == 0x8) {
			free(payload);
			ws_close(c, "closed by the TV");
			return -1;
		} else if (opcode == 0x9) {
			ws_send_frame(c, 0xA, payload, (size_t)plen);
			free(payload);
		} else if (opcode == 0xA) {
			free(payload);
		} else if (opcode == 0x1 || opcode == 0x0) {
			if (opcode == 0x1 && fin && c->fragn == 0) {
				if (on_text) on_text(owner, (const char *)payload, (size_t)plen);
				free(payload);
				if (c->fd < 0) return -1;
			} else {
				if (opcode == 0x1) { c->fragn = 0; c->frag_op = 0x1; }
				if (c->frag_op == 0x1) {
					if (c->fragn + (size_t)plen + 1 > WS_RX_MAX) {
						logmsg("dropped an oversized fragmented WebSocket message");
						free(payload);
						c->fragn = 0;
						c->frag_op = 0;
						continue;
					}
					if (c->fragn + (size_t)plen + 1 > c->fragcap) {
						size_t nc = c->fragcap ? c->fragcap * 2 : 16384;
						while (nc < c->fragn + (size_t)plen + 1) nc *= 2;
						unsigned char *nf = realloc(c->frag, nc);
						if (!nf) { free(payload); ws_close(c, "out of memory"); return -1; }
						c->frag = nf;
						c->fragcap = nc;
					}
					if (plen) memcpy(c->frag + c->fragn, payload, (size_t)plen);
					c->fragn += (size_t)plen;
					c->frag[c->fragn] = 0;
					free(payload);
					if (fin) {
						char *msg = malloc(c->fragn + 1);
						size_t mlen = c->fragn;
						c->fragn = 0;
						c->frag_op = 0;
						if (msg) {
							memcpy(msg, c->frag, mlen + 1);
							if (on_text) on_text(owner, msg, mlen);
							free(msg);
							if (c->fd < 0) return -1;
						}
					}
				} else {
					free(payload);
				}
			}
		} else {
			free(payload);
		}
	}
}

static int ws_pump(struct ws_conn *c, ws_up_cb on_up, ws_text_cb on_text, void *owner) {
	if (!c || c->fd < 0) return -1;
	if (c->connecting) {
		int err = 0;
		socklen_t el = sizeof err;
		struct pollfd p = { .fd = c->fd, .events = POLLOUT };
		if (poll(&p, 1, 0) != 1) return 0;
		getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err) {
			char why[96];
			snprintf(why, sizeof why, "connect: %s", strerror(err));
			ws_close(c, why);
			return -1;
		}
		c->connecting = 0;
		if (!c->use_tls) c->transport_up = 1;
	}

	if (!c->use_tls) {
		for (int guard = 0; guard < 64; guard++) {
			int did = 0;
			if (c->txn) {
				ssize_t w = send(c->fd, c->tx, c->txn, MSG_NOSIGNAL);
				if (w > 0) {
					memmove(c->tx, c->tx + w, c->txn - (size_t)w);
					c->txn -= (size_t)w;
					did = 1;
				} else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					ws_close(c, "send failed");
					return -1;
				}
			}
			unsigned char tmp[4096];
			ssize_t r = recv(c->fd, tmp, sizeof tmp, 0);
			if (r > 0) {
				if (ws_rx_ensure(c, (size_t)r) < 0) { ws_close(c, "receive buffer overflow"); return -1; }
				memcpy(c->rx + c->rxn, tmp, (size_t)r);
				c->rxn += (size_t)r;
				c->last_rx = now_ms();
				if (ws_process_rx(c, on_up, on_text, owner) < 0) return -1;
				did = 1;
			} else if (r == 0) {
				ws_close(c, c->ws_up ? "closed by the TV" : "closed during upgrade");
				return -1;
			} else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				ws_close(c, "receive failed");
				return -1;
			}
			if (!did) break;
		}
		return 0;
	}

	br_ssl_engine_context *eng = &c->cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			char why[96];
			snprintf(why, sizeof why, e ? "TLS error %d" : "closed by the TV", e);
			ws_close(c, why);
			return -1;
		}
		if (!c->transport_up && (st & BR_SSL_SENDAPP)) c->transport_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(c->fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
			ws_close(c, "send failed");
			return -1;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			if (ws_rx_ensure(c, len) < 0) { ws_close(c, "receive buffer overflow"); return -1; }
			memcpy(c->rx + c->rxn, buf, len);
			c->rxn += len;
			br_ssl_engine_recvapp_ack(eng, len);
			c->last_rx = now_ms();
			if (ws_process_rx(c, on_up, on_text, owner) < 0) return -1;
			continue;
		}
		if (c->transport_up && (st & BR_SSL_SENDAPP) && c->txn) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			if (len > c->txn) len = c->txn;
			memcpy(buf, c->tx, len);
			memmove(c->tx, c->tx + len, c->txn - len);
			c->txn -= len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t r = recv(c->fd, buf, len, 0);
			if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); c->last_rx = now_ms(); continue; }
			if (r == 0) { ws_close(c, "closed by the TV"); return -1; }
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
			ws_close(c, "receive failed");
			return -1;
		}
		return 0;
	}
	return 0;
}

static short ws_events(const struct ws_conn *c) {
	if (!c || c->fd < 0) return 0;
	if (c->connecting) return POLLOUT;
	short ev = POLLIN;
	if (!c->use_tls) {
		if (c->txn) ev |= POLLOUT;
		return ev;
	}
	unsigned st = br_ssl_engine_current_state(&c->cc.eng);
	if (st & BR_SSL_SENDREC) ev |= POLLOUT;
	if (c->txn && (st & BR_SSL_SENDAPP)) ev |= POLLOUT;
	return ev;
}

/* ================================================================== one-shot HTTP(S) requests */

enum http_purpose {
	HP_NONE = 0,
	HP_IP,        /* IP Control JSON-RPC (per-TV send/poll, or pairing) */
	HP_REST,      /* :8001 device info */
	HP_UPNP_VOL,  /* :9197 GetVolume */
	HP_UPNP_MUTE  /* :9197 GetMute */
};

struct tv;

struct http_req {
	int in_use;
	struct tv *tv;
	int purpose;
	int stage;        /* IP port try: 0 preferred, 1 other port */
	int use_tls;
	char host[16];
	int port;
	int fd;
	int connecting;
	int transport_up;
	int failed;
	char error[96];
	br_ssl_client_context cc;
	struct any_x509 x509;
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
	unsigned char tx[HTTP_TX_MAX];
	size_t txn, txoff;
	unsigned char rx[HTTP_RX_MAX];
	size_t rxn;
	int status;
	long long started, deadline;
	/* IP Control send bookkeeping (replies wait for these) */
	char reply_id[24];
	char cmd[64];
	char arg[64];     /* input source / key / mute target */
	int mute_next;    /* for HP_IP mute chain stage */
	/* Pairing IP createAccessToken runs on the pair's own request. */
	int is_pair;
};

static void http_close_req(struct http_req *r) {
	if (r->fd >= 0) close(r->fd);
	r->fd = -1;
	r->in_use = 0;
	r->connecting = r->transport_up = 0;
}

/* Start a request. Returns 0 started, -1 could not. tx is the full request. */
static int http_start(struct http_req *r, struct tv *tv, int purpose, const char *host, int port,
                      int use_tls, const char *tx, size_t txlen, long long timeout_ms) {
	struct sockaddr_in sa;
	if (r->in_use) return -1;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) return -1;
	if (txlen > sizeof r->tx) return -1;
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) return -1;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	memset(r, 0, sizeof *r);
	r->tv = tv;
	r->purpose = purpose;
	snprintf(r->host, sizeof r->host, "%s", host);
	r->port = port;
	r->use_tls = use_tls;
	memcpy(r->tx, tx, txlen);
	r->txn = txlen;
	r->txoff = 0;
	r->fd = fd;
	r->connecting = 1;
	r->status = -1;
	r->started = now_ms();
	r->deadline = r->started + timeout_ms;
	r->in_use = 1;
	if (use_tls) {
		tls_init(&r->cc, &r->x509, r->iobuf);
		if (!br_ssl_client_reset(&r->cc, NULL, 0)) {
			snprintf(r->error, sizeof r->error, "TLS reset failed");
			r->failed = 1;
			return 0;
		}
	}
	return 0;
}

/* True once headers + a Content-Length body have fully arrived (chunked or
 * length-less replies complete on connection close instead). */
static int http_response_complete(struct http_req *r) {
	size_t hoff = 0;
	int found = 0;
	for (size_t i = 0; i + 4 <= r->rxn; i++) {
		if (!memcmp(r->rx + i, "\r\n\r\n", 4)) { hoff = i + 4; found = 1; break; }
	}
	if (!found) return 0;
	char head[2048];
	size_t hn = hoff < sizeof head - 1 ? hoff : sizeof head - 1;
	memcpy(head, r->rx, hn);
	head[hn] = 0;
	if (strcasestr(head, "chunked")) return 0;
	char *cl = strcasestr(head, "\r\nContent-Length:");
	if (!cl) return 0;
	long want = strtol(cl + 17, NULL, 10);
	if (want < 0) return 0;
	return r->rxn >= hoff + (size_t)want;
}

/* Returns 1 complete (transport ok, status/body in rx), -1 failed, 0 pending. */
static int http_pump(struct http_req *r) {
	if (!r->in_use) return -1;
	if (r->failed) return -1;
	long long now = now_ms();
	if (now >= r->deadline) {
		snprintf(r->error, sizeof r->error, "timed out");
		return -1;
	}
	if (r->connecting) {
		int err = 0;
		socklen_t el = sizeof err;
		struct pollfd p = { .fd = r->fd, .events = POLLOUT };
		if (poll(&p, 1, 0) != 1) return 0;
		getsockopt(r->fd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err) {
			snprintf(r->error, sizeof r->error, "connect: %s", strerror(err));
			return -1;
		}
		r->connecting = 0;
		if (!r->use_tls) r->transport_up = 1;
	}
	if (!r->use_tls) {
		for (int guard = 0; guard < 64; guard++) {
			int did = 0;
			if (r->txoff < r->txn) {
				ssize_t w = send(r->fd, r->tx + r->txoff, r->txn - r->txoff, MSG_NOSIGNAL);
				if (w > 0) { r->txoff += (size_t)w; did = 1; }
				else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					snprintf(r->error, sizeof r->error, "send failed");
					return -1;
				}
			}
			if (r->rxn < sizeof r->rx) {
				ssize_t n = recv(r->fd, r->rx + r->rxn, sizeof r->rx - r->rxn, 0);
				if (n > 0) {
					r->rxn += (size_t)n;
					did = 1;
					if (http_response_complete(r)) return 1;
				}
				else if (n == 0) return r->rxn ? 1 : -1;
				else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					snprintf(r->error, sizeof r->error, "receive failed");
					return -1;
				}
			} else {
				snprintf(r->error, sizeof r->error, "response too large");
				return -1;
			}
			if (!did) break;
		}
		return 0;
	}
	br_ssl_engine_context *eng = &r->cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			if (r->rxn) return 1;
			snprintf(r->error, sizeof r->error, e ? "TLS error %d" : "closed by the TV", e);
			return -1;
		}
		if (!r->transport_up && (st & BR_SSL_SENDAPP)) r->transport_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(r->fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
			snprintf(r->error, sizeof r->error, "send failed");
			return -1;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			if (len > sizeof r->rx - r->rxn) {
				snprintf(r->error, sizeof r->error, "response too large");
				return -1;
			}
			memcpy(r->rx + r->rxn, buf, len);
			r->rxn += len;
			br_ssl_engine_recvapp_ack(eng, len);
			if (http_response_complete(r)) return 1;
			continue;
		}
		if (r->transport_up && (st & BR_SSL_SENDAPP) && r->txoff < r->txn) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			size_t want = r->txn - r->txoff;
			if (len > want) len = want;
			memcpy(buf, r->tx + r->txoff, len);
			r->txoff += len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			/* Do not close the engine yet: pairing replies can lag the
			 * request by the TV's Allow-prompt delay, and the request's
			 * Connection: close makes the TV end the response itself. */
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t n = recv(r->fd, buf, len, 0);
			if (n > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)n); continue; }
			if (n == 0) { if (r->rxn) return 1; snprintf(r->error, sizeof r->error, "closed by the TV"); return -1; }
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
			snprintf(r->error, sizeof r->error, "receive failed");
			return -1;
		}
		return 0;
	}
	return 0;
}

static short http_events(const struct http_req *r) {
	if (!r->in_use || r->fd < 0) return 0;
	if (r->connecting) return POLLOUT;
	short ev = POLLIN;
	if (!r->use_tls) {
		if (r->txoff < r->txn) ev |= POLLOUT;
		return ev;
	}
	unsigned st = br_ssl_engine_current_state(&r->cc.eng);
	if (st & BR_SSL_SENDREC) ev |= POLLOUT;
	if (r->txoff < r->txn && (st & BR_SSL_SENDAPP)) ev |= POLLOUT;
	return ev;
}

/* Parse status + locate body. Returns body pointer/length inside rx (NUL-terminated copy is the caller's). */
static int http_parse(struct http_req *r, const char **body, size_t *blen) {
	char head[HTTP_RX_MAX];
	size_t hn = r->rxn < sizeof head - 1 ? r->rxn : sizeof head - 1;
	memcpy(head, r->rx, hn);
	head[hn] = 0;
	char *eol = strstr(head, "\r\n");
	if (!eol) return -1;
	*eol = 0;
	int status = -1;
	if (sscanf(head, "HTTP/%*d.%*d %d", &status) != 1) return -1;
	r->status = status;
	char *he = strstr(head, "\r\n\r\n"); /* head is truncated at first CRLF; search raw instead below */
	(void)he;
	/* Find header end in the raw buffer. */
	size_t hoff = 0;
	int found = 0;
	for (size_t i = 0; i + 4 <= r->rxn; i++) {
		if (!memcmp(r->rx + i, "\r\n\r\n", 4)) { hoff = i + 4; found = 1; break; }
	}
	if (!found) return -1;
	*body = (const char *)(r->rx + hoff);
	*blen = r->rxn - hoff;
	/* Dechunk if needed, in place at the body start. */
	char *hl = malloc(hoff + 1);
	if (!hl) return -1;
	memcpy(hl, r->rx, hoff);
	hl[hoff] = 0;
	int chunked = strcasestr(hl, "\r\nTransfer-Encoding:") && strcasestr(strcasestr(hl, "\r\nTransfer-Encoding:"), "chunked");
	free(hl);
	if (chunked) {
		unsigned char *src = r->rx + hoff;
		size_t left = *blen, out = 0;
		while (left) {
			char szbuf[32];
			size_t sl = 0;
			while (left && src[sl] != '\r' && sl < sizeof szbuf - 1) { szbuf[sl] = src[sl]; sl++; }
			if (left < sl + 2 || src[sl] != '\r' || src[sl + 1] != '\n') break;
			szbuf[sl] = 0;
			long chunk = strtol(szbuf, NULL, 16);
			src += sl + 2;
			left -= sl + 2;
			if (chunk <= 0) break;
			if ((size_t)chunk > left) chunk = (long)left;
			memmove(r->rx + hoff + out, src, (size_t)chunk);
			out += (size_t)chunk;
			src += chunk;
			left -= (size_t)chunk;
			if (left >= 2 && src[0] == '\r' && src[1] == '\n') { src += 2; left -= 2; }
		}
		if (out) *blen = out;
	}
	return 0;
}

/* ================================================================== Wake-on-LAN, ARP (brokered) */

static void broker_wol(const char *mac);
static void broker_arp(struct tv *t);

static int send_wol(const char *mac) {
	char norm[18];
	if (normalize_mac(mac, norm) < 0 || !norm[0]) return 0;
	broker_wol(norm);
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

	struct ws_conn *c;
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

	int dirty;
	long long last_event;
	char last_snap[640];
};

static struct tv tvs[MAX_TVS];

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
		t->ip.fd = t->rest.fd = t->upnp.fd = t->upnp2.fd = -1;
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
		t->dirty = 1;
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
	return ws_send_text(t->c, body, (size_t)n);
}

static void tv_ws_up(void *owner) {
	(void)owner;
	DBG("TV WebSocket up, waiting for connect message");
}

static void tv_ws_text(void *owner, const char *text, size_t len);

static void tv_lost(struct tv *t, const char *why) {
	int was_tls = t->c ? t->c->use_tls : 0;
	int was_connected = t->ws_connected;
	if (t->c && t->c->fd >= 0) ws_close(t->c, why);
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
	if (ws_open(t->c, t->host, port, path, use_tls) < 0) {
		tv_lost(t, t->c->error);
		return;
	}
	t->connects++;
	t->dirty = 1;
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
		ws_close(t->c, "unauthorized");
		t->ws_connected = 0;
		t->next_attempt = now_ms() + 30000;
		t->dirty = 1;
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
		t->dirty = 1;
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

/* ================================================================== HTTP request builders */

static int http_build(char *out, size_t cap, const char *method, const char *host, int port,
                      const char *path, const char *body, const char *extra_headers) {
	int n = snprintf(out, cap, "%s %s HTTP/1.1\r\nHost: %s:%d\r\n", method, path, host, port);
	if (n <= 0 || (size_t)n >= cap) return -1;
	if (extra_headers) {
		int m = snprintf(out + n, cap - (size_t)n, "%s", extra_headers);
		if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
		n += m;
	}
	if (body) {
		int m = snprintf(out + n, cap - (size_t)n, "Content-Length: %zu\r\n", strlen(body));
		if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
		n += m;
	}
	int m = snprintf(out + n, cap - (size_t)n, "Connection: close\r\n\r\n");
	if (m < 0 || (size_t)m >= cap - (size_t)n) return -1;
	n += m;
	if (body) {
		size_t bl = strlen(body);
		if ((size_t)n + bl >= cap) return -1;
		memcpy(out + n, body, bl);
		n += (int)bl;
	}
	return n;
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
		t->dirty = 1;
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
	char req[HTTP_TX_MAX];
	int rn = http_build(req, sizeof req, "POST", t ? t->host : r->host, port, "/",
	                    body, "Accept: application/json\r\nContent-Type: application/json\r\n");
	if (rn < 0) return -1;
	const char *host = t ? t->host : r->host;
	return http_start(r, t, HP_IP, host, port, 1, req, (size_t)rn, timeout_ms);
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
	char req[512];
	int rn = http_build(req, sizeof req, "GET", t->host, opt_rest_port, "/api/v2/",
	                    NULL, "Accept: application/json\r\n");
	if (rn < 0) return;
	if (http_start(&t->rest, t, HP_REST, t->host, opt_rest_port, 0, req, (size_t)rn, REST_TIMEOUT_MS) == 0) {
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
	char extra[256];
	snprintf(extra, sizeof extra,
	         "Content-Type: text/xml; charset=\"utf-8\"\r\n"
	         "SOAPACTION: \"urn:schemas-upnp-org:service:RenderingControl:1#GetVolume\"\r\n");
	char req[HTTP_TX_MAX];
	int rn = http_build(req, sizeof req, "POST", t->host, opt_upnp_port,
	                    "/upnp/control/RenderingControl1", inner, extra);
	if (rn < 0) return;
	http_start(&t->upnp, t, HP_UPNP_VOL, t->host, opt_upnp_port, 0, req, (size_t)rn, REST_TIMEOUT_MS);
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
	char extra[256];
	snprintf(extra, sizeof extra,
	         "Content-Type: text/xml; charset=\"utf-8\"\r\n"
	         "SOAPACTION: \"urn:schemas-upnp-org:service:RenderingControl:1#GetMute\"\r\n");
	char req[HTTP_TX_MAX];
	int rn = http_build(req, sizeof req, "POST", t->host, opt_upnp_port,
	                    "/upnp/control/RenderingControl1", inner, extra);
	if (rn < 0) return;
	http_start(&t->upnp2, t, HP_UPNP_MUTE, t->host, opt_upnp_port, 0, req, (size_t)rn, REST_TIMEOUT_MS);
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
	int ip_tried_other;
	char ip_token[TOKEN_MAX];
	int ip_port;
	int ip_supported; /* -1 unknown, 0 no, 1 yes */
	char ws_token[TOKEN_MAX];
	struct ws_conn *c;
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
	if (pair.c && pair.c->fd >= 0) ws_close(pair.c, "pairing ended");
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
	char body[256];
	snprintf(body, sizeof body, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"createAccessToken\"}");
	char req[HTTP_TX_MAX];
	int rn = http_build(req, sizeof req, "POST", pair.host, port, "/",
	                    body, "Accept: application/json\r\nContent-Type: application/json\r\n");
	if (rn < 0) return -1;
	if (http_start(&pair.http, NULL, HP_IP, pair.host, port, 1, req, (size_t)rn, IP_PAIR_TIMEOUT_MS) < 0)
		return -1;
	pair.http.is_pair = 1;
	pair.http.stage = 0;
	pair.ip_port = port;
	pair.state = PST_PROMPT_IP;
	pair.started = now_ms();
	return 0;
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
				t->ip.fd = t->rest.fd = t->upnp.fd = t->upnp2.fd = -1;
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
			t->dirty = 1;
			if (t->c && t->c->fd >= 0) ws_close(t->c, "re-paired");
			t->ws_connected = 0;
			snprintf(pair.tv_id, sizeof pair.tv_id, "%s", t->id);
			pair.saving = 1;
			pair.save_gen = tvs_request_save();
			if (pair.c) ws_close(pair.c, "paired");
			return;
		}
		if (data) {
			/* Connected without a token (already-trusted): treat as paired with no new token. */
			struct tv *t = pair_target();
			if (t && t->ws_token[0]) {
				pair.state = PST_PAIRED;
				pair.error[0] = 0;
				if (pair.c) ws_close(pair.c, "paired");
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
	t->dirty = 1;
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
	if (ws_open(pair.c, pair.host, port, path, use_tls) < 0) {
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
	char req[512];
	int rn = http_build(req, sizeof req, "GET", pair.host, opt_rest_port, "/api/v2/",
	                    NULL, "Accept: application/json\r\n");
	pair.stage = PAIR_S_REST;
	pair.state = PST_CONNECTING;
	pair.started = now_ms();
	if (rn < 0 || http_start(&pair.http, NULL, HP_REST, pair.host, opt_rest_port, 0, req, (size_t)rn, REST_TIMEOUT_MS) < 0) {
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
			t->dirty = 1;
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
			t->dirty = 1;
		}
	}
	if (t->rest_power == PWR_ON) tv_flush_pending(t);
}

/* ================================================================== JSON output helpers (IPC) */

struct sbuf { char *b; size_t n, cap; int over; };

static void sb_init(struct sbuf *s, size_t cap) {
	s->b = malloc(cap);
	s->n = 0;
	s->over = 0;
	s->cap = s->b ? cap : 0;
	if (s->b) s->b[0] = 0;
}

static void sb_free(struct sbuf *s) {
	free(s->b);
	s->b = NULL;
	s->n = s->cap = 0;
}

static void sb(struct sbuf *s, const char *fmt, ...) {
	if (!s->b || s->over) return;
	va_list ap;
	va_start(ap, fmt);
	int w = vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap);
	va_end(ap);
	if (w < 0 || (size_t)w >= s->cap - s->n) {
		s->over = 1;
		return;
	}
	s->n += (size_t)w;
}

static void sb_str(struct sbuf *s, const char *v) {
	sb(s, "\"");
	for (const char *p = v ? v : ""; *p; p++) {
		if (*p == '"' || *p == '\\') sb(s, "\\%c", *p);
		else if ((unsigned char)*p < 0x20) sb(s, " ");
		else sb(s, "%c", *p);
	}
	sb(s, "\"");
}

static void sb_tv(struct sbuf *s, const struct tv *t) {
	int pwr = tv_power(t);
	sb(s, "{\"id\":\"%s\",\"name\":", t->id);
	sb_str(s, t->name);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"proto\":\"%s\",\"paired\":%s,\"ipPaired\":%s,"
	       "\"ipSupported\":%s,\"connected\":%s,\"standby\":%s,\"power\":\"%s\",\"volume\":%d,\"muted\":%s,\"activeInput\":",
	   t->host, t->mac, PROTO_NAMES[t->proto],
	   t->ws_token[0] ? "true" : "false",
	   t->ip_token[0] ? "true" : "false",
	   t->ip_state == 1 ? "true" : t->ip_state == 2 ? "false" : "null",
	   t->ws_connected && pwr != PWR_STANDBY ? "true" : "false",
	   pwr == PWR_STANDBY ? "true" : "false",
	   power_name(pwr),
	   t->volume, t->muted > 0 ? "true" : "false");
	sb_str(s, t->active_input);
	sb(s, ",\"ipPort\":%d,\"cmdsSent\":%lu,\"connects\":%lu,\"error\":", t->ip_port, t->cmds, t->connects);
	sb_str(s, t->ws_connected ? "" : t->last_err);
	sb(s, ",\"inputs\":[{\"id\":\"TV\",\"label\":\"TV (tuner)\"},"
	       "{\"id\":\"HDMI1\",\"label\":\"HDMI 1\"},{\"id\":\"HDMI2\",\"label\":\"HDMI 2\"},"
	       "{\"id\":\"HDMI3\",\"label\":\"HDMI 3\"},{\"id\":\"HDMI4\",\"label\":\"HDMI 4\"}]}");
}

/* ================================================================== hub IPC (fd 3) */

#define IPC_FD 3
#define FRAME_MAX 32768
#define OUT_CAP (96 * 1024)
#define CALL_SLOTS 16
#define WAITERS 4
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
	if (!id_raw || !id_raw[0]) return; /* silent execution (flushed held commands) */
	char *buf = malloc(strlen(result_obj) + 64);
	if (!buf) return;
	int n = snprintf(buf, strlen(result_obj) + 64, "{\"id\":%s,\"result\":%s}", id_raw, result_obj);
	if (n > 0) ipc_queue(buf, (size_t)n);
	free(buf);
}

static void reply_error(const char *id_raw, const char *code, const char *message) {
	if (!id_raw || !id_raw[0]) return;
	char buf[640];
	struct sbuf s = { buf, 0, sizeof buf, 0 };
	sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
	sb_str(&s, message ? message : "");
	sb(&s, "}}");
	if (!s.over) ipc_queue(buf, s.n);
}

static void reply_sent(const char *id_raw) { reply_result(id_raw, "{\"outcome\":\"sent\"}"); }
static void reply_queued(const char *id_raw) { reply_result(id_raw, "{\"outcome\":\"queued\"}"); }

/* ---- brokered calls (vault, ARP, Wake-on-LAN) ---- */

enum { K_NONE, K_VAULT_GET, K_VAULT_SET, K_ARP, K_WOL };

struct call {
	unsigned long id;
	int kind;
	unsigned gen;
	char tv_id[TV_ID_MAX];
	long long sent;
};
static struct call calls[CALL_SLOTS];
static unsigned long next_call_id = 1000000UL;

static struct call *call_start(int kind, const char *method, const char *params) {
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

static void broker_wol(const char *mac) {
	char params[64];
	snprintf(params, sizeof params, "{\"mac\":\"%s\"}", mac);
	if (!call_start(K_WOL, "system.wol", params)) logmsg("Wake-on-LAN request not queued");
}

static void broker_arp(struct tv *t) {
	char params[64];
	snprintf(params, sizeof params, "{\"ip\":\"%s\"}", t->host);
	struct call *c = call_start(K_ARP, "system.arp", params);
	if (c) {
		snprintf(c->tv_id, sizeof c->tv_id, "%s", t->id);
		t->arp_asked = 1;
	}
}

static int vault_loaded;
static int vault_get_inflight;
static long long vault_get_retry_at;

#define HEALTH_HOLD_MS 300
static char health_wait_id[24];
static long long health_wait_until;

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

static void vault_load_start(void) {
	if (vault_loaded || vault_get_inflight || minor_ver < 0) return;
	if (minor_ver < 1) { vault_loaded = 1; return; }
	if (now_ms() < vault_get_retry_at) return;
	if (call_start(K_VAULT_GET, "vault.get", "{\"key\":\"tvs.tsv\",\"encoding\":\"base64\"}"))
		vault_get_inflight = 1;
	else
		vault_get_retry_at = now_ms() + 500;
}

static void kick_save(void) {
	if (!vault_loaded || save_inflight_gen || save_req_gen == 0 || minor_ver < 1) return;
	if (now_ms() < save_retry_at) return;
	char tsv[MAX_TVS * 512];
	size_t n = tvs_serialize(tsv, sizeof tsv);
	size_t b64cap = (n + 2) / 3 * 4 + 4;
	size_t pcap = b64cap + 96;
	char *b64 = malloc(b64cap), *params = malloc(pcap);
	if (!b64 || !params) { free(b64); free(params); secure_zero(tsv, sizeof tsv); return; }
	b64_encode(b64, (const unsigned char *)tsv, n);
	secure_zero(tsv, sizeof tsv);
	snprintf(params, pcap, "{\"key\":\"tvs.tsv\",\"encoding\":\"base64\",\"data\":\"%s\"}", b64);
	secure_zero(b64, b64cap);
	free(b64);
	struct call *c = call_start(K_VAULT_SET, "vault.set", params);
	secure_zero(params, pcap);
	free(params);
	if (c) {
		c->gen = save_req_gen;
		save_inflight_gen = save_req_gen;
	} else {
		save_retry_at = now_ms() + 500;
	}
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
	struct sbuf s;
	sb_init(&s, 4096);
	if (!ok) {
		reply_error(w->id_raw, "failed", SAVE_FAIL_MSG);
	} else if (w->kind == W_SETTINGS) {
		struct tv *t = tv_by_id(w->tv_id);
		sb(&s, "{\"tv\":");
		if (t) sb_tv(&s, t); else sb(&s, "null");
		sb(&s, "}");
		if (!s.over) reply_result(w->id_raw, s.b);
		else reply_error(w->id_raw, "failed", "The TV list is too large to send.");
	} else {
		reply_result(w->id_raw, w->found ? "{}" : "{\"note\":\"no such TV\"}");
	}
	sb_free(&s);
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

static void handle_call_reply(struct call *c, const char *msg, size_t len) {
	const char *end = msg + len;
	const char *rend = NULL, *res = j_obj_find(msg, end, "result", &rend);
	int is_err = (res == NULL);
	int kind = c->kind;
	unsigned gen = c->gen;
	char tv_id[TV_ID_MAX];
	snprintf(tv_id, sizeof tv_id, "%s", c->tv_id);
	memset(c, 0, sizeof *c);

	if (kind == K_VAULT_GET) {
		vault_get_inflight = 0;
		if (is_err) { vault_get_retry_at = now_ms() + 2000; return; }
		int found = 0;
		j_obj_bool(res, rend, "found", &found);
		if (found) {
			const char *dv = NULL, *de = NULL;
			char *b64 = NULL;
			dv = j_obj_find(res, rend, "data", &de);
			if (dv && de > dv) {
				size_t blen = (size_t)(de - dv);
				b64 = malloc(blen + 1);
				if (b64 && j_decode_str(dv, de, b64, blen + 1) == 0) {
					size_t cap = blen / 4 * 3 + 8, got = 0;
					unsigned char *raw = malloc(cap + 1);
					if (raw && b64_decode(b64, strlen(b64), raw, cap, &got) == 0) {
						raw[got] = 0;
						tvs_parse((char *)raw);
					}
					if (raw) { secure_zero(raw, cap); free(raw); }
				}
				if (b64) { secure_zero(b64, blen + 1); free(b64); }
			}
		}
		vault_loaded = 1;
		if (save_req_gen) kick_save();
		return;
	}
	if (kind == K_VAULT_SET) {
		save_inflight_gen = 0;
		if (is_err) {
			if (++save_tries < 3) { save_retry_at = now_ms() + 2000; return; }
			save_done(gen, 0);
		} else {
			save_tries = 0;
			save_done(gen, 1);
		}
		if (save_req_gen > gen) kick_save();
		return;
	}
	if (kind == K_ARP && !is_err) {
		int found = 0;
		char mac[32] = "", norm[18] = "";
		j_obj_bool(res, rend, "found", &found);
		if (found && j_obj_str(res, rend, "mac", mac, sizeof mac) == 0 && normalize_mac(mac, norm) == 0 && norm[0]) {
			struct tv *t = tv_by_id(tv_id);
			if (t && !t->mac[0]) {
				snprintf(t->mac, sizeof t->mac, "%s", norm);
				tvs_request_save();
			}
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
		if (kind == K_VAULT_GET) { vault_get_inflight = 0; vault_get_retry_at = now + 2000; }
		if (kind == K_VAULT_SET) { save_inflight_gen = 0; save_done(gen, 0); }
	}
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && now >= waiters[i].deadline) waiter_finish(&waiters[i], 0);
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
				t->dirty = 1;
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
				t->dirty = 1;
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
			t->dirty = 1;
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
			t->dirty = 1;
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
			t->dirty = 1;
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
	struct sbuf s;
	if (dev[0]) {
		struct tv *t = tv_by_id(dev);
		if (!t) { reply_error(id_raw, "invalid", "No such Samsung TV."); return; }
		sb_init(&s, 4096);
		sb_tv(&s, t);
	} else {
		sb_init(&s, FRAME_MAX - 128);
		sb(&s, "{\"version\":\"%s\",\"tvs\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_TVS; i++) {
			if (!tvs[i].used) continue;
			if (!first) sb(&s, ",");
			sb_tv(&s, &tvs[i]);
			first = 0;
		}
		sb(&s, "]}");
	}
	if (s.over || !s.b) reply_error(id_raw, "failed", "The TV list is too large to send.");
	else reply_result(id_raw, s.b);
	sb_free(&s);
}

static void pair_json(struct sbuf *s) {
	struct tv *t = pair.tv_id[0] ? tv_by_id(pair.tv_id) : pair_target();
	sb(s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.tv_id, pair.host);
	sb_str(s, pair.name);
	sb(s, ",\"paired\":%s,\"ipPaired\":%s,\"ipSupported\":%s,\"mac\":\"%s\",\"error\":",
	   (t && t->ws_token[0]) ? "true" : "false",
	   (t && t->ip_token[0]) ? "true" : "false",
	   pair.ip_supported == 1 ? "true" : pair.ip_supported == 0 ? "false" : "null",
	   t && t->mac[0] ? t->mac : pair.mac);
	sb_str(s, pair.error);
	sb(s, "}");
}

static void reply_pair(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 1024);
	pair_json(&s);
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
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
	pair.ip_tried_other = 0;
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
		t->ip.fd = t->rest.fd = t->upnp.fd = t->upnp2.fd = -1;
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
	t->dirty = 1;
	if (host_changed) {
		if (t->c && t->c->fd >= 0) ws_close(t->c, "host changed");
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
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
	   t->id, cfg_revision, t->host, t->mac);
	sb_str(&s, t->name);
	sb(&s, ",\"proto\":\"%s\"},\"configured\":{\"pairing\":%s,\"ipControl\":%s}}",
	   PROTO_NAMES[t->proto],
	   t->ws_token[0] ? "true" : "false", t->ip_token[0] ? "true" : "false");
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_result(id_raw, "{\"note\":\"no such TV\"}"); return; }
	if (t->c) { ws_close(t->c, "forgotten"); free(t->c); }
	if (t->ip.in_use) http_close_req(&t->ip);
	if (t->rest.in_use) http_close_req(&t->rest);
	if (t->upnp.in_use) http_close_req(&t->upnp);
	if (t->upnp2.in_use) http_close_req(&t->upnp2);
	logmsg("forgot TV %s (%s)", t->id, t->name);
	secure_zero(t, sizeof *t);
	t->ip.fd = t->rest.fd = t->upnp.fd = t->upnp2.fd = -1;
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
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "{\"tv\":");
	sb_tv(&s, t);
	sb(&s, "}");
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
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
	vault_load_start();
}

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
	else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(id_raw);
	else if (!strcmp(method, "pair.submit")) on_pair_submit(id_raw, params, pend);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, pend);
	else if (!strcmp(method, "action")) on_action(id_raw, params, pend);
	else if (!strncmp(method, "discover.", 9))
		reply_error(id_raw, "unsupported", "Samsung TVs are added by their IPv4 address.");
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

/* ================================================================== IP/REST/UPnP completion handling */

static void tv_http_done(struct http_req *r, int transport_ok) {
	struct tv *t = r->tv;
	const char *body = NULL;
	size_t blen = 0;
	int parsed = 0;
	if (transport_ok) {
		/* Copy body out before in-place dechunking needs are handled by http_parse. */
		parsed = http_parse(r, &body, &blen) == 0;
	}
	char bodybuf[HTTP_RX_MAX];
	size_t bodylen = 0;
	if (parsed && r->status >= 200 && r->status < 300) {
		bodylen = blen < sizeof bodybuf - 1 ? blen : sizeof bodybuf - 1;
		memcpy(bodybuf, body, bodylen);
		bodybuf[bodylen] = 0;
		parsed = 1;
	} else {
		parsed = 0;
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
				if (vol >= 0 && vol <= 100 && vol != t->volume) { t->volume = vol; t->dirty = 1; }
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
				if (mu != t->muted) { t->muted = mu; t->dirty = 1; }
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
		} else if (transport_ok && r->status >= 400) {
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
				snprintf(t->ip.reply_id, sizeof reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof cmd, "%s", cmd);
				snprintf(t->ip.arg, sizeof arg, "%s", arg);
				if (ip_start(&t->ip, t, method, params[0] ? params : NULL, t->ip_token, 1, other, HTTP_TIMEOUT_MS) == 0) {
					t->ip.stage = 1;
					t->ip.mute_next = mute_next;
					t->ip.is_pair = 0;
					return;
				}
				/* Could not even start: treat as failure below with a fresh req shell. */
				memset(&t->ip, 0, sizeof t->ip);
				t->ip.fd = -1;
				snprintf(t->ip.reply_id, sizeof reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof cmd, "%s", cmd);
				snprintf(t->ip.arg, sizeof arg, "%s", arg);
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
				char vbuf[32] = "";
				int vol = -1, mu = -1;
				if (j_obj_int(res, rend, "volume", &vol) == 0 && vol >= 0 && vol <= 100) {
					if (vol != t->volume) { t->volume = vol; t->dirty = 1; }
				}
				(void)vbuf;
				char mbuf[16] = "";
				if (j_obj_str(res, rend, "mute", mbuf, sizeof mbuf) == 0 && mbuf[0]) {
					mu = !strcmp(mbuf, "muteOn") ? 1 : !strcmp(mbuf, "muteOff") ? 0 : -1;
					if (mu >= 0 && mu != t->muted) { t->muted = mu; t->dirty = 1; }
				}
				char ibuf[24] = "";
				if (j_obj_str(res, rend, "inputSource", ibuf, sizeof ibuf) == 0 && ibuf[0]) {
					if (strcmp(ibuf, t->active_input)) {
						snprintf(t->active_input, sizeof t->active_input, "%s", ibuf);
						t->dirty = 1;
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
				snprintf(t->ip.reply_id, sizeof reply_id, "%s", reply_id);
				snprintf(t->ip.cmd, sizeof cmd, "%s", "mute");
				snprintf(t->ip.arg, sizeof arg, "%s", target);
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
					snprintf(fr.reply_id, sizeof reply_id, "%s", reply_id);
					snprintf(fr.cmd, sizeof cmd, "%s", "mute");
					snprintf(fr.arg, sizeof arg, "%s", "KEY_MUTE");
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
						t->dirty = 1;
					}
				} else if (!strcasecmp(cmd, "poweron")) {
					t->ip_power = PWR_ON;
					t->ip_power_at = now_ms();
					t->waking_until = 0;
					t->dirty = 1;
				} else if (!strncasecmp(cmd, "input", 5)) {
					char ib[24] = "";
					if (j_obj_str(res, rend, "inputSource", ib, sizeof ib) == 0 && ib[0])
						snprintf(t->active_input, sizeof t->active_input, "%s", ib);
					else if (arg[0])
						snprintf(t->active_input, sizeof t->active_input, "%s", arg);
					t->dirty = 1;
				} else if (!strcasecmp(cmd, "mute")) {
					char mb[16] = "";
					if (j_obj_str(res, rend, "mute", mb, sizeof mb) == 0 && mb[0])
						t->muted = !strcmp(mb, "muteOn");
					t->dirty = 1;
				}
			}
			if (reply_id[0]) reply_sent(reply_id);
			break;
		}
		/* Failure paths. */
		if (!strcasecmp(cmd, "mute") && mute_next == 0 && oc == IPO_OK) {
			/* unreachable (handled above) */
		}
		{
			struct http_req fr;
			memset(&fr, 0, sizeof fr);
			snprintf(fr.reply_id, sizeof reply_id, "%s", reply_id);
			snprintf(fr.cmd, sizeof cmd, "%s", cmd);
			snprintf(fr.arg, sizeof arg, "%s", arg);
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
static void pair_http_complete(int transport_ok) {
	int stage = pair.stage;
	int tried_stage = pair.http.stage;
	int first_port = pair.ip_port;
	const char *body = NULL;
	size_t blen = 0;
	int have = 0;
	char bodybuf[HTTP_RX_MAX];
	size_t bl = 0;
	if (transport_ok && http_parse(&pair.http, &body, &blen) == 0 &&
	    pair.http.status >= 200 && pair.http.status < 300) {
		have = 1;
		bl = blen < sizeof bodybuf - 1 ? blen : sizeof bodybuf - 1;
		memcpy(bodybuf, body, bl);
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

/* ================================================================== state.changed events */

static const char *power_of(const struct tv *t) {
	return power_name(tv_power(t));
}

static void emit_states(long long now) {
	if (!ready_sent || minor_ver < 1) return;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		if (now - t->last_event < EVENT_MIN_MS) continue;
		char buf[768];
		struct sbuf s = { buf, 0, sizeof buf, 0 };
		int pwr = tv_power(t);
		int connected = t->ws_connected && pwr != PWR_STANDBY;
		sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		       "\"on\":%s,\"mute\":%s,\"muted\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\"",
		   t->id, t->ws_connected ? "true" : "false", t->ws_connected ? "true" : pwr != PWR_UNKNOWN ? "true" : "false",
		   connected ? "true" : "false", t->muted > 0 ? "true" : "false", t->muted > 0 ? "true" : "false",
		   t->ws_token[0] ? "true" : "false", connected ? "true" : "false", power_of(t));
		if (t->volume >= 0) sb(&s, ",\"volume\":%d", t->volume);
		sb(&s, ",\"keysSent\":%lu,\"connects\":%lu,\"host\":\"%s\",\"proto\":\"%s\"", t->cmds, t->connects,
		   t->host, PROTO_NAMES[t->proto]);
		if (t->mac[0]) sb(&s, ",\"mac\":\"%s\"", t->mac);
		if (t->active_input[0]) { sb(&s, ",\"input\":"); sb_str(&s, t->active_input); }
		sb(&s, ",\"name\":");
		sb_str(&s, t->name);
		sb(&s, ",\"error\":");
		sb_str(&s, !t->ws_connected ? t->last_err : "");
		sb(&s, "}}");
		if (s.over) continue;
		if (!t->dirty && now - t->last_event < EVENT_BEAT_MS && !strcmp(buf, t->last_snap)) continue;
		if (ipc_queue(buf, s.n) == 0) {
			t->last_event = now;
			t->dirty = 0;
			snprintf(t->last_snap, sizeof t->last_snap, "%s", buf);
		}
	}
}

/* ================================================================== main loop */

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
	signal(SIGPIPE, SIG_IGN);
	fcntl(IPC_FD, F_SETFL, fcntl(IPC_FD, F_GETFL, 0) | O_NONBLOCK);
	rng_init();
	for (int i = 0; i < MAX_TVS; i++) {
		tvs[i].ip.fd = tvs[i].rest.fd = tvs[i].upnp.fd = tvs[i].upnp2.fd = -1;
		tvs[i].volume = -1;
		tvs[i].muted = -1;
	}
	pair.http.fd = -1;
	pair.c = NULL;
	pair.state = PST_IDLE;
	pair.stage = PAIR_S_DONE;
	pair.started = 0;
	pair.ip_supported = -1;
	long long stop_at = 0;

	while (ipc_alive) {
		long long now = now_ms();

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
					ws_send_frame(t->c, 0x9, "ping", 4);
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
			if (t->ip.in_use && now >= t->ip.deadline) {
				/* http_pump reports timeout on next poll; force completion here. */
				t->ip.failed = 1;
			}
		}

		/* Pairing timeouts. */
		if (pair.stage == PAIR_S_REST && now - pair.started >= REST_TIMEOUT_MS + 2000) {
			http_close_req(&pair.http);
			pair_after_rest();
		} else if (pair.stage == PAIR_S_IP && pair.state == PST_PROMPT_IP) {
			if (now - pair.started >= IP_PAIR_TIMEOUT_MS && pair.http.in_use) {
				/* Let http_pump time it out (same deadline). */
			}
		} else if (pair.stage == PAIR_S_WS && !pair.saving) {
			long long limit = PAIR_PROMPT_TIMEOUT_MS;
			if (now - pair.started >= limit) {
				if (pair.c && pair.c->use_tls && !pair.c->ws_up && !pair.tried_fallback) {
					/* Never got a socket up on the secure port: try plain. */
					pair.tried_fallback = 1;
					pair_begin_ws(0);
				} else {
					pair_fail(PST_FAILED, "Timed out waiting for Allow on the TV.");
				}
			}
		}

		vault_load_start();
		if (health_wait_id[0] && (vault_loaded || now >= health_wait_until)) {
			reply_result(health_wait_id, vault_loaded ? "{\"ready\":true}" : "{\"ready\":false}");
			if (vault_loaded) ready_sent = 1;
			health_wait_id[0] = 0;
		}
		if (save_req_gen && !save_inflight_gen) kick_save();
		calls_expire(now);
		emit_states(now);
		ipc_flush();
		if (stopping) {
			if (!stop_at) stop_at = now + 100;
			if (out_off == out_n || now >= stop_at) break;
		}

		struct pollfd pfds[3 + MAX_TVS * 5];
		int idx_pair = -1, idx_pair_http = -1;
		int idx_tv[MAX_TVS], idx_ip[MAX_TVS], idx_rest[MAX_TVS], idx_upnp[MAX_TVS], idx_upnp2[MAX_TVS];
		int nfds = 0;

		pfds[nfds].fd = IPC_FD;
		pfds[nfds].events = POLLIN | (out_off < out_n ? POLLOUT : 0);
		nfds++;

		if (pair.c && pair.c->fd >= 0) {
			idx_pair = nfds;
			pfds[nfds].fd = pair.c->fd;
			pfds[nfds].events = ws_events(pair.c);
			nfds++;
		}
		if (pair.http.in_use && pair.http.fd >= 0) {
			idx_pair_http = nfds;
			pfds[nfds].fd = pair.http.fd;
			pfds[nfds].events = http_events(&pair.http);
			nfds++;
		}
		for (int i = 0; i < MAX_TVS; i++) {
			idx_tv[i] = idx_ip[i] = idx_rest[i] = idx_upnp[i] = idx_upnp2[i] = -1;
			struct tv *t = &tvs[i];
			if (!t->used) continue;
			if (t->c && t->c->fd >= 0) {
				idx_tv[i] = nfds;
				pfds[nfds].fd = t->c->fd;
				pfds[nfds].events = ws_events(t->c);
				nfds++;
			}
			if (t->ip.in_use && t->ip.fd >= 0) {
				idx_ip[i] = nfds;
				pfds[nfds].fd = t->ip.fd;
				pfds[nfds].events = http_events(&t->ip);
				nfds++;
			}
			if (t->rest.in_use && t->rest.fd >= 0) {
				idx_rest[i] = nfds;
				pfds[nfds].fd = t->rest.fd;
				pfds[nfds].events = http_events(&t->rest);
				nfds++;
			}
			if (t->upnp.in_use && t->upnp.fd >= 0) {
				idx_upnp[i] = nfds;
				pfds[nfds].fd = t->upnp.fd;
				pfds[nfds].events = http_events(&t->upnp);
				nfds++;
			}
			if (t->upnp2.in_use && t->upnp2.fd >= 0) {
				idx_upnp2[i] = nfds;
				pfds[nfds].fd = t->upnp2.fd;
				pfds[nfds].events = http_events(&t->upnp2);
				nfds++;
			}
		}

		int pr = poll(pfds, (nfds_t)nfds, 100);
		if (pr < 0) {
			if (errno == EINTR) continue;
			break;
		}

		if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (!ipc_read()) break;
		}

		if (idx_pair >= 0 && pfds[idx_pair].revents) {
			if (ws_pump(pair.c, pair_ws_up, pair_ws_text, NULL) < 0 && pair.stage == PAIR_S_WS && !pair.saving) {
				if (pair.c->use_tls && !pair.tried_fallback) {
					pair.tried_fallback = 1;
					pair_begin_ws(0);
				} else {
					char why[192];
					snprintf(why, sizeof why,
					         "Could not reach the TV at %s (%s). Is it powered on and on the LAN?",
					         pair.host, pair.c->error[0] ? pair.c->error : "connection closed");
					pair_fail(PST_FAILED, why);
				}
			}
		}

		if (pair.http.in_use && pair.http.fd >= 0 &&
		    (idx_pair_http >= 0 && pfds[idx_pair_http].revents)) {
			int r = http_pump(&pair.http);
			if (r != 0) pair_http_complete(r > 0);
		} else if (pair.http.in_use && pair.http.failed) {
			pair_http_complete(0);
		}

		for (int i = 0; i < MAX_TVS; i++) {
			struct tv *t = &tvs[i];
			if (!t->used) continue;
			if (t->c && t->c->fd >= 0 && (idx_tv[i] < 0 || pfds[idx_tv[i]].revents || t->c->txn)) {
				if (ws_pump(t->c, tv_ws_up, tv_ws_text, t) < 0) {
					tv_lost(t, t->c->error[0] ? t->c->error : "connection closed");
				}
			}
			if (t->ip.in_use && t->ip.fd >= 0 && (idx_ip[i] < 0 || pfds[idx_ip[i]].revents || t->ip.txoff < t->ip.txn)) {
				int r = http_pump(&t->ip);
				if (r != 0) tv_http_done(&t->ip, r > 0);
			} else if (t->ip.in_use && t->ip.failed) {
				tv_http_done(&t->ip, 0);
			}
			if (t->rest.in_use && t->rest.fd >= 0 && (idx_rest[i] < 0 || pfds[idx_rest[i]].revents)) {
				int r = http_pump(&t->rest);
				if (r != 0) tv_http_done(&t->rest, r > 0);
			} else if (t->rest.in_use && t->rest.failed) {
				tv_http_done(&t->rest, 0);
			}
			if (t->upnp.in_use && t->upnp.fd >= 0 && pfds[idx_upnp[i]].revents) {
				int r = http_pump(&t->upnp);
				if (r != 0) tv_http_done(&t->upnp, r > 0);
			} else if (t->upnp.in_use && t->upnp.failed) {
				tv_http_done(&t->upnp, 0);
			}
			if (t->upnp2.in_use && t->upnp2.fd >= 0 && pfds[idx_upnp2[i]].revents) {
				int r = http_pump(&t->upnp2);
				if (r != 0) tv_http_done(&t->upnp2, r > 0);
			} else if (t->upnp2.in_use && t->upnp2.failed) {
				tv_http_done(&t->upnp2, 0);
			}
		}
	}
	ipc_flush();
	return 0;
}
