/*
 * Protocol building blocks for the Apple TV plugin: buffers, crypto glue,
 * TLV8, binary plist, protobuf wire codec, MRP/AirPlay framing and RTSP.
 * New C written from protocol facts; see appletv_proto.h.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "appletv_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bearssl.h"
#include "inner.h"
#include "monocypher-ed25519.h"

/* ---------------- byte buffer ---------------- */
void atv_buf_init(struct atv_buf *b) { memset(b, 0, sizeof *b); }
void atv_buf_free(struct atv_buf *b) { free(b->data); memset(b, 0, sizeof *b); }
void atv_buf_reserve(struct atv_buf *b, size_t extra) {
	size_t need, cap;
	unsigned char *p;
	if (b->err) return;
	need = b->len + extra;
	if (need <= b->cap) return;
	cap = b->cap ? b->cap : 256;
	while (cap < need) cap *= 2;
	p = (unsigned char *)realloc(b->data, cap);
	if (!p) { b->err = 1; return; }
	b->data = p;
	b->cap = cap;
}
void atv_buf_put(struct atv_buf *b, const void *data, size_t len) {
	atv_buf_reserve(b, len);
	if (b->err) return;
	if (len) memcpy(b->data + b->len, data, len);
	b->len += len;
}
void atv_buf_u8(struct atv_buf *b, unsigned v) {
	unsigned char c = (unsigned char)v;
	atv_buf_put(b, &c, 1);
}
void atv_buf_zeros(struct atv_buf *b, size_t n) {
	atv_buf_reserve(b, n);
	if (b->err) return;
	memset(b->data + b->len, 0, n);
	b->len += n;
}
int atv_buf_hex(struct atv_buf *b, const char *hex) {
	size_t n = strlen(hex), i;
	unsigned char *tmp;
	if (n & 1) return -1;
	tmp = (unsigned char *)malloc(n / 2 + 1);
	if (!tmp) { b->err = 1; return -1; }
	for (i = 0; i < n; i += 2) {
		int a = 0, c = 0;
		char x = hex[i], y = hex[i + 1];
		a = x >= '0' && x <= '9' ? x - '0' : x >= 'a' && x <= 'f' ? x - 'a' + 10
			: x >= 'A' && x <= 'F' ? x - 'A' + 10 : -1;
		c = y >= '0' && y <= '9' ? y - '0' : y >= 'a' && y <= 'f' ? y - 'a' + 10
			: y >= 'A' && y <= 'F' ? y - 'A' + 10 : -1;
		if (a < 0 || c < 0) { free(tmp); return -1; }
		tmp[i / 2] = (unsigned char)((a << 4) | c);
	}
	atv_buf_put(b, tmp, n / 2);
	free(tmp);
	return b->err ? -1 : 0;
}

/* ---------------- random ---------------- */
static br_hmac_drbg_context atv_rng;
static int atv_rng_ready;
void atv_random_seed(const unsigned char seed[32]) {
	br_hmac_drbg_init(&atv_rng, &br_sha256_vtable, NULL, 0);
	br_hmac_drbg_update(&atv_rng, seed, 32);
	atv_rng_ready = 1;
}
void atv_random(void *out, size_t len) {
	if (!atv_rng_ready) {
		/* Callers must seed with the hub's hello entropy. This fallback keeps
		 * tests deterministic-ish without /dev/urandom, never secret. */
		static const unsigned char zero[32];
		atv_random_seed(zero);
	}
	br_hmac_drbg_generate(&atv_rng, out, len);
}

/* ---------------- hash helpers ---------------- */
void atv_sha512(unsigned char out[64], const void *data, size_t len) {
	br_sha512_context ctx;
	br_sha512_init(&ctx);
	br_sha512_update(&ctx, data, len);
	br_sha512_out(&ctx, out);
}
void atv_sha512_2(unsigned char out[64], const void *a, size_t alen,
    const void *b, size_t blen) {
	br_sha512_context ctx;
	br_sha512_init(&ctx);
	br_sha512_update(&ctx, a, alen);
	br_sha512_update(&ctx, b, blen);
	br_sha512_out(&ctx, out);
}
void atv_hmac_sha512(unsigned char out[64], const void *key, size_t klen,
    const void *data, size_t dlen) {
	br_hmac_key_context kc;
	br_hmac_context hc;
	br_hmac_key_init(&kc, &br_sha512_vtable, key, klen);
	br_hmac_init(&hc, &kc, 64);
	br_hmac_update(&hc, data, dlen);
	br_hmac_out(&hc, out);
}
void atv_hkdf32(unsigned char out[32], const void *salt, size_t salt_len,
    const void *info, size_t info_len, const void *ikm, size_t ikm_len) {
	unsigned char prk[64], t[64], ctr = 1;
	br_hmac_key_context kc;
	br_hmac_context hc;
	/* HKDF-Extract: PRK = HMAC-Hash(salt, IKM). */
	atv_hmac_sha512(prk, salt, salt_len, ikm, ikm_len);
	/* HKDF-Expand's first block: T(1) = HMAC-Hash(PRK, info || 0x01). */
	br_hmac_key_init(&kc, &br_sha512_vtable, prk, sizeof prk);
	br_hmac_init(&hc, &kc, 64);
	br_hmac_update(&hc, info, info_len);
	br_hmac_update(&hc, &ctr, 1);
	br_hmac_out(&hc, t);
	memcpy(out, t, 32);
	memset(prk, 0, sizeof prk);
	memset(t, 0, sizeof t);
}

/* ---------------- AEAD ---------------- */
void atv_aead_encrypt(unsigned char *out, unsigned char tag[16],
    const unsigned char key[32], const unsigned char nonce[12],
    const void *aad, size_t aad_len, const void *plain, size_t len) {
	memcpy(out, plain, len);
	br_poly1305_ctmul32_run(key, nonce, out, len, aad, aad_len, tag,
	    br_chacha20_ct_run, 1);
}
int atv_aead_decrypt(unsigned char *out,
    const unsigned char key[32], const unsigned char nonce[12],
    const void *aad, size_t aad_len, const void *cipher, size_t len,
    const unsigned char tag[16]) {
	unsigned char expect[16];
	uint32_t diff;
	size_t i;
	memcpy(out, cipher, len);
	br_poly1305_ctmul32_run(key, nonce, out, len, aad, aad_len, expect,
	    br_chacha20_ct_run, 0);
	diff = 0;
	for (i = 0; i < 16; i++) diff |= (uint32_t)(expect[i] ^ tag[i]);
	memset(expect, 0, sizeof expect);
	return diff == 0;
}

/* ---------------- X25519 ---------------- */
int atv_x25519(unsigned char out[32], const unsigned char scalar[32],
    const unsigned char point[32]) {
	unsigned char p[32];
	memcpy(p, point, 32);
	memcpy(out, p, 32);
	return br_ec_c25519_i31.mul(out, 32, scalar, 32, BR_EC_curve25519) == 1;
}

/* ---------------- Ed25519 ---------------- */
void atv_ed25519_key_pair(unsigned char secret_key[64], unsigned char public_key[32],
    const unsigned char seed[32]) {
	unsigned char s[32];
	memcpy(s, seed, 32);
	crypto_ed25519_key_pair(secret_key, public_key, s);
	memset(s, 0, sizeof s);
}
void atv_ed25519_expand_seed(unsigned char secret_key[64],
    const unsigned char seed[32], const unsigned char public_key[32]) {
	memcpy(secret_key, seed, 32);
	memcpy(secret_key + 32, public_key, 32);
}
void atv_ed25519_sign(unsigned char signature[64],
    const unsigned char secret_key[64], const void *msg, size_t len) {
	crypto_ed25519_sign(signature, secret_key, (const uint8_t *)msg, len);
}
int atv_ed25519_check(const unsigned char signature[64],
    const unsigned char public_key[32], const void *msg, size_t len) {
	return crypto_ed25519_check(signature, public_key, (const uint8_t *)msg, len) == 0;
}

/* ---------------- TLV8 ---------------- */
void atv_tlv_init(struct atv_tlv *t) { memset(t, 0, sizeof *t); }
void atv_tlv_free(struct atv_tlv *t) {
	size_t i;
	for (i = 0; i < t->n; i++) free(t->e[i].value);
	atv_tlv_init(t);
}
int atv_tlv_parse(struct atv_tlv *t, const unsigned char *data, size_t len) {
	size_t pos = 0;
	while (pos < len) {
		unsigned char tag;
		size_t l, i;
		struct atv_tlv_entry *e;
		if (len - pos < 2) return -1;
		tag = data[pos];
		l = data[pos + 1];
		if (pos + 2 + l > len) return -1;
		e = NULL;
		for (i = 0; i < t->n; i++) if (t->e[i].tag == tag) { e = &t->e[i]; break; }
		if (!e) {
			if (t->n >= ATV_TLV_MAX) return -1;
			e = &t->e[t->n++];
			e->tag = tag;
			e->value = NULL;
			e->len = e->cap = 0;
		}
		if (e->len + l > e->cap) {
			size_t cap = e->cap ? e->cap : 64;
			unsigned char *p;
			while (cap < e->len + l) cap *= 2;
			p = (unsigned char *)realloc(e->value, cap);
			if (!p) return -1;
			e->value = p;
			e->cap = cap;
		}
		if (l) memcpy(e->value + e->len, data + pos + 2, l);
		e->len += l;
		pos += 2 + l;
	}
	return 0;
}
const unsigned char *atv_tlv_get(const struct atv_tlv *t, unsigned char tag,
    size_t *len) {
	size_t i;
	for (i = 0; i < t->n; i++) if (t->e[i].tag == tag) {
		if (len) *len = t->e[i].len;
		return t->e[i].value;
	}
	if (len) *len = 0;
	return NULL;
}
void atv_tlv_put(struct atv_buf *b, unsigned char tag, const void *value, size_t len) {
	const unsigned char *p = (const unsigned char *)value;
	size_t left = len;
	while (left > 255) {
		atv_buf_u8(b, tag);
		atv_buf_u8(b, 255);
		atv_buf_put(b, p, 255);
		p += 255;
		left -= 255;
	}
	atv_buf_u8(b, tag);
	atv_buf_u8(b, (unsigned)left);
	if (left) atv_buf_put(b, p, left);
}

/* ---------------- protobuf ---------------- */
void atv_pb_varint(struct atv_buf *b, uint64_t v) {
	while (v >= 0x80) {
		atv_buf_u8(b, (unsigned)(v & 0x7f) | 0x80);
		v >>= 7;
	}
	atv_buf_u8(b, (unsigned)v);
}
void atv_pb_tag(struct atv_buf *b, unsigned field, unsigned wire) {
	atv_pb_varint(b, ((uint64_t)field << 3) | wire);
}
void atv_pb_uint(struct atv_buf *b, unsigned field, uint64_t v) {
	atv_pb_tag(b, field, 0);
	atv_pb_varint(b, v);
}
void atv_pb_bool(struct atv_buf *b, unsigned field, int v) {
	atv_pb_uint(b, field, v ? 1 : 0);
}
void atv_pb_bytes(struct atv_buf *b, unsigned field, const void *data, size_t len) {
	atv_pb_tag(b, field, 2);
	atv_pb_varint(b, len);
	atv_buf_put(b, data, len);
}
void atv_pb_fixed64(struct atv_buf *b, unsigned field, uint64_t v) {
	size_t i;
	atv_pb_tag(b, field, 1);
	for (i = 0; i < 8; i++) atv_buf_u8(b, (unsigned)(v >> (8 * i)));
}
void atv_pb_double(struct atv_buf *b, unsigned field, double d) {
	union { double d; uint64_t u; } x;
	x.d = d;
	atv_pb_fixed64(b, field, x.u);
}
void atv_pb_fixed32(struct atv_buf *b, unsigned field, uint32_t v) {
	size_t i;
	atv_pb_tag(b, field, 5);
	for (i = 0; i < 4; i++) atv_buf_u8(b, (unsigned)(v >> (8 * i)));
}
static int pb_get_varint(const unsigned char **pp, const unsigned char *end,
    uint64_t *out) {
	const unsigned char *p = *pp;
	uint64_t v = 0;
	unsigned shift = 0;
	while (p < end) {
		unsigned c = *p++;
		if (shift >= 64) return -1;
		if (shift == 63 && (c & 0x7e)) return -1;
		v |= (uint64_t)(c & 0x7f) << shift;
		if (!(c & 0x80)) { *out = v; *pp = p; return 0; }
		shift += 7;
	}
	return -1;
}
void atv_pb_scan_init(struct atv_pb_scan *s, const void *data, size_t len) {
	s->p = (const unsigned char *)data;
	s->end = s->p + len;
}
int atv_pb_next(struct atv_pb_scan *s, struct atv_pb_field *f) {
	uint64_t tag, len;
	const unsigned char *p = s->p;
	memset(f, 0, sizeof *f);
	if (p >= s->end) return 0;
	if (pb_get_varint(&p, s->end, &tag) < 0) return -1;
	f->num = (unsigned)(tag >> 3);
	f->wire = (unsigned)(tag & 7);
	if (f->num == 0) return -1;
	switch (f->wire) {
	case 0:
		if (pb_get_varint(&p, s->end, &f->v) < 0) return -1;
		break;
	case 1:
		if ((size_t)(s->end - p) < 8) return -1;
		{
			size_t i;
			f->v = 0;
			for (i = 0; i < 8; i++) f->v |= (uint64_t)p[i] << (8 * i);
		}
		p += 8;
		break;
	case 2:
		if (pb_get_varint(&p, s->end, &len) < 0) return -1;
		if (len > (uint64_t)(s->end - p)) return -1;
		f->p = p;
		f->n = (size_t)len;
		p += len;
		break;
	case 5:
		if ((size_t)(s->end - p) < 4) return -1;
		f->v = (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
			((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24);
		p += 4;
		break;
	default:
		/* groups 3/4 are obsolete; refuse instead of mis-framing. */
		return -1;
	}
	s->p = p;
	return 1;
}
int atv_pb_find(const void *data, size_t len, unsigned num, unsigned wire,
    struct atv_pb_field *out) {
	struct atv_pb_scan s;
	struct atv_pb_field f;
	int r;
	atv_pb_scan_init(&s, data, len);
	while ((r = atv_pb_next(&s, &f)) > 0) {
		if (f.num == num && (!wire || f.wire == wire)) {
			if (out) *out = f;
			return 1;
		}
	}
	return 0;
}
int atv_pb_path(const void *data, size_t len, const unsigned *path, size_t path_len,
    struct atv_pb_field *out) {
	const unsigned char *p = (const unsigned char *)data;
	size_t n = len, i;
	for (i = 0; i < path_len; i++) {
		struct atv_pb_field f;
		if (!atv_pb_find(p, n, path[i], 2, &f)) return 0;
		p = f.p;
		n = f.n;
	}
	/* The last path element's contents, exposed as a wire-2 field. */
	out->num = path[path_len - 1];
	out->wire = 2;
	out->p = p;
	out->n = n;
	out->v = 0;
	return 1;
}

/* ---------------- MRP ---------------- */
void atv_mrp_init(struct atv_mrp *m, unsigned type, const char *identifier) {
	memset(m, 0, sizeof *m);
	m->type = type;
	atv_buf_init(&m->msg);
	atv_buf_init(&m->inner);
	atv_pb_uint(&m->msg, 1, type);
	if (identifier && *identifier) {
		snprintf(m->identifier, sizeof m->identifier, "%s", identifier);
		atv_pb_bytes(&m->msg, 2, identifier, strlen(identifier));
	}
}
void atv_mrp_extension(struct atv_mrp *m, unsigned ext) { m->ext = ext; }
void atv_mrp_uint(struct atv_mrp *m, unsigned field, uint64_t v) {
	atv_pb_uint(&m->inner, field, v);
}
void atv_mrp_bytes(struct atv_mrp *m, unsigned field, const void *data, size_t len) {
	atv_pb_bytes(&m->inner, field, data, len);
}
static void atv_mrp_finish(struct atv_mrp *m) {
	if (m->ext && (m->inner.len || m->force_empty_ext)) {
		atv_pb_bytes(&m->msg, m->ext, m->inner.data, m->inner.len);
		m->ext = 0;
	}
	atv_buf_free(&m->inner);
}
void atv_mrp_append_framed(struct atv_mrp *m, struct atv_buf *out) {
	atv_mrp_finish(m);
	atv_pb_varint(out, m->msg.len);
	atv_buf_put(out, m->msg.data, m->msg.len);
	atv_buf_free(&m->msg);
}
void atv_mrp_append_raw(struct atv_mrp *m, struct atv_buf *out) {
	atv_mrp_finish(m);
	atv_buf_put(out, m->msg.data, m->msg.len);
	atv_buf_free(&m->msg);
}

/* ---------------- AirPlay data frame ---------------- */
void atv_df_frame(struct atv_buf *out, const char type[4], const char command[4],
    uint64_t seq, const void *payload, size_t payload_len) {
	uint32_t total = ATV_DF_HEADER + (uint32_t)payload_len;
	size_t i;
	unsigned char h[ATV_DF_HEADER];
	h[0] = (unsigned char)(total >> 24);
	h[1] = (unsigned char)(total >> 16);
	h[2] = (unsigned char)(total >> 8);
	h[3] = (unsigned char)total;
	memcpy(h + 4, type, 4);
	memset(h + 8, 0, 8);
	memcpy(h + 16, command, 4);
	for (i = 0; i < 8; i++) h[20 + i] = (unsigned char)(seq >> (8 * (7 - i)));
	memset(h + 28, 0, 4);
	atv_buf_put(out, h, ATV_DF_HEADER);
	if (payload_len) atv_buf_put(out, payload, payload_len);
}
int atv_df_next(const unsigned char *data, size_t len, size_t *consumed,
    const unsigned char **payload, size_t *payload_len, uint64_t *seq,
    char type[5], char command[5]) {
	uint32_t total;
	size_t i;
	if (len < ATV_DF_HEADER) return 0;
	total = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
		((uint32_t)data[2] << 8) | data[3];
	if (total < ATV_DF_HEADER || total > 16 * 1024 * 1024) return -1;
	if (total > len) return 0;
	if (type) { memcpy(type, data + 4, 4); type[4] = 0; }
	if (command) { memcpy(command, data + 16, 4); command[4] = 0; }
	if (seq) {
		uint64_t s = 0;
		for (i = 0; i < 8; i++) s = (s << 8) | data[20 + i];
		*seq = s;
	}
	if (payload) *payload = data + ATV_DF_HEADER;
	if (payload_len) *payload_len = total - ATV_DF_HEADER;
	*consumed = total;
	return 1;
}

/* ---------------- RTSP/HTTP ---------------- */
int atv_http_parse_response(struct atv_http_head *h,
    const unsigned char *data, size_t len) {
	const unsigned char *end, *p;
	size_t i;
	int line = 0;
	memset(h, 0, sizeof *h);
	h->cseq = -1;
	h->status = -1;
	end = NULL;
	for (i = 0; i + 3 < len; i++) {
		if (data[i] == '\r' && data[i + 1] == '\n' && data[i + 2] == '\r' && data[i + 3] == '\n') {
			end = data + i + 4;
			h->head_len = i + 4;
			break;
		}
	}
	if (!end) return 0;
	p = data;
	while (p < end) {
		const unsigned char *nl = p;
		while (nl + 1 < end && !(nl[0] == '\r' && nl[1] == '\n')) nl++;
		if (line == 0) {
			int code = 0;
			const unsigned char *q = p;
			while (q < nl && *q != ' ') q++;
			while (q < nl && *q == ' ') q++;
			while (q < nl && *q >= '0' && *q <= '9') { code = code * 10 + (*q - '0'); q++; }
			h->status = code;
		} else {
			const unsigned char *colon = p;
			char name[40];
			size_t nl2;
			while (colon < nl && *colon != ':') colon++;
			if (colon == nl) { line++; p = nl + 2; continue; }
			nl2 = (size_t)(colon - p);
			if (nl2 >= sizeof name) nl2 = sizeof name - 1;
			memcpy(name, p, nl2);
			name[nl2] = 0;
			{
				const char *v = (const char *)colon + 1;
				size_t vl = (size_t)(nl - colon - 1);
				while (vl && (*v == ' ' || *v == '\t')) { v++; vl--; }
				while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) vl--;
				if (!strcasecmp(name, "CSeq")) h->cseq = atoi(v);
				else if (!strcasecmp(name, "Content-Length")) {
					h->content_length = (size_t)strtoul(v, NULL, 10);
					h->has_content_length = 1;
				} else if (!strcasecmp(name, "Server")) {
					size_t n = vl < sizeof h->server - 1 ? vl : sizeof h->server - 1;
					memcpy(h->server, v, n); h->server[n] = 0;
				} else if (!strcasecmp(name, "Session")) {
					size_t n = vl < sizeof h->session - 1 ? vl : sizeof h->session - 1;
					memcpy(h->session, v, n); h->session[n] = 0;
				}
			}
		}
		line++;
		p = nl + 2;
	}
	return 1;
}
void atv_http_request(struct atv_buf *b, const char *method, const char *uri,
    int cseq, const char *dacp_id, unsigned long active_remote,
    const char *session, const char *content_type,
    const void *body, size_t body_len) {
	char line[1280];
	int n;
	n = snprintf(line, sizeof line, "%s %s RTSP/1.0\r\n", method, uri);
	atv_buf_put(b, line, (size_t)n);
	n = snprintf(line, sizeof line, "CSeq: %d\r\n", cseq);
	atv_buf_put(b, line, (size_t)n);
	atv_buf_put(b, "User-Agent: AirPlay/550.10\r\n", 28);
	n = snprintf(line, sizeof line, "DACP-ID: %s\r\n", dacp_id);
	atv_buf_put(b, line, (size_t)n);
	n = snprintf(line, sizeof line, "Active-Remote: %lu\r\n", active_remote);
	atv_buf_put(b, line, (size_t)n);
	n = snprintf(line, sizeof line, "Client-Instance: %s\r\n", dacp_id);
	atv_buf_put(b, line, (size_t)n);
	atv_buf_put(b, "Connection: keep-alive\r\n", 24);
	if (session) {
		n = snprintf(line, sizeof line, "Session: %s\r\n", session);
		atv_buf_put(b, line, (size_t)n);
	}
	if (content_type) {
		n = snprintf(line, sizeof line, "Content-Type: %s\r\n", content_type);
		atv_buf_put(b, line, (size_t)n);
	}
	n = snprintf(line, sizeof line, "Content-Length: %lu\r\n\r\n",
	    (unsigned long)body_len);
	atv_buf_put(b, line, (size_t)n);
	if (body_len) atv_buf_put(b, body, body_len);
}

/* ---------------- HAP framing ---------------- */
void atv_hap_set_keys(struct atv_hap_crypt *c,
    const unsigned char out_key[32], const unsigned char in_key[32]) {
	memcpy(c->enc_key, out_key, 32);
	memcpy(c->dec_key, in_key, 32);
	c->enc_seq = c->dec_seq = 0;
	c->enabled = 1;
}
static void hap_nonce(unsigned char nonce[12], uint64_t seq) {
	size_t i;
	memset(nonce, 0, 4);
	for (i = 0; i < 8; i++) nonce[4 + i] = (unsigned char)(seq >> (8 * i));
}
int atv_hap_encrypt(struct atv_hap_crypt *c, struct atv_buf *out,
    const void *plain, size_t len) {
	const unsigned char *p = (const unsigned char *)plain;
	while (len) {
		size_t chunk = len > 1024 ? 1024 : len;
		unsigned char nonce[12], tag[16], hdr[2];
		hdr[0] = (unsigned char)(chunk & 0xff);
		hdr[1] = (unsigned char)(chunk >> 8);
		atv_buf_reserve(out, chunk + 18);
		if (out->err) return -1;
		atv_buf_put(out, hdr, 2);
		if (c->enabled) {
			hap_nonce(nonce, c->enc_seq++);
			atv_aead_encrypt(out->data + out->len, tag, c->enc_key, nonce,
			    hdr, 2, p, chunk);
			out->len += chunk;
			atv_buf_put(out, tag, 16);
		} else {
			atv_buf_put(out, p, chunk);
		}
		p += chunk;
		len -= chunk;
	}
	return 0;
}
int atv_hap_decrypt(struct atv_hap_crypt *c, struct atv_buf *in,
    struct atv_buf *plain_out) {
	size_t used = 0;
	if (!c->enabled) {
		atv_buf_put(plain_out, in->data, in->len);
		atv_buf_free(in);
		return 1;
	}
	while (in->len - used >= 2) {
		size_t blen = in->data[used] | ((size_t)in->data[used + 1] << 8);
		unsigned char nonce[12];
		if (blen > 1024) return -1;
		if (in->len - used < blen + 2 + 16) break;
		hap_nonce(nonce, c->dec_seq++);
		atv_buf_reserve(plain_out, blen);
		if (plain_out->err) return -1;
		if (!atv_aead_decrypt(plain_out->data + plain_out->len, c->dec_key, nonce,
		    in->data + used, 2, in->data + used + 2, blen,
		    in->data + used + 2 + blen)) return -1;
		plain_out->len += blen;
		used += blen + 2 + 16;
	}
	if (used) {
		memmove(in->data, in->data + used, in->len - used);
		in->len -= used;
	}
	return 1;
}