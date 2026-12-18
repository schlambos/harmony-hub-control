/*
 * worker_util.h — Time, encoding, PRNG, and validation helpers for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_UTIL_H
#define WORKER_SDK_UTIL_H

#include <stddef.h>
#include <stdint.h>

struct w_prng {
	uint64_t state;
};

int64_t w_now_ms(void);

static inline void w_secure_zero(void *p, size_t n) {
	volatile unsigned char *v = (volatile unsigned char *)p;
	while (n--) *v++ = 0;
}

static inline unsigned w_be16(const unsigned char *p) {
	return ((unsigned)p[0] << 8) | p[1];
}

static inline void w_put_be16(unsigned char *p, unsigned v) {
	p[0] = (unsigned char)(v >> 8);
	p[1] = (unsigned char)v;
}

static inline uint32_t w_be32(const unsigned char *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static inline void w_put_be32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v >> 24);
	p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8);
	p[3] = (unsigned char)v;
}

static inline int w_hex_nibble(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

void w_hex_encode(char *out, const unsigned char *in, size_t len);
int w_hex_decode(const char *hex, unsigned char *out, size_t out_len);

size_t w_b64_encode(char *out, const unsigned char *in, size_t len);
int w_b64_decode(const char *in, size_t len, unsigned char *out, size_t cap, size_t *outlen);

void w_prng_init(struct w_prng *p);
void w_prng_seed(struct w_prng *p, const void *data, size_t len);
int w_prng_seed_hex(struct w_prng *p, const char *hex);
void w_prng_bytes(struct w_prng *p, unsigned char *out, size_t len);

int w_valid_ipv4(const char *s);
int w_valid_id(const char *id, const char *prefix, size_t max_cap);
int w_normalize_mac(const char *in, char out[18]);
void w_sanitize_name(char *s);
uint32_t w_fnv1a(const char *s);

#endif
