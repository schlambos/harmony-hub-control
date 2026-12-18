/*
 * worker_util.c — Time, encoding, PRNG, and validation helpers for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "worker_util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int64_t w_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void w_hex_encode(char *out, const unsigned char *in, size_t len) {
	static const char hx[] = "0123456789abcdef";
	for (size_t i = 0; i < len; i++) {
		out[2 * i] = hx[in[i] >> 4];
		out[2 * i + 1] = hx[in[i] & 15];
	}
	out[2 * len] = 0;
}

int w_hex_decode(const char *hex, unsigned char *out, size_t out_len) {
	if (!hex || strlen(hex) != out_len * 2) return -1;
	for (size_t i = 0; i < out_len; i++) {
		int hi = w_hex_nibble((unsigned char)hex[2 * i]);
		int lo = w_hex_nibble((unsigned char)hex[2 * i + 1]);
		if (hi < 0 || lo < 0) return -1;
		out[i] = (unsigned char)((hi << 4) | lo);
	}
	return 0;
}

size_t w_b64_encode(char *out, const unsigned char *in, size_t len) {
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		unsigned v = (unsigned)in[i] << 16;
		if (i + 1 < len) v |= (unsigned)in[i + 1] << 8;
		if (i + 2 < len) v |= (unsigned)in[i + 2];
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

int w_b64_decode(const char *in, size_t len, unsigned char *out, size_t cap, size_t *outlen) {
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

static uint64_t xorshift64(uint64_t x) {
	if (!x) x = 0x9e3779b97f4a7c15ULL;
	x ^= x >> 12;
	x ^= x << 25;
	x ^= x >> 27;
	return x * 0x2545F4914F6CDD1DULL;
}

void w_prng_init(struct w_prng *p) {
	uint64_t t = (uint64_t)w_now_ms();
	uint64_t pid = (uint64_t)getpid();
	p->state = xorshift64((t << 20) ^ (pid << 16) ^ 0x9e3779b97f4a7c15ULL);
}

void w_prng_seed(struct w_prng *p, const void *data, size_t len) {
	const unsigned char *b = data;
	if (!p->state) w_prng_init(p);
	uint64_t h = p->state;
	for (size_t i = 0; i < len; i++) {
		h ^= (uint64_t)b[i] << ((i & 7) * 8);
		if ((i & 7) == 7 || i + 1 == len) h = xorshift64(h);
	}
	p->state = h ? h : 0x9e3779b97f4a7c15ULL;
}

int w_prng_seed_hex(struct w_prng *p, const char *hex) {
	unsigned char seed[32];
	if (w_hex_decode(hex, seed, sizeof seed) < 0) return -1;
	w_prng_seed(p, seed, sizeof seed);
	w_secure_zero(seed, sizeof seed);
	return 0;
}

void w_prng_bytes(struct w_prng *p, unsigned char *out, size_t len) {
	if (!p->state) w_prng_init(p);
	size_t i = 0;
	while (i < len) {
		p->state = xorshift64(p->state);
		uint64_t v = p->state;
		for (int k = 0; k < 8 && i < len; k++) {
			out[i++] = (unsigned char)(v & 0xff);
			v >>= 8;
		}
	}
}

int w_valid_ipv4(const char *s) {
	if (!s || !*s || strlen(s) > 15) return 0;
	struct in_addr a;
	return inet_pton(AF_INET, s, &a) == 1;
}

int w_valid_id(const char *id, const char *prefix, size_t max_cap) {
	size_t plen = prefix ? strlen(prefix) : 0;
	size_t n = id ? strlen(id) : 0;
	if (n < plen + 4 || n >= max_cap) return 0;
	if (plen && strncmp(id, prefix, plen) != 0) return 0;
	for (size_t i = plen; i < n; i++)
		if (!isxdigit((unsigned char)id[i]) || isupper((unsigned char)id[i])) return 0;
	return 1;
}

int w_normalize_mac(const char *in, char out[18]) {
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
			int hi = w_hex_nibble((unsigned char)in[i * 3]);
			int lo = w_hex_nibble((unsigned char)in[i * 3 + 1]);
			if (hi < 0 || lo < 0) return -1;
			if (i < 5 && in[i * 3 + 2] != sep) return -1;
			b[i] = (unsigned char)((hi << 4) | lo);
		}
	} else if (len == 12) {
		for (int i = 0; i < 6; i++) {
			int hi = w_hex_nibble((unsigned char)in[i * 2]);
			int lo = w_hex_nibble((unsigned char)in[i * 2 + 1]);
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

void w_sanitize_name(char *s) {
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7f || *s == '"' || *s == '\\') *s = ' ';
}

uint32_t w_fnv1a(const char *s) {
	uint32_t h = 2166136261u;
	for (; *s; s++) {
		h ^= (unsigned char)*s;
		h *= 16777619u;
	}
	return h;
}
