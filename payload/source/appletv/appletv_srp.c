/*
 * SRP-6a (RFC 5054) over BearSSL's internal i31 arithmetic.
 *
 * Written in house for the Apple TV plugin, no third-party SRP code. The
 * group is the RFC 5054 Appendix A 3072-bit prime with g=5. HAP uses
 * SHA-512 throughout. The server half exists for the fake Apple TV and
 * unit tests; production is the client half.
 *
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "appletv_proto.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef ATV_TEST_MONTYMUL_US
#include <time.h>
#endif

#include "bearssl.h"
#include "inner.h"

#define NW ATV_SRP_I31_WORDS
#define TMP_WORDS (ATV_SRP_I31_WORDS * 16 + 32)
/* The window br_i31_modpow_opt picks for a 3072-bit modulus and TMP_WORDS. */
#define WIN 4

#ifdef ATV_TEST_MONTYMUL_US
/* Test builds only: slow each client multiplication to hub speed. */
__attribute__((used)) static const char test_marker[] =
	"MELODIOUS_TEST_ONLY=ATV_TEST_MONTYMUL_US";
#endif

static const char N_hex[] =
	"FFFFFFFFFFFFFFFFC90FDAA22168C234C4C6628B80DC1CD129024E088A67CC74"
	"020BBEA63B139B22514A08798E3404DDEF9519B3CD3A431B302B0A6DF25F143"
	"74FE1356D6D51C245E485B576625E7EC6F44C42E9A637ED6B0BFF5CB6F406B7ED"
	"EE386BFB5A899FA5AE9F24117C4B1FE649286651ECE45B3DC2007CB8A163BF05"
	"98DA48361C55D39A69163FA8FD24CF5F83655D23DCA3AD961C62F356208552BB9"
	"ED529077096966D670C354E4ABC9804F1746C08CA18217C32905E462E36CE3BE3"
	"9E772C180E86039B2783A2EC07A28FB5C55DF06F4C52C9DE2BCBF69558171839"
	"95497CEA956AE515D2261898FA051015728E5A8AAAC42DAD33170D04507A33A8"
	"5521ABDF1CBA64ECFB850458DBEF0A8AEA71575D060C7DB3970F85A6E1E4C7AB"
	"F5AE8CDB0933D71E8C94E04A25619DCEE3D2261AD2EE6BF12FFA06D98A0864D8"
	"7602733EC86A64521F2B18177B200CBBE117577A615D6C770988C0BAD946E208E2"
	"4FA074E5AB3143DB5BFCE0FD108E4B82D120A93AD2CAFFFFFFFFFFFFFFFF";

static void load_N(struct atv_srp *s) {
	unsigned char bytes[ATV_SRP_NBYTES];
	size_t i;
	for (i = 0; i < ATV_SRP_NBYTES; i++) {
		int hi = N_hex[2 * i] <= '9' ? N_hex[2 * i] - '0' : N_hex[2 * i] - 'A' + 10;
		int lo = N_hex[2 * i + 1] <= '9' ? N_hex[2 * i + 1] - '0' : N_hex[2 * i + 1] - 'A' + 10;
		bytes[i] = (unsigned char)((hi << 4) | lo);
	}
	br_i31_decode(s->N, bytes, ATV_SRP_NBYTES);
	memset(s->g, 0, sizeof s->g);
	s->g[0] = s->N[0];
	s->g[1] = 5;
}
static uint32_t n0i(const struct atv_srp *s) { return br_i31_ninv31(s->N[1]); }
static size_t nwords(const struct atv_srp *s) {
	return (s->N[0] + 63) >> 5;
}
static void dec(struct atv_srp *s, uint32_t *x,
    const unsigned char *bytes, size_t len) {
	/* i31_decode only writes the words covered by the input and leaves the
	 * rest untouched; clear the high words so expanding to the modulus
	 * length does not read uninitialised stack data. */
	memset(x, 0, NW * sizeof(uint32_t));
	br_i31_decode(x, bytes, len);
	x[0] = s->N[0];
}
static void encode(const struct atv_srp *s, unsigned char out[ATV_SRP_NBYTES],
    const uint32_t *x) {
	(void)s;
	br_i31_encode(out, ATV_SRP_NBYTES, x);
}
/* Minimal unsigned big-endian encoding (what srptools/pyatv uses for S, K
 * inputs and A/B in the session proof). Returns the byte length. */
static size_t encode_min(const struct atv_srp *s,
    unsigned char out[ATV_SRP_NBYTES], const uint32_t *x) {
	size_t n = ATV_SRP_NBYTES, i = 0;
	br_i31_encode(out, ATV_SRP_NBYTES, x);
	while (i < n - 1 && out[i] == 0) i++;
	memmove(out, out + i, n - i);
	(void)s;
	return n - i;
}
static void to_mont(struct atv_srp *s, uint32_t *x) { br_i31_to_monty(x, s->N); }
static void from_mont(struct atv_srp *s, uint32_t *x) {
	br_i31_from_monty(x, s->N, n0i(s));
}
static void mont_mul(struct atv_srp *s, uint32_t *d,
    const uint32_t *a, const uint32_t *b) {
	/* br_i31_montymul requires d distinct from both operands (it zeroes d
	 * first); callers often scale in place, so stage the overlapping input. */
	uint32_t ta[NW], tb[NW];
	if (d == a) { memcpy(ta, a, nwords(s) * sizeof(uint32_t)); a = ta; }
	if (d == b) { memcpy(tb, b, nwords(s) * sizeof(uint32_t)); b = tb; }
	br_i31_montymul(d, a, b, s->N, n0i(s));
}
/* d = (a - b) mod N, normal representations. */
static void sub_mod(struct atv_srp *s, uint32_t *d,
    const uint32_t *a, const uint32_t *b) {
	memcpy(d, a, nwords(s) * sizeof(uint32_t));
	if (br_i31_sub(d, b, 1)) br_i31_add(d, s->N, 1);
}
static void reduce_mod(struct atv_srp *s, uint32_t *x) {
	uint32_t t[NW];
	memcpy(t, x, nwords(s) * sizeof(uint32_t));
	if (br_i31_sub(t, s->N, 1) == 0) memcpy(x, t, nwords(s) * sizeof(uint32_t));
}
/* d = (a + b) mod N, normal representations (a, b < N). */
static void add_mod(struct atv_srp *s, uint32_t *d,
    const uint32_t *a, const uint32_t *b) {
	memcpy(d, a, nwords(s) * sizeof(uint32_t));
	br_i31_add(d, b, 1);
	reduce_mod(s, d);
}
static void password_hash(unsigned char out[64],
    const unsigned char *salt, size_t salt_len,
    const char *user, const char *password) {
	size_t ul = strlen(user), pl = strlen(password);
	unsigned char *buf = (unsigned char *)malloc(ul + 1 + pl);
	unsigned char inner[64];
	if (!buf) { memset(out, 0, 64); return; }
	memcpy(buf, user, ul);
	buf[ul] = ':';
	memcpy(buf + ul + 1, password, pl);
	atv_sha512(inner, buf, ul + 1 + pl);
	memset(buf, 0, ul + 1 + pl);
	free(buf);
	atv_sha512_2(out, salt, salt_len, inner, 64);
	memset(inner, 0, sizeof inner);
}
static void multiplier(struct atv_srp *s, uint32_t *k) {
	unsigned char nbytes[ATV_SRP_NBYTES], gpad[ATV_SRP_NBYTES], kh[64];
	br_i31_encode(nbytes, ATV_SRP_NBYTES, s->N);
	memset(gpad, 0, sizeof gpad);
	gpad[ATV_SRP_NBYTES - 1] = 5;
	atv_sha512_2(kh, nbytes, ATV_SRP_NBYTES, gpad, ATV_SRP_NBYTES);
	dec(s, k, kh, 64);
	memset(kh, 0, sizeof kh);
}
static void scrambling(struct atv_srp *s, uint32_t *u,
    const unsigned char A[ATV_SRP_NBYTES],
    const unsigned char B[ATV_SRP_NBYTES]) {
	unsigned char ub[ATV_SRP_NBYTES * 2], uh[64];
	memcpy(ub, A, ATV_SRP_NBYTES);
	memcpy(ub + ATV_SRP_NBYTES, B, ATV_SRP_NBYTES);
	atv_sha512(uh, ub, sizeof ub);
	dec(s, u, uh, 64);
	memset(uh, 0, sizeof uh);
}
static void session_key(struct atv_srp *s, const uint32_t *S) {
	unsigned char sb[ATV_SRP_NBYTES];
	size_t n = encode_min(s, sb, S);
	atv_sha512(s->K, sb, n);
	s->K_len = 64;
	memset(sb, 0, sizeof sb);
}
static void proof(struct atv_srp *s, const char *username,
    const unsigned char A[ATV_SRP_NBYTES],
    const unsigned char B[ATV_SRP_NBYTES], unsigned char out[64]) {
	unsigned char nbytes[ATV_SRP_NBYTES], gpad[1];
	unsigned char hn[64], hg[64], hxor[64], hu[64];
	unsigned char abuf[ATV_SRP_NBYTES], bbuf[ATV_SRP_NBYTES];
	uint32_t ai[NW], bi[NW];
	struct atv_buf b;
	size_t i, alen, blen;
	br_i31_encode(nbytes, ATV_SRP_NBYTES, s->N);
	atv_sha512(hn, nbytes, ATV_SRP_NBYTES);
	/* H(g) hashes the minimal unsigned encoding of g (one byte for g=5),
	 * not the 384-byte padded group element. A and B are also minimal in
	 * the proof, matching srptools/pyatv. */
	gpad[0] = 5;
	atv_sha512(hg, gpad, 1);
	for (i = 0; i < 64; i++) hxor[i] = hn[i] ^ hg[i];
	atv_sha512(hu, username, strlen(username));
	dec(s, ai, A, ATV_SRP_NBYTES);
	dec(s, bi, B, ATV_SRP_NBYTES);
	alen = encode_min(s, abuf, ai);
	blen = encode_min(s, bbuf, bi);
	atv_buf_init(&b);
	atv_buf_put(&b, hxor, 64);
	atv_buf_put(&b, hu, 64);
	atv_buf_put(&b, s->salt, s->salt_len);
	atv_buf_put(&b, abuf, alen);
	atv_buf_put(&b, bbuf, blen);
	atv_buf_put(&b, s->K, 64);
	atv_sha512(out, b.data, b.len);
	atv_buf_free(&b);
	memset(abuf, 0, sizeof abuf);
	memset(bbuf, 0, sizeof bbuf);
}

/* H(A|M|K) hashes the minimal encoding of A, as the proof does. */
static void put_min(struct atv_buf *b, const unsigned char x[ATV_SRP_NBYTES]) {
	size_t i = 0;
	while (i < ATV_SRP_NBYTES - 1 && !x[i]) i++;
	atv_buf_put(b, x + i, ATV_SRP_NBYTES - i);
}

/* ======================================================= resumable modpow
 * The same fixed-window, constant-time sequence as br_i31_modpow_opt (window
 * 4 for this modulus and table), cut into single Montgomery multiplications
 * so the worker can answer the hub between slices. The accumulator is s->S
 * and the window table lives in s->tmp. */
static void mp_mul(struct atv_srp *s, uint32_t *d, const uint32_t *a,
    const uint32_t *b) {
	br_i31_montymul(d, a, b, s->N, n0i(s));
#ifdef ATV_TEST_MONTYMUL_US
	{
		struct timespec t0, t;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		do clock_gettime(CLOCK_MONOTONIC, &t);
		while ((t.tv_sec - t0.tv_sec) * 1000000L +
		    (t.tv_nsec - t0.tv_nsec) / 1000 < ATV_TEST_MONTYMUL_US);
	}
#endif
}
static void mp_begin(struct atv_srp *s, const uint32_t *base,
    const unsigned char *e, size_t elen) {
	memset(&s->mp, 0, sizeof s->mp);
	if (base != s->S) memcpy(s->S, base, nwords(s) * sizeof(uint32_t));
	memcpy(s->exp, e, elen);
	s->mp.elen = elen;
}
/* Returns 1 when s->S holds the result; spends *budget multiplications. */
static int mp_step(struct atv_srp *s, unsigned *budget) {
	struct atv_srp_mp *m = &s->mp;
	size_t mw = (s->N[0] + 63) >> 5, mlen = mw * sizeof(uint32_t);
	size_t mwlen = mw + (mw & 1), v;
	uint32_t *x = s->S, *t1 = s->tmp, *t2 = s->tmp + mwlen, *base;
	uint32_t u;
	for (;;) {
		switch (m->phase) {
		case 0:
			br_i31_to_monty(x, s->N);
			memcpy(t2 + mwlen, x, mlen);
			m->u = 2;
			m->phase = 1;
			break;
		case 1:
			if (m->u < (1u << WIN)) {
				if (!*budget) return 0;
				base = t2 + (m->u - 1) * mwlen;
				mp_mul(s, base + mwlen, base, x);
				m->u++;
				(*budget)--;
				break;
			}
			br_i31_zero(x, s->N[0]);
			x[(s->N[0] + 31) >> 5] = 1;
			br_i31_muladd_small(x, 0, s->N);
			m->phase = 2;
			break;
		case 2:
			if (m->acc_len <= 0 && m->epos >= m->elen) { m->phase = 5; break; }
			m->k = WIN;
			if (m->acc_len < WIN) {
				if (m->epos < m->elen) {
					m->acc = (m->acc << 8) | s->exp[m->epos++];
					m->acc_len += 8;
				} else {
					m->k = m->acc_len;
				}
			}
			m->bits = (m->acc >> (m->acc_len - m->k)) & ((1u << m->k) - 1);
			m->acc_len -= m->k;
			m->sq = 0;
			m->phase = 3;
			break;
		case 3:
			if (m->sq < m->k) {
				if (!*budget) return 0;
				mp_mul(s, t1, x, x);
				memcpy(x, t1, mlen);
				m->sq++;
				(*budget)--;
				break;
			}
			m->phase = 4;
			break;
		case 4:
			if (!*budget) return 0;
			br_i31_zero(t2, s->N[0]);
			base = t2 + mwlen;
			for (u = 1; u < (1u << m->k); u++) {
				uint32_t mask = -EQ(u, m->bits);
				for (v = 1; v < mwlen; v++) t2[v] |= mask & base[v];
				base += mwlen;
			}
			mp_mul(s, t1, x, t2);
			CCOPY(NEQ(m->bits, 0), x, t1, mlen);
			(*budget)--;
			m->phase = 2;
			break;
		case 5:
			br_i31_from_monty(x, s->N, n0i(s));
			m->phase = 6;
			return 1;
		default:
			return 1;
		}
	}
}

/* ================================================================== client */
void atv_srp_client_start_begin(struct atv_srp *s,
    const unsigned char private_value[64]) {
	load_N(s);
	s->is_server = 0;
	s->M_len = 0;
	mp_begin(s, s->g, private_value, 64);
}

int atv_srp_client_start_step(struct atv_srp *s, unsigned budget,
    unsigned char a_public[ATV_SRP_NBYTES]) {
	if (!budget) budget = UINT_MAX;
	if (!mp_step(s, &budget)) return 0;
	encode(s, a_public, s->S);
	memset(s->exp, 0, sizeof s->exp);
	return 1;
}

int atv_srp_client_start(struct atv_srp *s,
    unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char private_value[64]) {
	atv_srp_client_start_begin(s, private_value);
	atv_srp_client_start_step(s, 0, a_public);
	return 0;
}

void atv_srp_client_finish_begin(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_B[ATV_SRP_NBYTES],
    const unsigned char *salt, size_t salt_len,
    const char *username, const char *password,
    const unsigned char private_value[64]) {
	load_N(s);
	s->is_server = 0;
	s->M_len = 0;
	s->salt_len = salt_len <= sizeof s->salt ? salt_len : sizeof s->salt;
	memcpy(s->salt, salt, s->salt_len);
	snprintf(s->username, sizeof s->username, "%s", username);
	memcpy(s->own_A, a_public, ATV_SRP_NBYTES);
	memcpy(s->peer_B, server_B, ATV_SRP_NBYTES);
	memcpy(s->private_bytes, private_value, 64);
	password_hash(s->xhash, salt, salt_len, username, password);
	/* g^x first, then S */
	mp_begin(s, s->g, s->xhash, 64);
	s->stage = 1;
}

int atv_srp_client_finish_step(struct atv_srp *s, unsigned budget) {
	if (!budget) budget = UINT_MAX;
	if (s->stage == 1) {
		uint32_t k[NW], gx[NW], bval[NW], base[NW], u[NW], x[NW];
		uint32_t aexp[NW], ux[NW], aval[NW];
		unsigned char ebytes[ATV_SRP_NBYTES];
		if (!mp_step(s, &budget)) return 0;

		/* k*g^x mod N */
		memcpy(gx, s->S, nwords(s) * sizeof(uint32_t));
		multiplier(s, k);
		to_mont(s, gx);
		to_mont(s, k);
		mont_mul(s, gx, gx, k);
		from_mont(s, gx);

		/* base = B - k*g^x mod N */
		dec(s, bval, s->peer_B, ATV_SRP_NBYTES);
		sub_mod(s, base, bval, gx);

		/* exponent = a + u*x, below 2^1025, so the low bytes are all of it */
		scrambling(s, u, s->own_A, s->peer_B);
		dec(s, x, s->xhash, 64);
		memcpy(ux, x, nwords(s) * sizeof(uint32_t));
		to_mont(s, ux);
		to_mont(s, u);
		mont_mul(s, ux, ux, u);
		from_mont(s, ux);
		dec(s, aval, s->private_bytes, 64);
		add_mod(s, aexp, ux, aval);
		br_i31_encode(ebytes, ATV_SRP_NBYTES, aexp);

		/* S = base^exp mod N */
		mp_begin(s, base, ebytes + ATV_SRP_NBYTES - ATV_SRP_EXP_BYTES,
		    ATV_SRP_EXP_BYTES);
		memset(ebytes, 0, sizeof ebytes);
		memset(aexp, 0, sizeof aexp);
		memset(aval, 0, sizeof aval);
		memset(x, 0, sizeof x);
		memset(ux, 0, sizeof ux);
		s->stage = 2;
	}
	if (s->stage == 2) {
		if (!mp_step(s, &budget)) return 0;
		session_key(s, s->S);
		proof(s, s->username, s->own_A, s->peer_B, s->M);
		s->M_len = 64;
		memset(s->xhash, 0, sizeof s->xhash);
		memset(s->exp, 0, sizeof s->exp);
		memset(s->private_bytes, 0, sizeof s->private_bytes);
		s->stage = 3;
	}
	return s->stage == 3;
}

int atv_srp_client_finish(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_B[ATV_SRP_NBYTES],
    const unsigned char *salt, size_t salt_len,
    const char *username, const char *password,
    const unsigned char private_value[64]) {
	atv_srp_client_finish_begin(s, a_public, server_B, salt, salt_len,
	    username, password, private_value);
	atv_srp_client_finish_step(s, 0);
	return 0;
}

int atv_srp_client_verify(struct atv_srp *s,
    const unsigned char a_public[ATV_SRP_NBYTES],
    const unsigned char server_proof[64], size_t proof_len) {
	unsigned char expect[64];
	struct atv_buf b;
	uint32_t diff = 0;
	size_t i;
	if (proof_len != 64 || !s->M_len) return 0;
	atv_buf_init(&b);
	put_min(&b, a_public);
	atv_buf_put(&b, s->M, 64);
	atv_buf_put(&b, s->K, 64);
	atv_sha512(expect, b.data, b.len);
	atv_buf_free(&b);
	for (i = 0; i < 64; i++) diff |= (uint32_t)(expect[i] ^ server_proof[i]);
	memset(expect, 0, sizeof expect);
	return diff == 0;
}

/* ================================================================== server */
int atv_srp_server_start(struct atv_srp *s, unsigned char salt[16],
    const char *username, const char *password,
    unsigned char server_B[ATV_SRP_NBYTES],
    const unsigned char private_value[64]) {
	uint32_t k[NW], v[NW], gb[NW];
	unsigned char xhash[64];
	load_N(s);
	s->is_server = 1;
	memcpy(s->salt, salt, 16);
	s->salt_len = 16;
	memcpy(s->private_bytes, private_value, 64);
	memcpy(s->b, private_value, 32);
	snprintf(s->username, sizeof s->username, "%s", username);
	password_hash(xhash, s->salt, 16, username, password);
	/* v = g^x mod N */
	memcpy(v, s->g, nwords(s) * sizeof(uint32_t));
	memset(s->tmpx, 0, ATV_SRP_NBYTES + 64);
	br_i31_encode(s->tmpx, ATV_SRP_NBYTES, v);
	memcpy(s->tmpx + ATV_SRP_NBYTES, xhash, 64);
	br_i31_decode(v, s->tmpx, ATV_SRP_NBYTES);
	v[0] = s->N[0];
	br_i31_modpow_opt(v, s->tmpx + ATV_SRP_NBYTES, 64, s->N, n0i(s),
	    s->tmp, TMP_WORDS);
	memcpy(s->v, v, nwords(s) * sizeof(uint32_t));
	/* B = (k*v + g^b) mod N */
	multiplier(s, k);
	to_mont(s, k);
	to_mont(s, v);
	mont_mul(s, v, v, k);
	from_mont(s, v);
	memcpy(gb, s->g, nwords(s) * sizeof(uint32_t));
	br_i31_modpow_opt(gb, private_value, 64, s->N, n0i(s),
	    s->tmp, TMP_WORDS);
	add_mod(s, v, v, gb);
	memcpy(s->B, v, nwords(s) * sizeof(uint32_t));
	encode(s, server_B, v);
	memset(xhash, 0, sizeof xhash);
	return 0;
}

int atv_srp_server_finish(struct atv_srp *s,
    const unsigned char client_A[ATV_SRP_NBYTES],
    const unsigned char client_proof[64], size_t proof_len) {
	uint32_t u[NW], av[NW], v[NW], base[NW];
	unsigned char bb[ATV_SRP_NBYTES], uh[64];
	uint32_t diff = 0;
	size_t i;

	if (proof_len != 64) return 0;
	encode(s, bb, s->B);
	scrambling(s, u, client_A, bb);
	/* v^u */
	memcpy(v, s->v, nwords(s) * sizeof(uint32_t));
	{
		unsigned char ub[ATV_SRP_NBYTES * 2];
		memcpy(ub, client_A, ATV_SRP_NBYTES);
		memcpy(ub + ATV_SRP_NBYTES, bb, ATV_SRP_NBYTES);
		atv_sha512(uh, ub, sizeof ub);
	}
	br_i31_modpow_opt(v, uh, 64, s->N, n0i(s),
	    s->tmp, TMP_WORDS);
	/* S = (A * v^u)^b mod N */
	dec(s, av, client_A, ATV_SRP_NBYTES);
	to_mont(s, av);
	to_mont(s, v);
	mont_mul(s, base, av, v);
	from_mont(s, base);
	br_i31_modpow_opt(base, s->private_bytes, 64, s->N, n0i(s),
	    s->tmp, TMP_WORDS);
	session_key(s, base);
	proof(s, s->username, client_A, bb, s->M);
	s->M_len = 64;
	for (i = 0; i < 64; i++) diff |= (uint32_t)(s->M[i] ^ client_proof[i]);
	return diff == 0;
}

int atv_srp_server_proof(struct atv_srp *s,
    const unsigned char client_A[ATV_SRP_NBYTES],
    unsigned char out[64]) {
	struct atv_buf b;
	atv_buf_init(&b);
	put_min(&b, client_A);
	atv_buf_put(&b, s->M, 64);
	atv_buf_put(&b, s->K, 64);
	atv_sha512(out, b.data, b.len);
	atv_buf_free(&b);
	return 0;
}