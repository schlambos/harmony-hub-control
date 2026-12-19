// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Host unit test for initramfs/unlzma.h: compresses test buffers with system
 * xz (--format=lzma), patches the 8-byte uncompressed size like build.sh, and
 * checks exact round-trip decoding plus rejection of truncated/corrupt input.
 *
 *   cc -Wall -Wextra -Werror -I build/kernel6-sprint1/initramfs \
 *      -o /tmp/unlzma_test build/kernel6-sprint1/tests/unlzma_test.c && /tmp/unlzma_test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "unlzma.h"

static const char *test_xz_opts = "--lzma1=preset=6,dict=8MiB";
static int test_expect_props = -1;

static int test_with_xz(void)
{
	static uint8_t src[131072], comp[140000], out[131072];
	char in_path[64], lz_path[64], cmd[256];
	FILE *f;
	size_t clen, olen = 0;
	uint64_t sz;
	int rc;

	/* Structured + pseudo-random payload exercising literals, short/long matches, and reps. */
	uint32_t x = 0x12345678U;
	for (size_t i = 0; i < sizeof(src); i++) {
		if ((i & 255) < 128)
			src[i] = (uint8_t)("Harmony-k6-loader-test-pattern!!"[i & 31]);
		else {
			x = x * 1664525U + 1013904223U;
			src[i] = (uint8_t)(x >> 24);
		}
	}

	snprintf(in_path, sizeof(in_path), "/tmp/k6-unlzma-%ld.bin", (long)getpid());
	snprintf(lz_path, sizeof(lz_path), "/tmp/k6-unlzma-%ld.lzma", (long)getpid());
	f = fopen(in_path, "wb");
	if (!f)
		return -1;
	fwrite(src, 1, sizeof(src), f);
	fclose(f);

	snprintf(cmd, sizeof(cmd),
		 "xz --format=lzma %s -c %s > %s",
		 test_xz_opts, in_path, lz_path);
	rc = system(cmd);
	remove(in_path);
	if (rc != 0) {
		remove(lz_path);
		fprintf(stderr, "FAIL: xz command failed\n");
		return -1;
	}

	f = fopen(lz_path, "rb");
	if (!f)
		return -1;
	clen = fread(comp, 1, sizeof(comp), f);
	fclose(f);
	remove(lz_path);
	if (clen < UNLZMA_HDR_SIZE + 5)
		return -1;
	if (test_expect_props >= 0 && comp[0] != (uint8_t)test_expect_props) {
		fprintf(stderr, "FAIL: LZMA props byte is 0x%02x, expected 0x%02x\n",
			comp[0], test_expect_props);
		return -1;
	}

	/* 1. Unknown-size stream (end-marker terminated, as emitted directly by xz -c). */
	if (unlzma_decode(comp, clen, out, sizeof(out), &olen) != 0 ||
	    olen != sizeof(src) || memcmp(out, src, sizeof(src)) != 0) {
		fprintf(stderr, "FAIL: unknown-size LZMA decode mismatch (olen=%zu)\n", olen);
		return -1;
	}

	/* 2. Known-size stream (8-byte LE size patched into header, as build.sh produces). */
	sz = sizeof(src);
	for (int i = 0; i < 8; i++)
		comp[5 + i] = (uint8_t)((sz >> (8 * i)) & 0xffU);
	memset(out, 0, sizeof(out));
	olen = 0;
	if (unlzma_decode(comp, clen, out, sizeof(out), &olen) != 0 ||
	    olen != sizeof(src) || memcmp(out, src, sizeof(src)) != 0) {
		fprintf(stderr, "FAIL: known-size LZMA decode mismatch (olen=%zu)\n", olen);
		return -1;
	}

	/* 3. Truncated stream must fail cleanly. */
	if (unlzma_decode(comp, clen / 2, out, sizeof(out), &olen) == 0) {
		fprintf(stderr, "FAIL: truncated LZMA stream unexpectedly succeeded\n");
		return -1;
	}

	/* 4. Buffer too small for declared size must fail cleanly. */
	if (unlzma_decode(comp, clen, out, sizeof(src) - 1, &olen) == 0) {
		fprintf(stderr, "FAIL: undersized output buffer unexpectedly succeeded\n");
		return -1;
	}

	/* 5. Invalid properties byte must fail cleanly. */
	comp[0] = 0xff;
	if (unlzma_decode(comp, clen, out, sizeof(out), &olen) == 0) {
		fprintf(stderr, "FAIL: invalid LZMA props unexpectedly succeeded\n");
		return -1;
	}

	printf("ok: unlzma bounded LZMA1 decode (128 KiB round-trip + error bounds)\n");
	return 0;
}

int main(void)
{
	if (test_with_xz() != 0)
		return 1;
	/* The hub images use LZMA1 lc=1,lp=2,pb=2 (props 0x6d, lc+lp=3): the
	 * bounded loader decoder must round-trip that stream too. */
	test_xz_opts = "--lzma1=preset=9e,dict=8MiB,lc=1,lp=2,pb=2";
	test_expect_props = 0x6d;
	return test_with_xz() == 0 ? 0 : 1;
}
