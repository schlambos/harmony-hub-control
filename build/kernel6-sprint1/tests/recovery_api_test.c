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
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_tmpdir[40];
static char g_proc_mtd[192];
static char g_proc_mounts[192];
static char g_ssh_state[192];
static char g_mtdflash_stub[192];
static char g_mtdflash_log[192];

#define K6_RECOVERY_API_HOST_TEST
/* Upload idle timeout, shortened by the stall case so it does not wait 60 s. */
static int g_upload_idle_ms = 60000;
#define UPLOAD_IDLE_TIMEOUT_MS	g_upload_idle_ms
/* Declare one byte more than is sent and keep the CGI's stdin open. */
static int g_stall;
#define MS_RDONLY 1
#define MS_NOSUID 2
#define MS_NODEV  4
#define MS_NOEXEC 8
/* Quiesce fault injection, armed per restore case and inherited by the
 * forked CGI child. All zero (no fault) for the other endpoints. */
static int g_mount_fail_rw, g_mount_fail_ro, g_umount_fail;
static int g_opendir_fail_boot;
static int g_stat_fail_boot; /* 1 = EIO on boot pointers, 2 = EIO on the verify stat only */
static int g_stat_seen_active, g_stat_seen_previous;
static int g_rename_fail_previous;
static int mock_mount(const char *s, const char *t, const char *fs, unsigned long fl, const void *d)
{
	(void)s; (void)t; (void)fs; (void)d;
	if ((fl & MS_RDONLY) ? g_mount_fail_ro : g_mount_fail_rw) { errno = EIO; return -1; }
	return 0;
}
static int mock_umount2(const char *t, int fl)
{
	(void)t; (void)fl;
	if (g_umount_fail) { errno = EBUSY; return -1; }
	return 0;
}
static DIR *mock_opendir(const char *path)
{
	if (g_opendir_fail_boot && strstr(path, "rec-store/kernel6/boot")) { errno = EIO; return NULL; }
	return opendir(path);
}
static int mock_stat(const char *path, struct stat *st)
{
	if (g_stat_fail_boot && strstr(path, "rec-store/kernel6/boot/")) {
		int *seen = strstr(path, "/previous") ? &g_stat_seen_previous : &g_stat_seen_active;
		(*seen)++;
		if (g_stat_fail_boot == 1 || *seen >= 2) { errno = EIO; return -1; }
	}
	return stat(path, st);
}
static int mock_rename(const char *oldp, const char *newp)
{
	if (g_rename_fail_previous && strstr(oldp, "rec-store/kernel6/boot/previous")) { errno = EIO; return -1; }
	return rename(oldp, newp);
}
#define mount mock_mount
#define umount2 mock_umount2
#define opendir(path) mock_opendir(path)
#define stat(path, st) mock_stat(path, st)
#define rename(oldp, newp) mock_rename(oldp, newp)
#define MTDFLASH_BIN	g_mtdflash_stub
#define PROC_MTD_PATH	g_proc_mtd
#define PROC_MOUNTS_PATH	g_proc_mounts
#define SYS_MTD_FMT	"/nonexistent/mtd%u/flags"
#define SSH_STATE_PATH	g_ssh_state
#define TMP_DIR		g_tmpdir
#define MTD_DEV_DIR	g_tmpdir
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
			snprintf(cl, sizeof(cl), "%lu", (unsigned long)body_len + (g_stall ? 1 : 0));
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
	if (!g_stall) {
		close(in_pipe[1]);
	} else {
		/* The CGI must answer by itself; kill it if it never does. */
		struct pollfd pfd = { .fd = out_pipe[0], .events = POLLIN };
		if (poll(&pfd, 1, 5000) == 0)
			kill(pid, SIGKILL);
	}
	while (got + 1 < resp_sz && (n = read(out_pipe[0], resp_out + got, resp_sz - 1 - got)) > 0)
		got += (size_t)n;
	resp_out[got] = '\0';
	close(out_pipe[0]);
	waitpid(pid, NULL, 0);
	if (g_stall)
		close(in_pipe[1]);
}


/* ---- Stock-restore test helpers ----------------------------------------- */
static void write_file_bytes(const char *path, const uint8_t *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	if (!f) { fprintf(stderr, "cannot write %s\n", path); exit(1); }
	fwrite(data, 1, len, f);
	fclose(f);
}

static uint8_t *read_file_bytes(const char *path, size_t *len_out)
{
	FILE *f = fopen(path, "rb");
	uint8_t *buf;
	long n;
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = malloc(n > 0 ? (size_t)n : 1);
	if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); return NULL; }
	fclose(f);
	*len_out = (size_t)n;
	return buf;
}

static void reset_mtdflash_log(void)
{
	FILE *f = fopen(g_mtdflash_log, "w");
	char p[256];
	if (f) fclose(f);
	snprintf(p, sizeof(p), "%s/mtdflash-count", g_tmpdir);
	unlink(p);
	snprintf(p, sizeof(p), "%s/mtdflash-fail-at", g_tmpdir);
	unlink(p);
}

static char *mtdflash_log_text(void)
{
	size_t n = 0;
	uint8_t *b = read_file_bytes(g_mtdflash_log, &n);
	if (!b) {
		b = malloc(1);
		n = 0;
	}
	{
		char *s = realloc(b, n + 1);
		s[n] = '\0';
		return s;
	}
}

static int mtdflash_log_empty(void)
{
	char *log = mtdflash_log_text();
	int empty = (log[0] == '\0');
	free(log);
	return empty;
}

static void reset_quiesce_faults(void)
{
	g_mount_fail_rw = g_mount_fail_ro = g_umount_fail = 0;
	g_opendir_fail_boot = 0;
	g_stat_fail_boot = 0;
	g_stat_seen_active = g_stat_seen_previous = 0;
	g_rename_fail_previous = 0;
}

/* Controlled mount-table evidence for the restore gate, rewritten per
 * case; the forked CGI child re-reads the file on every request. */
static const char MOUNTS_NO_STORE[] =
	"proc /proc proc rw,nosuid,nodev,noexec 0 0\n"
	"tmpfs /tmp tmpfs rw,nosuid,nodev 0 0\n";

static void set_mounts_evidence(const char *text)
{
	write_file_bytes(g_proc_mounts, (const uint8_t *)text, strlen(text));
}

static int boot_pointer_present(const char *name)
{
	char p[256];
	snprintf(p, sizeof(p), "%s/rec-store/kernel6/boot/%s", g_tmpdir, name);
	return access(p, F_OK) == 0;
}

#define MAKE_LZMA_CMD_CAP 640
#define RESET_DEV_PATH_CAP 288

/* Compress plain[0..len) as a raw LZMA1 stream with the uncompressed size
 * patched into the header, exactly as build.sh produces stock kernels. */
static size_t make_lzma(const uint8_t *plain, size_t len, uint8_t *out, size_t out_cap)
{
	char in_path[256], lz_path[256], cmd[MAKE_LZMA_CMD_CAP];
	FILE *f;
	size_t n;
	int rc;

	snprintf(in_path, sizeof(in_path), "%s/plain.bin", g_tmpdir);
	snprintf(lz_path, sizeof(lz_path), "%s/plain.lzma", g_tmpdir);
	write_file_bytes(in_path, plain, len);
	snprintf(cmd, sizeof(cmd), "xz --format=lzma --lzma1=preset=6,dict=8MiB -c %s > %s",
		 in_path, lz_path);
	rc = system(cmd);
	if (rc != 0) { fprintf(stderr, "xz failed\n"); exit(1); }
	f = fopen(lz_path, "rb");
	n = fread(out, 1, out_cap, f);
	fclose(f);
	put_le64(out + 5, len);
	return n;
}

static size_t build_stock_uimage(uint8_t *out, const uint8_t *lzma, size_t lzma_len,
				 size_t plain_len, int padded)
{
	size_t total = padded ? 0x0F0000U : 64 + lzma_len;

	memset(out, 0xff, total);
	memset(out, 0, 64);
	memcpy(out + 64, lzma, lzma_len);
	put_be32(out + 0, UIMAGE_MAGIC);
	put_be32(out + 12, (uint32_t)lzma_len);
	put_be32(out + 16, 0x80002000U);
	put_be32(out + 20, 0x80002000U + 0x100U);
	put_be32(out + 24, crc32_update(0xFFFFFFFFU, out + 64, lzma_len) ^ 0xFFFFFFFFU);
	out[28] = IH_OS_LINUX;
	out[29] = IH_ARCH_MIPS;
	out[30] = IH_TYPE_KERNEL;
	out[31] = IH_COMP_LZMA;
	snprintf((char *)(out + 32), 32, "%s", "Linux-2.6.31-stock");
	put_be32(out + 4, crc32_update(0xFFFFFFFFU, out, 64) ^ 0xFFFFFFFFU);
	(void)plain_len;
	return total;
}

static size_t build_lzma_recovery_uimage(uint8_t *out, const uint8_t *lzma,
					 size_t lzma_len, uint32_t entry_off)
{
	memset(out, 0, 64);
	memcpy(out + 64, lzma, lzma_len);
	put_be32(out + 0, UIMAGE_MAGIC);
	put_be32(out + 12, (uint32_t)lzma_len);
	put_be32(out + 16, 0x80060000U);
	put_be32(out + 20, 0x80060000U + entry_off);
	put_be32(out + 24, crc32_update(0xFFFFFFFFU, out + 64, lzma_len) ^ 0xFFFFFFFFU);
	out[28] = IH_OS_LINUX;
	out[29] = IH_ARCH_MIPS;
	out[30] = IH_TYPE_KERNEL;
	out[31] = IH_COMP_LZMA;
	snprintf((char *)(out + 32), 32, "%s", "Linux-6.18.65-recovery");
	put_be32(out + 4, crc32_update(0xFFFFFFFFU, out, 64) ^ 0xFFFFFFFFU);
	return 64 + lzma_len;
}

struct tar_member_spec { const char *name; const uint8_t *data; size_t len; };

static void tar_header(uint8_t *h, const char *name, size_t len)
{
	unsigned int sum = 0;
	int i;

	memset(h, 0, 512);
	snprintf((char *)h, 100, "%s", name);
	snprintf((char *)(h + 100), 8, "%07o", 0644);
	snprintf((char *)(h + 108), 8, "%07o", 0);
	snprintf((char *)(h + 116), 8, "%07o", 0);
	snprintf((char *)(h + 124), 12, "%011o", (unsigned int)len);
	snprintf((char *)(h + 136), 12, "%011o", 0);
	h[156] = '0';
	memcpy(h + 257, "ustar", 6);
	memcpy(h + 263, "00", 2);
	memset(h + 148, ' ', 8);
	for (i = 0; i < 512; i++)
		sum += h[i];
	snprintf((char *)(h + 148), 7, "%06o", sum);
	h[148 + 6] = '\0';
	h[148 + 7] = ' ';
}

static size_t build_tar(uint8_t *out, const struct tar_member_spec *ms, int n)
{
	size_t off = 0;
	int i;

	for (i = 0; i < n; i++) {
		size_t pad;
		tar_header(out + off, ms[i].name, ms[i].len);
		off += 512;
		memcpy(out + off, ms[i].data, ms[i].len);
		off += ms[i].len;
		pad = (512 - (ms[i].len % 512)) % 512;
		memset(out + off, 0, pad);
		off += pad;
	}
	memset(out + off, 0, 1024);
	off += 1024;
	/* Pad to a 10240-byte record like desktop tar writers. */
	while (off % 10240 != 0)
		out[off++] = 0;
	return off;
}

static void device_path(char *out, size_t sz, int idx, const char *suffix)
{
	snprintf(out, sz, "%s/mtd%d%s", g_tmpdir, idx, suffix);
}

static void reset_devices(const uint8_t *m0, const uint8_t *m6, const uint8_t *rec_img, size_t rec_len)
{
	char p[RESET_DEV_PATH_CAP];
	int i;

	for (i = 0; i < 7; i++) {
		uint8_t *fill;
		size_t sz = i == 0 || i == 6 ? 0x10000U :
			    i == 1 ? 0x0F0000U : i == 2 ? 0x1B0000U :
			    i == 3 ? 0x310000U : i == 4 ? 0x590000U : 0x4A0000U;
		fill = malloc(sz);
		memset(fill, 0xe5, sz);
		device_path(p, sizeof(p), i, "");
		write_file_bytes(p, fill, sz);
		free(fill);
	}
	device_path(p, sizeof(p), 0, "");
	write_file_bytes(p, m0, 0x10000U);
	device_path(p, sizeof(p), 6, "");
	write_file_bytes(p, m6, 0x10000U);
	{
		uint8_t *recfull = malloc(0x1B0000U);
		memset(recfull, 0xff, 0x1B0000U);
		memcpy(recfull, rec_img, rec_len);
		device_path(p, sizeof(p), 2, "");
		write_file_bytes(p, recfull, 0x1B0000U);
		free(recfull);
	}
	/* Stage-2 boot pointers for the quiesce check. */
	{
		char boot[256];
		snprintf(boot, sizeof(boot), "%s/rec-store/kernel6/boot", g_tmpdir);
		mkdir_p_mode(boot);
		snprintf(p, sizeof(p), "%s/active.quiesced-restore", boot);
		unlink(p);
		snprintf(p, sizeof(p), "%s/previous.quiesced-restore", boot);
		unlink(p);
		snprintf(p, sizeof(p), "%s/active", boot);
		write_file_bytes(p, (const uint8_t *)"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n", 65);
		snprintf(p, sizeof(p), "%s/previous", boot);
		write_file_bytes(p, (const uint8_t *)"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n", 65);
	}
}

static int device_matches_member(int idx, const uint8_t *member, size_t member_len, size_t full)
{
	char p[256];
	size_t n = 0, i;
	uint8_t *dev;
	int ok = 1;

	device_path(p, sizeof(p), idx, "");
	dev = read_file_bytes(p, &n);
	if (!dev || n != full)
		ok = 0;
	for (i = 0; ok && i < full; i++) {
		uint8_t want = i < member_len ? member[i] : 0xff;
		if (dev[i] != want)
			ok = 0;
	}
	free(dev);
	return ok;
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
	snprintf(g_proc_mounts, sizeof(g_proc_mounts), "%s/proc_mounts", g_tmpdir);
	snprintf(g_ssh_state, sizeof(g_ssh_state), "%s/ssh_state", g_tmpdir);
	snprintf(g_mtdflash_stub, sizeof(g_mtdflash_stub), "%s/mtdflash", g_tmpdir);
	snprintf(g_mtdflash_log, sizeof(g_mtdflash_log), "%s/mtdflash.log", g_tmpdir);

	f = fopen(g_proc_mtd, "w");
	fprintf(f,
		"dev:    size   erasesize  name\n"
		"mtd0: 00010000 00010000 \"u-boot\"\n"
		"mtd1: 000f0000 00010000 \"loader\"\n"
		"mtd2: 001b0000 00010000 \"recovery\"\n"
		"mtd3: 00310000 00010000 \"root\"\n"
		"mtd4: 00590000 00010000 \"data\"\n"
		"mtd5: 004a0000 00010000 \"store\"\n"
		"mtd6: 00010000 00010000 \"mfg\"\n");
	fclose(f);
	f = fopen(g_ssh_state, "w");
	fprintf(f, "disabled_no_keys:none\n");
	fclose(f);
	set_mounts_evidence(MOUNTS_NO_STORE);
	setenv("K6_TEST_TMP", g_tmpdir, 1);
	setenv("K6_MTDFLASH_LOG", g_mtdflash_log, 1);
	f = fopen(g_mtdflash_stub, "w");
	fputs("#!/usr/bin/env python3\n"
	      "import os,sys\n"
	      "tmp=os.environ['K6_TEST_TMP']; log=os.environ['K6_MTDFLASH_LOG']\n"
	      "args=sys.argv[1:]\n"
	      "with open(log,'a') as fh: fh.write(' '.join(args)+'\\n')\n"
	      "cntp=tmp+'/mtdflash-count'\n"
	      "cnt=(int(open(cntp).read())+1) if os.path.exists(cntp) else 1\n"
	      "open(cntp,'w').write(str(cnt))\n"
	      "failp=tmp+'/mtdflash-fail-at'\n"
	      "if os.path.exists(failp) and int(open(failp).read())==cnt: sys.exit(1)\n"
	      "parts={'u-boot':0,'loader':1,'kernel':1,'recovery':2,'kernel2':2,'root':3,'data':4,'store':5,'cache':5,'mfg':6}\n"
	      "sizes={0:0x10000,1:0xf0000,2:0x1b0000,3:0x310000,4:0x590000,5:0x4a0000,6:0x10000}\n"
	      "def dev(idx):\n"
	      " p=tmp+'/mtd%d'%idx\n"
	      " if not os.path.exists(p):\n"
	      "  with open(p,'wb') as fh: fh.write(b'\\xff'*sizes[idx])\n"
	      " return p\n"
	      "cmd=args[0]; idx=parts[args[1]]\n"
	      "if cmd=='erase':\n"
	      " with open(dev(idx),'wb') as fh: fh.write(b'\\xff'*sizes[idx])\n"
	      "elif cmd=='invalidate':\n"
	      " with open(dev(idx),'r+b') as fh: fh.write(b'\\xff'*0x10000)\n"
	      "elif cmd in ('write','verify'):\n"
	      " data=open(args[2],'rb').read(); data=data+b'\\xff'*(sizes[idx]-len(data))\n"
	      " if cmd=='verify': sys.exit(0 if open(dev(idx),'rb').read()==data else 1)\n"
	      " with open(dev(idx),'wb') as fh: fh.write(data)\n"
	      "elif cmd in ('write-range','write-range-from','verify-range-from'):\n"
	      " off=int(args[2],16); ln=int(args[3],16)\n"
	      " if cmd=='write-range': data=open(args[4],'rb').read()\n"
	      " else:\n"
	      "  so=int(args[4],16); sl=int(args[5],16); data=open(args[6],'rb').read()[so:so+sl]\n"
	      " data=data+b'\\xff'*(ln-len(data))\n"
	      " if cmd=='verify-range-from':\n"
	      "  with open(dev(idx),'rb') as fh:\n"
	      "   fh.seek(off); sys.exit(0 if fh.read(ln)==data else 1)\n"
	      " with open(dev(idx),'r+b') as fh:\n"
	      "  fh.seek(off); fh.write(data)\n"
	      "sys.exit(0)\n", f);
	fclose(f);
	chmod(g_mtdflash_stub, 0755);

	/* 1. GET /status works even with no SSH keys */
	invoke_cgi("GET", "/status", NULL, NULL, NULL, 0, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"layout\":\"layout-r\"") &&
	      strstr(resp, "\"ssh\":\"disabled_no_keys\"") && strstr(resp, "\"label\":\"recovery\""),
	      "GET /status must return 200 JSON with Layout R map and SSH status");
	CHECK(strstr(resp, "\"label\":\"u-boot\",\"offset\":\"0x000000\",\"size\":65536") &&
	      strstr(resp, "\"label\":\"loader\",\"offset\":\"0x010000\",\"size\":983040") &&
	      strstr(resp, "\"label\":\"recovery\",\"offset\":\"0x100000\",\"size\":1769472") &&
	      strstr(resp, "\"label\":\"root\",\"offset\":\"0x2b0000\",\"size\":3211264") &&
	      strstr(resp, "\"label\":\"data\",\"offset\":\"0x5c0000\",\"size\":5832704") &&
	      strstr(resp, "\"label\":\"store\",\"offset\":\"0xb50000\",\"size\":4849664") &&
	      strstr(resp, "\"label\":\"mfg\",\"offset\":\"0xff0000\",\"size\":65536"),
	      "GET /status must report the full Layout R offset/size array");

	/* 1b. GET /status: busy flag and ?sha256=<label> */
	{
		static const char *const bad[] = { "sha256=", "sha256", "sha256=../mfg", "sha256=mfg/",
						   "sha256=%6dfg", "sha256=mfg&sha256=mfg" };
		char p[256], want[128];
		size_t i;
		int lock;

		snprintf(p, sizeof(p), "%s/recovery-flash.lock", g_tmpdir);
		lock = open(p, O_RDWR | O_CREAT, 0600);
		CHECK(lock >= 0 && flock(lock, LOCK_EX) == 0, "test must hold the flash lock");
		invoke_cgi("GET", "/status", NULL, NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"busy\":true"),
		      "GET /status must report busy:true while the flash lock is held");
		invoke_cgi("GET", "/status", "sha256=mfg", NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 409"), "GET /status?sha256= must return 409 when busy");
		close(lock);
		invoke_cgi("GET", "/status", NULL, NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "\"busy\":false"), "GET /status must report busy:false when unlocked");

		memset(buf, 0x6d, 0x10000);
		device_path(p, sizeof(p), 6, "");
		write_file_bytes(p, buf, 0x10000);
		sha256_bytes(buf, 0x10000, sha);
		snprintf(want, sizeof(want), "\"sha256\":\"%s\",\"sha256_label\":\"mfg\"", sha);
		invoke_cgi("GET", "/status", "sha256=mfg", NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, want),
		      "GET /status?sha256=mfg must return that partition's SHA-256");
		buf[0] ^= 1;
		device_path(p, sizeof(p), 6, "ro");
		write_file_bytes(p, buf, 0x10000);
		sha256_bytes(buf, 0x10000, sha);
		snprintf(want, sizeof(want), "\"sha256\":\"%s\",\"sha256_label\":\"mfg\"", sha);
		invoke_cgi("GET", "/status", "sha256=mfg", NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, want),
		      "GET /status?sha256= must read the read-only node first");
		unlink(p);

		invoke_cgi("GET", "/status", "sha256=mtd6", NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 404"), "GET /status?sha256= unknown label must return 404");
		for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
			invoke_cgi("GET", "/status", bad[i], NULL, NULL, 0, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400"), "malformed sha256 query must return 400");
		}
	}

	/* 2. u-boot and mfg unconditionally refused (403) */
	len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
	invoke_cgi("POST", "/flash/u-boot", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 403"), "POST /flash/u-boot must return 403");
	invoke_cgi("POST", "/flash/mfg", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 403"), "POST /flash/mfg must return 403");

	/* 3. Valid Layout R loader uImage -> 200 OK */
	len = build_uimage(buf, "Linux-6.18.65-loader-r", 1024);
	invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"ok\":true"), "valid loader uImage accepted");

	/* 4. Corrupt CRC loader uImage -> 400 refused */
	buf[100] ^= 0x01;
	invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "CRC32"), "bad data CRC refused");

	/* 4b. Stock-map loader refused on Layout R across all three routes before writing */
	{
		static const char *const routes[3] = { "/flash/loader", "/flash/kernel", "/flash/mtd1" };
		int i;

		len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
		for (i = 0; i < 3; i++) {
			reset_mtdflash_log();
			invoke_cgi("POST", routes[i], NULL, NULL, buf, len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"),
			      "stock-map loader refused on Layout R route");
			CHECK(mtdflash_log_empty(),
			      "stock-map loader refusal must make zero mtdflash calls");
		}
		len = build_uimage(buf, "Linux-7.0.1-loader-r", 1024);
		invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"ok\":true"),
		      "Layout R loader acceptance must not depend on kernel version");
		f = fopen(g_proc_mtd, "w");
		fprintf(f,
			"dev:    size   erasesize  name\n"
			"mtd0: 00010000 00010000 \"u-boot\"\n"
			"mtd1: 000f0000 00010000 \"kernel\"\n"
			"mtd2: 000f0000 00010000 \"kernel2\"\n"
			"mtd3: 00400000 00010000 \"root\"\n"
			"mtd4: 00500000 00010000 \"data\"\n"
			"mtd5: 00500000 00010000 \"cache\"\n"
			"mtd6: 00010000 00010000 \"mfg\"\n");
		fclose(f);
		len = build_uimage(buf, "Linux-6.18.65-loader", 1024);
		invoke_cgi("POST", "/flash/loader", NULL, NULL, buf, len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"ok\":true"),
		      "stock map must still accept stock-map loader");
		len = build_uimage(buf, "Linux-6.18.65-k6s2", 1024);
		invoke_cgi("POST", "/flash/stage2", NULL, NULL, buf, len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK"), "stock map must still accept stock-map stage-2");
		f = fopen(g_proc_mtd, "w");
		fprintf(f,
			"dev:    size   erasesize  name\n"
			"mtd0: 00010000 00010000 \"u-boot\"\n"
			"mtd1: 000f0000 00010000 \"loader\"\n"
			"mtd2: 001b0000 00010000 \"recovery\"\n"
			"mtd3: 00310000 00010000 \"root\"\n"
			"mtd4: 00590000 00010000 \"data\"\n"
			"mtd5: 004a0000 00010000 \"store\"\n"
			"mtd6: 00010000 00010000 \"mfg\"\n");
		fclose(f);
	}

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

	/* 11b. Layout R takes only the k6s2-r stage-2 */
	{
		char p[256];

		snprintf(p, sizeof(p), "%s/rec-store", g_tmpdir);
		rm_rf_dir(p);
		len = build_uimage(buf, "Linux-6.18.65-k6s2", 1024);
		reset_mtdflash_log();
		invoke_cgi("POST", "/flash/stage2", NULL, NULL, buf, len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 400") && strstr(resp, "wrong partition"),
		      "stock-map stage-2 refused on Layout R");
		CHECK(access(p, F_OK) != 0 && mtdflash_log_empty(),
		      "refused stage-2 must make zero staging or writer calls");
		len = build_uimage(buf, "Linux-6.18.65-k6s2-r", 1024);
		invoke_cgi("POST", "/flash/stage2", NULL, NULL, buf, len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "\"partition\":\"stage2\""),
		      "k6s2-r stage-2 accepted on Layout R");
		rm_rf_dir(p);
	}

	/* 12. POST /restore-stock without SHA-256 -> 400 refused */
	invoke_cgi("POST", "/restore-stock", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400"), "restore-stock without SHA-256 refused");

	/* 13. POST /reboot -> 200 OK */
	invoke_cgi("POST", "/reboot", NULL, NULL, NULL, 0, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "rebooting"), "POST /reboot accepted");


	/* 14. /flash/dongle: valid SquashFS-xz pack + SHA-256 -> 200 (448 KiB floor
	 * is above the free space this host fixture reports, so staging succeeds);
	 * without SHA-256 -> 400 and nothing is staged. */
	len = build_sqfs(buf, 8192, SQUASHFS_COMP_XZ);
	sha256_bytes(buf, len, sha);
	reset_mtdflash_log();
	invoke_cgi("POST", "/flash/dongle", NULL, sha, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK"), "valid dongle pack accepted by /flash/dongle");
	invoke_cgi("POST", "/flash/dongle", NULL, NULL, buf, len, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 400") && strstr(resp, "SHA-256"), "dongle without SHA-256 refused");

	/* 14b. POST /flash/store?erase=1 */
	reset_mtdflash_log();
	invoke_cgi("POST", "/flash/store", "erase=1", NULL, NULL, 0, resp, sizeof(resp));
	CHECK(strstr(resp, "Status: 200 OK") &&
	      strstr(resp, "\"partition\":\"store\",\"action\":\"erased\""), "store erase must succeed");
	{
		char *log = mtdflash_log_text();
		CHECK(strcmp(log, "erase store\n") == 0, "store erase must make exactly one erase call");
		free(log);
	}

	/* 14c. A stalled upload times out, drops its temp file and the lock */
	{
		char p[256];

		len = build_sqfs(buf, 8192, SQUASHFS_COMP_XZ);
		sha256_bytes(buf, len, sha);
		reset_mtdflash_log();
		g_upload_idle_ms = 200;
		g_stall = 1;
		invoke_cgi("POST", "/flash/root", NULL, sha, buf, len, resp, sizeof(resp));
		g_stall = 0;
		g_upload_idle_ms = 60000;
		CHECK(strstr(resp, "Status: 400") && strstr(resp, "stalled"), "stalled upload must time out");
		snprintf(p, sizeof(p), "%s/recovery-upload.bin", g_tmpdir);
		CHECK(access(p, F_OK) != 0 && mtdflash_log_empty(),
		      "stalled upload must delete its temp file and write nothing");
		invoke_cgi("GET", "/status", NULL, NULL, NULL, 0, resp, sizeof(resp));
		CHECK(strstr(resp, "\"busy\":false"), "stalled upload must release the flash lock");
	}

	/* 15. POST /restore-stock: strict seven-member tar, two-pass streaming. */
	{
		static uint8_t plain[8192], lzma[16384];
		static uint8_t mem0[0x10000], mem6[0x10000];
		static uint8_t mem1p[0x0F0000], mem2p[0x0F0000], mem1u[0x10000], mem2u[0x10000];
		static uint8_t mem3[0x400000], mem4[0x500000], mem5[0x500000];
		static uint8_t recimg[8192];
		uint8_t *tar = malloc(20 * 1024 * 1024);
		size_t lzma_len, len1p, len2p, len1u, len2u, rec_len, tar_len;
		struct tar_member_spec ms[7];
		char p[256];
		int i;

		for (i = 0; i < (int)sizeof(plain); i++)
			plain[i] = (uint8_t)("stock-kernel-plain-pattern!!"[i & 27]);
		lzma_len = make_lzma(plain, sizeof(plain), lzma, sizeof(lzma));
		for (i = 0; i < 0x10000; i++) {
			mem0[i] = (uint8_t)(0x10 + (i * 31));
			mem6[i] = (uint8_t)(0x60 + (i * 17));
		}
		len1p = build_stock_uimage(mem1p, lzma, lzma_len, sizeof(plain), 1);
		len2p = build_stock_uimage(mem2p, lzma, lzma_len, sizeof(plain), 1);
		len1u = build_stock_uimage(mem1u, lzma, lzma_len, sizeof(plain), 0);
		len2u = build_stock_uimage(mem2u, lzma, lzma_len, sizeof(plain), 0);
		memset(mem3, 0, sizeof(mem3));
		build_sqfs(mem3, sizeof(mem3), SQUASHFS_COMP_LZMA);
		put_le64(mem3 + 40, 4096);
		memset(mem3 + 4096, 0xff, sizeof(mem3) - 4096);
		memset(mem4, 0xff, sizeof(mem4));
		mem4[0] = 0x19; mem4[1] = 0x85;
		memset(mem5, 0xff, sizeof(mem5));
		mem5[0] = 0x19; mem5[1] = 0x85;
		rec_len = build_uimage(recimg, "Linux-6.18.65-recovery", 2048);

		ms[0].name = "mtd0.bin"; ms[0].data = mem0; ms[0].len = sizeof(mem0);
		ms[1].name = "mtd1.bin"; ms[1].data = mem1p; ms[1].len = len1p;
		ms[2].name = "mtd2.bin"; ms[2].data = mem2p; ms[2].len = len2p;
		ms[3].name = "mtd3.bin"; ms[3].data = mem3; ms[3].len = sizeof(mem3);
		ms[4].name = "mtd4.bin"; ms[4].data = mem4; ms[4].len = sizeof(mem4);
		ms[5].name = "mtd5.bin"; ms[5].data = mem5; ms[5].len = sizeof(mem5);
		ms[6].name = "mtd6.bin"; ms[6].data = mem6; ms[6].len = sizeof(mem6);

		/* Positive: padded stock dumps restore byte-identically. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "stock_restored"),
		      "seven-member padded stock backup must restore");
		CHECK(device_matches_member(0, mem0, sizeof(mem0), 0x10000U), "mtd0 untouched and matching");
		CHECK(device_matches_member(1, mem1p, len1p, 0x0F0000U), "stock mtd1 restored");
		{
			/* The Layout R root partition holds the head of stock mtd3;
			 * the rest of stock mtd3 lands in data/store spans, so check
			 * the assembled NOR view instead of single devices. */
			uint8_t *nor = malloc(0x1000000), *dev;
			size_t dn = 0;
			static const struct { int idx; uint32_t off; } dm[7] = {
				{0, 0x000000}, {1, 0x010000}, {2, 0x100000}, {3, 0x2B0000},
				{4, 0x5C0000}, {5, 0xB50000}, {6, 0xFF0000}
			};
			static const uint32_t dsz[7] = { 0x10000, 0x0F0000, 0x1B0000, 0x310000, 0x590000, 0x4A0000, 0x10000 };
			const uint8_t *memb[7];
			size_t mlen[7];
			uint32_t nor_off[7] = { 0x0, 0x10000, 0x100000, 0x1F0000, 0x5F0000, 0xAF0000, 0xFF0000 };
			int ok = 1;
			uint32_t o;

			memb[0] = mem0; memb[1] = mem1p; memb[2] = mem2p; memb[3] = mem3;
			memb[4] = mem4; memb[5] = mem5; memb[6] = mem6;
			mlen[0] = sizeof(mem0); mlen[1] = len1p; mlen[2] = len2p; mlen[3] = sizeof(mem3);
			mlen[4] = sizeof(mem4); mlen[5] = sizeof(mem5); mlen[6] = sizeof(mem6);
			memset(nor, 0, 0x1000000);
			for (i = 0; i < 7; i++) {
				device_path(p, sizeof(p), dm[i].idx, "");
				dev = read_file_bytes(p, &dn);
				if (!dev || dn != dsz[i]) ok = 0;
				else memcpy(nor + dm[i].off, dev, dn);
				free(dev);
			}
			for (i = 0; ok && i < 7; i++) {
				for (o = 0; o < stock_member_info[i].full_size; o++) {
					uint8_t want = o < mlen[i] ? memb[i][o] : 0xff;
					if (nor[nor_off[i] + o] != want) { ok = 0; break; }
				}
			}
			CHECK(ok, "assembled 16 MiB NOR image matches the backup byte-for-byte");
			free(nor);
		}
		snprintf(p, sizeof(p), "%s/recovery-stock", g_tmpdir);
		CHECK(access(p, F_OK) != 0, "restore must not create an extraction directory");
		snprintf(p, sizeof(p), "%s/rec-store/kernel6/boot/active", g_tmpdir);
		CHECK(access(p, F_OK) != 0, "stage-2 active pointer must be quiesced before writes");
		snprintf(p, sizeof(p), "%s/rec-store/kernel6/boot/active.quiesced-restore", g_tmpdir);
		CHECK(access(p, F_OK) == 0, "quiesced active pointer kept under a loader-ignored name");
		CHECK(!boot_pointer_present("previous") && boot_pointer_present("previous.quiesced-restore"),
		      "stage-2 previous pointer must be quiesced before writes");
		{
			char *log = mtdflash_log_text();
			const char *s_store = strstr(log, "write-range-from store");
			const char *s_data = strstr(log, "write-range-from data");
			const char *s_root = strstr(log, "write-range-from root");
			const char *s_inv = strstr(log, "invalidate loader");
			const char *s_rec = strstr(log, "write-range-from recovery");
			const char *s_loader = strstr(log, "write-range-from loader");
			CHECK(s_store && s_data && s_root && s_inv && s_rec && s_loader &&
			      s_inv < s_store && s_store < s_data && s_data < s_root &&
			      s_root < s_rec && s_rec < s_loader,
			      "write order must be quiesce, invalidate, store, data, root, overlap, mtd1");
			CHECK(strncmp(log, "invalidate loader", 17) == 0,
			      "first raw writer call must be the loader block 0 invalidation");
			CHECK(strstr(log, "restore-slice") == NULL, "restore must not use slice files");
			free(log);
		}

		/* Positive: unpadded stock kernels restore to identical flash bytes. */
		ms[1].data = mem1u; ms[1].len = len1u;
		ms[2].data = mem2u; ms[2].len = len2u;
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK"), "unpadded stock kernels must restore");
		CHECK(device_matches_member(1, mem1p, len1p, 0x0F0000U), "unpadded mtd1 pads to the padded bytes");
		ms[1].data = mem1p; ms[1].len = len1p;
		ms[2].data = mem2p; ms[2].len = len2p;

		/* Negative cases: every one must be refused before any mtdflash call. */
		{
			struct tar_member_spec bad[7];
			int v;

			for (v = 0; v < 12; v++) {
				static uint8_t badmem1[0x0F0000], badmem3[0x400000];
				size_t badlen = len1p, badtar;
				const char *mname = "mtd1.bin";

				memcpy(bad, ms, sizeof(bad));
				memcpy(badmem1, mem1p, len1p);
				memcpy(badmem3, mem3, sizeof(mem3));
				switch (v) {
				case 0: badmem1[0] ^= 0xff; break;			/* bad magic */
				case 1: badmem1[40] ^= 0xff; break;			/* bad header CRC */
				case 2: badmem1[100] ^= 0xff; break;			/* bad data CRC */
				case 3:							/* wrong load address */
					put_be32(badmem1 + 16, 0x80060000U);
					put_be32(badmem1 + 4, 0);
					put_be32(badmem1 + 4, crc32_update(0xFFFFFFFFU, badmem1, 64) ^ 0xFFFFFFFFU);
					break;
				case 4: badmem1[len1p - 1] = 0x00; break;		/* non-0xFF padding */
				case 5: bad[6].name = "mtd1.bin"; bad[6].data = mem1p; bad[6].len = len1p; break; /* duplicate */
				case 6: mname = "../mtd1.bin"; break;			/* traversal */
				case 7: {						/* oversize member */
					static uint8_t big4[0x500000 + 512];
					memcpy(big4, mem4, sizeof(mem4));
					memset(big4 + sizeof(mem4), 0xff, 512);
					bad[4].data = big4;
					bad[4].len = sizeof(big4);
					break;
				}
				case 8: badmem3[5000] = 0x00;				/* bad SquashFS padding */
					bad[3].data = badmem3;
					break;
				case 9:							/* CRC-valid, truncated LZMA stream */
					badlen = build_stock_uimage(badmem1, lzma, 32, sizeof(plain), 1);
					break;
				case 10: bad[3].len = 0x3FF000U; break;			/* short root member */
				case 11: bad[1].len = len1p; bad[0].name = "mtd0.bin";	/* bad tar checksum (name flipped later) */
					break;
				}
				if (v == 5) { bad[6].data = mem1p; }
				if (v != 5 && v != 6) { bad[1].data = badmem1; bad[1].len = badlen; }
				if (v == 6) { bad[1].name = mname; bad[1].data = mem1p; bad[1].len = len1p; }
				reset_devices(mem0, mem6, recimg, rec_len);
				reset_mtdflash_log();
				badtar = build_tar(tar, bad, 7);
				if (v == 11)
					tar[512 + 0x10000 + 20] ^= 0x01;	/* corrupt mtd1 header after checksum */
				sha256_bytes(tar, badtar, sha);
				invoke_cgi("POST", "/restore-stock", NULL, sha, tar, badtar, resp, sizeof(resp));
				if (!strstr(resp, "Status: 400")) {
					fprintf(stderr, "FAIL: restore negative case %d not refused\n--- resp ---\n%s\n", v, resp);
					return 1;
				}
				{
					char *log = mtdflash_log_text();
					int empty = (log[0] == '\0');
					free(log);
					if (!empty) {
						fprintf(stderr, "FAIL: restore negative case %d made mtdflash calls\n", v);
						return 1;
					}
				}
			}
		}

		/* Missing member and truncated archive are refused with zero writes. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		tar_len = build_tar(tar, ms, 6);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 400"), "missing mtd6 member refused");
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len / 2, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len / 2, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 400"), "truncated tar refused");
		{
			char *log = mtdflash_log_text();
			CHECK(log[0] == '\0', "missing/truncated cases must not call mtdflash");
			free(log);
		}

		/* Corrupt current mtd2 recovery is refused before any write. */
		{
			static uint8_t badrec[8192];
			memcpy(badrec, recimg, rec_len);
			badrec[100] ^= 0xff;
			reset_devices(mem0, mem6, badrec, rec_len);
			reset_mtdflash_log();
			tar_len = build_tar(tar, ms, 7);
			sha256_bytes(tar, tar_len, sha);
			invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400"), "corrupt current mtd2 recovery refused");
			char *log = mtdflash_log_text();
			CHECK(log[0] == '\0', "corrupt-recovery case must not call mtdflash");
			free(log);
		}

		/* A failing mtdflash call (power cut) stops the restore at once. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		snprintf(p, sizeof(p), "%s/mtdflash-fail-at", g_tmpdir);
		write_file_bytes(p, (const uint8_t *)"2", 1);
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 500"), "mtdflash failure during restore reported");
		{
			char *log = mtdflash_log_text();
			int lines = 0;
			char *q;
			for (q = log; *q; q++)
				if (*q == '\n') lines++;
			CHECK(lines == 2, "restore must stop at the first failing mtdflash call");
			free(log);
		}
		/* Quiesce fault cases: an uncertain store state must refuse the
		 * restore with zero raw writer (mtdflash) calls. Metadata renames
		 * that already completed are checked separately from raw writes. */
		/* Q1: writable mount fails but the store is readable read-only
		 * with live pointers the loader could still boot. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_mount_fail_rw = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "readable store with live pointers and a failed writable mount must refuse restore");
		CHECK(mtdflash_log_empty(), "failed-writable-mount case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
		      !boot_pointer_present("active.quiesced-restore"),
		      "failed-writable-mount case must leave both pointers untouched");

		/* Q2: boot directory inspection fails with an I/O error. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_opendir_fail_boot = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "boot directory I/O error must refuse restore");
		CHECK(mtdflash_log_empty(), "boot-directory-error case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous"),
		      "boot-directory-error case must leave both pointers untouched");

		/* Q3: pointer stat fails with an I/O error (not absence). */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_stat_fail_boot = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "pointer I/O error must refuse restore");
		CHECK(mtdflash_log_empty(), "pointer-error case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous"),
		      "pointer-error case must leave both pointers untouched");

		/* Q4: the second rename fails after the first completed. The
		 * remaining pointer can still boot; no raw write may follow. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_rename_fail_previous = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "failed second pointer rename must refuse restore");
		CHECK(mtdflash_log_empty(), "partial-quiesce case must make zero raw writer calls");
		CHECK(!boot_pointer_present("active") && boot_pointer_present("active.quiesced-restore") &&
		      boot_pointer_present("previous"),
		      "partial quiesce: active renamed, previous still present and bootable");

		/* Q5: absence verification itself fails with an I/O error. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_stat_fail_boot = 2;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "failed absence verification must refuse restore");
		CHECK(mtdflash_log_empty(), "failed-verification case must make zero raw writer calls");
		CHECK(!boot_pointer_present("active") && !boot_pointer_present("previous") &&
		      boot_pointer_present("active.quiesced-restore") && boot_pointer_present("previous.quiesced-restore"),
		      "failed verification happens after both renames completed");

		/* Q6: the store cannot be unmounted after quiesce. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_umount_fail = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "failed store unmount must refuse restore");
		CHECK(mtdflash_log_empty(), "failed-unmount case must make zero raw writer calls");
		CHECK(!boot_pointer_present("active") && !boot_pointer_present("previous"),
		      "failed unmount happens after both renames completed");

		/* Q7: neither a writable nor a read-only mount can inspect the
		 * store, so its state is ambiguous and no write is permitted. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_mount_fail_rw = 1;
		g_mount_fail_ro = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 500"), "uninspectable store must refuse restore");
		CHECK(mtdflash_log_empty(), "uninspectable-store case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous"),
		      "uninspectable-store case must leave both pointers untouched");

		/* Q8: writable mount fails, read-only inspection proves both
		 * pointers are already absent: the restore may proceed. */
		reset_devices(mem0, mem6, recimg, rec_len);
		snprintf(p, sizeof(p), "%s/rec-store/kernel6/boot", g_tmpdir);
		rm_rf_dir(p);
		reset_mtdflash_log();
		reset_quiesce_faults();
		g_mount_fail_rw = 1;
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		reset_quiesce_faults();
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "stock_restored"),
		      "proven-absent pointers on a read-only store must still restore");

		/* Q9: a read-only startup mount of the store survives at
		 * /mnt/ro while both pointers are absent. Quiesce succeeds on
		 * its own mount, but the earlier mount still holds the store,
		 * so no raw write may follow. */
		reset_devices(mem0, mem6, recimg, rec_len);
		snprintf(p, sizeof(p), "%s/rec-store/kernel6/boot", g_tmpdir);
		rm_rf_dir(p);
		reset_mtdflash_log();
		reset_quiesce_faults();
		set_mounts_evidence("proc /proc proc rw 0 0\n"
				    "/dev/mtdblock5 /mnt/ro jffs2 ro,nodev,nosuid,noexec 0 0\n");
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		set_mounts_evidence(MOUNTS_NO_STORE);
		CHECK(strstr(resp, "Status: 500"), "surviving read-only store mount must refuse restore");
		CHECK(strstr(resp, "still mounted"), "surviving-mount refusal must say the store is still mounted");
		CHECK(mtdflash_log_empty(), "surviving-read-only-mount case must make zero raw writer calls");

		/* Q10: a writable startup mount of the store survives at
		 * /mnt/ro. Quiescence itself is valid (both pointers are
		 * renamed and our own mount detaches), but the earlier mount
		 * still holds the store. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		set_mounts_evidence("proc /proc proc rw 0 0\n"
				    "/dev/mtdblock5 /mnt/ro jffs2 rw,nodev,nosuid,noexec 0 0\n");
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		set_mounts_evidence(MOUNTS_NO_STORE);
		CHECK(strstr(resp, "Status: 500"), "surviving writable store mount must refuse restore");
		CHECK(strstr(resp, "still mounted"), "surviving-mount refusal must say the store is still mounted");
		CHECK(mtdflash_log_empty(), "surviving-writable-mount case must make zero raw writer calls");
		CHECK(!boot_pointer_present("active") && !boot_pointer_present("previous") &&
		      boot_pointer_present("active.quiesced-restore") && boot_pointer_present("previous.quiesced-restore"),
		      "surviving-mount refusal happens after valid quiescence completed");

		/* Q11: mount-table evidence is unavailable, so the store
		 * cannot be proven unmounted. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		unlink(g_proc_mounts);
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		set_mounts_evidence(MOUNTS_NO_STORE);
		CHECK(strstr(resp, "Status: 500"), "unavailable mount evidence must refuse restore");
		CHECK(strstr(resp, "cannot verify"), "unavailable-evidence refusal must say the store cannot be verified unmounted");
		CHECK(mtdflash_log_empty(), "unavailable-evidence case must make zero raw writer calls");

		/* Q12: writable data (mtd4) mount at /mnt/data with no
		 * surviving store mount must refuse restore before quiescence
		 * or any raw writer call. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		set_mounts_evidence("proc /proc proc rw 0 0\n"
				    "/dev/mtdblock4 /mnt/data jffs2 rw 0 0\n"
				    "tmpfs /tmp tmpfs rw 0 0\n");
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		set_mounts_evidence(MOUNTS_NO_STORE);
		CHECK(strstr(resp, "Status: 500"), "surviving writable data mount must refuse restore");
		CHECK(strstr(resp, "data") && strstr(resp, "still mounted"),
		      "surviving-writable-data-mount refusal must identify the mounted data partition");
		CHECK(mtdflash_log_empty(), "surviving-writable-data-mount case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
		      !boot_pointer_present("active.quiesced-restore") && !boot_pointer_present("previous.quiesced-restore"),
		      "surviving-writable-data-mount refusal must leave boot pointers untouched");

		/* Q13: actual recovery startup case where data (mtd4) remains
		 * mounted read-only at /mnt/ro with no surviving store mount.
		 * Refusal must precede quiescence and any raw writer call. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		set_mounts_evidence("proc /proc proc rw 0 0\n"
				    "/dev/mtdblock4 /mnt/ro jffs2 ro,nodev,nosuid,noexec 0 0\n"
				    "tmpfs /tmp tmpfs rw 0 0\n");
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		set_mounts_evidence(MOUNTS_NO_STORE);
		CHECK(strstr(resp, "Status: 500"), "surviving read-only startup data mount must refuse restore");
		CHECK(strstr(resp, "data") && strstr(resp, "still mounted"),
		      "surviving-read-only-data-mount refusal must identify the mounted data partition");
		CHECK(mtdflash_log_empty(), "surviving-read-only-data-mount case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
		      !boot_pointer_present("active.quiesced-restore") && !boot_pointer_present("previous.quiesced-restore"),
		      "surviving-read-only-data-mount refusal must leave boot pointers untouched");

		/* Q14: clean positive control with neither data nor store
		 * mounted: a valid restore still returns 200 stock_restored
		 * and completes the full write order. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		set_mounts_evidence(MOUNTS_NO_STORE);
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "stock_restored"),
		      "clean positive control with neither data nor store mounted must restore");
		CHECK(device_matches_member(0, mem0, sizeof(mem0), 0x10000U) &&
		      device_matches_member(1, mem1p, len1p, 0x0F0000U),
		      "clean positive control must preserve mtd0 and restore stock mtd1");
		{
			char *log = mtdflash_log_text();
			const char *s_store = strstr(log, "write-range-from store");
			const char *s_data = strstr(log, "write-range-from data");
			const char *s_root = strstr(log, "write-range-from root");
			const char *s_inv = strstr(log, "invalidate loader");
			const char *s_rec = strstr(log, "write-range-from recovery");
			const char *s_loader = strstr(log, "write-range-from loader");
			CHECK(s_store && s_data && s_root && s_inv && s_rec && s_loader &&
			      s_inv < s_store && s_store < s_data && s_data < s_root &&
			      s_root < s_rec && s_rec < s_loader,
			      "clean positive control must preserve full restore write order");
			CHECK(strncmp(log, "invalidate loader", 17) == 0,
			      "clean positive control first raw call must be invalidation");
			free(log);
		}

		/* Cut-42: invalidation is the first raw writer call. A failed
		 * invalidation stops with exactly one attempt and no span. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		snprintf(p, sizeof(p), "%s/mtdflash-fail-at", g_tmpdir);
		write_file_bytes(p, (const uint8_t *)"1", 1);
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 500"), "failed loader invalidation must refuse restore");
		{
			char *log = mtdflash_log_text();
			int lines = 0;
			char *q;
			for (q = log; *q; q++)
				if (*q == '\n') lines++;
			CHECK(lines == 1 && strncmp(log, "invalidate loader", 17) == 0 &&
			      strstr(log, "write-range-from") == NULL,
			      "invalidation failure must be exactly one invalidate and no subsequent writes");
			free(log);
		}
		CHECK(!boot_pointer_present("active") && boot_pointer_present("active.quiesced-restore"),
		      "invalidation failure happens after quiesce and before any span");

		/* Store failure after successful invalidation: loader block 0
		 * erased, mtd2 recovery intact, no later spans. */
		reset_devices(mem0, mem6, recimg, rec_len);
		reset_mtdflash_log();
		reset_quiesce_faults();
		snprintf(p, sizeof(p), "%s/mtdflash-fail-at", g_tmpdir);
		write_file_bytes(p, (const uint8_t *)"2", 1);
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 500"), "store failure after invalidation must be reported");
		{
			char *log = mtdflash_log_text();
			int lines = 0;
			char *q;
			for (q = log; *q; q++)
				if (*q == '\n') lines++;
			CHECK(lines == 2 && strncmp(log, "invalidate loader", 17) == 0 &&
			      strstr(log, "write-range-from store") != NULL &&
			      strstr(log, "write-range-from data") == NULL &&
			      strstr(log, "write-range-from root") == NULL &&
			      strstr(log, "write-range-from recovery") == NULL &&
			      strstr(log, "write-range-from loader") == NULL,
			      "store failure after invalidation must stop before data, root and overlap spans");
			free(log);
		}
		{
			uint8_t *dev;
			size_t dn = 0, i;
			int erased = 1;
			device_path(p, sizeof(p), 1, "");
			dev = read_file_bytes(p, &dn);
			if (!dev || dn != 0x0F0000U)
				erased = 0;
			for (i = 0; erased && i < 0x10000U; i++)
				if (dev[i] != 0xff)
					erased = 0;
			free(dev);
			CHECK(erased, "loader block 0 must be erased after successful invalidation");
			CHECK(device_matches_member(2, recimg, rec_len, 0x1B0000U),
			      "mtd2 recovery must stay intact after a store failure");
		}

		/* Live mtd2 fallback must decode: missing, CRC-valid
		 * undecodable and entry-outside images refuse before any
		 * pointer change or raw write. */
		reset_devices(mem0, mem6, recimg, rec_len);
		device_path(p, sizeof(p), 2, "");
		unlink(p);
		reset_mtdflash_log();
		reset_quiesce_faults();
		tar_len = build_tar(tar, ms, 7);
		sha256_bytes(tar, tar_len, sha);
		invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
		CHECK(strstr(resp, "Status: 400"), "missing current mtd2 recovery refused");
		CHECK(mtdflash_log_empty(), "missing-recovery case must make zero raw writer calls");
		CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
		      !boot_pointer_present("active.quiesced-restore"),
		      "missing-recovery refusal must leave boot pointers untouched");
		{
			static uint8_t badlz[8192];
			size_t badlz_len = build_lzma_recovery_uimage(badlz, lzma, 32, 0x100U);
			reset_devices(mem0, mem6, badlz, badlz_len);
			reset_mtdflash_log();
			reset_quiesce_faults();
			tar_len = build_tar(tar, ms, 7);
			sha256_bytes(tar, tar_len, sha);
			invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400"), "CRC-valid undecodable current mtd2 recovery refused");
			CHECK(mtdflash_log_empty(), "undecodable-recovery case must make zero raw writer calls");
			CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
			      !boot_pointer_present("active.quiesced-restore"),
			      "undecodable-recovery refusal must leave boot pointers untouched");
		}
		{
			static uint8_t outrec[8192];
			size_t outrec_len = build_lzma_recovery_uimage(outrec, lzma, lzma_len, (uint32_t)sizeof(plain));
			reset_devices(mem0, mem6, outrec, outrec_len);
			reset_mtdflash_log();
			reset_quiesce_faults();
			tar_len = build_tar(tar, ms, 7);
			sha256_bytes(tar, tar_len, sha);
			invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400"), "current mtd2 recovery with entry outside decoded image refused");
			CHECK(mtdflash_log_empty(), "entry-outside-recovery case must make zero raw writer calls");
			CHECK(boot_pointer_present("active") && boot_pointer_present("previous") &&
			      !boot_pointer_present("active.quiesced-restore"),
			      "entry-outside-recovery refusal must leave boot pointers untouched");
		}
		{
			static uint8_t outraw[8192];
			size_t outraw_len = build_uimage(outraw, "Linux-6.18.65-recovery", 2048);
			put_be32(outraw + 20, 0x80060000U + 2048U);
			put_be32(outraw + 4, 0);
			put_be32(outraw + 4, crc32_update(0xFFFFFFFFU, outraw, 64) ^ 0xFFFFFFFFU);
			reset_devices(mem0, mem6, outraw, outraw_len);
			reset_mtdflash_log();
			reset_quiesce_faults();
			tar_len = build_tar(tar, ms, 7);
			sha256_bytes(tar, tar_len, sha);
			invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 400"), "uncompressed current mtd2 recovery with entry outside image refused");
			CHECK(mtdflash_log_empty(), "uncompressed entry-outside case must make zero raw writer calls");
			CHECK(boot_pointer_present("active") && boot_pointer_present("previous"),
			      "uncompressed entry-outside refusal must leave boot pointers untouched");
		}
		{
			static uint8_t goodlz[8192];
			size_t goodlz_len = build_lzma_recovery_uimage(goodlz, lzma, lzma_len, 0x100U);
			reset_devices(mem0, mem6, goodlz, goodlz_len);
			reset_mtdflash_log();
			reset_quiesce_faults();
			tar_len = build_tar(tar, ms, 7);
			sha256_bytes(tar, tar_len, sha);
			invoke_cgi("POST", "/restore-stock", NULL, sha, tar, tar_len, resp, sizeof(resp));
			CHECK(strstr(resp, "Status: 200 OK") && strstr(resp, "stock_restored"),
			      "valid LZMA current mtd2 recovery must still restore");
		}

		free(tar);
	}


	/* 16. Regression check: make_lzma cmd and reset_devices path capacities
	 * must fit worst-case 255-byte inputs, fixed text, and terminating NUL. */
	{
		char max_path[256];

		memset(max_path, 'a', sizeof(max_path) - 1);
		max_path[sizeof(max_path) - 1] = '\0';
		CHECK((size_t)snprintf(NULL, 0,
				       "xz --format=lzma --lzma1=preset=6,dict=8MiB -c %s > %s",
				       max_path, max_path) < MAKE_LZMA_CMD_CAP,
		      "make_lzma cmd buffer must fit two 255-byte paths and xz command");
		CHECK((size_t)snprintf(NULL, 0, "%s/active", max_path) < RESET_DEV_PATH_CAP &&
		      (size_t)snprintf(NULL, 0, "%s/previous", max_path) < RESET_DEV_PATH_CAP,
		      "reset_devices path buffer must fit 255-byte boot path plus /active or /previous");
	}

	free(buf);
	rm_rf_dir(g_tmpdir);
	printf("ok: recovery HTTP API verification, wrong-partition guards, SHA-256/CRC enforcement, dongle staging, and strict two-pass stock restore\n");
	return 0;
}
