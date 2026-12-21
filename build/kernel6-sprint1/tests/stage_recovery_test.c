// SPDX-License-Identifier: GPL-2.0
/*
 * Host unit test for tools/k6-stage-recovery.c.
 *
 * The stager runs unchanged against real files in a temporary directory. Only what a
 * host cannot do is replaced: unshare, mount and umount (the "flash" directory is moved
 * onto the mount point and back), statvfs's free space, and dropping the page cache.
 * The other wrappers record the write order or inject one failure, then call through.
 *
 *   cc -Wall -Wextra -Werror -o /tmp/stage_recovery_test \
 *      build/kernel6-sprint1/tests/stage_recovery_test.c && /tmp/stage_recovery_test
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#define CLONE_NEWNS	0x20000
#define MS_NOSUID	2
#define MS_NODEV	4
#define MS_NOEXEC	8
#define MS_REC		16384
#define MS_PRIVATE	(1 << 18)

/* Same interface as the wpa_supplicant sha256_i.h that build.sh links. */
struct sha256_state {
	uint32_t state[8];
	uint64_t bitlen;
	uint8_t buf[64];
	size_t buflen;
};
static const uint32_t k256[64] = {
	0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
	0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
	0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
	0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
	0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
	0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
	0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
	0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};
static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static void sha256_transform(struct sha256_state *s, const uint8_t b[64])
{
	uint32_t w[64], v[8], t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)b[4*i] << 24) | ((uint32_t)b[4*i+1] << 16) |
		       ((uint32_t)b[4*i+2] << 8) | b[4*i+3];
	for (i = 16; i < 64; i++)
		w[i] = w[i-16] + w[i-7] +
		       (rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3)) +
		       (rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10));
	memcpy(v, s->state, sizeof(v));
	for (i = 0; i < 64; i++) {
		t1 = v[7] + (rotr32(v[4], 6) ^ rotr32(v[4], 11) ^ rotr32(v[4], 25)) +
		     ((v[4] & v[5]) ^ (~v[4] & v[6])) + k256[i] + w[i];
		t2 = (rotr32(v[0], 2) ^ rotr32(v[0], 13) ^ rotr32(v[0], 22)) +
		     ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
		memmove(v + 1, v, 7 * sizeof(v[0]));
		v[4] += t1;
		v[0] = t1 + t2;
	}
	for (i = 0; i < 8; i++)
		s->state[i] += v[i];
}
static void sha256_init(struct sha256_state *s)
{
	static const uint32_t iv[8] = {
		0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
	};
	memcpy(s->state, iv, sizeof(iv));
	s->bitlen = 0;
	s->buflen = 0;
}
static int sha256_process(struct sha256_state *s, const unsigned char *in, unsigned long len)
{
	while (len--) {
		s->buf[s->buflen++] = *in++;
		s->bitlen += 8;
		if (s->buflen == 64) {
			sha256_transform(s, s->buf);
			s->buflen = 0;
		}
	}
	return 0;
}
static int sha256_done(struct sha256_state *s, unsigned char *out)
{
	uint64_t total = s->bitlen;
	uint8_t pad = 0x80;
	int i;

	do {
		sha256_process(s, &pad, 1);
		pad = 0;
	} while (s->buflen != 56);
	for (i = 7; i >= 0; i--)
		s->buf[s->buflen++] = (uint8_t)(total >> (i * 8));
	sha256_transform(s, s->buf);
	for (i = 0; i < 32; i++)
		out[i] = (uint8_t)(s->state[i / 4] >> (24 - 8 * (i % 4)));
	return 0;
}

/* ---- The replaced boundaries -------------------------------------------- */
static struct {
	unsigned long free_kib;
	int unshare_fails, mount_fails, mount_ro;
	const char *write_fails;	/* ENOSPC on the first write to this file */
	const char *rename_fails;
	const char *flash_damages;	/* the flash holds other bytes than were written */
} h;
static char fd_name[256][80];
static int fd_dir[256];
static int in_namespace, fds_at_mount;

static void event(const char *what, const char *name)
{
	int fd = open("events", O_WRONLY | O_CREAT | O_APPEND, 0600);

	if (write(fd, what, strlen(what)) < 0 || write(fd, name, strlen(name)) < 0 ||
	    write(fd, "\n", 1) < 0)
		abort();
	close(fd);
}

static int open_fds(void)
{
	int fd, n = 0;

	for (fd = 0; fd < 256; fd++)
		n += fcntl(fd, F_GETFD) >= 0;
	return n;
}

static int host_unshare(int flags)
{
	if (flags != CLONE_NEWNS || h.unshare_fails) { errno = EPERM; return -1; }
	in_namespace = 1;
	return 0;
}

static int host_mount(const char *dev, const char *dir, const char *type, unsigned long flags,
		      const void *data)
{
	FILE *f;

	(void)data;
	if (!dev) {	/* the new namespace must stop sharing mounts first */
		if (strcmp(dir, "/") || flags != (MS_REC | MS_PRIVATE) || !in_namespace) abort();
		in_namespace = 2;
		return 0;
	}
	if (in_namespace != 2 || strcmp(type, "jffs2") ||
	    flags != (MS_NODEV | MS_NOSUID | MS_NOEXEC)) abort();
	if (h.mount_fails) { errno = EBUSY; return -1; }
	event("mount ", dev);
	fds_at_mount = open_fds();
	if (rmdir(dir) < 0 || rename("flash", dir) < 0) abort();
	f = fopen("mounts", "a");
	fprintf(f, "%s %s jffs2 %s,nosuid,nodev,noexec,relatime 0 0\n", dev, dir,
		h.mount_ro ? "ro" : "rw");
	fclose(f);
	return 0;
}

static int host_umount(const char *dir)
{
	if (open_fds() != fds_at_mount) { errno = EBUSY; return -1; }
	event("umount", "");
	return rename(dir, "flash") < 0 || mkdir(dir, 0700) < 0 ? -1 : 0;
}

static int host_fstatvfs(int fd, struct statvfs *sv)
{
	(void)fd;
	memset(sv, 0, sizeof(*sv));
	sv->f_frsize = 4096;
	sv->f_bavail = (fsblkcnt_t)(h.free_kib / 4);
	return 0;
}

static int host_openat(int dir, const char *name, int flags, ...)
{
	va_list ap;
	int fd, mode;

	va_start(ap, flags);
	mode = flags & O_CREAT ? va_arg(ap, int) : 0;
	va_end(ap);
	fd = openat(dir, name, flags, mode);
	if (fd >= 0) {
		snprintf(fd_name[fd], sizeof(fd_name[fd]), "%s", name);
		fd_dir[fd] = dir;
	}
	if (fd >= 0 && (flags & O_CREAT))
		event("create ", name);
	return fd;
}

/* Dropping the cached pages is what makes the next read come from flash. */
static int host_posix_fadvise(int fd, off_t off, off_t len, int advice)
{
	(void)off; (void)len; (void)advice;
	event("cold ", fd_name[fd]);
	if (h.flash_damages && !strcmp(fd_name[fd], h.flash_damages)) {
		int w = openat(fd_dir[fd], fd_name[fd], O_WRONLY);

		if (w < 0 || pwrite(w, "X", 1, 9) != 1) abort();
		close(w);
	}
	return 0;
}

static int host_fsync(int fd)
{
	struct stat st;

	if (fstat(fd, &st) < 0) abort();
	event("fsync ", S_ISDIR(st.st_mode) ? "directory" : fd_name[fd]);
	return fsync(fd);
}

static ssize_t host_write(int fd, const void *buf, size_t len)
{
	if (h.write_fails && !strcmp(fd_name[fd], h.write_fails)) { errno = ENOSPC; return -1; }
	return write(fd, buf, len > 5000 ? 5000 : len);	/* short writes are legal */
}

static int host_renameat(int from, const char *old, int to, const char *new)
{
	if (h.rename_fails) { errno = EIO; return -1; }
	event("rename ", new);
	return renameat(from, old, to, new);
}

#ifndef POSIX_FADV_DONTNEED
#define POSIX_FADV_DONTNEED 4
#endif
#define unshare host_unshare
#define mount host_mount
#define umount host_umount
#define fstatvfs host_fstatvfs
#define openat host_openat
#define posix_fadvise host_posix_fadvise
#define fsync host_fsync
#define write host_write
#define renameat host_renameat
#define main stage_recovery_main
#define PROC_MTD_PATH		"mtd"
#define PROC_MEMINFO_PATH	"meminfo"
#define PROC_MOUNTS_PATH	"mounts"
#define SYS_MTD_FLAGS_FMT	"mtd%d-flags"
#define TMP_DIR			"tmp"
#define K6_STAGE_RECOVERY_HOST_TEST
#include "../tools/k6-stage-recovery.c"
#undef unshare
#undef mount
#undef umount
#undef fstatvfs
#undef openat
#undef posix_fadvise
#undef fsync
#undef write
#undef renameat
#undef main

/* ---- Fixture ------------------------------------------------------------ */
#define CHECK(c) do { if (!(c)) { \
	fprintf(stderr, "FAIL %s:%d: %s\n--- stderr\n%s--- events\n%s", __func__, __LINE__, #c, \
		err_text, events); exit(1); } } while (0)
#define PAYLOAD 40000

static uint8_t img[64 + PAYLOAD];
static char id[65], kernel_hash[65], other_id[65], err_text[2048], out_text[2048], events[4096];

static void run_sh(const char *cmd)
{
	if (system(cmd) != 0) { fprintf(stderr, "fixture command failed: %s\n", cmd); exit(1); }
}

static void put(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");

	if (!f || fwrite(data, 1, len, f) != len || fclose(f)) { perror(path); exit(1); }
}

static void put_text(const char *path, const char *text) { put(path, text, strlen(text)); }

static size_t get(const char *path, char *buf, size_t size)
{
	FILE *f = fopen(path, "rb");
	size_t n = f ? fread(buf, 1, size - 1, f) : 0;

	if (f)
		fclose(f);
	buf[n] = '\0';
	return n;
}

/* Absolute, so that code which followed the link would really arrive somewhere. */
static void link_to(const char *target, const char *path)
{
	char cwd[PATH_MAX], full[2 * PATH_MAX];

	if (!getcwd(cwd, sizeof(cwd))) abort();
	snprintf(full, sizeof(full), "%s/%s", cwd, target);
	if (symlink(full, path) < 0) { perror(path); exit(1); }
}

static int exists(const char *path) { struct stat st; return lstat(path, &st) == 0; }

static const char *path_in(const char *base, const char *dir, const char *name)
{
	static char p[4][PATH_MAX];
	static int i;

	i = (i + 1) % 4;
	snprintf(p[i], sizeof(p[i]), "%s/%s%s%s", base, dir, *name ? "/" : "", name);
	return p[i];
}
#define SRC(name)	path_in("bundle", id, name)
#define DEST(name)	path_in("flash/kernel6/boot", id, name)
#define BOOT(name)	path_in("flash/kernel6/boot", name, "")

static void hash_hex(const void *data, size_t len, char out[65])
{
	struct sha256_state st;

	sha256_init(&st);
	sha256_process(&st, data, len);
	sha256_hex(&st, out);
}

static void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static void seal_header(void)
{
	memset(img + 4, 0, 4);
	put_be32(img + 4, ~crc32_update(~0U, img, 64));
}

static void make_image(const char *name)
{
	int i;

	memset(img, 0, 64);
	for (i = 0; i < PAYLOAD; i++)
		img[64 + i] = (uint8_t)(i * 7 + (i >> 8));
	put_be32(img, 0x27051956U);
	put_be32(img + 12, PAYLOAD);
	put_be32(img + 24, ~crc32_update(~0U, img + 64, PAYLOAD));
	memcpy(img + 32, name, strlen(name));
	seal_header();
}

/* Write bundle/<id>/ for the current image (or manifest text) and name it correctly. */
static void make_bundle_with(const char *manifest)
{
	char text[256];

	hash_hex(img, sizeof(img), kernel_hash);
	if (manifest)
		snprintf(text, sizeof(text), manifest, kernel_hash);
	else
		snprintf(text, sizeof(text), "%s  kernel.uImage\n", kernel_hash);
	hash_hex(text, strlen(text), id);
	run_sh("rm -rf bundle && mkdir -p bundle");
	mkdir(SRC(""), 0700);
	put_text(SRC("SHA256SUMS"), text);
	put(SRC("kernel.uImage"), img, sizeof(img));
}

static void reset(void)
{
	memset(&h, 0, sizeof(h));
	h.free_kib = 4340;
	run_sh("rm -rf ./* && mkdir -p tmp flash bundle");
	put_text("meminfo", "MemTotal:          61320 kB\nMemFree:           20000 kB\n");
	put_text("mtd", "dev:    size   erasesize  name\n"
		 "mtd1: 000f0000 00010000 \"kernel\"\nmtd4: 00500000 00010000 \"data\"\n"
		 "mtd5: 00500000 00010000 \"cache\"\n");
	put_text("mtd5-flags", "0xc00\n");
	put_text("mounts", "rootfs / rootfs rw 0 0\n/dev/mtdblock5 /cache jffs2 rw,relatime 0 0\n");
	make_image("Linux-6.18.65-recovery");
	make_bundle_with(NULL);
	memset(other_id, 'a', 64);
}

/* Run the stager in a child, exactly as from a shell. Returns its exit status. */
static int run_args(const char *a1, const char *a2)
{
	int status;
	pid_t pid;

	unlink("events");
	fflush(NULL);
	pid = fork();
	if (pid == 0) {
		char arg0[] = "k6-stage-recovery", b1[PATH_MAX], b2[PATH_MAX];
		char *argv[4] = { arg0, NULL, NULL, NULL };
		int argc = 1;

		if (a1) { snprintf(b1, sizeof(b1), "%s", a1); argv[argc++] = b1; }
		if (a2) { snprintf(b2, sizeof(b2), "%s", a2); argv[argc++] = b2; }
		if (!freopen("err", "w", stderr) || !freopen("out", "w", stdout)) abort();
		alarm(20);	/* a FIFO must be refused, not waited for */
		exit(stage_recovery_main(argc, argv));
	}
	waitpid(pid, &status, 0);
	get("err", err_text, sizeof(err_text));
	get("out", out_text, sizeof(out_text));
	get("events", events, sizeof(events));
	CHECK(WIFEXITED(status));
	return WEXITSTATUS(status);
}
static int run(void) { return run_args(SRC(""), NULL); }

static int tmp_is_empty(void) { return rmdir("tmp") == 0 && mkdir("tmp", 0700) == 0; }

static int active_is(const char *want)
{
	char text[256], line[80];

	snprintf(line, sizeof(line), "%s\n", want);
	get(BOOT("active"), text, sizeof(text));
	return !strcmp(text, line);
}

static int dest_is_complete(void)
{
	static char a[sizeof(img) + 2], b[sizeof(img) + 2];
	size_t n = get(SRC("kernel.uImage"), a, sizeof(a));

	if (get(DEST("kernel.uImage"), b, sizeof(b)) != n || n != sizeof(img) || memcmp(a, b, n))
		return 0;
	n = get(SRC("SHA256SUMS"), a, sizeof(a));
	return n && get(DEST("SHA256SUMS"), b, sizeof(b)) == n && !memcmp(a, b, n);
}

static void staged_ok(void)
{
	CHECK(dest_is_complete());
	CHECK(active_is(id));
	CHECK(!exists(BOOT("active.new")));
	CHECK(!exists(BOOT("previous")));
	CHECK(tmp_is_empty());
	CHECK(strstr(events, "umount") != NULL);
	CHECK(strstr(out_text, id) != NULL && strstr(out_text, " KiB free") != NULL);
	CHECK(!*err_text);
}

/* Refused before the store was mounted: nothing on flash can have changed. */
static void refused_unmounted(int status, const char *why)
{
	CHECK(status == 1);
	CHECK(strstr(err_text, why) != NULL);
	CHECK(!*events && !*out_text);
	CHECK(rmdir("flash") == 0 && mkdir("flash", 0700) == 0);
	CHECK(tmp_is_empty());
}

/* Refused with the store mounted: the older active pointer survives, the mount does not. */
static void refused_mounted(int status, const char *why)
{
	CHECK(status == 1);
	CHECK(strstr(err_text, why) != NULL);
	CHECK(!*out_text);
	CHECK(strstr(events, "mount /dev/mtdblock5\n") && strstr(events, "umount\n"));
	CHECK(strstr(events, "rename") == NULL);
	CHECK(!exists(BOOT("previous")));
	CHECK(tmp_is_empty());
}

/* An older stage-2 is active, with its bundle and an unrelated file on the store. */
static void other_active(void)
{
	char line[80];

	run_sh("mkdir -p flash/kernel6/boot");
	mkdir(BOOT(other_id), 0700);
	put_text(path_in("flash/kernel6/boot", other_id, "kernel.uImage"), "older\n");
	snprintf(line, sizeof(line), "%s\n", other_id);
	put_text(BOOT("active"), line);
	put_text("flash/crashlog-1.json", "{}\n");
}

static int others_untouched(void)
{
	return exists(path_in("flash/kernel6/boot", other_id, "kernel.uImage")) &&
	       exists("flash/crashlog-1.json");
}

/* ---- Tests -------------------------------------------------------------- */
static void test_fresh_stage_and_order(void)
{
	char want[1024];

	reset();
	CHECK(run() == 0);
	staged_ok();
	/* Each file is synced and read back from flash before the next one starts. */
	snprintf(want, sizeof(want),
		 "mount /dev/mtdblock5\n"
		 "fsync directory\nfsync directory\nfsync directory\n"
		 "create kernel.uImage\nfsync kernel.uImage\nfsync directory\ncold kernel.uImage\n"
		 "create SHA256SUMS\nfsync SHA256SUMS\nfsync directory\ncold SHA256SUMS\n"
		 "create active.new\nfsync active.new\nrename active\nfsync directory\ncold active\n"
		 "umount\n");
	CHECK(!strcmp(events, want));
	/* A trailing slash names the same bundle; so does the Layout R "store" label. */
	reset();
	put_text("mtd", "mtd5: 004a0000 00010000 \"store\"\n");
	CHECK(run_args(path_in(SRC(""), "", ""), NULL) == 0);
	staged_ok();
	/* sysfs flags are optional (older kernels). */
	reset();
	unlink("mtd5-flags");
	CHECK(run() == 0);
	staged_ok();
}

static void test_idempotent(void)
{
	reset();
	CHECK(run() == 0);
	h.free_kib = 100;	/* a complete bundle needs no room */
	CHECK(run() == 0);
	staged_ok();
	CHECK(!strstr(events, "create") && !strstr(events, "rename"));
	/* Complete but never activated: only the pointer is written. */
	unlink(BOOT("active"));
	CHECK(run() == 0);
	staged_ok();
	CHECK(!strstr(events, "create kernel.uImage") && !strstr(events, "create SHA256SUMS"));
	/* The loader rejects a pointer with trailing data, so it is rewritten. */
	{
		char line[100];

		snprintf(line, sizeof(line), "%s\njunk", id);
		put_text(BOOT("active"), line);
	}
	CHECK(run() == 0);
	staged_ok();
}

static void test_incomplete_destination(void)
{
	int mode;

	for (mode = 0; mode < 5; mode++) {
		reset();
		other_active();
		unlink(BOOT("active"));
		mkdir(DEST(""), 0700);
		if (mode == 1 || mode == 3)	/* cut during the kernel copy */
			put(DEST("kernel.uImage"), img, 9000);
		if (mode == 2 || mode == 4) {	/* right length, wrong bytes */
			char text[128];

			img[500] ^= 1;
			put(DEST("kernel.uImage"), img, sizeof(img));
			img[500] ^= 1;
			get(SRC("SHA256SUMS"), text, sizeof(text));
			put_text(DEST("SHA256SUMS"), mode == 4 ? text : "damaged\n");
		}
		if (mode == 3) {
			put_text(DEST("notes.txt"), "someone else's file\n");
			refused_mounted(run(), "unexpected files");
			CHECK(exists(DEST("notes.txt")) && exists(DEST("kernel.uImage")));
			CHECK(!exists(BOOT("active")));
			continue;
		}
		CHECK(run() == 0);
		staged_ok();
		CHECK(others_untouched());
	}
	/* An interrupted pointer update leaves active.new behind. */
	reset();
	run_sh("mkdir -p flash/kernel6/boot");
	put_text(BOOT("active.new"), "half");
	CHECK(run() == 0);
	staged_ok();
}

static void test_different_active(void)
{
	reset();
	other_active();
	refused_mounted(run(), "--replace-active");
	CHECK(active_is(other_id) && !exists(DEST("")) && others_untouched());

	CHECK(run_args("--replace-active", SRC("")) == 0);
	staged_ok();
	CHECK(others_untouched());

	/* A "previous" pointer someone else wrote is neither updated nor removed. */
	reset();
	other_active();
	put_text(BOOT("previous"), "left alone\n");
	CHECK(run_args("--replace-active", SRC("")) == 0);
	CHECK(active_is(id));
	{
		char text[64];

		get(BOOT("previous"), text, sizeof(text));
		CHECK(!strcmp(text, "left alone\n"));
	}
}

static void test_bad_bundles(void)
{
	static const char *const manifests[] = {
		"%s  kernel.uImage", "%s kernel.uImage\n", "%s  kernel.uImage\n\n",
		"%s  other.uImage\n", "%.63sG  kernel.uImage\n", "",
	};
	char wrong[PATH_MAX];
	size_t i;

	for (i = 0; i < sizeof(manifests) / sizeof(manifests[0]); i++) {
		reset();
		make_bundle_with(manifests[i]);
		refused_unmounted(run(), "SHA256SUMS must");
	}
	reset();	/* directory name is not the manifest's hash */
	snprintf(wrong, sizeof(wrong), "%s", path_in("bundle", other_id, ""));
	CHECK(rename(SRC(""), wrong) == 0);
	refused_unmounted(run_args(wrong, NULL), "directory name");
	reset();	/* directory name is no hash at all */
	CHECK(rename(SRC(""), "bundle/recovery") == 0);
	refused_unmounted(run_args("bundle/recovery", NULL), "directory name");
	reset();	/* kernel differs from the manifest */
	img[300] ^= 1;
	put(SRC("kernel.uImage"), img, sizeof(img));
	refused_unmounted(run(), "does not match SHA256SUMS");
	reset();
	put_text(SRC("extra"), "x");
	refused_unmounted(run(), "exactly");
	reset();
	unlink(SRC("kernel.uImage"));
	refused_unmounted(run(), "kernel.uImage is missing");
	reset();
	unlink(SRC("SHA256SUMS"));
	refused_unmounted(run(), "SHA256SUMS is missing");
}

static void test_bad_uimages(void)
{
	reset();
	img[0] ^= 1;
	seal_header();
	make_bundle_with(NULL);
	refused_unmounted(run(), "magic");
	reset();
	img[40] ^= 1;	/* header changed after its CRC was taken */
	make_bundle_with(NULL);
	refused_unmounted(run(), "header CRC");
	reset();
	img[64 + PAYLOAD - 1] ^= 1;
	make_bundle_with(NULL);
	refused_unmounted(run(), "data CRC");
	reset();
	put_be32(img + 12, PAYLOAD - 1);	/* length disagrees with the file */
	seal_header();
	make_bundle_with(NULL);
	refused_unmounted(run(), "data CRC");
	reset();
	make_image("Linux-6.18.65-k6s2");
	make_bundle_with(NULL);
	refused_unmounted(run(), "not a recovery image");
	reset();	/* any version, any case, and a name that fills the field */
	make_image("Linux-7.1-harmony-build-RECOVERY");
	make_bundle_with(NULL);
	CHECK(run() == 0);
	staged_ok();
}

static void test_memory_and_space(void)
{
	reset();
	put_text("meminfo", "MemTotal:          39999 kB\n");
	refused_unmounted(run(), "39999 kB");
	put_text("meminfo", "MemFree:           50000 kB\n");
	refused_unmounted(run(), "MemTotal");
	put_text("meminfo", "MemTotal:          40000 kB\n");
	CHECK(run() == 0);
	staged_ok();

	reset();
	other_active();
	h.free_kib = 1748;
	refused_mounted(run_args("--replace-active", SRC("")), "1748 KiB");
	CHECK(active_is(other_id) && !exists(DEST("")) && others_untouched());
	h.free_kib = 1752;
	CHECK(run_args("--replace-active", SRC("")) == 0);
	staged_ok();
}

static void test_symlinks_and_special_files(void)
{
	static const char *const levels[] = { "flash/kernel6", "flash/kernel6/boot" };
	size_t i;

	reset();
	run_sh("mv bundle real && mkdir bundle");
	link_to(path_in("real", id, ""), SRC(""));
	refused_unmounted(run(), "not a plain directory");
	refused_unmounted(run_args(path_in(SRC(""), "", ""), NULL), "not a plain directory");
	for (i = 0; i < 2; i++) {
		const char *name = i ? "kernel.uImage" : "SHA256SUMS";

		reset();
		CHECK(rename(SRC(name), "moved") == 0);
		link_to("moved", SRC(name));
		refused_unmounted(run(), "not a regular file");
		reset();
		unlink(SRC(name));
		CHECK(mkfifo(SRC(name), 0600) == 0);
		refused_unmounted(run(), "not a regular file");
	}
	for (i = 0; i < 2; i++) {
		reset();
		run_sh(i ? "mkdir -p elsewhere flash/kernel6" : "mkdir -p elsewhere/boot");
		link_to("elsewhere", levels[i]);
		refused_mounted(run(), "not a plain directory");
		CHECK(!exists(path_in("elsewhere", id, "")) &&
		      !exists(path_in("elsewhere/boot", id, "")));
	}
	reset();
	run_sh("mkdir -p elsewhere flash/kernel6/boot");
	link_to("elsewhere", DEST(""));
	refused_mounted(run(), "not a plain directory");
	CHECK(rmdir("elsewhere") == 0);
	reset();
	run_sh("mkdir -p flash/kernel6/boot");
	put_text("elsewhere", "keep\n");
	link_to("elsewhere", BOOT("active"));
	refused_mounted(run_args("--replace-active", SRC("")), "active is not a regular file");
	reset();	/* a planted active.new is replaced, never followed */
	run_sh("mkdir -p flash/kernel6/boot");
	put_text("elsewhere", "keep\n");
	link_to("elsewhere", BOOT("active.new"));
	CHECK(run() == 0);
	staged_ok();
	{
		char text[16];

		get("elsewhere", text, sizeof(text));
		CHECK(!strcmp(text, "keep\n"));
	}
}

static void test_partition_and_mount_guards(void)
{
	int fd;

	reset();
	put_text("mtd", "mtd4: 00500000 00010000 \"data\"\n");
	refused_unmounted(run(), "no store or cache partition");
	reset();
	put_text("mtd", "mtd5: 00508000 00010000 \"cache\"\n");
	refused_unmounted(run(), "no store or cache partition");
	reset();
	put_text("mtd5-flags", "0x800\n");
	refused_unmounted(run(), "read-only");
	reset();
	put_text("mtd5-flags", "\n");
	refused_unmounted(run(), "read-only");
	reset();
	h.unshare_fails = 1;
	refused_unmounted(run(), "namespace");
	reset();
	h.mount_fails = 1;
	refused_unmounted(run(), "cannot mount");
	reset();
	other_active();
	h.mount_ro = 1;
	refused_mounted(run_args("--replace-active", SRC("")), "not writable JFFS2");
	CHECK(active_is(other_id) && !strstr(events, "create"));

	/* The same /tmp lock the other staging scripts take. */
	reset();
	fd = open("tmp", O_RDONLY);
	CHECK(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0);
	refused_unmounted(run(), "another staging operation");
	close(fd);
	CHECK(run() == 0);
	staged_ok();

	reset();
	CHECK(run_args(NULL, NULL) == 2 && !*events);
	CHECK(run_args("--force", NULL) == 2 && !*events);
	CHECK(run_args("--force", SRC("")) == 2 && !*events);
}

static void test_failures_keep_active(void)
{
	static const char *const files[] = { "kernel.uImage", "SHA256SUMS", "active.new" };
	size_t i;

	for (i = 0; i < 3; i++) {
		reset();
		other_active();
		h.write_fails = files[i];
		refused_mounted(run_args("--replace-active", SRC("")), "cannot write");
		CHECK(active_is(other_id) && others_untouched());
		/* A failed copy must not leave the hub's cache partition full. */
		CHECK(exists(DEST("")) == (i == 2));
		h.write_fails = NULL;	/* the next run finishes the job */
		CHECK(run_args("--replace-active", SRC("")) == 0);
		staged_ok();
	}
	reset();
	other_active();
	h.rename_fails = "active";
	refused_mounted(run_args("--replace-active", SRC("")), "cannot write");
	CHECK(active_is(other_id));

	/* What the flash returns after the sync differs from what was written. */
	for (i = 0; i < 2; i++) {
		reset();
		other_active();
		h.flash_damages = files[i];
		refused_mounted(run_args("--replace-active", SRC("")), "read back");
		CHECK(active_is(other_id) && others_untouched() && !exists(DEST("")));
	}
}

int main(void)
{
	char dir[] = "/tmp/stage-recovery-test.XXXXXX", cmd[80];

	if (!mkdtemp(dir) || chdir(dir) < 0) { perror("mkdtemp"); return 1; }
	test_fresh_stage_and_order();
	test_idempotent();
	test_incomplete_destination();
	test_different_active();
	test_bad_bundles();
	test_bad_uimages();
	test_memory_and_space();
	test_symlinks_and_special_files();
	test_partition_and_mount_guards();
	test_failures_keep_active();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	run_sh(cmd);
	printf("ok: recovery stager bundle checks, memory and space floors, write order, readback, "
	       "restage, replace guard, no previous pointer\n");
	return 0;
}
