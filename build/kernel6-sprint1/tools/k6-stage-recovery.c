// SPDX-License-Identifier: GPL-2.0
/*
 * Stage the recovery image on the stock mtd5 as /kernel6/boot/<id>/ and point
 * /kernel6/boot/active at it, for the stock-map kexec loader to boot.
 *
 *   k6-stage-recovery [--replace-active] /path/to/<id>
 *
 * <id>/ holds exactly SHA256SUMS ("<sha256>  kernel.uImage\n") and kernel.uImage;
 * <id> is the SHA-256 of SHA256SUMS. Runs on stock 2.6.31 and on two-slot 6.18 and
 * needs no BusyBox applet. It links musl, not nolibc like k6-stage: nolibc's stat
 * needs statx, which 2.6.31 does not have.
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
#include <unistd.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#ifndef K6_STAGE_RECOVERY_HOST_TEST
#include <sched.h>
#include <sys/mount.h>
#include "sha256_i.h"
#define PROC_MTD_PATH		"/proc/mtd"
#define PROC_MEMINFO_PATH	"/proc/meminfo"
#define PROC_MOUNTS_PATH	"/proc/mounts"
#define SYS_MTD_FLAGS_FMT	"/sys/class/mtd/mtd%d/flags"
#define TMP_DIR			"/tmp"
#endif

#define MIN_MEM_KB	40000UL		/* 64 MB hubs only, as in stage-stage2.sh */
#define MIN_FREE_KIB	1750U
#define UIMAGE_MAGIC	0x27051956U
#define MTD_WRITEABLE	0x400UL
#define MANIFEST_TAIL	"  kernel.uImage\n"
#define MANIFEST_LEN	(64 + (int)sizeof(MANIFEST_TAIL) - 1)
#define DIR_FLAGS	(O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
#define NEW_FLAGS	(O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC)

static int fail(const char *fmt, ...)
{
	va_list ap;

	fputs("Recovery staging stopped: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	return -1;
}

static u32 be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static u32 crc32_update(u32 crc, const u8 *p, size_t len)
{
	int bit;

	while (len--) {
		crc ^= *p++;
		for (bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320U & -(crc & 1U));
	}
	return crc;
}

static void sha256_hex(struct sha256_state *st, char out[65])
{
	u8 digest[32];
	int i;

	sha256_done(st, digest);
	for (i = 0; i < 32; i++)
		snprintf(out + 2 * i, 3, "%02x", digest[i]);
}

static int is_hex64(const char *s)
{
	return strspn(s, "0123456789abcdef") == 64 && s[64] == '\0';
}

static ssize_t read_full(int fd, void *buf, size_t len)
{
	size_t got = 0;
	ssize_t n;

	while (got < len && (n = read(fd, (u8 *)buf + got, len - got)) != 0) {
		if (n < 0)
			return -1;
		got += (size_t)n;
	}
	return (ssize_t)got;
}

static int write_full(int fd, const void *buf, size_t len)
{
	const u8 *p = buf;
	ssize_t n;

	for (; len; p += n, len -= (size_t)n)
		if ((n = write(fd, p, len)) <= 0)
			return -1;
	return 0;
}

/* Open a regular file, never through a symlink; O_NONBLOCK so a FIFO cannot hang us.
 * On flash the cached pages are dropped first, so the read comes back from the NOR. */
static int open_file(int dir, const char *name, int on_flash)
{
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat st;

	if (fd < 0)
		return -1;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		errno = EINVAL;
		return -1;
	}
	if (on_flash)
		posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
	return fd;
}

/* Returns what is wrong, or NULL; hash gets the kernel hash the manifest names. */
static const char *check_manifest(int dir, const char *id, char hash[65], int on_flash)
{
	int fd = open_file(dir, "SHA256SUMS", on_flash);
	char text[MANIFEST_LEN + 1], sum[65];
	struct sha256_state st;
	ssize_t n;

	if (fd < 0)
		return "SHA256SUMS is missing or not a regular file";
	n = read_full(fd, text, sizeof(text));
	close(fd);
	snprintf(hash, 65, "%.64s", n == MANIFEST_LEN ? text : "");
	if (!is_hex64(hash) || memcmp(text + 64, MANIFEST_TAIL, sizeof(MANIFEST_TAIL) - 1))
		return "SHA256SUMS must be the one line \"<sha256>  kernel.uImage\"";
	sha256_init(&st);
	sha256_process(&st, (u8 *)text, MANIFEST_LEN);
	sha256_hex(&st, sum);
	return strcmp(sum, id) ? "the directory name is not the SHA-256 of SHA256SUMS" : NULL;
}

static const char *check_kernel(int dir, const char *hash, int on_flash)
{
	int fd = open_file(dir, "kernel.uImage", on_flash);
	u8 hdr[64], buf[16384];
	char sum[65], name[33];
	struct sha256_state st;
	u32 crc = ~0U, hcrc;
	u64 len = 0;
	ssize_t n;

	if (fd < 0)
		return "kernel.uImage is missing or not a regular file";
	sha256_init(&st);
	n = read_full(fd, hdr, sizeof(hdr));
	if (n == sizeof(hdr)) {
		sha256_process(&st, hdr, sizeof(hdr));
		while ((n = read_full(fd, buf, sizeof(buf))) > 0) {
			sha256_process(&st, buf, (size_t)n);
			crc = crc32_update(crc, buf, (size_t)n);
			len += (u64)n;
		}
	} else {
		n = -1;
	}
	close(fd);
	if (n < 0)
		return "kernel.uImage is too short or cannot be read";
	sha256_hex(&st, sum);
	if (strcmp(sum, hash))
		return "kernel.uImage does not match SHA256SUMS";
	if (be32(hdr) != UIMAGE_MAGIC)
		return "kernel.uImage has no uImage magic";
	hcrc = be32(hdr + 4);
	memset(hdr + 4, 0, 4);
	if (~crc32_update(~0U, hdr, sizeof(hdr)) != hcrc)
		return "kernel.uImage has a bad header CRC";
	if (be32(hdr + 12) != len || ~crc != be32(hdr + 24))
		return "kernel.uImage has a bad data CRC";
	snprintf(name, sizeof(name), "%.32s", (char *)hdr + 32);
	return strcasestr(name, "recovery") ? NULL : "kernel.uImage is not a recovery image";
}

static int only_bundle_files(int dir)
{
	int fd = openat(dir, ".", DIR_FLAGS), ok = 1;
	DIR *d = fd < 0 ? NULL : fdopendir(fd);
	struct dirent *e;

	if (!d)
		return 0;
	while ((e = readdir(d)))
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") &&
		    strcmp(e->d_name, "SHA256SUMS") && strcmp(e->d_name, "kernel.uImage"))
			ok = 0;
	closedir(d);
	return ok;
}

static unsigned long mem_total_kb(void)
{
	FILE *f = fopen(PROC_MEMINFO_PATH, "r");
	unsigned long kb = 0;
	char line[128];

	if (!f)
		return 0;
	while (!kb && fgets(line, sizeof(line), f))
		if (!strncmp(line, "MemTotal:", 9))
			kb = strtoul(line + 9, NULL, 10);
	fclose(f);
	return kb;
}

/* The writable "store" or stock "cache" partition's mtd number, or -1. */
static int find_store(void)
{
	unsigned long idx, size;
	char line[128], *end;
	int mtd = -1, store = 0;
	FILE *f = fopen(PROC_MTD_PATH, "r");

	/* mtd5: 00500000 00010000 "cache" */
	while (f && !store && fgets(line, sizeof(line), f)) {
		store = strstr(line, " \"store\"\n") != NULL;
		if (strncmp(line, "mtd", 3) || !(store || strstr(line, " \"cache\"\n")))
			continue;
		idx = strtoul(line + 3, &end, 10);
		size = *end == ':' ? strtoul(end + 1, NULL, 16) : 0;
		mtd = size >= 0x100000 && size % 0x10000 == 0 ? (int)idx : -1;
	}
	if (f)
		fclose(f);
	if (mtd < 0)
		return fail("no store or cache partition of a valid size in /proc/mtd");
	snprintf(line, sizeof(line), SYS_MTD_FLAGS_FMT, mtd);
	f = fopen(line, "r");
	if (f) {
		end = fgets(line, sizeof(line), f);
		fclose(f);
		if (!end || !(strtoul(line, NULL, 16) & MTD_WRITEABLE))
			return fail("the running kernel marks mtd%d read-only", mtd);
	}
	return mtd;
}

static int mounted_rw(const char *dev, const char *mnt)
{
	char line[PATH_MAX + 128], want[PATH_MAX + 64];
	FILE *f = fopen(PROC_MOUNTS_PATH, "r");
	int ok = 0;

	snprintf(want, sizeof(want), "%s %s jffs2 rw,", dev, mnt);
	while (f && fgets(line, sizeof(line), f))
		ok |= !strncmp(line, want, strlen(want));
	if (f)
		fclose(f);
	return ok;
}

static unsigned long free_kib(int fd)
{
	struct statvfs sv;

	return fstatvfs(fd, &sv) < 0 ? 0 : (unsigned long)((u64)sv.f_bavail * sv.f_frsize / 1024);
}

/* Open one directory level, creating it if absent, never through a symlink. */
static int open_dir(int parent, const char *name)
{
	if (mkdirat(parent, name, 0700) == 0 ? fsync(parent) < 0 : errno != EEXIST)
		return -1;
	return openat(parent, name, DIR_FLAGS);
}

static int copy_file(int from, int to, const char *name)
{
	int in = open_file(from, name, 0), out = openat(to, name, NEW_FLAGS, 0600);
	int ok = in >= 0 && out >= 0;
	ssize_t n = 0;
	u8 buf[16384];

	while (ok && (n = read_full(in, buf, sizeof(buf))) > 0)
		ok = write_full(out, buf, (size_t)n) == 0;
	ok = ok && n == 0 && fsync(out) == 0 && fsync(to) == 0;
	if (!ok)
		fail("cannot write %s to mtd5: %s", name, strerror(errno));
	if (in >= 0)
		close(in);
	if (out >= 0)
		close(out);
	return ok ? 0 : -1;
}

/* Fill /kernel6/boot/<id>/ unless it already holds the verified bundle. */
static int stage_bundle(int boot, int src, const char *id, const char *hash)
{
	int dest = openat(boot, id, DIR_FLAGS), rc = -1, writing = 0;
	const char *bad;
	unsigned long kib;
	char got[65];

	if (dest < 0 && errno != ENOENT)
		return fail("%s on mtd5 is not a plain directory", id);
	if (dest >= 0) {
		if (!check_manifest(dest, id, got, 1) && !check_kernel(dest, hash, 1)) {
			close(dest);
			return 0;
		}
		if (!only_bundle_files(dest)) {
			fail("unexpected files in the incomplete %s on mtd5; nothing removed", id);
			goto out;
		}
		if ((unlinkat(dest, "SHA256SUMS", 0) < 0 && errno != ENOENT) ||
		    (unlinkat(dest, "kernel.uImage", 0) < 0 && errno != ENOENT) ||
		    fsync(dest) < 0) {
			fail("cannot clear the incomplete %s on mtd5: %s", id, strerror(errno));
			goto out;
		}
	}
	kib = free_kib(boot);
	if (kib < MIN_FREE_KIB) {
		fail("mtd5 has %lu KiB free and staging needs %u KiB", kib, MIN_FREE_KIB);
		goto out;
	}
	if (dest < 0 && (dest = open_dir(boot, id)) < 0) {
		fail("cannot create %s on mtd5: %s", id, strerror(errno));
		goto out;
	}
	writing = 1;
	if (copy_file(src, dest, "kernel.uImage") < 0)
		goto out;
	bad = check_kernel(dest, hash, 1);
	if (!bad) {
		if (copy_file(src, dest, "SHA256SUMS") < 0)
			goto out;
		bad = check_manifest(dest, id, got, 1);
	}
	rc = bad ? fail("read back from mtd5: %s", bad) : 0;
out:
	if (writing && rc < 0) {	/* do not leave the hub's cache partition full */
		unlinkat(dest, "SHA256SUMS", 0);
		unlinkat(dest, "kernel.uImage", 0);
		unlinkat(boot, id, AT_REMOVEDIR);
	}
	if (dest >= 0)
		close(dest);
	return rc;
}

/* 1 when active is exactly "<id>\n", 0 when absent, 2 for this id with other bytes
 * after it, 3 for anything else, -1 when it is not a readable regular file. */
static int read_active(int boot, const char *id)
{
	int fd = open_file(boot, "active", 1);
	char text[66];
	ssize_t n;

	if (fd < 0)
		return errno == ENOENT ? 0 : -1;
	n = read_full(fd, text, sizeof(text));
	close(fd);
	if (n < 0)
		return -1;
	if (n < 64 || memcmp(text, id, 64))
		return 3;
	return n == 65 && text[64] == '\n' ? 1 : 2;
}

static int write_active(int boot, const char *id)
{
	char line[66];
	int fd, ok;

	snprintf(line, sizeof(line), "%s\n", id);
	unlinkat(boot, "active.new", 0);
	fd = openat(boot, "active.new", NEW_FLAGS, 0600);
	ok = fd >= 0 && write_full(fd, line, 65) == 0 && fsync(fd) == 0;
	if (!ok || renameat(boot, "active.new", boot, "active") < 0) {
		fail("cannot write the active pointer: %s", strerror(errno));
		ok = 0;
	}
	if (fd >= 0)
		close(fd);
	if (ok && (fsync(boot) < 0 || read_active(boot, id) != 1))
		return fail("the active pointer did not read back from mtd5");
	return ok ? 0 : -1;
}

static int stage(int root, int src, const char *id, const char *hash, int replace)
{
	int k6 = open_dir(root, "kernel6"), boot = k6 < 0 ? -1 : open_dir(k6, "boot");
	int rc = -1, active;

	if (boot < 0) {
		fail("/kernel6/boot on mtd5 is not a plain directory: %s", strerror(errno));
	} else if ((active = read_active(boot, id)) < 0) {
		fail("/kernel6/boot/active is not a regular file");
	} else if (active == 3 && !replace) {
		fail("another stage-2 is active on mtd5; pass --replace-active to replace it");
	} else {
		rc = stage_bundle(boot, src, id, hash);
		if (rc == 0 && active != 1)
			rc = write_active(boot, id);
	}
	if (boot >= 0)
		close(boot);
	if (k6 >= 0)
		close(k6);
	return rc;
}

/* Mount the store in a private namespace, which also ends with this process, and stage. */
static int stage_on_store(int src, const char *id, const char *hash, int replace)
{
	char dev[32], tmp[] = TMP_DIR "/k6-recovery.XXXXXX", mnt[PATH_MAX];
	int mtd = find_store(), lock, root, rc = -1;
	unsigned long kib = 0;

	if (mtd < 0)
		return -1;
	snprintf(dev, sizeof(dev), "/dev/mtdblock%d", mtd);
	/* The other staging scripts lock /tmp too. The lock is held until exit. */
	lock = open(TMP_DIR, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0)
		return fail("another staging operation is running");
	if (unshare(CLONE_NEWNS) < 0 || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
		return fail("cannot create a private mount namespace: %s", strerror(errno));
	if (!mkdtemp(tmp))
		return fail("cannot create a mount point: %s", strerror(errno));
	if (!realpath(tmp, mnt) ||
	    mount(dev, mnt, "jffs2", MS_NODEV | MS_NOSUID | MS_NOEXEC, NULL) < 0) {
		fail("cannot mount %s: %s", dev, strerror(errno));
		rmdir(tmp);
		return -1;
	}
	root = open(mnt, DIR_FLAGS);
	if (root < 0 || !mounted_rw(dev, mnt))
		fail("%s is not writable JFFS2", dev);
	else
		rc = stage(root, src, id, hash, replace);
	if (root >= 0) {
		kib = free_kib(root);
		close(root);
	}
	if (umount(mnt) < 0 || rmdir(mnt) < 0)
		rc = fail("cannot unmount %s: %s", dev, strerror(errno));
	if (rc == 0)
		printf("Recovery image %s staged and active; mtd5 has %lu KiB free\n", id, kib);
	return rc;
}

int main(int argc, char **argv)
{
	int replace = argc == 3 && !strcmp(argv[1], "--replace-active"), src;
	char *path = argv[argc - 1], *id, hash[65];
	unsigned long mem_kb = mem_total_kb();
	const char *bad;
	size_t len;

	if (argc != 2 + replace || path[0] == '-') {
		fprintf(stderr, "usage: k6-stage-recovery [--replace-active] /path/to/<id>\n");
		return 2;
	}
	for (len = strlen(path); len > 1 && path[len - 1] == '/'; )
		path[--len] = '\0';	/* "link/" would be followed */
	id = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
	src = open(path, DIR_FLAGS);
	if (!is_hex64(id))
		bad = "the directory name is not a SHA-256";
	else if (src < 0)
		bad = "it is not a plain directory";
	else if (!only_bundle_files(src))
		bad = "it must hold exactly SHA256SUMS and kernel.uImage";
	else if (!(bad = check_manifest(src, id, hash, 0)))
		bad = check_kernel(src, hash, 0);
	if (bad)
		fail("bundle refused: %s", bad);
	else if (mem_kb < MIN_MEM_KB)
		fail("this hub has too little memory for 6.18 (MemTotal %lu kB)", mem_kb);
	else if (stage_on_store(src, id, hash, replace) == 0)
		return 0;
	return 1;
}
