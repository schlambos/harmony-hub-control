/*
 * worker_tls.c — BearSSL TLS 1.2 client context with self-signed and pinned-SHA256
 * X.509 modes for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#include "worker_tls.h"

#include <string.h>

static void tls_start_chain(const br_x509_class **ctx, const char *server_name) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	(void)server_name;
	c->index = 0;
	memset(&c->pkey, 0, sizeof c->pkey);
}

static void tls_start_cert(const br_x509_class **ctx, uint32_t length) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	(void)length;
	if (c->index == 0) {
		br_x509_decoder_init(&c->dc, NULL, NULL);
		if (c->mode == WORKER_TLS_PINNED_SHA256) br_sha256_init(&c->sha256_ctx);
	}
}

static void tls_append(const br_x509_class **ctx, const unsigned char *buf, size_t len) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	if (c->index == 0) {
		br_x509_decoder_push(&c->dc, buf, len);
		if (c->mode == WORKER_TLS_PINNED_SHA256) br_sha256_update(&c->sha256_ctx, buf, len);
	}
}

static void tls_end_cert(const br_x509_class **ctx) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	c->index++;
}

static unsigned tls_end_chain(const br_x509_class **ctx) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	if (c->index == 0) return BR_ERR_X509_EMPTY_CHAIN;
	if (c->mode == WORKER_TLS_PINNED_SHA256) {
		unsigned char digest[32];
		br_sha256_out(&c->sha256_ctx, digest);
		unsigned diff = 0;
		for (size_t i = 0; i < 32; i++) diff |= digest[i] ^ c->expected_sha256[i];
		if (diff != 0) return BR_ERR_X509_NOT_TRUSTED;
	}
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

static const br_x509_pkey *tls_get_pkey(const br_x509_class *const *ctx, unsigned *usages) {
	struct worker_tls_x509 *c = (struct worker_tls_x509 *)ctx;
	if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
	return &c->pkey;
}

static const br_x509_class tls_x509_vtable = {
	sizeof(struct worker_tls_x509),
	tls_start_chain,
	tls_start_cert,
	tls_append,
	tls_end_cert,
	tls_end_chain,
	tls_get_pkey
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

int worker_tls_init(struct worker_tls *tls, enum worker_tls_mode mode,
                    const unsigned char *pin_sha256, struct w_prng *prng,
                    const char *server_name) {
	if (!tls) return -1;
	ssl_profile(&tls->cc);

	unsigned char entropy[32];
	if (prng) {
		w_prng_bytes(prng, entropy, sizeof entropy);
	} else {
		struct w_prng tmp;
		w_prng_init(&tmp);
		w_prng_bytes(&tmp, entropy, sizeof entropy);
	}
	br_ssl_engine_inject_entropy(&tls->cc.eng, entropy, sizeof entropy);
	w_secure_zero(entropy, sizeof entropy);

	memset(&tls->x509, 0, sizeof tls->x509);
	tls->x509.vtable = &tls_x509_vtable;
	tls->x509.mode = mode;
	if (mode == WORKER_TLS_PINNED_SHA256) {
		if (!pin_sha256) return -1;
		memcpy(tls->x509.expected_sha256, pin_sha256, 32);
	}
	br_ssl_engine_set_x509(&tls->cc.eng, &tls->x509.vtable);
	br_ssl_engine_set_buffer(&tls->cc.eng, tls->iobuf, sizeof tls->iobuf, 1);
	if (!br_ssl_client_reset(&tls->cc, server_name, 0)) return -1;
	return 0;
}
