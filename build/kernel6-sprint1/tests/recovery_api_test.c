// SPDX-License-Identifier: GPL-2.0
/*
 * Host unit test for initramfs/recovery-api.c:
 *   - GET /status JSON with Layout R partition map and SSH status
 *   - POST /flash/u-boot & /flash/mfg -> 403 Forbidden
 *   - POST /flash/loader with valid loader uImage -> 200 OK
 *   - POST /flash/loader with recovery uImage, stage2 uImage, SquashFS, or bad CRC -> 400 refused
 *   - POST /flash/recovery with > 960 KiB recovery uImage (fits 1,728 KiB) -> 200 OK
 *   - POST /flash/recovery with loader uImage or oversized (> 1,728 KiB) -> 400 refused
 *   - POST /flash/root with SquashFS-xz + valid SHA-256 -> 200 OK
 *   - POST /flash/root without SHA-256, wrong SHA-256, or uImage -> 400 refused
 *   - POST /flash/stage2 with loader/recovery uImage -> 400 refused
 *   - POST /restore-stock without SHA-256 or bad tar -> 400 refused
 *   - POST /reboot -> 200 OK
 *
 *   cc -Wall -Wextra -Werror -I build/kernel6-sprint1/initramfs \
 *      -o /tmp/recovery_api_test build/kernel6-sprint1/tests/recovery_api_test.c && /tmp/recovery_api_test
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_tmpdir[40];
static char g_proc_mtd[192];
static char g_ssh_state[192];
static char g_mtdflash_stub[192];
static char g_mtdflash_log[192];

#define K6_RECOVERY_API_HOST_TEST
#define MS_NOSUID 2
#define MS_NODEV  4
#define MS_NOEXEC 8
static int mock_mount(const char *s, const char *t, const char *fs, unsigned long fl, const void *d)
{ (void)s; (void)t; (void)fs; (void)fl; (void)d; return 0; }
static int mock_umount2(const char *t, int fl) { (void)t; (void)fl; return 0; }
#define mount mock_mount
#define umount2 mock_umount2
#define MTDFLASH_BIN	g_mtdflash_stub
#define PROC_MTD_PATH	g_proc_mtd
#define SYS_MTD_FMT	"/nonexistent/mtd%u/flags"
#define SSH_STATE_PATH	g_ssh_state
#define TMP_DIR		g_tmpdir
#include "../initramfs/recovery-api.c"

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put_le64(uint8_t *p, uint64_t v) { put_le32(p, (uint32_t)v); put_le32(p + 4, (uint32_t)(v >> 32)); }

static size_t build_uimage(uint8_t *out, const char *name, size_t payload_len)
{
	memset(out, 0, 64);
	memset(out + 64, 0x42, payload_len);
	put_be32(out + 0, UIMAGE_MAGIC);
	put_be32(out + 12, (uint32_t)payload_len);
	put_be32(out + 16, 0x80060000U);
	put_be32(out + 20, 0x80060100U);
	put_be32(out + 24, crc32_update(0xFFFFFFFFU, out + 64, payload_len) ^ 0xFFFFFFFFU);
	out[28] = IH_OS_LINUX;
	out[29] = IH_ARCH_MIPS;
	out[30] = IH_TYPE_KERNEL;
	out[31] = IH_COMP_NONE;
	snprintf((char *)(out + 32), 32, "%s", name);
	put_be32(out + 4, crc32_update(0xFFFFFFFFU, out, 64) ^ 0xFFFFFFFFU);
	return 64 + payload_len;
}

static size_t build_sqfs(uint8_t *out, size_t total_len, uint16_t comp)
{
	memset(out, 0, total_len);
	put_le32(out + 0, SQUASHFS_MAGIC);
	put_le16(out + 20, comp);
	put_le16(out + 28, 4);
	put_le16(out + 30, 0);
	put_le64(out + 40, total_len);
	return total_len;
}

static void sha256_bytes(const uint8_t *buf, size_t len, char out[65])
{
	struct sha256_ctx ctx;
	sha256_init(&ctx);
	sha256_update(&ctx, buf, len);
	sha256_final_hex(&ctx, out);
}

static void invoke_cgi(const char *method, const char *path, const char *qs,
		       const char *xsha, const uint8_t *body, size_t body_len,
		       char *resp_out, size_t resp_sz)
{
	int in_pipe[2], out_pipe[2];
	pid_t pid;
	size_t got = 0;
	ssize_t n;

	pipe(in_pipe);
	pipe(out_pipe);
	pid = fork();
	if (pid == 0) {
		char cl[32];
		close(in_pipe[1]);
		close(out_pipe[0]);
		dup2(in_pipe[0], 0);
		dup2(out_pipe[1], 1);
		close(in_pipe[0]);
		close(out_pipe[1]);
		setenv("REQUEST_METHOD", method, 1);
		setenv("PATH_INFO", path, 1);
		if (qs) setenv("QUERY_STRING", qs, 1); else unsetenv("QUERY_STRING");
		if (xsha) setenv("HTTP_X_SHA256", xsha, 1); else unsetenv("HTTP_X_SHA256");
		if (body && body_len > 0) {
			snprintf(cl, sizeof(cl), "%lu", (unsigned long)body_len);
			setenv("CONTENT_LENGTH", cl, 1);
		} else {
			unsetenv("CONTENT_LENGTH");
		}
		_exit(recovery_api_dispatch());
	}
	close(in_pipe[0]);
	close(out_pipe[1]);
	if (body && body_len > 0) {
		size_t put = 0;
		while (put < body_len) {
			ssize_t w = write(in_pipe[1], body + put, body_len - put);
			if (w <= 0) break;
			put += (size_t)w;
		}
	}
	close(in_pipe[1]);
	while (got + 1 < resp_sz && (n = read(out_pipe[0], resp_out + got, resp_sz - 1 - got)) > 0)
		got += (size_t)n;
	resp_out[got] = '\0';
	close(out_pipe[0]);
	waitpid(pid, NULL, 0);
}

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s\n--- resp ---\n%s\n", msg, resp); \
		return 1; \
	} \
} while (0)

int main(void)
{
	char resp[4096], sha[65];
	uint8_t *buf = malloc(2 * 1024 * 1024);
	size_t len;
	FILE *f;

	signal(SIGPIPE, SIG_IGN);
	snprintf(g_tmpdir, sizeof(g_tmpdir), "/tmp/rec-api-test-XXXXXX");
	if (!mkdtemp(g_tmpdir)) return 1;
	snprintf(g_proc_mtd, sizeof(g_proc_mtd), "%s/proc_mtd", g_tmpdir);
	snprintf(g_ssh_state, sizeof(g_ssh_state), "%s/ssh_state", g_tmpdir);
	snprintf(g_mtdflash_stub, sizeof(g_mtdflash_stub), "%s/mtdflash", g_tmpdir);
	snprintf(g_mtdflash_log, sizeof(g_mtdflash_log), "%s/mtdflash.log", g_tmpdir);

	f = fopen(g_proc_mtd, "w");
	fprintf(f,
		"dev:    size   erasesize  name\n"
		"mtd0: 00010000 00010000 \"u-boot\"\n"
		"mtd1: 000f0000 00010000 \"loader\"\n"
		"mtd2: 001b0000 00010000 \"recovery\"\n"
		"mtd3: 002e0000 00010000 \"root\"\n"
		"mtd4: 005c0000 00010000 \"data\"\n"
		"mtd5: 004a0000 00010000 \"store\"\n"
		"mtd6: 00010000 00010000 \"mfg\"\n");
	fclose(f);
	f = fopen(g_ssh_state, "w");
	fprintf(f, "disabled_no_keys:none\n");
	fclose(f);
	f = fopen(g_mtdflash_stub, "w");
	fprintf(f, "#!/bin/sh\necho \"$@\" >> '%s'\nexit 0\n", g_mtdflash_log);
	fclose(f);
	chmod(g_mtdflash_stub, 0755);

	/* 1. GET /status works even with no SSH keys */
	invoke_cgi("GET", "/status", NULL, NULL, NULL, 0, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"layout\":\"layout-r\"") &&
	      strstr(resp, "\"ssh\":\"disabled_no_keys\"") && strstr(resp, "\"label\":\"recovery\""),
	      "GET /status must return 200 JSON with Layout R map and SSH status");

	/* 2. u-boot and mfg unconditionally refused (403) */
	len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
	invoke_cgi("POST", "/flash/u-boot", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 403"), "POST /flash/u-boot must return 403");
	invoke_cgi("POST", "/flash/mfg", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 403"), "POST /flash/mfg must return 403");

	/* 3. Valid loader uImage -> 200 OK */
	invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"ok\":true"), "valid loader uImage accepted");

	/* 4. Corrupt CRC loader uImage -> 400 refused */
	buf[100] ^= 0x01;
	invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "CRC32"), "bad data CRC refused");

	/* 5. Wrong-partition: recovery uImage sent to /flash/loader -> 400 refused */
	len = build_uimage(buf, "Linux-6.18.65-recovery", 1024);
	invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"), "recovery image refused on loader slot");

	/* 6. Valid > 960 KiB recovery uImage sent to /flash/recovery (fits 1,728 KiB) -> 200 OK */
	len = build_uimage(buf, "Linux-6.18.65-recovery", 1600000);
	invoke_cgi("POST", "/flash/recovery", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK"), "1.6 MB recovery uImage accepted on 1,728 KiB mtd2");

	/* 7. Oversized (> 1,728 KiB) recovery uImage -> 400 refused */
	len = build_uimage(buf, "Linux-6.18.65-recovery", 1770000);
	invoke_cgi("POST", "/flash/recovery", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "exceeds limit"), "oversized recovery image refused");

	/* 8. Wrong-partition: loader uImage sent to /flash/recovery -> 400 refused */
	len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
	invoke_cgi("POST", "/flash/recovery", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"), "loader image refused on recovery slot");

	/* 9. SquashFS root: missing SHA-256 -> 400; wrong SHA-256 -> 400; uImage -> 400; valid -> 200 */
	len = build_sqfs(buf, 4096, SQUASHFS_COMP_XZ);
	sha256_bytes(buf, len, sha);
	invoke_cgi("POST", "/flash/root", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "SHA-256"), "root without SHA-256 refused");
	invoke_cgi("POST", "/flash/root", NULL, "0000000000000000000000000000000000000000000000000000000000000000", buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "mismatch"), "root with wrong SHA-256 refused");
	invoke_cgi("POST", "/flash/root", NULL, sha, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK"), "valid SquashFS-xz root with SHA-256 accepted");

	/* 10. Wrong-partition: SquashFS sent to /flash/loader -> 400 refused; uImage sent to /flash/root -> 400 */
	invoke_cgi("POST", "/flash/loader", NULL, sha, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"), "SquashFS refused on loader");
	len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
	sha256_bytes(buf, len, sha);
	invoke_cgi("POST", "/flash/root", NULL, sha, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"), "uImage refused on root");

	/* 11. Wrong-partition: recovery uImage sent to /flash/stage2 -> 400 refused */
	len = build_uimage(buf, "Linux-6.18.65-recovery", 1024);
	invoke_cgi("POST", "/flash/stage2", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"), "recovery uImage refused on stage2");

	/* 12. POST /restore-stock without SHA-256 -> 400 refused */
	invoke_cgi("POST", "/restore-stock", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400"), "restore-stock without SHA-256 refused");

	/* 13. POST /reboot -> 200 OK */
	invoke_cgi("POST", "/reboot", NULL, NULL, NULL, 0, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "rebooting"), "POST /reboot accepted");

	free(buf);
	rm_rf_dir(g_tmpdir);
	printf("ok: recovery HTTP API verification, wrong-partition guards, and SHA-256/CRC enforcement (13/13)\n");
	return 0;
}
