// SPDX-License-Identifier: GPL-2.0
/*
 * QEMU test-only helper for asserting trusted.overlay.* xattrs on JFFS2.
 *
 *   qemu-xattr-check set PATH NAME VALUE    set xattr via lsetxattr
 *   qemu-xattr-check assert-clean TREE      recursively verify zero trusted.overlay.* xattrs
 *   qemu-xattr-check assert-val PATH NAME VAL  verify lgetxattr(PATH, NAME) == VAL
 */
#include "nolibc.h"
#include <linux/limits.h>

#ifndef __NR_lsetxattr
#define __NR_lsetxattr 4225
#endif
#ifndef __NR_lgetxattr
#define __NR_lgetxattr 4228
#endif
#ifndef __NR_llistxattr
#define __NR_llistxattr 4231
#endif

static int check_clean_one(const char *path)
{
	static char names[4096];
	long n = my_syscall3(__NR_llistxattr, path, names, sizeof(names));
	char *p;

	if (n == -EOPNOTSUPP || n == -ENODATA || n == 0)
		return 0;
	if (n < 0) {
		fprintf(stderr, "llistxattr %s failed (%ld)\n", path, n);
		return 1;
	}
	for (p = names; p < names + n; p += strlen(p) + 1) {
		if (!strncmp(p, "trusted.overlay.", 16)) {
			fprintf(stderr, "leftover xattr %s on %s\n", p, path);
			return 1;
		}
	}
	return 0;
}

static int check_clean_tree(char *path, size_t len)
{
	DIR *d;
	struct dirent ent, *res;
	struct statx st;
	int bad = 0;

	bad |= check_clean_one(path);
	if (my_syscall5(__NR_statx, AT_FDCWD, path, AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS, &st) < 0)
		return 1;
	if (!S_ISDIR(st.stx_mode))
		return bad;
	d = opendir(path);
	if (!d)
		return 1;
	while (!readdir_r(d, &ent, &res) && res) {
		size_t nlen = strlen(ent.d_name);

		if (!strcmp(ent.d_name, ".") || !strcmp(ent.d_name, ".."))
			continue;
		if (len + nlen + 2 > PATH_MAX) {
			bad = 1;
			continue;
		}
		path[len] = '/';
		memcpy(path + len + 1, ent.d_name, nlen + 1);
		bad |= check_clean_tree(path, len + nlen + 1);
		path[len] = '\0';
	}
	closedir(d);
	return bad;
}

int main(int argc, char **argv)
{
	if (argc == 5 && !strcmp(argv[1], "set")) {
		size_t vlen = strlen(argv[4]);
		long rc = my_syscall5(__NR_lsetxattr, argv[2], argv[3], argv[4], vlen, 0);

		if (rc < 0) {
			fprintf(stderr, "lsetxattr %s %s failed (%ld)\n", argv[2], argv[3], rc);
			return 1;
		}
		return 0;
	}
	if (argc == 3 && !strcmp(argv[1], "assert-clean")) {
		static char buf[PATH_MAX];
		size_t len = strlen(argv[2]);

		if (len >= sizeof(buf))
			return 1;
		memcpy(buf, argv[2], len + 1);
		return check_clean_tree(buf, len);
	}
	if (argc == 5 && !strcmp(argv[1], "assert-val")) {
		char val[64];
		long n = my_syscall4(__NR_lgetxattr, argv[2], argv[3], val, sizeof(val));

		if (n != (long)strlen(argv[4]) || memcmp(val, argv[4], (size_t)n) != 0) {
			fprintf(stderr, "xattr %s on %s mismatch (rc=%ld)\n", argv[3], argv[2], n);
			return 1;
		}
		return 0;
	}
	fprintf(stderr, "usage: qemu-xattr-check set|assert-clean|assert-val ...\n");
	return 2;
}
