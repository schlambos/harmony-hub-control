/* SPDX-License-Identifier: GPL-2.0 */
/* /init restore-stock-data runs only in the recovery root, with no overlay
 * mounted. Recursively merges upper/ back into the flat mtd4 root (symmetric
 * with data-migration.h), translates overlayfs 0:0 char whiteouts -> .wh.<name>
 * and trusted.overlay.opaque="y" -> .wh.__dir_opaque, and strips trusted.overlay.*
 * xattrs so returning to stock 2.6.31 leaves a clean Unionfs mtd4. */

struct restore_ctx {
	char from[PATH_MAX], to[PATH_MAX];
	size_t raw_len;
	int check_only;
};

static int strip_overlay_xattrs(const char *path)
{
	static char names[XATTR_LIST_MAX];
	long count = my_syscall3(__NR_llistxattr, path, names, sizeof(names));
	char *name;

	if (count == -EOPNOTSUPP || count == -ENODATA)
		return 0;
	if (count < 0)
		return -1;
	for (name = names; name < names + count; name += strlen(name) + 1) {
		if (!strncmp(name, OVERLAY_XATTR_PREFIX, sizeof(OVERLAY_XATTR_PREFIX) - 1)) {
			long rc = my_syscall2(__NR_lremovexattr, path, name);

			if (rc < 0 && rc != -ENODATA && rc != -EOPNOTSUPP)
				return -1;
		}
	}
	return 0;
}

static int has_overlay_opaque(const char *path)
{
	char val[8];
	long rc = my_syscall4(__NR_lgetxattr, path, OVERLAY_XATTR_OPAQUE, val, sizeof(val));

	if (rc == -ENODATA || rc == -EOPNOTSUPP)
		return 0;
	if (rc < 0)
		return -1;
	return rc == 1 && val[0] == 'y';
}

static int copy_non_overlay_xattrs(const char *from, const char *to)
{
	static char names[XATTR_LIST_MAX];
	long count = my_syscall3(__NR_llistxattr, from, names, sizeof(names));
	char *name;

	if (count == -EOPNOTSUPP || count == -ENODATA)
		return 0;
	if (count < 0)
		return -1;
	for (name = names; name < names + count; name += strlen(name) + 1) {
		long size, rc;
		char *value;

		if (!strncmp(name, OVERLAY_XATTR_PREFIX, sizeof(OVERLAY_XATTR_PREFIX) - 1))
			continue;
		size = my_syscall4(__NR_lgetxattr, from, name, NULL, 0);
		if (size < 0 || size > XATTR_SIZE_MAX)
			return -1;
		value = malloc(size ? (size_t)size : 1);
		if (!value)
			return -1;
		rc = my_syscall4(__NR_lgetxattr, from, name, value, size);
		if (rc == size)
			rc = my_syscall5(__NR_lsetxattr, to, name, value, size, 0);
		else
			rc = -EIO;
		free(value);
		if (rc < 0)
			return -1;
	}
	return 0;
}

static int create_unionfs_marker(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_NOFOLLOW, 0644);

	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

static int restore_directory(struct restore_ctx *r, size_t from_len, size_t to_len);

static int restore_entry(struct restore_ctx *r, size_t from_len, size_t to_len,
			 const char *name, size_t name_len)
{
	struct statx source, target;
	int found;

	if (lookup_entry(r->from, &source) != 1 || (found = lookup_entry(r->to, &target)) < 0) {
		fprintf(stderr, "Restore stopped: cannot read metadata for %s.\n", r->from);
		return -1;
	}

	/* Guard reserved top-level names inside mtd4. */
	if (to_len - name_len - 1 == r->raw_len &&
	    (!strcmp(name, "upper") || !strcmp(name, "work"))) {
		fprintf(stderr, "Restore stopped: reserved name %s exists inside upper/.\n", name);
		return -1;
	}

	/* Directory: create or recursively merge with existing flat directory. */
	if (S_ISDIR(source.stx_mode)) {
		int opaque;
		char opaque_path[PATH_MAX];
		size_t op_len = to_len + 1 + sizeof(UNIONFS_WH_OPAQUE);

		if (found && !S_ISDIR(target.stx_mode)) {
			fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n", r->to);
			return -1;
		}
		if (found && same_entry(&source, &target)) {
			fprintf(stderr, "Restore stopped: %s has two parent links.\n", r->to);
			return -1;
		}
		opaque = has_overlay_opaque(r->from);
		if (opaque < 0) {
			fprintf(stderr, "Restore stopped: cannot read xattrs of %s.\n", r->from);
			return -1;
		}
		if (opaque) {
			struct statx op_st;
			int op_found;

			if (op_len > sizeof(opaque_path)) {
				fprintf(stderr, "Restore stopped: path exceeds PATH_MAX at %s.\n", r->to);
				return -1;
			}
			snprintf(opaque_path, sizeof(opaque_path), "%s/" UNIONFS_WH_OPAQUE, r->to);
			if (found) {
				op_found = lookup_entry(opaque_path, &op_st);
				if (op_found < 0 || (op_found == 1 && !S_ISREG(op_st.stx_mode))) {
					fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n",
						opaque_path);
					return -1;
				}
			}
		}
		if (!r->check_only) {
			if (!found) {
				if (mkdir(r->to, source.stx_mode & 07777) < 0 ||
				    copy_non_overlay_xattrs(r->from, r->to) < 0 ||
				    chown(r->to, source.stx_uid, source.stx_gid) < 0 ||
				    chmod(r->to, source.stx_mode & 07777) < 0) {
					rmdir(r->to);
					fprintf(stderr, "Restore stopped: could not create directory %s.\n", r->to);
					return -1;
				}
			} else if (strip_overlay_xattrs(r->to) < 0) {
				fprintf(stderr, "Restore stopped: could not clean xattrs on %s.\n", r->to);
				return -1;
			}
			if (opaque && create_unionfs_marker(opaque_path) < 0) {
				fprintf(stderr, "Restore stopped: could not write %s.\n", opaque_path);
				return -1;
			}
		}
		if (restore_directory(r, from_len, to_len) < 0)
			return -1;
		if (!r->check_only && rmdir(r->from) < 0) {
			fprintf(stderr, "Restore stopped: could not remove source directory %s.\n", r->from);
			return -1;
		}
		return 0;
	}

	/* Overlayfs 0:0 char-device whiteout -> Unionfs .wh.<name> regular file. */
	if (is_overlay_whiteout(&source)) {
		char wh_path[PATH_MAX];
		struct statx wh_st;
		size_t parent_len = to_len - name_len - 1;
		int wh_found;

		if (found) {
			fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n", r->to);
			return -1;
		}
		if (parent_len + 1 + 4 + name_len + 1 > sizeof(wh_path)) {
			fprintf(stderr, "Restore stopped: whiteout path exceeds PATH_MAX at %s.\n", r->to);
			return -1;
		}
		memcpy(wh_path, r->to, parent_len);
		wh_path[parent_len] = '/';
		memcpy(wh_path + parent_len + 1, UNIONFS_WH_PREFIX, 4);
		memcpy(wh_path + parent_len + 5, name, name_len + 1);

		wh_found = lookup_entry(wh_path, &wh_st);
		if (wh_found < 0 || (wh_found == 1 && !S_ISREG(wh_st.stx_mode))) {
			fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n", wh_path);
			return -1;
		}
		if (r->check_only)
			return 0;
		/* Create .wh.<name> before unlinking 0:0 char device for power-cut idempotency. */
		if (!wh_found && create_unionfs_marker(wh_path) < 0) {
			fprintf(stderr, "Restore stopped: could not create %s.\n", wh_path);
			return -1;
		}
		if (unlink(r->from) < 0) {
			fprintf(stderr, "Restore stopped: could not remove whiteout %s.\n", r->from);
			return -1;
		}
		return 0;
	}

	/* Regular file, symlink, fifo, or non-whiteout device. */
	{
		int same_file = 0;

		if (found) {
			/* JFFS2 writes the new link before unlinking the old one. If
			 * interrupted between those writes, both file names can survive. */
			same_file = !S_ISDIR(target.stx_mode) && same_entry(&source, &target);
			if (!same_file) {
				fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n", r->to);
				return -1;
			}
		}
		if (r->check_only)
			return 0;
		if (same_file ? unlink(r->from) < 0 :
		    my_syscall5(__NR_renameat2, AT_FDCWD, r->from, AT_FDCWD, r->to, 1 /* RENAME_NOREPLACE */) < 0) {
			fprintf(stderr, "Restore stopped: could not move %s; rerun after fixing mtd4.\n", r->from);
			return -1;
		}
		if (strip_overlay_xattrs(r->to) < 0) {
			fprintf(stderr, "Restore stopped: could not strip overlay xattrs on %s.\n", r->to);
			return -1;
		}
		return 0;
	}
}

static int restore_directory(struct restore_ctx *r, size_t from_len, size_t to_len)
{
	DIR *dir = opendir(r->from);
	struct dirent entry, *result;
	int status = 0;

	if (!dir)
		return (from_len == r->raw_len + 6 && errno == ENOENT) ? 0 : -1;
	while (!(status = readdir_r(dir, &entry, &result)) && result) {
		const char *name = entry.d_name;
		size_t len = strlen(name);

		if (!strcmp(name, ".") || !strcmp(name, ".."))
			continue;
		if (from_len + len + 2 > sizeof(r->from) || to_len + len + 2 > sizeof(r->to)) {
			fprintf(stderr, "Restore stopped: path exceeds PATH_MAX below %s.\n", r->from);
			status = -1;
			break;
		}
		r->from[from_len] = r->to[to_len] = '/';
		memcpy(r->from + from_len + 1, name, len + 1);
		memcpy(r->to + to_len + 1, name, len + 1);
		if (restore_entry(r, from_len + len + 1, to_len + len + 1, name, len) < 0) {
			r->from[from_len] = r->to[to_len] = '\0';
			status = -1;
			break;
		}
		r->from[from_len] = r->to[to_len] = '\0';
	}
	closedir(dir);
	return status ? -1 : 0;
}

static int restore_pass(int check_only)
{
	static struct restore_ctx r;
	size_t from_len, to_len;

	memset(&r, 0, sizeof(r));
	r.raw_len = strlen(RAW_DATA);
	r.check_only = check_only;
	from_len = (size_t)snprintf(r.from, sizeof(r.from), RAW_DATA "/upper");
	to_len = (size_t)snprintf(r.to, sizeof(r.to), RAW_DATA);
	return restore_directory(&r, from_len, to_len);
}

static int restore_stock_data(void)
{
	int lock = open(RESTORE_READY, O_RDONLY | O_CLOEXEC);
	mode_t mask;
	int rc;

	if (lock < 0) {
		fprintf(stderr, "Restore requires the offline mtd4 recovery boot. See tools/hub2-recovery/README.md.\n");
		return 1;
	}
	if (my_syscall2(__NR_flock, lock, 6 /* LOCK_EX | LOCK_NB */) < 0) {
		fprintf(stderr, "Restore could not lock mtd4 recovery; another restore may be running.\n");
		return 1;
	}
	if (restore_pass(1) < 0)
		return 1;
	mask = umask(0);
	rc = restore_pass(0);
	umask(mask);
	if (rc < 0)
		return 1;
	strip_overlay_xattrs(RAW_DATA);
	/* rmdir also catches any entry left in upper/ before removing work/. */
	if (rmdir(RAW_DATA "/upper") < 0 && errno != ENOENT) {
		fprintf(stderr, "Restore stopped: upper/ is not empty or cannot be removed.\n");
		return 1;
	}
	/* index=off leaves at most overlayfs' empty inner work directory.
	 * Refuse unknown content under the reserved name instead of deleting it. */
	if ((rmdir(RAW_DATA "/work/work") < 0 && errno != ENOENT) ||
	    (rmdir(RAW_DATA "/work") < 0 && errno != ENOENT)) {
		fprintf(stderr, "Restore stopped: overlay work/ is not empty or cannot be removed.\n");
		return 1;
	}
	my_syscall0(__NR_sync);
	puts("Stock data layout ready: mtd4 is flat.");
	puts("mtd5 was preserved. Stock mounts it as /cache and erases it on factory reset.");
	return 0;
}
