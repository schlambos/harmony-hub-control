/* SPDX-License-Identifier: GPL-2.0 */
/* /init restore-stock-data runs only in the recovery root, with no overlay
 * mounted. JFFS2 supports RENAME_NOREPLACE: never copy or overwrite an entry. */
#ifndef __NR_renameat2
#define __NR_renameat2 4351
#endif

static int restore_one(const char *name, int check_only)
{
	char from[sizeof(RAW_DATA) + 7 + 256], to[sizeof(RAW_DATA) + 1 + 256];
	struct statx source, target;
	int same_file = 0;

	snprintf(from, sizeof(from), RAW_DATA "/upper/%s", name);
	snprintf(to, sizeof(to), RAW_DATA "/%s", name);
	if (exists(to)) {
		/* JFFS2 writes the new link before unlinking the old one. If
		 * interrupted between those writes, both file names can survive. */
		same_file = !my_syscall5(__NR_statx, AT_FDCWD, from, AT_SYMLINK_NOFOLLOW,
					STATX_BASIC_STATS, &source) &&
			    !my_syscall5(__NR_statx, AT_FDCWD, to, AT_SYMLINK_NOFOLLOW,
					STATX_BASIC_STATS, &target) &&
			    !S_ISDIR(source.stx_mode) && source.stx_ino == target.stx_ino &&
			    source.stx_dev_major == target.stx_dev_major &&
			    source.stx_dev_minor == target.stx_dev_minor;
		if (!same_file) {
			fprintf(stderr, "Restore stopped: %s already exists; both entries were kept.\n", to);
			return -1;
		}
	}
	if (check_only)
		return 0;
	if (same_file ? unlink(from) == 0 :
	    my_syscall5(__NR_renameat2, AT_FDCWD, from, AT_FDCWD, to, 1 /* RENAME_NOREPLACE */) == 0)
		return 0;
	fprintf(stderr, "Restore stopped: could not move %s; rerun after fixing mtd4.\n", from);
	return -1;
}

static int restore_pass(int check_only)
{
	DIR *dir = opendir(RAW_DATA "/upper");
	struct dirent entry, *result;
	int status = 0;

	if (!dir)
		return errno == ENOENT ? 0 : -1;
	while (!(status = readdir_r(dir, &entry, &result)) && result) {
		if (!strcmp(entry.d_name, ".") || !strcmp(entry.d_name, ".."))
			continue;
		if (restore_one(entry.d_name, check_only) < 0) {
			status = -1;
			break;
		}
	}
	closedir(dir);
	return status ? -1 : 0;
}

static int restore_stock_data(void)
{
	char *const remove_work[] = { "/bin/rm", "-rf", RAW_DATA "/work", NULL };
	int status, lock = open(RESTORE_READY, O_RDONLY | O_CLOEXEC);
	pid_t child;

	if (lock < 0) {
		fprintf(stderr, "Restore requires the offline mtd4 recovery boot. See tools/hub2-recovery/README.md.\n");
		return 1;
	}
	if (my_syscall2(__NR_flock, lock, 6 /* LOCK_EX | LOCK_NB */) < 0) {
		fprintf(stderr, "Restore could not lock mtd4 recovery; another restore may be running.\n");
		return 1;
	}
	if (restore_pass(1) < 0 || restore_pass(0) < 0)
		return 1;
	/* rmdir also catches any entry left in upper/ before removing work/. */
	if (rmdir(RAW_DATA "/upper") < 0 && errno != ENOENT) {
		fprintf(stderr, "Restore stopped: upper/ is not empty or cannot be removed.\n");
		return 1;
	}
	child = fork();
	if (!child) {
		execve(remove_work[0], remove_work, env);
		_exit(127);
	}
	if (child < 0 || waitpid(child, &status, 0) != child || status) {
		fprintf(stderr, "Restore stopped: could not remove overlay work/.\n");
		return 1;
	}
	my_syscall0(__NR_sync);
	puts("Stock data layout ready: mtd4 is flat.");
	puts("mtd5 was preserved. Stock mounts it as /cache and erases it on factory reset.");
	return 0;
}
