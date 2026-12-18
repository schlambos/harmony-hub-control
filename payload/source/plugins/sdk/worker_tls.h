/*
 * worker_tls.h — BearSSL client context wrapper (self-signed & pinned-cert modes)
 * for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_TLS_H
#define WORKER_SDK_TLS_H

#include <stddef.h>
#include <stdint.h>

#include "bearssl.h"
#include "worker_util.h"

enum worker_tls_mode {
	WORKER_TLS_SELF_SIGNED = 0,
	WORKER_TLS_PINNED_SHA256 = 1
};

struct worker_tls_x509 {
	const br_x509_class *vtable;
	int index;
	int mode;
	unsigned char expected_sha256[32];
	br_sha256_context sha256_ctx;
	br_x509_decoder_context dc;
	br_x509_pkey pkey;
	unsigned char n[512], e[8];
	unsigned char q[256];
};

struct worker_tls {
	br_ssl_client_context cc;
	struct worker_tls_x509 x509;
	unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
};

int worker_tls_init(struct worker_tls *tls, enum worker_tls_mode mode,
                    const unsigned char *pin_sha256, struct w_prng *prng,
                    const char *server_name);

#endif
