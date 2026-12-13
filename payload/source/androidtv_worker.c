/*
 * androidtv_worker — Android TV / Google TV network control for Melodious, as a
 * device-plugin worker (docs/PLUGINS.md, package com.melodious.androidtv).
 *
 * Copyright (c) 2026 Josh Lukens. MIT License (see LICENSE, section 2 terms; this file is
 * contributed under the MIT License).
 *
 * Android and Google TVs take keys only over the Android TV Remote protocol v2: TLS with
 * a paired client certificate, varint-length-delimited protobuf, one long-lived connection
 * with pings. This worker keeps that connection for every paired TV and turns the hub's
 * requests into keys. It also pairs new TVs (the "polo" protocol on port 6467), finds them
 * with mDNS and wakes them with Wake-on-LAN.
 *
 * Worker contract (this is NOT a daemon any more):
 *   - The hub starts one copy as an unprivileged user inside an empty chroot (no /proc, no
 *     /dev, no /data, RLIMIT_NPROC 1, RLIMIT_FSIZE 0) and talks to it over the inherited
 *     AF_UNIX socket on fd 3: 4-byte big-endian length + JSON.
 *   - The old HTTP listener on 127.0.0.1:8095 is gone. The engine's legacy
 *     {"device","command"} POSTs are answered by plugin-service's compatibility ingress and
 *     arrive here as `send`; the web app's /api/androidtv/... routes arrive as `discover.*`,
 *     `pair.*`, `settings.*`, `unpair`, `action` and `state.get`.
 *   - Every file the daemon kept in /data/codex/androidtv lives in the hub's plugin vault
 *     and is read and written only through the brokered vault.get / vault.set calls:
 *       client.key.der  client.crt.der   the hub's own identity (RSA-2048, made on first use)
 *       tvs.tsv                          one paired TV per line: id host mac btaddr name
 *       tv-<id>.crt.der                  each TV's certificate; its public key is pinned
 *       inputs-<id>.tsv                  how the TV switches inputs (see INPUT PROFILES)
 *     The worker never opens a file.
 *   - Wake-on-LAN and ARP are brokered (system.wol, system.arp): a worker without privileges
 *     cannot bind a socket to an interface or read /proc/net/arp.
 *   - The chroot has no /dev/urandom, so the hub's `hello` entropy seeds the worker's PRNG
 *     and every TLS context (BearSSL would otherwise fail with BR_ERR_NO_RANDOM).
 *   - RLIMIT_NPROC is 1 and the hub's reply deadline is 450 ms, so the RSA-2048 identity is
 *     made in small resumable steps (see KEYGEN) instead of one 25-second call.
 *
 * TLS is BearSSL (third_party/bearssl-0.6). See docs/ANDROID_TV.md.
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
#include "inner.h"

#define VERSION "1.2.0"
#define MAX_TVS 8
/* A TV id is TV_ID_PREFIX plus 8 hex digits of SHA-256 over its certificate. */
#define TV_ID_PREFIX "androidtv"
#define TV_ID_MAX 24
#define REMOTE_PORT 6466
#define PAIR_PORT 6467

/* ================================================================== options, log */

/* The supervisor starts the worker with no arguments. These exist so an offline test can
 * point it at a fake TV on other ports (the same flags the old daemon had); nothing is
 * stored with them, so a restart goes back to these. */
static int opt_remote_port = REMOTE_PORT;
static int opt_pair_port = PAIR_PORT;
static const char *opt_client_name = "Melodious (Harmony Hub)";
static int opt_verbose = 0;

/* The worker's stderr is /dev/null under the supervisor, so this only shows in offline
 * tests that run it by hand. Never pass a key or a certificate to it. */
static void logmsg(const char *fmt, ...) {
	if (!opt_verbose) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("androidtv_worker: ", stderr);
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

/* ================================================================== base64 (the vault's envelope) */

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

/* RFC 4648 decode of the vault's base64 envelope. 0 on success. */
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

/* Find a direct key inside a JSON object slice [obj, end). Returns value start or NULL. */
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

/* Seeded from the hub's `hello` entropy: the jail has no /dev/urandom. Until hello
 * arrives (or if a minor-0 hub sends none) the clock and PID are mixed in so the
 * generator is never empty. */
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

/* ================================================================== forward declarations */

struct tv;
static int valid_ipv4(const char *s) {
	struct in_addr a;
	return inet_pton(AF_INET, s, &a) == 1;
}
static void inputs_key(const struct tv *t, char *out, size_t cap);
static unsigned vault_write(const char *key, const void *data, size_t len);
static unsigned vault_delete(const char *key);
static unsigned vault_save_tvs(void);
static int keygen_busy(void);
static int vault_loaded;

/* ================================================================== protobuf */

struct pbuf { unsigned char b[640]; size_t n; };

static void pb_varint(struct pbuf *p, uint64_t v) {
	while (v >= 0x80 && p->n < sizeof p->b) { p->b[p->n++] = (unsigned char)(v | 0x80); v >>= 7; }
	if (p->n < sizeof p->b) p->b[p->n++] = (unsigned char)v;
}
static void pb_tag(struct pbuf *p, unsigned field, unsigned wt) { pb_varint(p, ((uint64_t)field << 3) | wt); }
static void pb_uint(struct pbuf *p, unsigned field, uint64_t v) { pb_tag(p, field, 0); pb_varint(p, v); }
static void pb_bytes(struct pbuf *p, unsigned field, const void *d, size_t len) {
	pb_tag(p, field, 2);
	pb_varint(p, len);
	if (p->n + len <= sizeof p->b) { memcpy(p->b + p->n, d, len); p->n += len; }
}
static void pb_str(struct pbuf *p, unsigned field, const char *s) { pb_bytes(p, field, s, strlen(s)); }
static void pb_sub(struct pbuf *p, unsigned field, const struct pbuf *sub) { pb_bytes(p, field, sub->b, sub->n); }

struct pfield { unsigned num, wt; uint64_t v; const unsigned char *d; size_t len; };

static int pb_read_varint(const unsigned char **pp, const unsigned char *end, uint64_t *out) {
	uint64_t v = 0;
	int shift = 0;
	while (*pp < end && shift < 64) {
		unsigned char c = *(*pp)++;
		v |= (uint64_t)(c & 0x7f) << shift;
		if (!(c & 0x80)) { *out = v; return 0; }
		shift += 7;
	}
	return -1;
}

static int pb_next(const unsigned char **pp, const unsigned char *end, struct pfield *f) {
	if (*pp >= end) return 0;
	uint64_t key;
	if (pb_read_varint(pp, end, &key)) return -1;
	f->num = (unsigned)(key >> 3);
	f->wt = (unsigned)(key & 7);
	f->v = 0; f->d = NULL; f->len = 0;
	switch (f->wt) {
	case 0: if (pb_read_varint(pp, end, &f->v)) return -1; break;
	case 1: if (end - *pp < 8) return -1; *pp += 8; break;
	case 5: if (end - *pp < 4) return -1; *pp += 4; break;
	case 2: {
		uint64_t l;
		if (pb_read_varint(pp, end, &l) || (uint64_t)(end - *pp) < l) return -1;
		f->d = *pp; f->len = (size_t)l; *pp += l; break;
	}
	default: return -1;
	}
	return 1;
}

static uint64_t pb_get_uint(const unsigned char *d, size_t len, unsigned field) {
	const unsigned char *p = d, *end = d + len;
	struct pfield f;
	while (pb_next(&p, end, &f) == 1)
		if (f.num == field && f.wt == 0) return f.v;
	return 0;
}

/* A length-delimited field as a printable string (anything else becomes '?'). */
static void pb_get_str(const unsigned char *d, size_t len, unsigned field, char *out, size_t outlen) {
	const unsigned char *p = d, *end = d + len;
	struct pfield f;
	out[0] = 0;
	while (pb_next(&p, end, &f) == 1) {
		if (f.num != field || f.wt != 2) continue;
		size_t n = f.len < outlen - 1 ? f.len : outlen - 1;
		for (size_t i = 0; i < n; i++) out[i] = f.d[i] >= 0x20 && f.d[i] < 0x7f && f.d[i] != '"' && f.d[i] != '\\' ? (char)f.d[i] : '?';
		out[n] = 0;
		return;
	}
}

/* ================================================================== identity */

static struct {
	int ready;
	unsigned char *key, *crt;       /* the vault records; the decoders point into them */
	size_t keylen, crtlen;
	int have_key, have_crt;
	br_x509_certificate chain[1];
	br_skey_decoder_context skey;   /* the private key points into this */
	const br_rsa_private_key *sk;
	unsigned char n[512], e[8];      /* client public key, for the pairing secret */
	size_t nlen, elen;
} ident;

/* --- DER builder ---------------------------------------------------- */

struct der { unsigned char *b; size_t n, cap; };

static void der_raw(struct der *d, const void *p, size_t len) {
	if (d->n + len > d->cap) {
		size_t cap = d->cap ? d->cap : 1024;
		while (cap < d->n + len) cap *= 2;
		unsigned char *nb = realloc(d->b, cap);
		if (!nb) return;
		d->b = nb;
		d->cap = cap;
	}
	memcpy(d->b + d->n, p, len);
	d->n += len;
}

static void der_tlv(struct der *d, unsigned char tag, const void *content, size_t len) {
	unsigned char hdr[6];
	size_t h = 0;
	hdr[h++] = tag;
	if (len < 0x80) hdr[h++] = (unsigned char)len;
	else if (len < 0x100) { hdr[h++] = 0x81; hdr[h++] = (unsigned char)len; }
	else if (len < 0x10000) { hdr[h++] = 0x82; hdr[h++] = (unsigned char)(len >> 8); hdr[h++] = (unsigned char)len; }
	else { hdr[h++] = 0x83; hdr[h++] = (unsigned char)(len >> 16); hdr[h++] = (unsigned char)(len >> 8); hdr[h++] = (unsigned char)len; }
	der_raw(d, hdr, h);
	der_raw(d, content, len);
}

static void der_wrap(struct der *d, unsigned char tag, struct der *inner) {
	der_tlv(d, tag, inner->b, inner->n);
	free(inner->b);
	memset(inner, 0, sizeof *inner);
}

static void der_uint(struct der *d, const unsigned char *v, size_t len) {
	while (len > 1 && v[0] == 0) { v++; len--; }
	unsigned char tmp[520];
	size_t n = 0;
	if (v[0] & 0x80) tmp[n++] = 0;
	memcpy(tmp + n, v, len);
	der_tlv(d, 0x02, tmp, n + len);
}

static void der_small(struct der *d, unsigned v) {
	unsigned char b[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v };
	der_uint(d, b, 4);
}

static const unsigned char OID_RSA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01 };
static const unsigned char OID_SHA256_RSA[] = { 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b };
static const unsigned char OID_CN[] = { 0x55, 0x04, 0x03 };
static const unsigned char OID_BASIC[] = { 0x55, 0x1d, 0x13 };
static const unsigned char OID_SAN[] = { 0x55, 0x1d, 0x11 };

static void der_algid(struct der *d, const unsigned char *oid, size_t len) {
	struct der in = {0};
	der_tlv(&in, 0x06, oid, len);
	der_tlv(&in, 0x05, NULL, 0);
	der_wrap(d, 0x30, &in);
}

static void der_name(struct der *d, const char *cn) {
	struct der attr = {0}, set = {0}, seq = {0};
	der_tlv(&attr, 0x06, OID_CN, sizeof OID_CN);
	der_tlv(&attr, 0x0c, cn, strlen(cn));
	der_wrap(&set, 0x30, &attr);
	der_wrap(&seq, 0x31, &set);
	der_wrap(d, 0x30, &seq);
}

/* Both records are in hand: decode them. 0 when they are usable. */
static int identity_load(void) {
	if (ident.ready) return 0;
	if (!ident.have_key || !ident.have_crt) return -1;
	br_skey_decoder_init(&ident.skey);
	br_skey_decoder_push(&ident.skey, ident.key, ident.keylen);
	if (br_skey_decoder_last_error(&ident.skey) || br_skey_decoder_key_type(&ident.skey) != BR_KEYTYPE_RSA) {
		logmsg("client.key.der is not an RSA key");
		return -1;
	}
	ident.sk = br_skey_decoder_get_rsa(&ident.skey);
	br_x509_decoder_context dc;
	br_x509_decoder_init(&dc, NULL, NULL);
	br_x509_decoder_push(&dc, ident.crt, ident.crtlen);
	const br_x509_pkey *pk = br_x509_decoder_get_pkey(&dc);
	if (!pk || pk->key_type != BR_KEYTYPE_RSA || pk->key.rsa.nlen > sizeof ident.n || pk->key.rsa.elen > sizeof ident.e) {
		logmsg("client.crt.der is not an RSA certificate");
		return -1;
	}
	memcpy(ident.n, pk->key.rsa.n, pk->key.rsa.nlen);
	ident.nlen = pk->key.rsa.nlen;
	memcpy(ident.e, pk->key.rsa.e, pk->key.rsa.elen);
	ident.elen = pk->key.rsa.elen;
	ident.chain[0].data = ident.crt;
	ident.chain[0].data_len = ident.crtlen;
	ident.ready = 1;
	logmsg("hub identity loaded");
	return 0;
}

/* ================================================================== KEYGEN
 *
 * The hub's own RSA-2048 key and self-signed certificate, made in steps the event
 * loop can interleave: the supervisor kills a worker that misses a 450 ms reply, and
 * the jail forbids a second process (RLIMIT_NPROC 1) and every file write. The
 * arithmetic is BearSSL's own i31 code (src/rsa/rsa_i31_keygen_inner.c, MIT), split
 * so that one candidate's trial division, or one Miller-Rabin round, is one step.
 * The certificate is the androidtvremote2 shape: CN, basicConstraints CA, a DNS SAN. */

enum { KG_IDLE = 0, KG_P, KG_Q, KG_TAIL, KG_DONE };

#define KG_SIZE 2048
#define KG_PUBEXP 65537
/* The temporaries BearSSL's keygen wants: 7 integers of a factor's size. */
#define KG_TEMPS 512
#define KG_WORDS (2 * 40 + KG_TEMPS)

static struct {
	int state;
	int rounds;                 /* Miller-Rabin rounds still owed to this candidate */
	int have;                   /* the current candidate passed trial division */
	uint32_t esize_p, esize_q;
	size_t plen, qlen, tlen;
	uint32_t *p, *q, *t;
	union {
		uint32_t t32[KG_WORDS];
		uint64_t t64[KG_WORDS / 2];   /* for 64-bit alignment */
	} tmp;
	br_rsa_private_key sk;
	br_rsa_public_key pk;
	unsigned char kpriv[BR_RSA_KBUF_PRIV_SIZE(KG_SIZE)];
	unsigned char kpub[BR_RSA_KBUF_PUB_SIZE(KG_SIZE)];
	unsigned char key_der[1600], crt_der[1600];
	size_t key_der_len, crt_der_len;
	long long started;
} kg;

/* A vault record for one half of the identity arrived (the buffers stay for life). */
static void identity_record(const char *key, unsigned char *data, size_t len) {
	if (!strcmp(key, "client.key.der")) {
		free(ident.key);
		ident.key = data; ident.keylen = len; ident.have_key = 1;
	} else if (!strcmp(key, "client.crt.der")) {
		free(ident.crt);
		ident.crt = data; ident.crtlen = len; ident.have_crt = 1;
	} else {
		free(data);
		return;
	}
	identity_load();
}

/* The big-endian product of every prime from 13 to 1481 (BearSSL's table). */
static const unsigned char KG_SMALL_PRIMES[] = {
	0x2E, 0xAB, 0x92, 0xD1, 0x8B, 0x12, 0x47, 0x31, 0x54, 0x0A,
	0x99, 0x5D, 0x25, 0x5E, 0xE2, 0x14, 0x96, 0x29, 0x1E, 0xB7,
	0x78, 0x70, 0xCC, 0x1F, 0xA5, 0xAB, 0x8D, 0x72, 0x11, 0x37,
	0xFB, 0xD8, 0x1E, 0x3F, 0x5B, 0x34, 0x30, 0x17, 0x8B, 0xE5,
	0x26, 0x28, 0x23, 0xA1, 0x8A, 0xA4, 0x29, 0xEA, 0xFD, 0x9E,
	0x39, 0x60, 0x8A, 0xF3, 0xB5, 0xA6, 0xEB, 0x3F, 0x02, 0xB6,
	0x16, 0xC3, 0x96, 0x9D, 0x38, 0xB0, 0x7D, 0x82, 0x87, 0x0C,
	0xF7, 0xBE, 0x24, 0xE5, 0x5F, 0x41, 0x04, 0x79, 0x76, 0x40,
	0xE7, 0x00, 0x22, 0x7E, 0xB5, 0x85, 0x7F, 0x8D, 0x01, 0x50,
	0xE9, 0xD3, 0x29, 0x42, 0x08, 0xB3, 0x51, 0x40, 0x7B, 0xD7,
	0x8D, 0xCC, 0x10, 0x01, 0x64, 0x59, 0x28, 0xB6, 0x53, 0xF3,
	0x50, 0x4E, 0xB1, 0xF2, 0x58, 0xCD, 0x6E, 0xF5, 0x56, 0x3E,
	0x66, 0x2F, 0xD7, 0x07, 0x7F, 0x52, 0x4C, 0x13, 0x24, 0xDC,
	0x8E, 0x8D, 0xCC, 0xED, 0x77, 0xC4, 0x21, 0xD2, 0xFD, 0x08,
	0xEA, 0xD7, 0xC0, 0x5C, 0x13, 0x82, 0x81, 0x31, 0x2F, 0x2B,
	0x08, 0xE4, 0x80, 0x04, 0x7A, 0x0C, 0x8A, 0x3C, 0xDC, 0x22,
	0xE4, 0x5A, 0x7A, 0xB0, 0x12, 0x5E, 0x4A, 0x76, 0x94, 0x77,
	0xC2, 0x0E, 0x92, 0xBA, 0x8A, 0xA0, 0x1F, 0x14, 0x51, 0x1E,
	0x66, 0x6C, 0x38, 0x03, 0x6C, 0xC7, 0x4A, 0x4B, 0x70, 0x80,
	0xAF, 0xCA, 0x84, 0x51, 0xD8, 0xD2, 0x26, 0x49, 0xF5, 0xA8,
	0x5E, 0x35, 0x4B, 0xAC, 0xCE, 0x29, 0x92, 0x33, 0xB7, 0xA2,
	0x69, 0x7D, 0x0C, 0xE0, 0x9C, 0xDB, 0x04, 0xD6, 0xB4, 0xBC,
	0x39, 0xD7, 0x7F, 0x9E, 0x9D, 0x78, 0x38, 0x7F, 0x51, 0x54,
	0x50, 0x8B, 0x9E, 0x9C, 0x03, 0x6C, 0xF5, 0x9D, 0x2C, 0x74,
	0x57, 0xF0, 0x27, 0x2A, 0xC3, 0x47, 0xCA, 0xB9, 0xD7, 0x5C,
	0xFF, 0xC2, 0xAC, 0x65, 0x4E, 0xBD
};

/* A random integer of the encoded size. The header word is untouched. */
static void kg_mkrand(uint32_t *x, uint32_t esize) {
	size_t len = (esize + 31) >> 5;
	random_bytes((unsigned char *)(x + 1), len * sizeof(uint32_t));
	for (size_t u = 1; u < len; u++) x[u] &= 0x7FFFFFFF;
	unsigned m = esize & 31;
	if (m == 0) x[len] &= 0x7FFFFFFF;
	else x[len] &= 0x7FFFFFFF >> (31 - m);
}

/* One candidate: random bits, the cheap residues, then the small-prime product.
 * 0 when it is not worth a Miller-Rabin round. */
static int kg_candidate(uint32_t *x, uint32_t esize, uint32_t *t) {
	size_t len = (esize + 31) >> 5;
	x[0] = esize;
	kg_mkrand(x, esize);
	if ((esize & 31) == 0) x[len] |= 0x60000000;
	else if ((esize & 31) == 1) { x[len] |= 0x00000001; x[len - 1] |= 0x40000000; }
	else x[len] |= 0x00000003 << ((esize & 31) - 2);
	x[1] |= 0x00000003;

	uint32_t m3 = 0, m5 = 0, m7 = 0, m11 = 0;
	int s7 = 0, s11 = 0;
	for (size_t u = 0; u < len; u++) {
		uint32_t w = x[1 + u];
		uint32_t w3 = (w & 0xFFFF) + (w >> 16);
		uint32_t w5 = (w & 0xFFFF) + (w >> 16);
		uint32_t w7 = (w & 0x7FFF) + (w >> 15);
		uint32_t w11 = (w & 0xFFFFF) + (w >> 20);
		m3 += w3 << (u & 1);
		m3 = (m3 & 0xFF) + (m3 >> 8);
		m5 += w5 << ((4 - u) & 3);
		m5 = (m5 & 0xFFF) + (m5 >> 12);
		m7 += w7 << s7;
		m7 = (m7 & 0x1FF) + (m7 >> 9);
		if (++s7 == 3) s7 = 0;
		m11 += w11 << s11;
		if (++s11 == 10) s11 = 0;
		m11 = (m11 & 0x3FF) + (m11 >> 10);
	}
	m3 = (m3 & 0x3F) + (m3 >> 6);
	m3 = (m3 & 0x0F) + (m3 >> 4);
	m3 = ((m3 * 43) >> 5) & 3;
	m5 = (m5 & 0xFF) + (m5 >> 8);
	m5 = (m5 & 0x0F) + (m5 >> 4);
	m5 -= 20 & -GT(m5, 19);
	m5 -= 10 & -GT(m5, 9);
	m5 -= 5 & -GT(m5, 4);
	m7 = (m7 & 0x3F) + (m7 >> 6);
	m7 = (m7 & 0x07) + (m7 >> 3);
	m7 = ((m7 * 147) >> 7) & 7;
	m11 = (m11 & 0x3FF) + (m11 >> 10);
	m11 = (m11 & 0x3FF) + (m11 >> 10);
	m11 = (m11 & 0x1F) + 33 - (m11 >> 5);
	m11 -= 44 & -GT(m11, 43);
	m11 -= 22 & -GT(m11, 21);
	m11 -= 11 & -GT(m11, 10);
	if (m3 == 0 || m5 == 0 || m7 == 0 || m11 == 0) return 0;
	/* The public exponent must stay invertible modulo p-1. */
	if ((KG_PUBEXP == 3 && m3 == 1) || (KG_PUBEXP == 5 && m5 == 5) ||
	    (KG_PUBEXP == 7 && m5 == 7) || (KG_PUBEXP == 11 && m5 == 11)) return 0;

	/* The product of the small primes, reduced modulo x: a common factor shows up
	 * as a value that is not invertible. */
	uint32_t *y = t;
	uint32_t *tt = t + 1 + ((x[0] + 31) >> 5);
	br_i31_decode_reduce(y, KG_SMALL_PRIMES, sizeof KG_SMALL_PRIMES, x);
	return br_i31_moddiv(y, y, x, br_i31_ninv31(x[1]), tt);
}

/* One Miller-Rabin round on x (which is 3 mod 4). 1 when it passes. */
static int kg_mr_round(uint32_t *x, uint32_t *t, size_t tlen) {
	unsigned char *xm1d2 = (unsigned char *)t;
	size_t xm1d2_len = ((x[0] - (x[0] >> 5)) + 7) >> 3;
	br_i31_encode(xm1d2, xm1d2_len, x);
	unsigned cc = 0;
	for (size_t u = 0; u < xm1d2_len; u++) {
		unsigned w = xm1d2[u];
		xm1d2[u] = (unsigned char)((w >> 1) | cc);
		cc = w << 7;
	}
	size_t xm1d2_len_u32 = (xm1d2_len + 3) >> 2;
	t += xm1d2_len_u32;
	tlen -= xm1d2_len_u32;

	size_t xlen = (x[0] + 31) >> 5;
	uint32_t asize = x[0] - 1 - EQ0(x[0] & 31);
	uint32_t x0i = br_i31_ninv31(x[1]);
	uint32_t *a = t;
	a[0] = x[0];
	a[xlen] = 0;
	kg_mkrand(a, asize);

	uint32_t *t2 = t + 1 + xlen;
	size_t t2len = tlen - 1 - xlen;
	if ((t2len & 1) != 0) { t2++; t2len--; }
	if (!br_i31_modpow_opt(a, xm1d2, xm1d2_len, x, x0i, t2, t2len)) return 0;

	uint32_t eq1 = a[1] ^ 1, eqm1 = a[1] ^ (x[1] - 1);
	for (size_t u = 2; u <= xlen; u++) {
		eq1 |= a[u];
		eqm1 |= a[u] ^ x[u];
	}
	return (EQ0(eq1) | EQ0(eqm1)) != 0;
}

/* d = 1/e mod 2m, for an odd m and an odd e. 0 when e is not invertible. */
static uint32_t kg_invert_pubexp(uint32_t *d, const uint32_t *m, uint32_t e, uint32_t *t) {
	uint32_t *f = t;
	t += 1 + ((m[0] + 31) >> 5);
	br_i31_zero(d, m[0]);
	d[1] = 1;
	br_i31_zero(f, m[0]);
	f[1] = e & 0x7FFFFFFF;
	f[2] = e >> 31;
	uint32_t r = br_i31_moddiv(d, f, m, br_i31_ninv31(m[1]), t);
	br_i31_add(d, m, (uint32_t)(1 - (d[1] & 1)));
	return r;
}

static void kg_bufswap(void *b1, void *b2, size_t len) {
	unsigned char *a = b1, *b = b2;
	for (size_t u = 0; u < len; u++) { unsigned char w = a[u]; a[u] = b[u]; b[u] = w; }
}

/* DER for the private key and the self-signed certificate, from the finished key. */
static void kg_encode(void) {
	unsigned char dbuf[256];
	size_t dlen = br_rsa_compute_privexp_get_default()(dbuf, &kg.sk, KG_PUBEXP);
	struct der in = {0}, key = {0};
	der_small(&in, 0);
	der_uint(&in, kg.pk.n, kg.pk.nlen);
	der_uint(&in, kg.pk.e, kg.pk.elen);
	der_uint(&in, dbuf, dlen);
	der_uint(&in, kg.sk.p, kg.sk.plen);
	der_uint(&in, kg.sk.q, kg.sk.qlen);
	der_uint(&in, kg.sk.dp, kg.sk.dplen);
	der_uint(&in, kg.sk.dq, kg.sk.dqlen);
	der_uint(&in, kg.sk.iq, kg.sk.iqlen);
	der_wrap(&key, 0x30, &in);

	const char *cn = "melodious";
	unsigned char serial[8];
	random_bytes(serial, sizeof serial);
	serial[0] &= 0x7f;
	serial[0] |= 0x01;
	struct der tbs = {0}, t = {0}, ver = {0}, val = {0}, spki = {0}, rsapub = {0}, bits = {0};
	der_small(&ver, 2);
	der_wrap(&t, 0xa0, &ver);
	der_uint(&t, serial, sizeof serial);
	der_algid(&t, OID_SHA256_RSA, sizeof OID_SHA256_RSA);
	der_name(&t, cn);
	der_tlv(&val, 0x17, "260101000000Z", 13);
	der_tlv(&val, 0x18, "20560101000000Z", 15);
	der_wrap(&t, 0x30, &val);
	der_name(&t, cn);
	der_uint(&rsapub, kg.pk.n, kg.pk.nlen);
	der_uint(&rsapub, kg.pk.e, kg.pk.elen);
	struct der rsaseq = {0};
	der_wrap(&rsaseq, 0x30, &rsapub);
	unsigned char zero = 0;
	der_raw(&bits, &zero, 1);
	der_raw(&bits, rsaseq.b, rsaseq.n);
	free(rsaseq.b);
	der_algid(&spki, OID_RSA, sizeof OID_RSA);
	der_wrap(&spki, 0x03, &bits);
	der_wrap(&t, 0x30, &spki);
	struct der exts = {0}, e1 = {0}, e1v = {0}, e1o = {0}, e2 = {0}, e2v = {0}, e2o = {0}, all = {0}, wrap3 = {0};
	unsigned char yes = 0xff;
	der_tlv(&e1v, 0x01, &yes, 1);
	der_small(&e1v, 0);
	der_wrap(&e1o, 0x30, &e1v);
	der_tlv(&e1, 0x06, OID_BASIC, sizeof OID_BASIC);
	der_wrap(&e1, 0x04, &e1o);
	der_wrap(&exts, 0x30, &e1);
	der_tlv(&e2v, 0x82, cn, strlen(cn));
	der_wrap(&e2o, 0x30, &e2v);
	der_tlv(&e2, 0x06, OID_SAN, sizeof OID_SAN);
	der_wrap(&e2, 0x04, &e2o);
	der_wrap(&exts, 0x30, &e2);
	der_wrap(&all, 0x30, &exts);
	der_wrap(&wrap3, 0xa3, &all);
	der_raw(&t, wrap3.b, wrap3.n);
	free(wrap3.b);
	der_wrap(&tbs, 0x30, &t);

	unsigned char hash[32], sig[512];
	br_sha256_context sh;
	br_sha256_init(&sh);
	br_sha256_update(&sh, tbs.b, tbs.n);
	br_sha256_out(&sh, hash);
	br_rsa_pkcs1_sign_get_default()(BR_HASH_OID_SHA256, hash, sizeof hash, &kg.sk, sig);
	struct der cert = {0}, c = {0}, sbits = {0};
	der_raw(&c, tbs.b, tbs.n);
	der_algid(&c, OID_SHA256_RSA, sizeof OID_SHA256_RSA);
	der_raw(&sbits, &zero, 1);
	der_raw(&sbits, sig, kg.pk.nlen);
	der_wrap(&c, 0x03, &sbits);
	der_wrap(&cert, 0x30, &c);

	kg.key_der_len = key.n < sizeof kg.key_der ? key.n : 0;
	if (kg.key_der_len) memcpy(kg.key_der, key.b, key.n);
	kg.crt_der_len = cert.n < sizeof kg.crt_der ? cert.n : 0;
	if (kg.crt_der_len) memcpy(kg.crt_der, cert.b, cert.n);
	secure_zero(key.b, key.n);
	free(key.b);
	free(cert.b);
	free(tbs.b);
}

static int keygen_busy(void) { return kg.state == KG_P || kg.state == KG_Q || kg.state == KG_TAIL; }

/* Ask for an identity (first use, or a pairing that needs one). */
static void keygen_start(void) {
	if (ident.ready || kg.state != KG_IDLE) return;
	memset(&kg, 0, sizeof kg);
	kg.state = KG_P;
	kg.started = now_ms();
	/* The key buffers are laid out from the plain bit lengths (128 bytes each for a
	 * 2048-bit key, which is exactly BR_RSA_KBUF_PRIV_SIZE); the encoded sizes below
	 * are only what the i31 arithmetic announces. */
	uint32_t bits_p = (KG_SIZE + 1) >> 1;
	uint32_t bits_q = KG_SIZE - bits_p;
	kg.esize_p = bits_p + (MUL31(bits_p, 16913) >> 19);
	kg.esize_q = bits_q + (MUL31(bits_q, 16913) >> 19);
	kg.plen = (kg.esize_p + 31) >> 5;
	kg.qlen = (kg.esize_q + 31) >> 5;
	kg.p = kg.tmp.t32;
	kg.q = kg.p + 1 + kg.plen;
	kg.t = kg.q + 1 + kg.qlen;
	kg.tlen = KG_WORDS - (2 + kg.plen + kg.qlen);
	kg.sk.n_bitlen = KG_SIZE;
	kg.sk.p = kg.kpriv;
	kg.sk.plen = (bits_p + 7) >> 3;
	kg.sk.q = kg.sk.p + kg.sk.plen;
	kg.sk.qlen = (bits_q + 7) >> 3;
	kg.sk.dp = kg.sk.q + kg.sk.qlen;
	kg.sk.dplen = kg.sk.plen;
	kg.sk.dq = kg.sk.dp + kg.sk.dplen;
	kg.sk.dqlen = kg.sk.qlen;
	kg.sk.iq = kg.sk.dq + kg.sk.dqlen;
	kg.sk.iqlen = kg.sk.plen;
	kg.pk.n = kg.kpub;
	kg.pk.nlen = (KG_SIZE + 7) >> 3;
	kg.pk.e = kg.pk.n + kg.pk.nlen;
	kg.pk.elen = 4;
	br_enc32be(kg.pk.e, KG_PUBEXP);
	while (*kg.pk.e == 0) { kg.pk.e++; kg.pk.elen--; }
	logmsg("making the hub's identity (one RSA-2048 key, first use only)");
}

/* Work for at most budget_ms. Returns 1 when the identity is ready to store. */
static int keygen_step(long long budget_ms) {
	if (kg.state != KG_P && kg.state != KG_Q && kg.state != KG_TAIL) return 0;
	long long t0 = now_ms();
	rng_init();
	while (now_ms() - t0 < budget_ms) {
		if (kg.state == KG_P || kg.state == KG_Q) {
			uint32_t *x = kg.state == KG_P ? kg.p : kg.q;
			uint32_t esize = kg.state == KG_P ? kg.esize_p : kg.esize_q;
			if (!kg.have) {
				if (!kg_candidate(x, esize, kg.t)) continue;
				kg.have = 1;
				kg.rounds = esize < 309 ? 12 : esize < 464 ? 9 : esize < 670 ? 6 : esize < 877 ? 4 : esize < 1341 ? 3 : 2;
				continue;
			}
			if (kg.rounds > 0) {
				kg.rounds--;
				if (!kg_mr_round(x, kg.t, kg.tlen)) kg.have = 0;
				continue;
			}
			/* Prime. Now the inverse of the public exponent modulo x-1. */
			size_t xlen = kg.state == KG_P ? kg.plen : kg.qlen;
			uint32_t *d = kg.t;
			br_i31_rshift(x, 1);
			if (!kg_invert_pubexp(d, x, KG_PUBEXP, kg.t + 1 + xlen)) { kg.have = 0; continue; }
			br_i31_add(x, x, 1);
			x[1] |= 1;
			if (kg.state == KG_P) {
				br_i31_encode(kg.sk.p, kg.sk.plen, x);
				br_i31_encode(kg.sk.dp, kg.sk.dplen, d);
				kg.state = KG_Q;
			} else {
				br_i31_encode(kg.sk.q, kg.sk.qlen, x);
				br_i31_encode(kg.sk.dq, kg.sk.dqlen, d);
				kg.state = KG_TAIL;
			}
			kg.have = 0;
			continue;
		}
		/* KG_TAIL: p > q, iq = 1/dq mod p, and the public modulus. */
		if (kg.esize_p == kg.esize_q && br_i31_sub(kg.p, kg.q, 0) == 1) {
			kg_bufswap(kg.p, kg.q, (1 + kg.plen) * sizeof *kg.p);
			kg_bufswap(kg.sk.p, kg.sk.q, kg.sk.plen);
			kg_bufswap(kg.sk.dp, kg.sk.dq, kg.sk.dplen);
		}
		kg.q[0] = kg.p[0];
		if (kg.plen > kg.qlen) { kg.q[kg.plen] = 0; kg.t++; kg.tlen--; }
		br_i31_zero(kg.t, kg.p[0]);
		kg.t[1] = 1;
		uint32_t r = br_i31_moddiv(kg.t, kg.q, kg.p, br_i31_ninv31(kg.p[1]), kg.t + 1 + kg.plen);
		br_i31_encode(kg.sk.iq, kg.sk.iqlen, kg.t);
		br_i31_zero(kg.t, kg.p[0]);
		br_i31_mulacc(kg.t, kg.p, kg.q);
		br_i31_encode(kg.pk.n, kg.pk.nlen, kg.t);
		if (!r) { logmsg("making the hub's identity failed"); kg.state = KG_IDLE; return 0; }
		kg_encode();
		if (!kg.key_der_len || !kg.crt_der_len) {
			logmsg("making the hub's identity failed");
			kg.state = KG_IDLE;
			return 0;
		}
		logmsg("made the hub's RSA-2048 key in %lld ms", now_ms() - kg.started);
		kg.state = KG_DONE;
		return 1;
	}
	return 0;
}

/* ================================================================== TLS connections */

/* Accepts any server certificate and keeps its DER and RSA key: used only while
 * pairing, where the code typed from the TV's screen authenticates both ends. */
struct capture_x509 {
	const br_x509_class *vtable;
	int index;
	br_x509_decoder_context dc;
	unsigned char der[2048];
	size_t der_len;
	int overflow;
	br_x509_pkey pkey;
	unsigned char n[512], e[8];
};

static void cap_start_chain(const br_x509_class **ctx, const char *server_name) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	(void)server_name;
	c->index = 0;
	c->der_len = 0;
	c->overflow = 0;
}
static void cap_start_cert(const br_x509_class **ctx, uint32_t length) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	(void)length;
	if (c->index == 0) br_x509_decoder_init(&c->dc, NULL, NULL);
}
static void cap_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	if (c->index != 0) return;
	br_x509_decoder_push(&c->dc, buf, len);
	if (c->der_len + len <= sizeof c->der) { memcpy(c->der + c->der_len, buf, len); c->der_len += len; }
	else c->overflow = 1;
}
static void cap_end_cert(const br_x509_class **ctx) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	c->index++;
}
static unsigned cap_end_chain(const br_x509_class **ctx) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	const br_x509_pkey *pk = br_x509_decoder_get_pkey(&c->dc);
	if (c->overflow || !pk || pk->key_type != BR_KEYTYPE_RSA || pk->key.rsa.nlen > sizeof c->n || pk->key.rsa.elen > sizeof c->e)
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
static const br_x509_pkey *cap_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
	struct capture_x509 *c = (struct capture_x509 *)ctx;
	if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
	return &c->pkey;
}
static const br_x509_class capture_vtable = {
	sizeof(struct capture_x509), cap_start_chain, cap_start_cert, cap_append, cap_end_cert, cap_end_chain, cap_get_pkey
};

struct conn {
	int fd;
	int connecting;           /* TCP connect in progress */
	int tls_up;
	long long started, last_rx;
	br_ssl_client_context cc;
	br_x509_knownkey_context known;
	struct capture_x509 cap;
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
	unsigned char out[2048];
	size_t outn;
	unsigned char rx[8192];
	size_t rxn;
	char error[96];
};

static void ssl_profile(br_ssl_client_context *c) {
	static const uint16_t suites[] = {
		BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
		BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
		BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
	};
	br_ssl_client_zero(c);
	br_ssl_engine_set_versions(&c->eng, BR_TLS12, BR_TLS12);
	br_ssl_engine_set_suites(&c->eng, suites, sizeof suites / sizeof suites[0]);
	br_ssl_engine_set_default_ec(&c->eng);
	br_ssl_client_set_default_rsapub(c);
	br_ssl_engine_set_default_rsavrfy(&c->eng);
	br_ssl_engine_set_hash(&c->eng, br_sha256_ID, &br_sha256_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha384_ID, &br_sha384_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha512_ID, &br_sha512_vtable);
	br_ssl_engine_set_hash(&c->eng, br_sha1_ID, &br_sha1_vtable);
	br_ssl_engine_set_prf_sha256(&c->eng, &br_tls12_sha256_prf);
	br_ssl_engine_set_prf_sha384(&c->eng, &br_tls12_sha384_prf);
	br_ssl_engine_set_default_aes_gcm(&c->eng);
	br_ssl_engine_set_default_chapol(&c->eng);
}

static void conn_close(struct conn *c, const char *why) {
	if (c->fd >= 0) close(c->fd);
	c->fd = -1;
	c->connecting = c->tls_up = 0;
	c->outn = c->rxn = 0;
	snprintf(c->error, sizeof c->error, "%s", why ? why : "");
}

/* Start a non-blocking TCP connect and a TLS client. pinned: the TV's public key, or
 * NULL to capture whatever certificate it shows (pairing). */
static int conn_open(struct conn *c, const char *host, int port, const br_rsa_public_key *pinned) {
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) { conn_close(c, "bad address"); return -1; }
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) { conn_close(c, "socket failed"); return -1; }
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		char why[64];
		snprintf(why, sizeof why, "connect: %s", strerror(errno));
		close(fd);
		conn_close(c, why);
		return -1;
	}
	c->fd = fd;
	c->connecting = 1;
	c->tls_up = 0;
	c->outn = c->rxn = 0;
	c->started = c->last_rx = now_ms();
	c->error[0] = 0;
	ssl_profile(&c->cc);
	/* No /dev/urandom in the jail: without this the handshake fails with
	 * BR_ERR_NO_RANDOM. br_ssl_client_zero() above wiped the context, so every
	 * connection needs its own injection. */
	{
		unsigned char entropy[32];
		random_bytes(entropy, sizeof entropy);
		br_ssl_engine_inject_entropy(&c->cc.eng, entropy, sizeof entropy);
		secure_zero(entropy, sizeof entropy);
	}
	if (pinned) {
		br_x509_knownkey_init_rsa(&c->known, pinned, BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN);
		br_ssl_engine_set_x509(&c->cc.eng, &c->known.vtable);
	} else {
		memset(&c->cap, 0, sizeof c->cap);
		c->cap.vtable = &capture_vtable;
		br_ssl_engine_set_x509(&c->cc.eng, &c->cap.vtable);
	}
	br_ssl_client_set_single_rsa(&c->cc, ident.chain, 1, ident.sk, br_rsa_pkcs1_sign_get_default());
	br_ssl_engine_set_buffer(&c->cc.eng, c->iobuf, sizeof c->iobuf, 1);
	if (!br_ssl_client_reset(&c->cc, NULL, 0)) { conn_close(c, "TLS reset failed"); return -1; }
	return 0;
}

static int conn_queue(struct conn *c, const struct pbuf *msg) {
	unsigned char hdr[10];
	size_t hn = 0;
	uint64_t v = msg->n;
	while (v >= 0x80) { hdr[hn++] = (unsigned char)(v | 0x80); v >>= 7; }
	hdr[hn++] = (unsigned char)v;
	if (c->outn + hn + msg->n > sizeof c->out) return -1;
	memcpy(c->out + c->outn, hdr, hn);
	memcpy(c->out + c->outn + hn, msg->b, msg->n);
	c->outn += hn + msg->n;
	return 0;
}

/* Move bytes between the socket and BearSSL until neither can progress. Calls
 * on_message for every complete varint-delimited message. Returns -1 when closed. */
typedef void (*msg_handler)(void *owner, const unsigned char *d, size_t len);

static int conn_pump(struct conn *c, msg_handler on_message, void *owner) {
	if (c->fd < 0) return -1;
	if (c->connecting) {
		int err = 0;
		socklen_t el = sizeof err;
		struct pollfd p = { .fd = c->fd, .events = POLLOUT };
		if (poll(&p, 1, 0) != 1) return 0;
		getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err) {
			char why[64];
			snprintf(why, sizeof why, "connect: %s", strerror(err));
			conn_close(c, why);
			return -1;
		}
		c->connecting = 0;
	}
	br_ssl_engine_context *eng = &c->cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			char why[64];
			snprintf(why, sizeof why, e ? "TLS error %d" : "closed by the TV", e);
			conn_close(c, why);
			return -1;
		}
		if (!c->tls_up && (st & BR_SSL_SENDAPP)) c->tls_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(c->fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
			conn_close(c, "send failed");
			return -1;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			size_t room = sizeof c->rx - c->rxn;
			if (len > room) len = room;
			memcpy(c->rx + c->rxn, buf, len);
			c->rxn += len;
			br_ssl_engine_recvapp_ack(eng, len);
			c->last_rx = now_ms();
			for (;;) {
				const unsigned char *p = c->rx, *end = c->rx + c->rxn;
				uint64_t mlen;
				if (pb_read_varint(&p, end, &mlen)) break;
				if (mlen > sizeof c->rx - 10) { conn_close(c, "oversized message"); return -1; }
				if ((uint64_t)(end - p) < mlen) break;
				size_t used = (size_t)(p - c->rx) + (size_t)mlen;
				unsigned char msg[8192];
				memcpy(msg, p, (size_t)mlen);
				memmove(c->rx, c->rx + used, c->rxn - used);
				c->rxn -= used;
				on_message(owner, msg, (size_t)mlen);
				if (c->fd < 0) return -1;
			}
			continue;
		}
		if (c->tls_up && (st & BR_SSL_SENDAPP) && c->outn) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			if (len > c->outn) len = c->outn;
			memcpy(buf, c->out, len);
			memmove(c->out, c->out + len, c->outn - len);
			c->outn -= len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t r = recv(c->fd, buf, len, 0);
			if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); c->last_rx = now_ms(); continue; }
			if (r == 0) { conn_close(c, "closed by the TV"); return -1; }
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
			conn_close(c, "receive failed");
			return -1;
		}
		return 0;
	}
	return 0;
}

static short conn_events(const struct conn *c) {
	if (c->fd < 0) return 0;
	if (c->connecting) return POLLOUT;
	short ev = POLLIN;
	unsigned st = br_ssl_engine_current_state(&c->cc.eng);
	if (st & BR_SSL_SENDREC) ev |= POLLOUT;
	/* Queued output BearSSL can take now: wake at once instead of after the poll
	 * timeout. The pump consumes it, so this doesn't spin. */
	if (c->outn && (st & BR_SSL_SENDAPP)) ev |= POLLOUT;
	return ev;
}

/* ================================================================== paired TVs */

enum { F_PING = 1, F_KEY = 2, F_POWER = 32, F_VOLUME = 64, F_APPLINK = 512 };
#define PSEUDO_POWER_ON 1001
#define PSEUDO_POWER_OFF 1002

#define PSEUDO_MENU 1003      /* the input menu, then Down x (arg - 1), then Select */

/* raw: a key from an input profile, sent as is (no vendor input link).
 * step/arg/gap: progress through PSEUDO_MENU. not_before: don't send before
 * this. gap_after: after sending, hold what follows for this long (Home before
 * an input when trying one). */
struct cmd {
	int code, dir, retry, raw, step, arg, gap, gap_after;
	char link[200];
	long long at, start, not_before;
};
#define QLEN 12
/* How long a command at the head of the queue may wait for the session:
 * PowerOn longer, since a TV woken by Wake-on-LAN takes a while to come back.
 * Commands behind a PowerOn don't age while it is pending or the TV is waking:
 * their clock restarts when it is done (tv_release). After the power key the
 * TV gets WAKE_CONFIRM_MS to report "on". A PowerOn that sent Wake-on-LAN, or
 * was retried after the TV dropped, waits WAKE_SETTLE_MS after the session's
 * latest state report before it presses the key: many TVs power fully on from
 * Wake-on-LAN (or the key that was ignored) and report standby for a moment
 * while booting, and a key then would turn them off again. */
#define CMD_WAIT_MS 8000
#define POWER_ON_WAIT_MS 20000
#define WAKE_CONFIRM_MS 8000
#define WAKE_RETRIES 1
#define WAKE_SETTLE_MS 5000
/* A connected TV pings every 5 s: this long without anything from it means it
 * isn't listening. While a PowerOn waits for an unreachable TV, Wake-on-LAN is
 * sent again this often (a TV still shutting down can miss one). */
#define QUIET_MS 7000
#define WOL_REPEAT_MS 5000
/* TVs that ignore KEYCODE_TV_INPUT_HDMI_1..4 but switch when the port's
 * TV-input passthrough URI is launched, by the vendor they report: fmt gets
 * the HDMI number plus offset. Hisense (checked on a 75U8H): HW<n+1> is HDMI n. */
static const struct { const char *vendor; const char *fmt; int offset; } INPUT_URIS[] = {
	{ "hisense", "content://android.media.tv/passthrough/com.hisense.tv.hitvinput%%2F.hdmi.HdmiTvInputService%%2FHW%d", 1 },
};

/* ================================================================== input profiles
 *
 * inputs-<id>.tsv says how a TV switches inputs; the web app writes it (POST
 * /inputs) and the daemon only checks and follows it. One setting per line,
 * tab-separated:
 *
 *   method  keys | link | menu | none
 *   pattern <link with {n}>         link only: slot values are numbers put in for {n}
 *   gap     <ms>                    menu only: between keys (default 500)
 *   slot    <n> <value> <status> <date>
 *
 * Slot n is the engine's input command: InputHdmi1..4 for 1..4, Input<n> for
 * 5..32. Its value is a key code (keys), a number for the pattern or a whole
 * link (link), or a position in the TV's input menu (menu). status and date
 * (untested|works|failed, YYYY-MM-DD or -) are the web app's record of the
 * user's last try; the daemon ignores them. Without a file the TV keeps the
 * built-in behaviour: the HDMI keys, or INPUT_URIS for vendors that ignore them. */
#define MAX_SLOTS 32
#define MENU_GAP_MS 500
#define PROFILE_MAX 12288
enum { IM_KEYS = 1, IM_LINK, IM_MENU, IM_NONE };
static const char *IM_NAMES[] = { "", "keys", "link", "menu", "none" };
struct slotdef { int used, value; char *uri; };
struct inputs {
	int method, gap;
	char pattern[192];
	struct slotdef slot[MAX_SLOTS + 1];
};

struct tv {
	int used;
	char id[TV_ID_MAX], host[16], mac[18], bt[18], name[65];
	unsigned char *certder;
	size_t certlen;
	br_x509_decoder_context dc;     /* pinned key points into this */
	br_rsa_public_key pk;
	struct conn *c;
	int ready, is_on, vol, vol_max, muted;
	int state_known;                /* remote_start seen on this connection */
	char vendor[32], model[48];     /* from the TV's remote_configure device_info */
	char seen[82];                  /* "vendor model" last logged */
	long long state_at;             /* last remote_start */
	int waking;                     /* power key sent for PowerOn, "on" not reported yet */
	int wake_retries;               /* PowerOn re-sent after the TV dropped while waking */
	long long wake_until;           /* give up waiting for "on" (and send the rest) then */
	unsigned features;
	long long next_attempt, unreachable_since, last_rediscover, last_wol;
	int backoff;
	unsigned long keys, connects;
	struct cmd q[QLEN];
	int qhead, qcount;
	struct inputs *in;              /* inputs-<id>.tsv, or NULL: built-in behaviour */
	char *in_text;                  /* the profile exactly as stored, for the app to read back */
	size_t in_text_len;

	/* state.changed bookkeeping: set whenever anything a client shows changed. */
	int dirty;
	int arp_asked;
	long long last_event;
	char last_snap[640];
	/* Keys an app holds down right now (a `press` without its `release`). */
	char held[4][32];
};

static struct tv tvs[MAX_TVS];
static void inputs_load(struct tv *t);

static struct tv *tv_by_id(const char *id) {
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].id, id)) return &tvs[i];
	return NULL;
}

static int tv_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_TVS; i++) n += tvs[i].used;
	return n;
}

static int tv_set_cert(struct tv *t, unsigned char *der, size_t len) {
	br_x509_decoder_init(&t->dc, NULL, NULL);
	br_x509_decoder_push(&t->dc, der, len);
	const br_x509_pkey *pk = br_x509_decoder_get_pkey(&t->dc);
	if (!pk || pk->key_type != BR_KEYTYPE_RSA) return -1;
	free(t->certder);
	t->certder = der;
	t->certlen = len;
	t->pk = pk->key.rsa;
	return 0;
}

static void sanitize(char *s) {
	for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r' || *s == '"' || *s == '\\') *s = ' ';
}

static int tvs_serialize(char *buf, size_t cap) {
	size_t n = 0;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		int w = snprintf(buf + n, cap - n, "%s\t%s\t%s\t%s\t%s\n", t->id, t->host,
		                 t->mac[0] ? t->mac : "-", t->bt[0] ? t->bt : "-", t->name);
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	return (int)n;
}

/* Parse a tvs.tsv image (NUL-terminated, modified in place). A TV whose
 * certificate is not in the vault yet is kept: its record arrives next. */
static void tvs_parse(char *text) {
	char *save = NULL;
	for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *f[5] = {0};
		int nf = 0;
		char *s2 = NULL;
		for (char *tok = strtok_r(line, "\t", &s2); tok && nf < 5; tok = strtok_r(NULL, "\t", &s2)) f[nf++] = tok;
		if (nf < 5) continue;
		struct tv *t = NULL;
		for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
		if (!t) break;
		memset(t, 0, sizeof *t);
		snprintf(t->id, sizeof t->id, "%s", f[0]);
		snprintf(t->host, sizeof t->host, "%s", f[1]);
		snprintf(t->mac, sizeof t->mac, "%s", strcmp(f[2], "-") ? f[2] : "");
		snprintf(t->bt, sizeof t->bt, "%s", strcmp(f[3], "-") ? f[3] : "");
		snprintf(t->name, sizeof t->name, "%s", f[4]);
		t->used = 1;
		t->backoff = 1000;
		t->vol = -1;
		t->dirty = 1;
		logmsg("TV %s (%s) at %s", t->id, t->name, t->host);
	}
}

/* A TV's certificate arrived: pin its public key. */
static void tv_cert_record(const char *key, unsigned char *der, size_t len) {
	if (strncmp(key, "tv-", 3) || strcmp(key + strlen(key) - 8, ".crt.der")) { free(der); return; }
	char id[TV_ID_MAX];
	size_t n = strlen(key) - 3 - 8;
	if (n == 0 || n >= sizeof id) { free(der); return; }
	memcpy(id, key + 3, n);
	id[n] = 0;
	struct tv *t = tv_by_id(id);
	if (!t) { free(der); return; }
	if (tv_set_cert(t, der, len) < 0) {
		logmsg("TV %s: certificate unreadable", t->id);
		free(der);
		t->used = 0;
	}
}

static void inputs_free(struct inputs *in) {
	if (!in) return;
	for (int i = 0; i <= MAX_SLOTS; i++) free(in->slot[i].uri);
	free(in);
}

/* A link the TV is asked to open: printable ASCII without spaces, quotes or
 * backslashes, starting with a scheme ("content:", "https:", ...). */
static int uri_ok(const char *u, size_t max) {
	size_t n = strlen(u);
	if (n < 3 || n > max) return 0;
	if (!((u[0] >= 'a' && u[0] <= 'z') || (u[0] >= 'A' && u[0] <= 'Z'))) return 0;
	const char *colon = strchr(u, ':');
	if (!colon) return 0;
	for (const char *p = u; p < colon; p++)
		if (!(isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')) return 0;
	for (const char *p = u; *p; p++)
		if (*p <= 0x20 || *p >= 0x7f || *p == '"' || *p == '\\' || *p == '`') return 0;
	return 1;
}

static int whole(const char *s, int lo, int hi, int *out) {
	if (!s || !*s) return 0;
	char *end;
	long v = strtol(s, &end, 10);
	if (*end || v < lo || v > hi) return 0;
	*out = (int)v;
	return 1;
}

static int date_ok(const char *d) {
	if (!strcmp(d, "-")) return 1;
	if (strlen(d) != 10 || d[4] != '-' || d[7] != '-') return 0;
	for (int i = 0; i < 10; i++) if (i != 4 && i != 7 && !isdigit((unsigned char)d[i])) return 0;
	return 1;
}

/* Parse and check a profile. NULL with *err set when it doesn't hold. */
static struct inputs *inputs_parse(const char *text, size_t len, const char **err) {
	static char why[96];
	struct inputs *in = calloc(1, sizeof *in);
	char *copy = malloc(len + 1);
	if (!in || !copy) { free(in); free(copy); *err = "out of memory"; return NULL; }
	memcpy(copy, text, len);
	copy[len] = 0;
	in->gap = MENU_GAP_MS;
	*err = NULL;
	int lineno = 0;
	char *save = NULL;
	for (char *line = strtok_r(copy, "\n", &save); line && !*err; line = strtok_r(NULL, "\n", &save)) {
		lineno++;
		size_t l = strlen(line);
		if (l && line[l - 1] == '\r') line[--l] = 0;
		if (!l || line[0] == '#') continue;
		char *f[6] = {0};
		int nf = 0;
		for (char *p = line; nf < 6; ) {
			f[nf++] = p;
			char *tab = strchr(p, '\t');
			if (!tab) break;
			*tab = 0;
			p = tab + 1;
		}
		if (!strcmp(f[0], "method") && nf == 2) {
			if (in->method) { snprintf(why, sizeof why, "line %d: method given twice", lineno); *err = why; break; }
			for (int m = IM_KEYS; m <= IM_NONE; m++) if (!strcmp(f[1], IM_NAMES[m])) in->method = m;
			if (!in->method) { snprintf(why, sizeof why, "line %d: unknown method", lineno); *err = why; }
		} else if (!strcmp(f[0], "pattern") && nf == 2) {
			const char *ph = strstr(f[1], "{n}");
			if (!ph || strstr(ph + 3, "{n}") || !uri_ok(f[1], sizeof in->pattern - 1)) {
				snprintf(why, sizeof why, "line %d: the pattern must be a link with {n} once", lineno); *err = why;
			} else snprintf(in->pattern, sizeof in->pattern, "%s", f[1]);
		} else if (!strcmp(f[0], "gap") && nf == 2) {
			if (!whole(f[1], 100, 2000, &in->gap)) { snprintf(why, sizeof why, "line %d: gap is 100-2000 ms", lineno); *err = why; }
		} else if (!strcmp(f[0], "slot") && nf == 5) {
			int n;
			if (!whole(f[1], 1, MAX_SLOTS, &n)) { snprintf(why, sizeof why, "line %d: slot is 1-%d", lineno, MAX_SLOTS); *err = why; break; }
			if (in->slot[n].used) { snprintf(why, sizeof why, "line %d: slot %d given twice", lineno, n); *err = why; break; }
			if (strcmp(f[3], "untested") && strcmp(f[3], "works") && strcmp(f[3], "failed")) {
				snprintf(why, sizeof why, "line %d: status is untested, works or failed", lineno); *err = why; break;
			}
			if (!date_ok(f[4])) { snprintf(why, sizeof why, "line %d: date is YYYY-MM-DD or -", lineno); *err = why; break; }
			in->slot[n].used = 1;
			/* The value is checked once the method is known (below). */
			in->slot[n].uri = strdup(f[2]);
			if (!in->slot[n].uri) { *err = "out of memory"; break; }
		} else {
			snprintf(why, sizeof why, "line %d: not a setting", lineno);
			*err = why;
		}
	}
	free(copy);
	if (!*err && !in->method) *err = "no method";
	if (!*err && in->method != IM_LINK && in->pattern[0]) *err = "only the link method takes a pattern";
	for (int n = 1; n <= MAX_SLOTS && !*err; n++) {
		struct slotdef *sd = &in->slot[n];
		if (!sd->used) continue;
		int ok = 0;
		switch (in->method) {
		case IM_KEYS: ok = whole(sd->uri, 1, 999, &sd->value); break;
		case IM_MENU: ok = whole(sd->uri, 1, MAX_SLOTS, &sd->value); break;
		case IM_LINK:
			ok = in->pattern[0] ? whole(sd->uri, 0, 9999, &sd->value) : uri_ok(sd->uri, sizeof ((struct cmd *)0)->link - 1);
			break;
		case IM_NONE: ok = 1; break;
		}
		if (!ok) {
			snprintf(why, sizeof why, "slot %d: not a %s for the %s method", n,
			         in->method == IM_KEYS ? "key code" : in->method == IM_MENU ? "menu position" :
			         in->pattern[0] ? "number" : "link", IM_NAMES[in->method]);
			*err = why;
		}
		if (in->method != IM_LINK || in->pattern[0]) { free(sd->uri); sd->uri = NULL; }
	}
	if (*err) { inputs_free(in); return NULL; }
	return in;
}

static void inputs_key(const struct tv *t, char *out, size_t cap) {
	snprintf(out, cap, "inputs-%s.tsv", t->id);
}

/* A TV's input profile arrived from the vault. */
static void inputs_record(const char *key, unsigned char *text, size_t len) {
	if (strncmp(key, "inputs-", 7) || strcmp(key + strlen(key) - 4, ".tsv")) { free(text); return; }
	char id[TV_ID_MAX];
	size_t n = strlen(key) - 7 - 4;
	if (n == 0 || n >= sizeof id) { free(text); return; }
	memcpy(id, key + 7, n);
	id[n] = 0;
	struct tv *t = tv_by_id(id);
	if (!t) { free(text); return; }
	inputs_free(t->in);
	t->in = NULL;
	free(t->in_text);
	t->in_text = NULL;
	t->in_text_len = 0;
	const char *err = NULL;
	t->in = inputs_parse((const char *)text, len, &err);
	if (t->in) {
		t->in_text = malloc(len + 1);
		if (t->in_text) { memcpy(t->in_text, text, len); t->in_text[len] = 0; t->in_text_len = len; }
	}
	free(text);
	if (!t->in) logmsg("TV %s: ignoring %s: %s", t->id, key, err);
	else DBG("TV %s: inputs by %s", t->id, IM_NAMES[t->in->method]);
}

/* The engine's input command for slot n: InputHdmi1..4, Input5..Input32. 0 if
 * the name isn't one. */
static int slot_of(const char *name) {
	int n;
	if (!strncasecmp(name, "InputHdmi", 9)) return whole(name + 9, 1, 4, &n) ? n : 0;
	if (!strncasecmp(name, "Input", 5) && isdigit((unsigned char)name[5])) return whole(name + 5, 5, MAX_SLOTS, &n) ? n : 0;
	return 0;
}

/* Fill c from the method and one slot's value (pattern for links, gap for the
 * menu). 1 when there is something to send. */
static int input_target(int method, int value, const char *uri, const char *pattern, int gap, struct cmd *c) {
	switch (method) {
	case IM_KEYS: c->code = value; c->raw = 1; return 1;
	case IM_MENU: c->code = PSEUDO_MENU; c->arg = value; c->gap = gap; return 1;
	case IM_LINK:
		if (pattern && pattern[0]) {
			const char *ph = strstr(pattern, "{n}");
			if (!ph) return 0;
			snprintf(c->link, sizeof c->link, "%.*s%d%s", (int)(ph - pattern), pattern, value, ph + 3);
		} else if (uri) snprintf(c->link, sizeof c->link, "%s", uri);
		else return 0;
		return 1;
	}
	return 0;
}

/* ================================================================== Wake-on-LAN, ARP (brokered) */

/* Both go through the hub: an unprivileged worker can neither bind a socket to an
 * interface nor read /proc/net/arp. The calls are asynchronous and the answers are
 * only used to log and to learn a missing MAC. */
static void broker_wol(const char *mac);
static void broker_arp(struct tv *t);

static void send_wol(const char *mac) {
	unsigned m[6];
	if (sscanf(mac, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) return;
	broker_wol(mac);
}

static void tv_requeue_power_on(struct tv *t);
static void tv_release(struct tv *t, long long now);
static void tv_pop(struct tv *t);

/* Wake-on-LAN, at most once per min_gap ms; then try to connect soon. */
static void tv_wake(struct tv *t, long long now, long long min_gap) {
	if (!t->mac[0] || now - t->last_wol <= min_gap) return;
	send_wol(t->mac);
	t->last_wol = now;
	if (t->next_attempt > now + 1000) { t->backoff = 1000; t->next_attempt = now + 1000; }
}

static void tv_lost(struct tv *t, const char *why) {
	if (t->c && t->c->fd >= 0) conn_close(t->c, why);
	if (t->ready || t->c) logmsg("TV %s: %s", t->id, why);
	t->ready = 0;
	t->state_known = 0;
	t->next_attempt = now_ms() + t->backoff;
	t->backoff = t->backoff < 30000 ? t->backoff * 2 : 30000;
	if (!t->unreachable_since) t->unreachable_since = now_ms();
	/* An input menu cut off part way: the menu may have closed, and the rest
	 * (Down..., Select) would act on whatever has focus. Drop it. */
	if (t->qcount && t->q[t->qhead].code == PSEUDO_MENU && t->q[t->qhead].step > 0) {
		logmsg("TV %s: dropped an input menu cut off at step %d", t->id, t->q[t->qhead].step);
		tv_pop(t);
	}
	/* The TV went away while turning on: one that is still shutting down
	 * ignores the power key and drops off the network. Try again. */
	if (t->waking) tv_requeue_power_on(t);
}

static void tv_on_message(void *owner, const unsigned char *d, size_t len) {
	struct tv *t = owner;
	const unsigned char *p = d, *end = d + len;
	struct pfield f;
	t->dirty = 1;
	while (pb_next(&p, end, &f) == 1) {
		if (f.wt != 2) continue;
		struct pbuf out = { .n = 0 }, sub = { .n = 0 }, info = { .n = 0 };
		switch (f.num) {
		case 1: { /* remote_configure */
			unsigned supported = (unsigned)pb_get_uint(f.d, f.len, 1);
			{
				/* device_info (field 2): model 1, vendor 2 */
				const unsigned char *q = f.d, *qend = f.d + f.len;
				struct pfield g;
				while (pb_next(&q, qend, &g) == 1) {
					if (g.num != 2 || g.wt != 2) continue;
					char vendor[sizeof t->vendor], model[sizeof t->model];
					pb_get_str(g.d, g.len, 2, vendor, sizeof vendor);
					pb_get_str(g.d, g.len, 1, model, sizeof model);
					snprintf(t->vendor, sizeof t->vendor, "%s", vendor);
					snprintf(t->model, sizeof t->model, "%s", model);
					char seen[sizeof t->seen];
					snprintf(seen, sizeof seen, "%s %s", vendor[0] ? vendor : "?", model[0] ? model : "?");
					if (strcmp(seen, t->seen)) {
						logmsg("TV %s is a %s", t->id, seen);
						snprintf(t->seen, sizeof t->seen, "%s", seen);
					}
				}
			}
			t->features = (F_PING | F_KEY | F_POWER | F_VOLUME | F_APPLINK) & supported;
			pb_uint(&info, 3, 1);
			pb_str(&info, 4, "1");
			pb_str(&info, 5, "atvremote");
			pb_str(&info, 6, VERSION);
			pb_uint(&sub, 1, t->features);
			pb_sub(&sub, 2, &info);
			pb_sub(&out, 1, &sub);
			conn_queue(t->c, &out);
			break;
		}
		case 2: /* remote_set_active */
			pb_uint(&sub, 1, t->features);
			pb_sub(&out, 2, &sub);
			conn_queue(t->c, &out);
			if (!t->ready) logmsg("TV %s: connected", t->id);
			t->ready = 1;
			t->backoff = 1000;
			t->unreachable_since = 0;
			break;
		case 8: /* remote_ping_request */
			pb_uint(&sub, 1, pb_get_uint(f.d, f.len, 1));
			pb_sub(&out, 9, &sub);
			conn_queue(t->c, &out);
			break;
		case 40: { /* remote_start */
			int on = (int)pb_get_uint(f.d, f.len, 1);
			if (on != t->is_on || !t->state_known) logmsg("TV %s is %s", t->id, on ? "on" : "in standby");
			t->is_on = on;
			t->state_known = 1;
			t->state_at = now_ms();
			t->ready = 1;
			if (on && t->waking) {
				t->waking = 0;
				t->wake_retries = 0;
				tv_release(t, t->state_at);
			}
			break;
		}
		case 50: /* remote_set_volume_level */
			t->vol_max = (int)pb_get_uint(f.d, f.len, 6);
			t->vol = (int)pb_get_uint(f.d, f.len, 7);
			t->muted = (int)pb_get_uint(f.d, f.len, 8);
			break;
		case 3:
			logmsg("TV %s reported an error", t->id);
			break;
		default:
			DBG("TV %s: unhandled field %u", t->id, f.num);
		}
	}
}

static void tv_connect(struct tv *t) {
	if (!ident.ready) return;
	if (!t->c) {
		t->c = calloc(1, sizeof *t->c);
		if (!t->c) return;
		t->c->fd = -1;
	}
	t->ready = 0;
	t->state_known = 0;
	t->vendor[0] = t->model[0] = 0;   /* this connection's remote_configure says */
	t->next_attempt = now_ms() + t->backoff;
	if (conn_open(t->c, t->host, opt_remote_port, &t->pk) < 0) {
		tv_lost(t, t->c->error);
		return;
	}
	t->connects++;
	t->dirty = 1;
	if (!t->mac[0] && !t->arp_asked) broker_arp(t);
}

static int is_power(int code) { return code == PSEUDO_POWER_ON || code == PSEUDO_POWER_OFF; }

static void tv_pop(struct tv *t) {
	t->qhead = (t->qhead + 1) % QLEN;
	t->qcount--;
}

static void tv_enqueue(struct tv *t, const struct cmd *c) {
	struct cmd n = *c;
	n.start = n.at;
	if (n.code == PSEUDO_POWER_ON) {
		/* A PowerOn after a PowerOn still pending (queued, or the TV waking)
		 * is the same request: the activity started again, a button pressed
		 * twice. A later power command decides otherwise. */
		int last = t->waking ? PSEUDO_POWER_ON : 0;
		struct cmd *pending = NULL;
		for (int i = 0; i < t->qcount; i++) {
			struct cmd *q = &t->q[(t->qhead + i) % QLEN];
			if (is_power(q->code)) { last = q->code; pending = q->code == PSEUDO_POWER_ON ? q : NULL; }
		}
		if (last == PSEUDO_POWER_ON) {
			/* It gets the newer request's full wait. */
			if (pending) pending->start = n.at;
			DBG("TV %s: PowerOn already pending", t->id);
			return;
		}
		t->wake_retries = 0;   /* a new request gets its own retry */
	} else if (n.code == PSEUDO_POWER_OFF) {
		/* A PowerOn not sent yet (a retry, or one waiting for an unreachable
		 * TV) is cancelled with what was queued behind it: the TV is to end
		 * up off, and needn't wake first. */
		int k = -1;
		for (int i = 0; i < t->qcount; i++)
			if (is_power(t->q[(t->qhead + i) % QLEN].code)) k = i;
		if (k >= 0 && t->q[(t->qhead + k) % QLEN].code == PSEUDO_POWER_ON) {
			logmsg("TV %s: PowerOff cancels a PowerOn not sent yet; dropped %d queued command(s)",
			       t->id, t->qcount - k);
			t->qcount = k;
			t->wake_retries = 0;
		}
	}
	if (t->qcount == QLEN) {
		/* Full: drop the oldest command that isn't a power command, which the
		 * commands behind it may depend on, nor an input menu part sent
		 * (which would leave the menu open). */
		int k = 0;
		for (int i = 0; i < t->qcount; i++) {
			const struct cmd *q = &t->q[(t->qhead + i) % QLEN];
			if (!is_power(q->code) && !(q->code == PSEUDO_MENU && q->step > 0)) { k = i; break; }
		}
		for (int i = k; i < t->qcount - 1; i++) t->q[(t->qhead + i) % QLEN] = t->q[(t->qhead + i + 1) % QLEN];
		t->qcount--;
	}
	t->q[(t->qhead + t->qcount) % QLEN] = n;
	t->qcount++;
}

/* A power command is done: what is behind it may now be sent, and its wait
 * clock starts now. */
static void tv_release(struct tv *t, long long now) {
	for (int i = 0; i < t->qcount; i++) t->q[(t->qhead + i) % QLEN].start = now;
}

/* The TV didn't come on: drop what an activity queued behind its PowerOn (its
 * input, say), up to the next power command, which is a new request. */
static void tv_drop_group(struct tv *t, const char *why) {
	int n = 0;
	while (t->qcount && !is_power(t->q[t->qhead].code)) { tv_pop(t); n++; }
	if (n) logmsg("TV %s %s; dropped %d queued command(s)", t->id, why, n);
	else logmsg("TV %s %s", t->id, why);
}

/* The TV dropped (or went quiet) while turning on: it ignored the power key,
 * still shutting down. Put the PowerOn back at the head of the queue and wake
 * it over the network, once; unless a later power command is queued, which
 * then decides. */
static void tv_requeue_power_on(struct tv *t) {
	t->waking = 0;
	for (int i = 0; i < t->qcount; i++) {
		if (!is_power(t->q[(t->qhead + i) % QLEN].code)) continue;
		DBG("TV %s: dropped while turning on; a later power command decides", t->id);
		t->wake_retries = 0;
		return;
	}
	if (t->wake_retries >= WAKE_RETRIES) {
		t->wake_retries = 0;
		tv_drop_group(t, "didn't come on after the power key was sent twice");
		return;
	}
	t->wake_retries++;
	long long now = now_ms();
	struct cmd c = { .code = PSEUDO_POWER_ON, .dir = 3, .retry = 1, .at = now, .start = now };
	if (t->qcount == QLEN) t->qcount--;   /* drop the newest to make room */
	t->qhead = (t->qhead + QLEN - 1) % QLEN;
	t->q[t->qhead] = c;
	t->qcount++;
	logmsg("TV %s: dropped off while turning on; trying again", t->id);
	t->backoff = 1000;
	t->next_attempt = now + 1000;
	t->last_wol = 0;
	tv_wake(t, now, 0);
}

/* The URI that opens HDMI <hdmi> on this TV, or 0 if it takes the key. */
static int tv_input_uri(const struct tv *t, int hdmi, char *out, size_t n) {
	if (!(t->features & F_APPLINK)) return 0;
	for (size_t i = 0; i < sizeof INPUT_URIS / sizeof INPUT_URIS[0]; i++) {
		size_t len = strlen(INPUT_URIS[i].vendor);
		if (strncasecmp(t->vendor, INPUT_URIS[i].vendor, len)) continue;
		snprintf(out, n, INPUT_URIS[i].fmt, hdmi + INPUT_URIS[i].offset);
		return 1;
	}
	return 0;
}

/* After the power key for PowerOn: the TV reported "on" (remote_start clears
 * waking), or the wait is over. Silent too (no pings): it ignored the key,
 * still shutting down; drop the session and tv_lost puts the PowerOn back.
 * Still talking: send the rest. Runs every loop, queue or not. */
static void tv_check_wake(struct tv *t, long long now) {
	if (!t->waking || !t->c || t->c->fd < 0 || now < t->wake_until) return;
	if (now - t->c->last_rx > QUIET_MS) {
		tv_lost(t, "the TV went quiet while turning on");
		return;
	}
	logmsg("TV %s: didn't report that it turned on; sending the rest anyway", t->id);
	t->waking = 0;
	tv_release(t, now);
}

/* Send what is queued once the session is up. PowerOn/PowerOff are discrete for the
 * Harmony engine but many TVs ignore KEYCODE_WAKEUP/SLEEP, so they send KEYCODE_POWER
 * only when the TV reports the other state. */
static void tv_flush(struct tv *t) {
	long long now = now_ms();
	while (t->qcount) {
		struct cmd *c = &t->q[t->qhead];
		/* After the power key for PowerOn, hold the rest (inputs above all)
		 * until the TV says it is on: a waking TV ignores them. Nothing ages
		 * meanwhile; tv_check_wake ends the hold. */
		if (t->waking) return;
		long long limit = c->code == PSEUDO_POWER_ON ? POWER_ON_WAIT_MS : CMD_WAIT_MS;
		if (now - c->start > limit) {
			int was_on = c->code == PSEUDO_POWER_ON;
			logmsg("TV %s: dropped a command that waited %lld ms%s", t->id, now - c->at,
			       is_power(c->code) && t->ready && !t->state_known ? " (the TV never said whether it is on or in standby)" : "");
			tv_pop(t);
			if (was_on) {
				tv_drop_group(t, "didn't come on");
				/* What is left is a new request: its wait starts now, as
				 * after a power command that completed. */
				tv_release(t, now);
			}
			continue;
		}
		if (!t->ready || !t->c || !t->c->tls_up) return;
		if (c->not_before && now < c->not_before) return;
		if (c->code == PSEUDO_MENU) {
			/* The input menu, Down to the position, Select: one key per pass,
			 * c->gap apart, each step with a fresh wait. A long press is one
			 * press: its release sends nothing. */
			if (c->dir == 2) { tv_pop(t); continue; }
			int key = c->step == 0 ? 178 : c->step < c->arg ? 20 : 23;
			struct pbuf mout = { .n = 0 }, msub = { .n = 0 };
			pb_uint(&msub, 1, (uint64_t)key);
			pb_uint(&msub, 2, 3);
			pb_sub(&mout, 10, &msub);
			if (conn_queue(t->c, &mout) < 0) return;
			t->keys++;
			DBG("TV %s: input menu step %d, key %d", t->id, c->step, key);
			if (++c->step > c->arg) {
				/* Done. What waited behind a long menu gets its wait from now. */
				tv_pop(t);
				tv_release(t, now);
				continue;
			}
			c->not_before = now + c->gap;
			c->start = now;
			return;
		}
		struct pbuf out = { .n = 0 }, sub = { .n = 0 };
		int code = c->code, set_on = -1, wake = 0, power = is_power(code);
		/* The TV last said it is in standby (before this key changes is_on). */
		int standby = t->state_known && !t->is_on;
		char link[sizeof c->link];
		snprintf(link, sizeof link, "%s", c->link);
		if (power) {
			/* remote_set_active carries no power state: wait for remote_start,
			 * or a stale is_on could toggle the TV the wrong way. */
			if (!t->state_known) return;
			int want_on = code == PSEUDO_POWER_ON;
			if (want_on && !t->is_on && (c->retry || (t->last_wol && t->last_wol >= c->at))
			    && now - t->state_at < WAKE_SETTLE_MS) return;
			if (t->is_on == want_on) {
				logmsg("TV %s: %s: it is already %s; no key sent", t->id,
				       want_on ? "PowerOn" : "PowerOff", want_on ? "on" : "in standby");
				code = 0;
				if (want_on) t->wake_retries = 0;
			} else {
				code = 26;
				set_on = want_on;   /* remote_start corrects this */
				wake = want_on;     /* and hold the queue until it says "on" */
			}
		} else if (code >= 243 && code <= 246 && !link[0] && !c->raw && tv_input_uri(t, code - 243 + 1, link, sizeof link)) {
			/* A long press launches it once, on the press. */
			if (c->dir == 2) code = 0, link[0] = 0;
			else DBG("TV %s: HDMI %d by its input URI", t->id, code - 243 + 1);
		}
		/* A link opens on the press; a long press's release sends nothing. */
		if (link[0] && c->dir == 2) link[0] = 0, code = 0;
		if (link[0]) {
			pb_str(&sub, 1, link);
			pb_sub(&out, 90, &sub);
		} else if (code) {
			pb_uint(&sub, 1, (uint64_t)code);
			pb_uint(&sub, 2, (uint64_t)c->dir);
			pb_sub(&out, 10, &sub);
		}
		if (out.n) {
			if (conn_queue(t->c, &out) < 0) return;
			if (set_on >= 0) t->is_on = set_on;
			if (wake) { t->waking = 1; t->wake_until = now + WAKE_CONFIRM_MS; }
			t->keys++;
			if (link[0]) DBG("TV %s: link %s", t->id, link);
			else if (code == 26) logmsg("TV %s: power key sent (%s, the TV said it was %s)", t->id,
			                            power ? (wake ? "PowerOn" : "PowerOff") : "PowerToggle",
			                            !t->state_known ? "unknown" : standby ? "in standby" : "on");
			else DBG("TV %s: key %d", t->id, code);
			/* A TV in standby that keeps the session can still ignore the
			 * power key: a Sony BRAVIA (#326) stayed in standby with the key
			 * that Home Assistant wakes it with. Wake-on-LAN as well, which
			 * only ever turns a TV on, so a TV the key did wake is unchanged. */
			if (code == 26 && standby && !link[0]) tv_wake(t, now, 0);
		}
		int gap_after = c->gap_after;
		tv_pop(t);
		if (power && !wake) tv_release(t, now);
		if (gap_after && t->qcount) {
			struct cmd *next = &t->q[t->qhead];
			next->not_before = now + gap_after;
			next->start = now;
		}
	}
}

/* ================================================================== key names */

struct keyname { const char *name; int code; };
static const struct keyname KEYS[] = {
	{"PowerOn", PSEUDO_POWER_ON}, {"PowerOff", PSEUDO_POWER_OFF}, {"PowerToggle", 26},
	{"Home", 3}, {"Back", 4}, {"Return", 4},
	{"DirectionUp", 19}, {"DirectionDown", 20}, {"DirectionLeft", 21}, {"DirectionRight", 22},
	{"Select", 23}, {"VolumeUp", 24}, {"VolumeDown", 25}, {"Mute", 164},
	{"ChannelUp", 166}, {"ChannelDown", 167}, {"PrevChannel", 229},
	{"Menu", 82}, {"Settings", 176}, {"Info", 165}, {"Guide", 172}, {"Search", 84}, {"Assistant", 219},
	{"Play", 126}, {"Pause", 127}, {"PlayPause", 85}, {"Stop", 86},
	{"FastForward", 90}, {"Rewind", 89}, {"SkipForward", 87}, {"SkipBack", 88}, {"Record", 130},
	{"InputHdmi1", 243}, {"InputHdmi2", 244}, {"InputHdmi3", 245}, {"InputHdmi4", 246},
	{"InputNext", 178}, {"Captions", 175},
	{"Red", 183}, {"Green", 184}, {"Yellow", 185}, {"Blue", 186},
	{"Number0", 7}, {"Number1", 8}, {"Number2", 9}, {"Number3", 10}, {"Number4", 11},
	{"Number5", 12}, {"Number6", 13}, {"Number7", 14}, {"Number8", 15}, {"Number9", 16},
	{NULL, 0}
};

static int key_lookup(const char *name) {
	if (!name || !*name) return -1;
	if (!strncasecmp(name, "key:", 4)) {
		char *end;
		long v = strtol(name + 4, &end, 10);
		return (*end == 0 && v > 0 && v < 1000) ? (int)v : -1;
	}
	for (const struct keyname *k = KEYS; k->name; k++)
		if (!strcasecmp(k->name, name)) return k->code;
	return -1;
}

/* ================================================================== mDNS discovery */

#define MAX_FOUND 16
struct found { char name[65], host[16], bt[18]; int port; long long seen; };
static struct {
	int fd;
	long long until, started;
	struct found f[MAX_FOUND];
	int n;
} mdns = { .fd = -1 };

/* Read a DNS name (with compression) into out as dotted text. Returns bytes used. */
static int dns_name(const unsigned char *msg, size_t len, size_t off, char *out, size_t cap) {
	size_t o = 0, pos = off;
	int used = -1, jumps = 0;
	while (pos < len) {
		unsigned l = msg[pos];
		if (l == 0) { if (used < 0) used = (int)(pos + 1 - off); break; }
		if ((l & 0xc0) == 0xc0) {
			if (pos + 1 >= len || ++jumps > 16) return -1;
			if (used < 0) used = (int)(pos + 2 - off);
			pos = ((l & 0x3f) << 8) | msg[pos + 1];
			continue;
		}
		pos++;
		if (pos + l > len) return -1;
		if (o && o < cap - 1) out[o++] = '.';
		for (unsigned i = 0; i < l && o < cap - 1; i++) out[o++] = (char)msg[pos + i];
		pos += l;
	}
	out[o < cap ? o : cap - 1] = 0;
	return used;
}

static const char ANDROIDTV_SERVICE[] = "_androidtvremote2._tcp.local";

static void mdns_query(void) {
	unsigned char q[64];
	size_t n = 0;
	memset(q, 0, 12);
	q[5] = 1; /* one question */
	n = 12;
	const char *labels[] = { "_androidtvremote2", "_tcp", "local" };
	for (int i = 0; i < 3; i++) { size_t l = strlen(labels[i]); q[n++] = (unsigned char)l; memcpy(q + n, labels[i], l); n += l; }
	q[n++] = 0;
	q[n++] = 0; q[n++] = 12;     /* PTR */
	q[n++] = 0x80; q[n++] = 1;   /* IN, unicast response requested */
	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons(5353);
	inet_pton(AF_INET, "224.0.0.251", &sa.sin_addr);
	sendto(mdns.fd, q, n, 0, (struct sockaddr *)&sa, sizeof sa);
}

static void mdns_start(int ms) {
	long long now = now_ms();
	if (mdns.fd < 0) {
		mdns.fd = socket(AF_INET, SOCK_DGRAM, 0);
		if (mdns.fd < 0) return;
		fcntl(mdns.fd, F_SETFD, FD_CLOEXEC);
		int one = 1;
		setsockopt(mdns.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof sa);
		sa.sin_family = AF_INET;
		sa.sin_port = htons(5353);
		if (bind(mdns.fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
			sa.sin_port = 0; /* someone owns 5353: unicast replies still reach us */
			bind(mdns.fd, (struct sockaddr *)&sa, sizeof sa);
		}
		struct ip_mreq mr;
		inet_pton(AF_INET, "224.0.0.251", &mr.imr_multiaddr);
		mr.imr_interface.s_addr = htonl(INADDR_ANY);
		setsockopt(mdns.fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mr, sizeof mr);
		unsigned char ttl = 255;
		setsockopt(mdns.fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
		mdns.started = now;
	}
	if (mdns.until < now + ms) mdns.until = now + ms;
	mdns_query();
}

static void mdns_stop(void) {
	if (mdns.fd >= 0) close(mdns.fd);
	mdns.fd = -1;
}

static struct found *found_slot(const char *name) {
	for (int i = 0; i < mdns.n; i++) if (!strcmp(mdns.f[i].name, name)) return &mdns.f[i];
	if (mdns.n == MAX_FOUND) return NULL;
	struct found *f = &mdns.f[mdns.n++];
	memset(f, 0, sizeof *f);
	snprintf(f->name, sizeof f->name, "%s", name);
	return f;
}

static void tv_rehost(struct tv *t, const char *host);

static void mdns_read(void) {
	unsigned char msg[1500];
	ssize_t len = recv(mdns.fd, msg, sizeof msg, 0);
	if (len < 12) return;
	unsigned qd = (msg[4] << 8) | msg[5];
	unsigned rr = ((msg[6] << 8) | msg[7]) + ((msg[8] << 8) | msg[9]) + ((msg[10] << 8) | msg[11]);
	if (!(msg[2] & 0x80)) return; /* a query, not a response */
	size_t pos = 12;
	char name[256];
	for (unsigned i = 0; i < qd; i++) {
		int u = dns_name(msg, (size_t)len, pos, name, sizeof name);
		if (u < 0) return;
		pos += (size_t)u + 4;
	}
	/* first pass collects SRV targets and A records; names are matched afterwards */
	struct { char target[256]; char inst[256]; int port; } srv[8];
	struct { char host[256]; char ip[16]; } arec[8];
	struct { char inst[256]; char bt[18]; } txt[8];
	int ns = 0, na = 0, nt = 0;
	char ptr_inst[8][256];
	int np = 0;
	for (unsigned i = 0; i < rr && pos < (size_t)len; i++) {
		int u = dns_name(msg, (size_t)len, pos, name, sizeof name);
		if (u < 0) return;
		pos += (size_t)u;
		if (pos + 10 > (size_t)len) return;
		unsigned type = (msg[pos] << 8) | msg[pos + 1];
		unsigned rdlen = (msg[pos + 8] << 8) | msg[pos + 9];
		size_t rd = pos + 10;
		pos = rd + rdlen;
		if (pos > (size_t)len) return;
		if (type == 12 && !strcasecmp(name, ANDROIDTV_SERVICE) && np < 8) {
			if (dns_name(msg, (size_t)len, rd, ptr_inst[np], sizeof ptr_inst[np]) > 0) np++;
		} else if (type == 33 && rdlen > 6 && ns < 8) {
			srv[ns].port = (msg[rd + 4] << 8) | msg[rd + 5];
			snprintf(srv[ns].inst, sizeof srv[ns].inst, "%s", name);
			if (dns_name(msg, (size_t)len, rd + 6, srv[ns].target, sizeof srv[ns].target) > 0) ns++;
		} else if (type == 1 && rdlen == 4 && na < 8) {
			snprintf(arec[na].host, sizeof arec[na].host, "%s", name);
			inet_ntop(AF_INET, msg + rd, arec[na].ip, sizeof arec[na].ip);
			na++;
		} else if (type == 16 && nt < 8) {
			snprintf(txt[nt].inst, sizeof txt[nt].inst, "%s", name);
			txt[nt].bt[0] = 0;
			for (size_t k = rd; k < rd + rdlen;) {
				unsigned l = msg[k++];
				if (k + l > rd + rdlen) break;
				if (l > 3 && !strncasecmp((const char *)msg + k, "bt=", 3)) {
					size_t bl = l - 3 < 17 ? l - 3 : 17;
					memcpy(txt[nt].bt, msg + k + 3, bl);
					txt[nt].bt[bl] = 0;
				}
				k += l;
			}
			nt++;
		}
	}
	/* an instance is named in a PTR, or carries an SRV for our service */
	for (int i = 0; i < ns; i++) {
		size_t il = strlen(srv[i].inst), sl = strlen(ANDROIDTV_SERVICE);
		if (il <= sl + 1 || strcasecmp(srv[i].inst + il - sl, ANDROIDTV_SERVICE)) continue;
		char inst[65];
		size_t cut = il - sl - 1;
		if (cut > 64) cut = 64;
		memcpy(inst, srv[i].inst, cut);
		inst[cut] = 0;
		struct found *f = found_slot(inst);
		if (!f) continue;
		f->port = srv[i].port;
		f->seen = now_ms();
		for (int a = 0; a < na; a++) if (!strcasecmp(arec[a].host, srv[i].target)) snprintf(f->host, sizeof f->host, "%s", arec[a].ip);
		for (int x = 0; x < nt; x++) if (!strcasecmp(txt[x].inst, srv[i].inst) && txt[x].bt[0]) snprintf(f->bt, sizeof f->bt, "%s", txt[x].bt);
		/* a paired TV that moved: follow it by its Bluetooth address */
		for (int k = 0; k < MAX_TVS; k++) {
			struct tv *t = &tvs[k];
			if (t->used && f->bt[0] && f->host[0] && !strcasecmp(t->bt, f->bt) && strcmp(t->host, f->host)) tv_rehost(t, f->host);
		}
	}
	(void)np;
}

/* ================================================================== pairing */

enum { P_IDLE, P_PREPARING, P_CONNECTING, P_CODE, P_CHECKING, P_PAIRED, P_FAILED };
static const char *PSTATE[] = { "idle", "preparing", "connecting", "code", "checking", "paired", "failed" };

static struct {
	int state;
	char host[16], name[65], error[160], tv_id[TV_ID_MAX];
	long long started, checking_since;
	struct conn *c;
	int saving;          /* waiting for the vault to confirm the new TV */
	unsigned save_gen;
} pair;

static void pair_fail(const char *why) {
	if (pair.c) conn_close(pair.c, why);
	pair.state = P_FAILED;
	snprintf(pair.error, sizeof pair.error, "%s", why);
	logmsg("pairing with %s failed: %s", pair.host, why);
}

static void polo_send(int field, const struct pbuf *body) {
	struct pbuf out = { .n = 0 };
	pb_uint(&out, 1, 2);       /* protocol_version */
	pb_uint(&out, 2, 200);     /* status OK */
	pb_sub(&out, (unsigned)field, body);
	conn_queue(pair.c, &out);
}

static void pair_on_message(void *owner, const unsigned char *d, size_t len) {
	(void)owner;
	uint64_t status = pb_get_uint(d, len, 2);
	if (status && status != 200) {
		pair_fail(status == 402 ? "The TV refused the code. Start again to get a new code." : "The TV stopped the pairing.");
		return;
	}
	const unsigned char *p = d, *end = d + len;
	struct pfield f;
	while (pb_next(&p, end, &f) == 1) {
		if (f.wt != 2) continue;
		struct pbuf body = { .n = 0 }, enc = { .n = 0 };
		switch (f.num) {
		case 11: /* pairing_request_ack → options: we type a 6-symbol hex code */
			pb_uint(&enc, 1, 3);
			pb_uint(&enc, 2, 6);
			pb_sub(&body, 1, &enc);
			pb_uint(&body, 3, 1);
			polo_send(20, &body);
			break;
		case 20: /* options → configuration */
			pb_uint(&enc, 1, 3);
			pb_uint(&enc, 2, 6);
			pb_sub(&body, 1, &enc);
			pb_uint(&body, 2, 1);
			polo_send(30, &body);
			break;
		case 31: /* configuration_ack: the TV shows the code */
			if (pair.state != P_CONNECTING) break;
			pair.state = P_CODE;
			logmsg("pairing with %s: the TV shows a code", pair.host);
			break;
		case 41: { /* secret_ack: paired */
			/* Only after we sent the secret: the pairing connection accepts any
			 * certificate, so an early ack must not skip the code check. */
			if (pair.state != P_CHECKING) {
				pair_fail("The TV answered out of order. Start again.");
				return;
			}
			unsigned char h[32];
			br_sha256_context sh;
			br_sha256_init(&sh);
			br_sha256_update(&sh, pair.c->cap.der, pair.c->cap.der_len);
			br_sha256_out(&sh, h);
			char id[TV_ID_MAX];
			snprintf(id, sizeof id, "%s", TV_ID_PREFIX);
			hex_encode(id + sizeof TV_ID_PREFIX - 1, h, 4);
			struct tv *t = tv_by_id(id);
			if (!t) for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
			if (!t) { pair_fail("Already paired with the most TVs this hub keeps (8)."); return; }
			int existed = t->used;
			if (!existed) { memset(t, 0, sizeof *t); t->backoff = 1000; t->vol = -1; }
			snprintf(t->id, sizeof t->id, "%s", id);
			snprintf(t->host, sizeof t->host, "%s", pair.host);
			snprintf(t->name, sizeof t->name, "%s", pair.name[0] ? pair.name : "Android TV");
			sanitize(t->name);
			if (!existed) {
				/* A new TV starts on the built-in behaviour: an input profile
				 * left in the vault for this id (its tvs.tsv line lost) isn't its. */
				char ikey[48];
				inputs_key(t, ikey, sizeof ikey);
				vault_delete(ikey);
			}
			/* the TV's certificate names its Bluetooth address: CN=atvremote/<bt> */
			const char *bt = memmem(pair.c->cap.der, pair.c->cap.der_len, "atvremote/", 10);
			if (bt && (size_t)(bt + 27 - (const char *)pair.c->cap.der) <= pair.c->cap.der_len) {
				memcpy(t->bt, bt + 10, 17);
				t->bt[17] = 0;
			}
			t->arp_asked = 0;   /* the hub looks its MAC up once it is connected */
			unsigned char *der = malloc(pair.c->cap.der_len);
			if (!der) { pair_fail("out of memory"); return; }
			memcpy(der, pair.c->cap.der, pair.c->cap.der_len);
			if (tv_set_cert(t, der, pair.c->cap.der_len) < 0) {
				free(der);
				pair_fail("could not save the TV's certificate");
				return;
			}
			t->used = 1;
			t->dirty = 1;
			if (t->c && t->c->fd >= 0) conn_close(t->c, "re-paired");
			t->waking = 0;
			t->next_attempt = 0;
			snprintf(pair.tv_id, sizeof pair.tv_id, "%s", t->id);
			/* The certificate and the TV list are brokered writes: the pairing
			 * stays at "checking" until the hub confirms them, then
			 * pair_save_done() reports paired (or the save failure). */
			char ckey[48];
			snprintf(ckey, sizeof ckey, "tv-%s.crt.der", t->id);
			unsigned gen = vault_write(ckey, der, pair.c->cap.der_len);
			gen = vault_save_tvs();
			pair.saving = 1;
			pair.save_gen = gen;
			conn_close(pair.c, "paired");
			return;
		}
		default:
			DBG("pairing: unhandled field %u", f.num);
		}
	}
}

static void pair_begin_connect(void) {
	if (!pair.c) {
		pair.c = calloc(1, sizeof *pair.c);
		if (!pair.c) { pair_fail("out of memory"); return; }
		pair.c->fd = -1;
	}
	if (conn_open(pair.c, pair.host, opt_pair_port, NULL) < 0) {
		char why[160];
		snprintf(why, sizeof why, "Could not reach the TV at %s (%s). Is it on and on this network?", pair.host, pair.c->error);
		pair_fail(why);
		return;
	}
	pair.state = P_CONNECTING;
	struct pbuf body = { .n = 0 };
	pb_str(&body, 1, "atvremote");
	pb_str(&body, 2, opt_client_name);
	polo_send(10, &body);
}

static void pair_start(const char *host, const char *name) {
	if (pair.c && pair.c->fd >= 0) conn_close(pair.c, "restarted");
	memset(pair.error, 0, sizeof pair.error);
	pair.tv_id[0] = 0;
	pair.saving = 0;
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name ? name : "");
	sanitize(pair.name);
	pair.started = now_ms();
	if (!ident.ready) { pair.state = P_PREPARING; keygen_start(); return; }
	pair_begin_connect();
}

/* The hub confirmed the certificate and the TV list. */
static void pair_save_done(int ok) {
	if (!pair.saving) return;
	pair.saving = 0;
	if (pair.state != P_CHECKING) return; /* cancelled or timed out meanwhile */
	struct tv *t = tv_by_id(pair.tv_id);
	if (!ok || !t) {
		pair_fail("could not save the paired TV");
		return;
	}
	pair.state = P_PAIRED;
	pair.error[0] = 0;
	logmsg("paired TV %s (%s) at %s", t->id, t->name, t->host);
}

/* Returns an error message, or NULL when the secret was sent. */
static const char *pair_finish(const char *code) {
	if (pair.state != P_CODE) return "The TV isn't waiting for a code. Start again.";
	char c[7];
	size_t n = 0;
	for (const char *s = code; *s && n < 7; s++) {
		if (*s == ' ' || *s == '-') continue;
		c[n++] = *s;
	}
	if (n != 6) return "The code has 6 characters.";
	c[6] = 0;
	unsigned char b[3];
	for (int i = 0; i < 3; i++) {
		char h[3] = { c[2 * i], c[2 * i + 1], 0 };
		char *end;
		long v = strtol(h, &end, 16);
		if (*end) return "The code uses only 0-9 and A-F.";
		b[i] = (unsigned char)v;
	}
	const unsigned char *cn = ident.n, *sn = pair.c->cap.pkey.key.rsa.n;
	size_t cnl = ident.nlen, snl = pair.c->cap.pkey.key.rsa.nlen;
	const unsigned char *ce = ident.e, *se = pair.c->cap.pkey.key.rsa.e;
	size_t cel = ident.elen, sel = pair.c->cap.pkey.key.rsa.elen;
	while (cnl > 1 && *cn == 0) { cn++; cnl--; }
	while (snl > 1 && *sn == 0) { sn++; snl--; }
	while (cel > 1 && *ce == 0) { ce++; cel--; }
	while (sel > 1 && *se == 0) { se++; sel--; }
	unsigned char h[32];
	br_sha256_context sh;
	br_sha256_init(&sh);
	br_sha256_update(&sh, cn, cnl);
	br_sha256_update(&sh, ce, cel);
	br_sha256_update(&sh, sn, snl);
	br_sha256_update(&sh, se, sel);
	br_sha256_update(&sh, b + 1, 2);
	br_sha256_out(&sh, h);
	if (h[0] != b[0]) return "That code doesn't match. Check the code on the TV and try again.";
	struct pbuf body = { .n = 0 };
	pb_bytes(&body, 1, h, sizeof h);
	polo_send(40, &body);
	pair.state = P_CHECKING;
	pair.checking_since = now_ms();
	return NULL;
}

/* ================================================================== TV host changes */

static void tv_rehost(struct tv *t, const char *host) {
	logmsg("TV %s moved from %s to %s", t->id, t->host, host);
	snprintf(t->host, sizeof t->host, "%s", host);
	t->mac[0] = 0;
	t->arp_asked = 0;
	t->dirty = 1;
	vault_save_tvs();
	if (t->c && t->c->fd >= 0) conn_close(t->c, "moved");
	t->ready = 0;
	t->state_known = 0;
	t->waking = 0;
	t->vendor[0] = t->model[0] = 0;
	t->backoff = 1000;
	t->next_attempt = 0;
}

/* ================================================================== JSON output helpers */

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
		s->over = 1; /* callers discard the whole buffer: never send half a JSON value */
		return;
	}
	s->n += (size_t)w;
}

static void sb_str(struct sbuf *s, const char *v) {
	sb(s, "\"");
	for (; *v; v++) {
		if (*v == '"' || *v == '\\') sb(s, "\\%c", *v);
		else if ((unsigned char)*v < 0x20) sb(s, " ");
		else sb(s, "%c", *v);
	}
	sb(s, "\"");
}

/* A TV as /api/androidtv/status has always shown it. */
static void sb_tv(struct sbuf *s, const struct tv *t) {
	sb(s, "{\"id\":\"%s\",\"name\":", t->id);
	sb_str(s, t->name);
	sb(s, ",\"vendor\":");
	sb_str(s, t->vendor);
	sb(s, ",\"model\":");
	sb_str(s, t->model);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"connected\":%s,\"on\":%s,\"volume\":%d,\"volume_max\":%d,\"muted\":%s,"
	       "\"keys_sent\":%lu,\"connects\":%lu,\"app_links\":%s,\"inputs\":\"%s\",\"error\":", t->host, t->mac,
	   t->ready ? "true" : "false", t->ready && t->is_on ? "true" : "false", t->vol, t->vol_max,
	   t->muted ? "true" : "false", t->keys, t->connects,
	   t->ready && (t->features & F_APPLINK) ? "true" : "false", t->in ? IM_NAMES[t->in->method] : "builtin");
	sb_str(s, t->ready || !t->c ? "" : t->c->error);
	sb(s, "}");
}

static const char *identity_state(void) {	if (ident.ready) return "ready";
	if (keygen_busy() || !vault_loaded) return "preparing";
	return "none";
}

static void status_json(struct sbuf *s) {
	sb(s, "{\"version\":\"%s\",\"identity\":\"%s\",\"tvs\":[", VERSION, identity_state());
	int first = 1;
	for (int i = 0; i < MAX_TVS; i++) {
		if (!tvs[i].used) continue;
		sb(s, "%s", first ? "" : ",");
		sb_tv(s, &tvs[i]);
		first = 0;
	}
	sb(s, "]}");
}

static void pair_json(struct sbuf *s) {
	sb(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.host);
	sb_str(s, pair.name);
	sb(s, ",\"error\":");
	sb_str(s, pair.error);
	sb(s, ",\"tvId\":\"%s\"}", pair.tv_id);
}

/* ================================================================== hub IPC (fd 3) */

#define IPC_FD 3
#define FRAME_MAX 32768
#define OUT_CAP (96 * 1024)
#define CALL_SLOTS 16
#define WAITERS 4
#define VWRITE_SLOTS 24
#define EVENT_MIN_MS 250
#define EVENT_BEAT_MS 10000
#define SAVE_WAIT_MS 3500

static unsigned char in_buf[4 + FRAME_MAX];
static size_t in_n;
static unsigned char out_buf[OUT_CAP];
static size_t out_n, out_off;
static int ipc_alive = 1;
static int stopping;
static int minor_ver = -1;       /* negotiated by hello; -1 until then */
static int ready_sent;           /* health has said ready:true: events are allowed */

static void be32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

static int ipc_queue(const char *json, size_t len) {
	if (!ipc_alive || len == 0 || len >= FRAME_MAX) return -1;
	size_t pending = out_n - out_off;
	if (pending + 4 + len > OUT_CAP) return -1; /* hub not reading: drop, never block */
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

/* code is one of the stable tokens (invalid, unavailable, failed, unsupported,
 * conflict, busy, expired); message is the human sentence the web app shows. */
static void reply_error(const char *id_raw, const char *code, const char *message) {
	char buf[512];
	struct sbuf s = { buf, 0, sizeof buf, 0 };
	sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
	sb_str(&s, message ? message : "");
	sb(&s, "}}");
	if (!s.over) ipc_queue(buf, s.n);
}

/* ---- brokered calls (vault, ARP, Wake-on-LAN) ---- */

enum { K_NONE, K_VAULT_GET, K_VAULT_SET, K_VAULT_DELETE, K_ARP, K_WOL };

struct call {
	unsigned long id;
	int kind;
	unsigned gen;
	char key[80];
	char tv_id[TV_ID_MAX];
	long long sent;
};
static struct call calls[CALL_SLOTS];
/* Keep our request IDs apart from the hub's (which count up from 1). */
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

/* ---- writes: one at a time, in order, each with a sequence number ---- */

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
static int write_inflight;
static int write_tries;
static long long write_retry_at;

struct waiter {
	int used;
	char id_raw[24];
	int kind;                 /* W_SETTINGS or W_UNPAIR */
	unsigned seq;
	long long deadline;
	char tv_id[TV_ID_MAX];
	int found;
};
enum { W_SETTINGS = 1, W_UNPAIR = 2 };
static struct waiter waiters[WAITERS];
static unsigned cfg_revision = 1;

static void waiter_finish(struct waiter *w, int ok);

/* Queue a record. Returns the sequence number a caller may wait for. */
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
	return write_seq; /* no slot: the caller's wait times out and says so */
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

/* Queue the TV list. Returns the sequence number a caller may wait for. */
static unsigned vault_save_tvs(void) {
	char buf[MAX_TVS * 200];
	int n = tvs_serialize(buf, sizeof buf);
	return vault_write("tvs.tsv", buf, (size_t)(n > 0 ? n : 0));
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
	size_t pcap = b64cap + 128;
	char *b64 = malloc(b64cap), *params = malloc(pcap);
	if (!b64 || !params) { free(b64); free(params); write_retry_at = now_ms() + 500; return; }
	b64_encode(b64, w->data, w->len);
	snprintf(params, pcap, "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", w->key, b64);
	secure_zero(b64, b64cap);
	free(b64);
	struct call *c = call_start(K_VAULT_SET, "vault.set", params);
	secure_zero(params, pcap);
	free(params);
	if (!c) { write_retry_at = now_ms() + 500; return; }
	snprintf(c->key, sizeof c->key, "%s", w->key);
	c->gen = w->seq;
	write_inflight = 1;
}

static void write_done(unsigned seq, int ok) {
	for (int i = 0; i < VWRITE_SLOTS; i++)
		if (vwrites[i].used && vwrites[i].seq == seq) {
			free(vwrites[i].data);
			memset(&vwrites[i], 0, sizeof vwrites[i]);
		}
	if (ok) acked_seq = seq;
	if (pair.saving && seq >= pair.save_gen) pair_save_done(ok);
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && seq >= waiters[i].seq) waiter_finish(&waiters[i], ok);
}

static struct waiter *waiter_add(const char *id_raw, int kind, unsigned seq, const char *tv_id, int found) {
	for (int i = 0; i < WAITERS; i++) {
		if (waiters[i].used) continue;
		struct waiter *w = &waiters[i];
		memset(w, 0, sizeof *w);
		w->used = 1;
		snprintf(w->id_raw, sizeof w->id_raw, "%s", id_raw);
		w->kind = kind;
		w->seq = seq;
		w->deadline = now_ms() + SAVE_WAIT_MS;
		snprintf(w->tv_id, sizeof w->tv_id, "%s", tv_id ? tv_id : "");
		w->found = found;
		return w;
	}
	return NULL;
}

static const char SAVE_FAIL_MSG[] = "Couldn't save the input settings on the hub.";

static void waiter_finish(struct waiter *w, int ok) {
	struct sbuf s;
	sb_init(&s, 4096);
	if (!ok) {
		reply_error(w->id_raw, "failed", SAVE_FAIL_MSG);
	} else if (w->kind == W_SETTINGS) {
		reply_result(w->id_raw, "{}");
	} else {
		reply_result(w->id_raw, w->found ? "{}" : "{\"note\":\"no such TV\"}");
	}
	sb_free(&s);
	w->used = 0;
}

/* ---- the load: tvs.tsv, then the identity and each TV's two records ---- */

static char load_keys[2 + 2 * MAX_TVS][80];
static int load_n, load_i;
static int load_inflight;
static long long load_retry_at;
static int load_stage;           /* 0: tvs.tsv, 1: the rest */

static void load_next(void) {
	if (load_inflight || minor_ver < 1 || load_i >= load_n) return;
	if (now_ms() < load_retry_at) return;
	char params[160];
	snprintf(params, sizeof params, "{\"key\":\"%s\",\"encoding\":\"base64\"}", load_keys[load_i]);
	struct call *c = call_start(K_VAULT_GET, "vault.get", params);
	if (!c) { load_retry_at = now_ms() + 500; return; }
	snprintf(c->key, sizeof c->key, "%s", load_keys[load_i]);
	load_inflight = 1;
}

static void load_queue_rest(void) {
	/* The identity and, per TV, its certificate and its input profile. */
	load_n = 0;
	load_i = 0;
	snprintf(load_keys[load_n++], sizeof load_keys[0], "client.key.der");
	snprintf(load_keys[load_n++], sizeof load_keys[0], "client.crt.der");
	for (int i = 0; i < MAX_TVS && load_n + 2 <= (int)(sizeof load_keys / sizeof load_keys[0]); i++) {
		if (!tvs[i].used) continue;
		snprintf(load_keys[load_n++], sizeof load_keys[0], "tv-%s.crt.der", tvs[i].id);
		snprintf(load_keys[load_n++], sizeof load_keys[0], "inputs-%s.tsv", tvs[i].id);
	}
}

static void load_record(const char *key, unsigned char *data, size_t len) {
	if (!strncmp(key, "client.", 7)) { identity_record(key, data, len); return; }
	if (!strncmp(key, "tv-", 3)) { tv_cert_record(key, data, len); return; }
	if (!strncmp(key, "inputs-", 7)) { inputs_record(key, data, len); return; }
	free(data);
}

/* The hub asks `health` once, then waits a full second before asking again, and a probe
 * at install time gives the worker barely more than that. So a health request that
 * arrives before the vault is read is held for up to 300 ms, not answered ready:false:
 * the load is a few local round trips and almost always lands well inside that. */
#define HEALTH_HOLD_MS 300
static char health_wait_id[24];
static long long health_wait_until;

static void handle_call_reply(struct call *c, const char *msg, size_t len) {
	const char *end = msg + len;
	const char *rend = NULL, *res = j_obj_find(msg, end, "result", &rend);
	int is_err = (res == NULL);
	int kind = c->kind;
	unsigned gen = c->gen;
	char key[80];
	snprintf(key, sizeof key, "%s", c->key);
	char tv_id[TV_ID_MAX];
	snprintf(tv_id, sizeof tv_id, "%s", c->tv_id);
	memset(c, 0, sizeof *c);

	if (kind == K_VAULT_GET) {
		load_inflight = 0;
		if (is_err) { load_retry_at = now_ms() + 2000; return; } /* never load "empty" on a failed read */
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
						if (!strcmp(key, "tvs.tsv")) {
							tvs_parse((char *)raw);
							free(raw);
							raw = NULL;
						} else {
							load_record(key, raw, got);
							raw = NULL;
						}
					}
					if (raw) free(raw);
				}
				if (b64) { secure_zero(b64, blen + 1); free(b64); }
			}
		}
		if (!strcmp(key, "tvs.tsv")) {
			load_queue_rest();   /* the TV list is in: everything else follows from it */
			load_stage = 1;
			return;
		}
		load_i++;
		if (load_i >= load_n) vault_loaded = 1;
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
	if (kind == K_ARP && !is_err) {
		int found = 0;
		char mac[32] = "";
		j_obj_bool(res, rend, "found", &found);
		if (found && j_obj_str(res, rend, "mac", mac, sizeof mac) == 0 && mac[0]) {
			struct tv *t = tv_by_id(tv_id);
			if (t && !t->mac[0] && strlen(mac) < sizeof t->mac) {
				snprintf(t->mac, sizeof t->mac, "%s", mac);
				t->dirty = 1;
				vault_save_tvs();
			}
		}
		return;
	}
	/* K_WOL: PowerOn reports success once the request is queued, as it always did. */
}

/* A broker answer that never comes must not pin a slot or a pending save. */
static void calls_expire(long long now) {
	for (int i = 0; i < CALL_SLOTS; i++) {
		struct call *c = &calls[i];
		if (c->kind == K_NONE || now - c->sent < 4000) continue;
		int kind = c->kind;
		unsigned gen = c->gen;
		memset(c, 0, sizeof *c);
		if (kind == K_VAULT_GET) { load_inflight = 0; load_retry_at = now + 2000; }
		if (kind == K_VAULT_SET || kind == K_VAULT_DELETE) { write_inflight = 0; write_done(gen, 0); }
	}
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && now >= waiters[i].deadline) waiter_finish(&waiters[i], 0);
}

/* ---- hub requests ---- */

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

static void p_tv_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (p_str(params, pend, "deviceId", id, cap) < 0 || !id[0]) p_str(params, pend, "id", id, cap);
	if (!id[0]) p_str(params, pend, "device", id, cap);
}

static void held_add(struct tv *t, const char *cmd) {
	for (int i = 0; i < 4; i++) if (!strcmp(t->held[i], cmd)) return;
	for (int i = 0; i < 4; i++) if (!t->held[i][0]) { snprintf(t->held[i], sizeof t->held[i], "%s", cmd); return; }
	snprintf(t->held[0], sizeof t->held[0], "%s", cmd);
}

static int held_has(struct tv *t, const char *cmd) {
	for (int i = 0; i < 4; i++) if (!strcmp(t->held[i], cmd)) return 1;
	return 0;
}

static void held_del(struct tv *t, const char *cmd) {
	for (int i = 0; i < 4; i++) if (!strcmp(t->held[i], cmd)) t->held[i][0] = 0;
}

/* The engine's command, the way the daemon took it from /cmd. Returns 1 when
 * something was queued, 2 for "don't switch inputs", 0 for an unknown command. */
static int tv_command(struct tv *t, const char *name, int dir, struct cmd *c) {
	c->dir = dir;
	if (!strncasecmp(name, "app:", 4)) {
		snprintf(c->link, sizeof c->link, "%s", name + 4);
		return 1;
	}
	char base[220];
	snprintf(base, sizeof base, "%s", name);
	int slot = slot_of(base);
	if (slot && t->in) {
		/* The TV's input profile says what this input does. */
		struct slotdef *sd = &t->in->slot[slot];
		if (t->in->method == IM_NONE) return 2;
		if (sd->used) return input_target(t->in->method, sd->value, sd->uri, t->in->pattern, t->in->gap, c);
		if (slot <= 4) {
			/* InputHdmi1-4 not in the profile (a button still bound to one, say):
			 * the built-in behaviour, as with no profile. */
			c->code = key_lookup(base);
			return c->code > 0;
		}
		logmsg("TV %s: input slot %d (%s) isn't in its input settings", t->id, slot, base);
		return 0;
	}
	c->code = key_lookup(base);
	return c->code > 0;
}

static void on_send(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "", name[220] = "", phase[16] = "fire";
	p_tv_id(params, pend, dev, sizeof dev);
	j_obj_str(params, pend, "commandId", name, sizeof name);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such TV."); return; }

	/* A held key: `press` puts it down, `hold` keeps it down, `release` lifts it.
	 * The engine's own long press still arrives as "<Name>:start" / "<Name>:end",
	 * exactly as it did at /cmd. */
	int dir = 3;
	char base[220];
	snprintf(base, sizeof base, "%s", name);
	char *colon = strchr(base, ':');
	if (colon && strncasecmp(base, "key:", 4) && strncasecmp(base, "app:", 4)) {
		*colon = 0;
		dir = !strcasecmp(colon + 1, "start") ? 1 : !strcasecmp(colon + 1, "end") ? 2 : 3;
	} else if (!strcmp(phase, "press") || !strcmp(phase, "hold")) {
		if (!strcmp(phase, "hold") && held_has(t, base)) { reply_result(id_raw, "{\"outcome\":\"sent\"}"); return; }
		dir = 1;
	} else if (!strcmp(phase, "release")) {
		dir = 2;
	}

	struct cmd c = { .dir = dir, .at = now_ms() };
	int ok = tv_command(t, base, dir, &c);
	if (!ok) {
		logmsg("unknown device or command: %s %s", dev, name);
		reply_error(id_raw, "invalid", "unknown TV or command");
		return;
	}
	if (dir == 1) held_add(t, base);
	if (dir == 2) held_del(t, base);
	if (ok == 2) { reply_result(id_raw, "{\"outcome\":\"sent\"}"); return; }
	tv_enqueue(t, &c);
	t->dirty = 1;
	if (c.code == PSEUDO_POWER_ON && !t->ready) tv_wake(t, now_ms(), 3000);
	if (!t->ready && (!t->c || t->c->fd < 0)) { t->backoff = 1000; t->next_attempt = 0; }
	reply_result(id_raw, "{\"outcome\":\"queued\"}");
}

static void on_state_get(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct sbuf s;
	sb_init(&s, FRAME_MAX - 128);
	if (dev[0]) {
		struct tv *t = tv_by_id(dev);
		if (!t) { sb_free(&s); reply_error(id_raw, "invalid", "No such TV."); return; }
		sb_tv(&s, t);
	} else {
		status_json(&s);
	}
	if (s.over || !s.b) reply_error(id_raw, "failed", "The TV list is too large to send.");
	else reply_result(id_raw, s.b);
	sb_free(&s);
}

static void reply_pair(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 1024);
	pair_json(&s);
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

static const char MSG_BAD_HOST[] = "Enter the TV's IPv4 address, such as 192.168.1.40.";
static const char MSG_FULL[] = "This hub already has 8 network TVs.";

static void on_pair_start(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "", name[80] = "";
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "name", name, sizeof name);
	if (!valid_ipv4(host)) { reply_error(id_raw, "invalid", MSG_BAD_HOST); return; }
	if (tv_count() >= MAX_TVS) {
		int known = 0;
		for (int k = 0; k < MAX_TVS; k++) known |= tvs[k].used && !strcmp(tvs[k].host, host);
		if (!known) { reply_error(id_raw, "conflict", MSG_FULL); return; }
	}
	pair_start(host, name);
	reply_pair(id_raw);
}

static void on_pair_submit(const char *id_raw, const char *params, const char *pend) {
	char code[24] = "";
	p_str(params, pend, "code", code, sizeof code);
	if (p_str(params, pend, "response", code, sizeof code) < 0 && !code[0]) p_str(params, pend, "value", code, sizeof code);
	const char *err = pair_finish(code);
	if (err) reply_error(id_raw, "invalid", err);
	else reply_pair(id_raw);
}

static void on_pair_cancel(const char *id_raw) {
	if (pair.c && pair.c->fd >= 0) conn_close(pair.c, "cancelled");
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
	reply_pair(id_raw);
}

/* discover.start and discover.status both answer the shape the web app has always
 * had: the search runs for a couple of seconds from the last start. */
static void reply_discover(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "{\"searching\":true,\"found\":[");
	int first = 1;
	for (int i = 0; i < mdns.n; i++) {
		struct found *f = &mdns.f[i];
		if (!f->host[0]) continue;
		const char *paired = "";
		for (int k = 0; k < MAX_TVS; k++)
			if (tvs[k].used && ((f->bt[0] && !strcasecmp(tvs[k].bt, f->bt)) || !strcmp(tvs[k].host, f->host)))
				paired = tvs[k].id;
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, f->name);
		sb(&s, ",\"host\":\"%s\",\"paired\":\"%s\"}", f->host, paired);
		first = 0;
	}
	sb(&s, "]}");
	if (!s.over) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The TV list is too large to send.");
	sb_free(&s);
}

/* The input profile of a TV, as stored (null: built-in). */
static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such TV."); return; }
	struct sbuf s;
	sb_init(&s, 2 * PROFILE_MAX + 1024);
	sb(&s, "{\"device\":\"%s\",\"profile\":", t->id);
	if (!t->in || !t->in_text) sb(&s, "null");
	else {
		/* The text as stored, so the app reads back exactly what it wrote. */
		sb(&s, "\"");
		for (size_t i = 0; i < t->in_text_len; i++) {
			char ch = t->in_text[i];
			if (ch == '\n') sb(&s, "\\n");
			else if (ch == '\t') sb(&s, "\\t");
			else if (ch == '"' || ch == '\\') sb(&s, "\\%c", ch);
			else if ((unsigned char)ch >= 0x20) sb(&s, "%c", ch);
		}
		sb(&s, "\"");
	}
	sb(&s, ",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":", cfg_revision, t->host, t->mac);
	sb_str(&s, t->name);
	sb(&s, "}}");
	if (!s.over) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The input settings are too long to send.");
	sb_free(&s);
}

/* Validate a profile without storing it. */
static const char *check_profile(const char *profile, struct inputs **out) {
	size_t len = strlen(profile);
	if (!len) { *out = NULL; return NULL; }
	if (len > PROFILE_MAX) return "too long";
	const char *err = NULL;
	struct inputs *in = inputs_parse(profile, len, &err);
	if (!in) return err ? err : "The input settings are not valid.";
	*out = in;
	return NULL;
}

static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "", profile[PROFILE_MAX + 2] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	if (!tv_by_id(dev)) { reply_error(id_raw, "invalid", "No such TV."); return; }
	if (p_str(params, pend, "profile", profile, sizeof profile) < 0) profile[0] = 0;
	if (strlen(profile) > PROFILE_MAX) { reply_error(id_raw, "invalid", "too long"); return; }
	struct inputs *in = NULL;
	const char *err = check_profile(profile, &in);
	inputs_free(in);
	if (err) reply_error(id_raw, "invalid", err);
	else reply_result(id_raw, "{\"valid\":true}");
}

/* Save a TV's input profile ("" goes back to the built-in behaviour) and/or its
 * name. The write is brokered: the reply waits for the hub to confirm it. */
static void on_settings_apply(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "", profile[PROFILE_MAX + 2] = "", name[80] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such TV."); return; }
	int rev = 0;
	if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The TV settings changed; reload and try again.");
		return;
	}
	int has_profile = p_find(params, pend, "profile", NULL) != NULL;
	if (has_profile) {
		if (p_str(params, pend, "profile", profile, sizeof profile) < 0) profile[0] = 0;
		if (strlen(profile) > PROFILE_MAX) { reply_error(id_raw, "invalid", "too long"); return; }
	}
	struct inputs *in = NULL;
	const char *err = has_profile ? check_profile(profile, &in) : NULL;
	if (err) { reply_error(id_raw, "invalid", err); return; }

	unsigned seq = 0;
	if (has_profile) {
		inputs_free(t->in);
		t->in = in;
		free(t->in_text);
		t->in_text = NULL;
		t->in_text_len = 0;
		if (in) {
			t->in_text = malloc(strlen(profile) + 1);
			if (t->in_text) { memcpy(t->in_text, profile, strlen(profile) + 1); t->in_text_len = strlen(profile); }
		}
		char ikey[48];
		inputs_key(t, ikey, sizeof ikey);
		if (in) {
			logmsg("TV %s: inputs by %s, saved", t->id, IM_NAMES[in->method]);
			seq = vault_write(ikey, profile, strlen(profile));
		} else {
			logmsg("TV %s: inputs back to built-in", t->id);
			seq = vault_delete(ikey);
		}
		t->dirty = 1;
	}
	if (p_str(params, pend, "name", name, sizeof name) == 0 && name[0]) {
		snprintf(t->name, sizeof t->name, "%s", name);
		sanitize(t->name);
		t->dirty = 1;
		seq = vault_save_tvs();
	}
	cfg_revision++;
	if (!seq) { reply_result(id_raw, "{}"); return; }
	if (!waiter_add(id_raw, W_SETTINGS, seq, dev, 1))
		reply_error(id_raw, "busy", "The hub is still saving the last change.");
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { reply_result(id_raw, "{\"note\":\"no such TV\"}"); return; }
	if (t->c) { conn_close(t->c, "forgotten"); free(t->c); }
	char ckey[48], ikey[48];
	snprintf(ckey, sizeof ckey, "tv-%s.crt.der", t->id);
	inputs_key(t, ikey, sizeof ikey);
	inputs_free(t->in);
	free(t->in_text);
	free(t->certder);
	logmsg("forgot TV %s (%s)", t->id, t->name);
	memset(t, 0, sizeof *t);
	vault_delete(ckey);
	vault_delete(ikey);
	unsigned seq = vault_save_tvs();
	if (!waiter_add(id_raw, W_UNPAIR, seq, dev, 1))
		reply_error(id_raw, "busy", "The hub is still saving the last change.");
}

/* The web app's Try: send one input target now, unsaved. Method "power" turns the
 * TV on. */
static void on_action(const char *id_raw, const char *params, const char *pend) {
	char action[24] = "", dev[TV_ID_MAX] = "", meth[8] = "", value[200] = "", pattern[192] = "", gap[8] = "", home[8] = "1";
	j_obj_str(params, pend, "action", action, sizeof action);
	if (action[0] && strcmp(action, "try_input") != 0) {
		reply_error(id_raw, "unsupported", "Unknown action.");
		return;
	}
	p_tv_id(params, pend, dev, sizeof dev);
	p_str(params, pend, "method", meth, sizeof meth);
	p_str(params, pend, "value", value, sizeof value);
	p_str(params, pend, "pattern", pattern, sizeof pattern);
	p_str(params, pend, "gap", gap, sizeof gap);
	p_str(params, pend, "home", home, sizeof home);
	struct tv *t = tv_by_id(dev);
	if (t && !strcmp(meth, "power")) {
		struct cmd p = { .code = PSEUDO_POWER_ON, .dir = 3, .at = now_ms() };
		tv_enqueue(t, &p);
		if (!t->ready) { tv_wake(t, now_ms(), 3000); t->backoff = 1000; t->next_attempt = 0; }
		reply_result(id_raw, "{}");
		return;
	}
	int m = 0, v = 0, g = MENU_GAP_MS;
	for (int k = IM_KEYS; k < IM_NONE; k++) if (!strcmp(meth, IM_NAMES[k])) m = k;
	const char *err = NULL;
	if (!t) err = "No such TV.";
	else if (!t->ready) err = "The TV isn't connected.";
	else if (!t->is_on) err = "The TV is off. Turn it on first.";
	else if (!m) err = "Choose how the TV switches inputs.";
	else if (m == IM_LINK && !(t->features & F_APPLINK)) err = "This TV doesn't accept input links.";
	else if (gap[0] && !whole(gap, 100, 2000, &g)) err = "The gap is 100-2000 ms.";
	else if (m == IM_KEYS && !whole(value, 1, 999, &v)) err = "Not a key code.";
	else if (m == IM_MENU && !whole(value, 1, MAX_SLOTS, &v)) err = "Not a position in the input menu.";
	else if (m == IM_LINK && pattern[0]) {
		const char *ph = strstr(pattern, "{n}");
		if (!ph || strstr(ph + 3, "{n}") || !uri_ok(pattern, sizeof pattern - 1)) err = "The pattern must be a link with {n} once.";
		else if (!whole(value, 0, 9999, &v)) err = "Not a number for the pattern.";
	} else if (m == IM_LINK && !uri_ok(value, sizeof value - 1)) err = "Not a link.";
	struct cmd c = { .dir = 3, .at = now_ms() };
	if (!err && !input_target(m, v, value, pattern, g, &c)) err = "Nothing to send.";
	if (err) { reply_error(id_raw, "invalid", err); return; }
	if (strcmp(home, "0")) {
		struct cmd h = { .code = 3, .dir = 3, .at = c.at, .gap_after = 1500 };
		tv_enqueue(t, &h);
	}
	tv_enqueue(t, &c);
	logmsg("TV %s: trying an input (%s %s%s%s)", t->id, meth, pattern[0] ? "no. " : "", value,
	       strcmp(home, "0") ? ", after Home" : "");
	reply_result(id_raw, "{}");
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
		load_n = 1;
		load_i = 0;
		load_stage = 0;
		snprintf(load_keys[0], sizeof load_keys[0], "tvs.tsv");
		load_next();
	} else {
		vault_loaded = 1;   /* no brokered calls: nothing to read, nothing to write */
	}
}

static void handle_request(const char *id_raw, const char *method, const char *msg, const char *end) {
	const char *pend = NULL;
	const char *params = j_obj_find(msg, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }

	if (!strcmp(method, "hello")) { on_hello(id_raw, params, pend); return; }
	if (minor_ver < 0) { reply_error(id_raw, "unsupported", "hello must come first."); return; }
	if (!strcmp(method, "health")) {
		/* Ready means the vault has been read: until then no engine command or
		 * setting may be handled, and a save would overwrite what was not read. */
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
		if (!strcmp(method, "discover.start")) mdns_start(2500);
		reply_discover(id_raw);
	} else if (!strcmp(method, "discover.cancel")) {
		mdns_stop();
		reply_discover(id_raw);
	} else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(id_raw);
	else if (!strcmp(method, "pair.submit")) on_pair_submit(id_raw, params, pend);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, pend);
	else if (!strcmp(method, "action")) on_action(id_raw, params, pend);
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
	/* Otherwise: the hub's answer to one of our brokered calls. */
	if (id_raw[0]) {
		unsigned long id = strtoul(id_raw, NULL, 10);
		for (int i = 0; i < CALL_SLOTS; i++)
			if (calls[i].kind != K_NONE && calls[i].id == id) { handle_call_reply(&calls[i], msg, len); return; }
	}
}

/* Read what the hub sent; returns 0 when the hub has gone. */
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

static const char *power_of(const struct tv *t) {
	if (!t->ready || !t->state_known) return "unknown";
	return t->is_on ? "on" : "standby";
}

/* One event per TV whose visible state changed (and a heartbeat so the hub's 30 s
 * staleness never marks a quiet TV stale). Events carry no secrets. */
static void emit_states(long long now) {
	if (!ready_sent || minor_ver < 1) return;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		if (now - t->last_event < EVENT_MIN_MS) continue;
		char buf[640];
		struct sbuf s = { buf, 0, sizeof buf, 0 };
		sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		       "\"on\":%s,\"mute\":%s,\"muted\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\"",
		   t->id, t->ready ? "true" : "false", t->ready ? "true" : "false",
		   t->ready && t->is_on ? "true" : "false", t->muted ? "true" : "false", t->muted ? "true" : "false",
		   "true", t->ready ? "true" : "false", power_of(t));
		if (t->vol >= 0) sb(&s, ",\"volume\":%d,\"volume_max\":%d", t->vol, t->vol_max);
		sb(&s, ",\"keys_sent\":%lu,\"connects\":%lu,\"app_links\":%s,\"appCount\":0,\"host\":\"%s\"",
		   t->keys, t->connects, (t->ready && (t->features & F_APPLINK)) ? "true" : "false", t->host);
		if (t->mac[0]) sb(&s, ",\"mac\":\"%s\"", t->mac);
		if (t->vendor[0]) { sb(&s, ",\"vendor\":"); sb_str(&s, t->vendor); }
		if (t->model[0]) { sb(&s, ",\"model\":"); sb_str(&s, t->model); }
		sb(&s, ",\"name\":");
		sb_str(&s, t->name);
		sb(&s, ",\"error\":");
		sb_str(&s, t->ready || !t->c ? "" : t->c->error);
		sb(&s, "}}");
		if (s.over) continue;
		/* Compare against what was last sent, ignoring the event envelope's own bytes. */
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
		else if (!strcmp(argv[i], "--remote-port") && i + 1 < argc) opt_remote_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--pair-port") && i + 1 < argc) opt_pair_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--client-name") && i + 1 < argc) opt_client_name = argv[++i];
	}
	signal(SIGPIPE, SIG_IGN);
	fcntl(IPC_FD, F_SETFL, fcntl(IPC_FD, F_GETFL, 0) | O_NONBLOCK);
	rng_init();
	long long stop_at = 0;

	while (ipc_alive) {
		long long now = now_ms();

		/* The hub's own key: made in slices, never in one blocking call. It is
		 * started as soon as the vault has been read, so it is ready before the
		 * first pairing, exactly as the daemon made it at boot. */
		if (!ident.ready && vault_loaded && !keygen_busy() && kg.state != KG_DONE) keygen_start();
		if (keygen_busy() && keygen_step(120)) {
			/* Store it, then load it from what was stored. */
			unsigned char *k = malloc(kg.key_der_len), *c = malloc(kg.crt_der_len);
			if (k && c) {
				memcpy(k, kg.key_der, kg.key_der_len);
				memcpy(c, kg.crt_der, kg.crt_der_len);
				identity_record("client.key.der", k, kg.key_der_len);
				identity_record("client.crt.der", c, kg.crt_der_len);
				if (ident.ready) {
					vault_write("client.key.der", kg.key_der, kg.key_der_len);
					vault_write("client.crt.der", kg.crt_der, kg.crt_der_len);
				}
			} else {
				free(k);
				free(c);
			}
			kg.state = KG_IDLE;
		}

		if (pair.state == P_PREPARING && ident.ready) pair_begin_connect();
		if (pair.state == P_CONNECTING && now - pair.started > 30000)
			pair_fail("The TV didn't answer. Is it on?");
		if (pair.state == P_CHECKING && !pair.saving && now - pair.checking_since > 15000)
			pair_fail("The TV didn't confirm the code. Start again.");
		if (pair.state == P_CODE && now - pair.started > 300000) pair_fail("The code expired. Start again.");
		if (mdns.fd >= 0 && now > mdns.until && now - mdns.started > 30000) mdns_stop();

		for (int i = 0; i < MAX_TVS; i++) {
			struct tv *t = &tvs[i];
			if (!t->used) continue;
			int open = t->c && t->c->fd >= 0;
			if (!open && now >= t->next_attempt && t->certder && ident.ready) tv_connect(t);
			open = t->c && t->c->fd >= 0;
			if (open && t->c->connecting && now - t->c->started > 3000) tv_lost(t, "the TV didn't answer");
			else if (open && !t->c->connecting && now - t->c->last_rx > 20000) tv_lost(t, "no traffic from the TV for 20 s");
			/* unreachable for a while: look for it on the network, it may have a new address */
			if (!t->ready && t->bt[0] && t->unreachable_since && now - t->unreachable_since > 60000 &&
			    now - t->last_rediscover > 300000) {
				t->last_rediscover = now;
				mdns_start(3000);
			}
			if (!t->ready) {
				for (int k = 0; k < t->qcount; k++)
					if (t->q[(t->qhead + k) % QLEN].code == PSEUDO_POWER_ON) { tv_wake(t, now, WOL_REPEAT_MS); break; }
			}
			tv_check_wake(t, now);
			if (t->c && t->c->fd >= 0) tv_flush(t);
			else if (t->qcount) tv_flush(t); /* expire stale */
		}

		load_next();
		kick_write();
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

		/* IPC + mDNS + pairing + one socket per TV. */
		struct pollfd p[3 + MAX_TVS];
		struct tv *owner[3 + MAX_TVS];
		int np = 0;
		p[np].fd = IPC_FD;
		p[np].events = POLLIN | (out_off < out_n ? POLLOUT : 0);
		owner[np++] = NULL;
		int mi = -1, pi = -1;
		if (mdns.fd >= 0) { mi = np; p[np].fd = mdns.fd; p[np].events = POLLIN; owner[np++] = NULL; }
		if (pair.c && pair.c->fd >= 0) { pi = np; p[np].fd = pair.c->fd; p[np].events = conn_events(pair.c); owner[np++] = NULL; }
		for (int i = 0; i < MAX_TVS; i++) {
			struct tv *t = &tvs[i];
			if (t->used && t->c && t->c->fd >= 0) { p[np].fd = t->c->fd; p[np].events = conn_events(t->c); owner[np++] = t; }
		}
		/* While a key is being made the loop is the keygen: come back at once. */
		int timeout = keygen_busy() ? 0 : 100;
		if (poll(p, (nfds_t)np, timeout) < 0 && errno != EINTR) { logmsg("poll: %s", strerror(errno)); continue; }
		if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (!ipc_read()) break; /* the hub is gone: so are we */
		}
		if (mi >= 0 && (p[mi].revents & POLLIN)) mdns_read();
		/* The request above may have closed or replaced connections (pairing
		 * restarted, TV forgotten or re-paired): only pump what is still the
		 * polled descriptor. */
		if (pi >= 0 && p[pi].revents && pair.c && pair.c->fd == p[pi].fd) {
			if (conn_pump(pair.c, pair_on_message, NULL) < 0 && pair.state != P_PAIRED && pair.state != P_FAILED &&
			    pair.state != P_IDLE && !pair.saving)
				pair_fail(pair.c->error[0] ? pair.c->error : "The TV closed the connection.");
		}
		for (int k = 0; k < np; k++) {
			struct tv *t = owner[k];
			if (!t || !p[k].revents) continue;
			if (!t->used || !t->c || t->c->fd != p[k].fd) continue;
			if (conn_pump(t->c, tv_on_message, t) < 0) tv_lost(t, t->c->error);
		}
		/* queued output (keys, pings) goes out even without socket events */
		if (pair.c && pair.c->fd >= 0 && pair.c->outn) conn_pump(pair.c, pair_on_message, NULL);
		for (int i = 0; i < MAX_TVS; i++) {
			struct tv *t = &tvs[i];
			if (t->used && t->c && t->c->fd >= 0 && (t->c->outn || t->c->connecting)) {
				if (conn_pump(t->c, tv_on_message, t) < 0) tv_lost(t, t->c->error);
			}
		}
	}
	ipc_flush();
	return 0;
}
