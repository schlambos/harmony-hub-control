/* SPDX-License-Identifier: GPL-2.0 */
#include <asm/statfs.h>
#include <linux/limits.h>
#include <linux/magic.h>

#ifndef __NR_mknod
#define __NR_mknod 4014
#endif
#ifndef __NR_lsetxattr
#define __NR_lsetxattr 4225
#endif
#ifndef __NR_lgetxattr
#define __NR_lgetxattr 4228
#endif
#ifndef __NR_llistxattr
#define __NR_llistxattr 4231
#endif
#ifndef __NR_lremovexattr
#define __NR_lremovexattr 4234
#endif

#define UNIONFS_WH_PREFIX ".wh."
#define UNIONFS_WH_OPAQUE ".wh.__dir_opaque"
#define OVERLAY_XATTR_PREFIX "trusted.overlay."
#define OVERLAY_XATTR_OPAQUE "trusted.overlay.opaque"

#define MIGRATION_REPORT "/var/k6-data-migration"
#define MIGRATION_PENDING ".k6-migration-resolve"
#define MIGRATION_PENDING_TMP MIGRATION_PENDING ".new"
#define MIGRATION_ARCHIVE ".k6-flat-conflicts."

/* JFFS2's reported space includes dirty bytes that still need GC. Keep two
 * 64 KiB eraseblocks of headroom beyond the estimated metadata writes. */
#define MIGRATION_HEADROOM (128 * 1024)

enum migration_result {
	MIGRATION_ERROR = -1,
	MIGRATION_OK,
	MIGRATION_CONFLICTS,
};

struct migration {
	char from[PATH_MAX], to[PATH_MAX];
	size_t root_len;
	int report, apply, report_conflicts, translate_wh, failed;
	unsigned int need, conflicts, moved;
};

static int is_overlay_whiteout(const struct statx *st)
{
	return S_ISCHR(st->stx_mode) && st->stx_rdev_major == 0 && st->stx_rdev_minor == 0;
}

/* Use statx without following links, including dangling symlinks and overlay
 * whiteouts. A lookup error other than ENOENT must not authorize a move. */
static int lookup_entry(const char *path, struct statx *st)
{
	long rc = my_syscall5(__NR_statx, AT_FDCWD, path, AT_SYMLINK_NOFOLLOW,
			      STATX_BASIC_STATS, st);

	return rc == 0 ? 1 : rc == -ENOENT ? 0 : -1;
}

static int same_entry(const struct statx *a, const struct statx *b)
{
	return a->stx_ino == b->stx_ino && a->stx_dev_major == b->stx_dev_major &&
	       a->stx_dev_minor == b->stx_dev_minor;
}

static void migration_note(struct migration *m, const char *reason, const char *path)
{
	/* A path is relative to the future overlay root. The report is in RAM,
	 * so it is still writable when the raw partition is full. */
	if (write(m->report, reason, strlen(reason)) != (ssize_t)strlen(reason) ||
	    write(m->report, path, strlen(path)) != (ssize_t)strlen(path) ||
	    write(m->report, "\n", 1) != 1)
		m->failed = 1;
}

static void migration_error(struct migration *m, const char *reason)
{
	migration_note(m, reason, m->from + m->root_len);
	m->failed = 1;
}

/* Keep newly made directories' ownership, permissions and xattrs. Existing
 * upper directories keep their own metadata when their children are merged.
 * A directory is never renamed: JFFS2's link-before-unlink rename can leave
 * two parent links after power loss, which the VFS cannot safely unlink. */
static int directory_xattrs(struct migration *m)
{
	static char names[XATTR_LIST_MAX];
	long count = my_syscall3(__NR_listxattr, m->from, names, sizeof(names));
	char *name;

	if (count == -EOPNOTSUPP)
		return 0;
	if (count < 0)
		return -1;
	for (name = names; name < names + count; name += strlen(name) + 1) {
		long size = my_syscall4(__NR_getxattr, m->from, name, NULL, 0);
		char *value;
		long rc;

		if (size < 0 || size > XATTR_SIZE_MAX)
			return -1;
		if (!m->apply) {
			m->need += size + strlen(name) + 128;
			continue;
		}
		value = malloc(size ? size : 1);
		if (!value)
			return -1;
		rc = my_syscall4(__NR_getxattr, m->from, name, value, size);
		if (rc == size)
			rc = my_syscall5(__NR_setxattr, m->to, name, value, size, 0);
		else
			rc = -EIO;
		free(value);
		if (rc < 0)
			return -1;
	}
	return 0;
}

static void migrate_directory(struct migration *m, size_t from_len, size_t to_len);

static void migration_did_move(struct migration *m)
{
	m->moved++;
#ifdef K6_MIGRATION_CUT_TEST
	if (m->moved == 1) {
		my_syscall0(__NR_sync);
		log_message("migration fixture: paused after one leaf");
		for (;;)
			sleep(60);
	}
#endif
}

/* Translate stock 2.6.31 Unionfs .wh.__dir_opaque -> trusted.overlay.opaque="y"
 * on the destination upper/ directory, and .wh.<name> -> 0:0 char whiteout <name>,
 * so stock-deleted files do not silently reappear under Linux 6.18 overlayfs. */
static void migrate_unionfs_opaque(struct migration *m, size_t to_parent_len)
{
	struct statx source;

	if (lookup_entry(m->from, &source) != 1) {
		migration_error(m, "cannot read unionfs opaque marker: ");
		return;
	}
	if (!S_ISREG(source.stx_mode)) {
		migration_error(m, "unexpected non-file unionfs opaque marker: ");
		return;
	}
	m->need += 256;
	if (!m->apply)
		return;
	m->to[to_parent_len] = '\0';
	/* Set xattr before unlinking .wh.__dir_opaque so power loss is idempotent. */
	if (my_syscall5(__NR_lsetxattr, m->to, OVERLAY_XATTR_OPAQUE, "y", 1, 0) < 0) {
		migration_error(m, "cannot mark overlayfs opaque directory: ");
		return;
	}
	if (unlink(m->from) < 0) {
		migration_error(m, "cannot remove unionfs opaque marker: ");
		return;
	}
	migration_did_move(m);
}

static void migrate_unionfs_whiteout(struct migration *m, size_t from_parent_len,
				     size_t to_parent_len, const char *target_name)
{
	struct statx source, target, flat_sib;
	char flat_target[PATH_MAX];
	size_t tlen = strlen(target_name);
	int found, flat_found;

	if (lookup_entry(m->from, &source) != 1) {
		migration_error(m, "cannot read unionfs whiteout: ");
		return;
	}
	if (!S_ISREG(source.stx_mode)) {
		migration_error(m, "unexpected non-file unionfs whiteout: ");
		return;
	}
	if (from_parent_len + tlen + 2 > sizeof(flat_target) ||
	    to_parent_len + tlen + 2 > sizeof(m->to)) {
		migration_error(m, "whiteout target exceeds PATH_MAX: ");
		return;
	}
	memcpy(flat_target, m->from, from_parent_len);
	flat_target[from_parent_len] = '/';
	memcpy(flat_target + from_parent_len + 1, target_name, tlen + 1);

	m->to[to_parent_len] = '/';
	memcpy(m->to + to_parent_len + 1, target_name, tlen + 1);

	found = lookup_entry(m->to, &target);
	flat_found = lookup_entry(flat_target, &flat_sib);
	if (found < 0 || flat_found < 0) {
		migration_error(m, "cannot check unionfs whiteout target: ");
		return;
	}
	if (flat_found == 1 || (found == 1 && !is_overlay_whiteout(&target))) {
		m->conflicts++;
		if (m->report_conflicts)
			migration_note(m, "conflict: ", m->from + m->root_len);
		return;
	}

	m->need += 256 + 2 * tlen;
	if (!m->apply)
		return;
	/* Create 0:0 char whiteout before unlinking .wh.<name> for power-cut safety. */
	if (!found && my_syscall3(__NR_mknod, m->to, S_IFCHR | 0, 0) < 0) {
		migration_error(m, "cannot create overlayfs whiteout: ");
		return;
	}
	if (unlink(m->from) < 0) {
		migration_error(m, "cannot remove unionfs whiteout: ");
		return;
	}
	migration_did_move(m);
}

static void migrate_entry(struct migration *m, size_t from_len, size_t to_len,
			  size_t name_len)
{
	struct statx source, target;
	int found;

	if (lookup_entry(m->from, &source) != 1 || (found = lookup_entry(m->to, &target)) < 0) {
		migration_error(m, "cannot read metadata: ");
		return;
	}

	if (S_ISDIR(source.stx_mode) && (!found || S_ISDIR(target.stx_mode))) {
		if (found && same_entry(&source, &target)) {
			/* A legacy boot may already have torn a directory rename.
			 * Preserve both names and do not descend through that alias. */
			migration_error(m, "directory has two parent links: ");
			return;
		}
		m->need += found ? 128 + name_len : 512 + 2 * name_len;
		if (!found) {
			if (m->apply && mkdir(m->to, source.stx_mode & 07777) < 0) {
				migration_error(m, "cannot create directory: ");
				return;
			}
			if (directory_xattrs(m) < 0 ||
			    (m->apply && (chown(m->to, source.stx_uid, source.stx_gid) < 0 ||
					   chmod(m->to, source.stx_mode & 07777) < 0))) {
				if (m->apply)
					rmdir(m->to);
				migration_error(m, "cannot preserve directory metadata: ");
				return;
			}
		}
		migrate_directory(m, from_len, to_len);
		if (m->apply && !m->failed && rmdir(m->from) < 0 && errno != ENOTEMPTY)
			migration_error(m, "cannot remove empty source directory: ");
		return;
	}

	if (found && !same_entry(&source, &target)) {
		m->conflicts++;
		if (m->report_conflicts)
			migration_note(m, "conflict: ", m->from + m->root_len);
		return;
	}

	m->need += 128 + 2 * name_len;
	if (!m->apply)
		return;
	/* On a torn leaf rename both names refer to the same inode. Removing
	 * the old link resumes the move without comparing or overwriting data. */
	if ((found ? unlink(m->from) :
	     my_syscall5(__NR_renameat2, AT_FDCWD, m->from, AT_FDCWD, m->to, 1 /* RENAME_NOREPLACE */)) < 0) {
		migration_error(m, "cannot move entry: ");
		return;
	}
	migration_did_move(m);
}

static void migrate_directory(struct migration *m, size_t from_len, size_t to_len)
{
	DIR *dir = opendir(m->from);
	struct dirent entry, *result;
	int rc;

	if (!dir) {
		migration_error(m, "cannot read directory: ");
		return;
	}
	while (!(rc = readdir_r(dir, &entry, &result)) && result) {
		const char *name = entry.d_name;
		size_t len = strlen(name);

		if (!strcmp(name, ".") || !strcmp(name, ".."))
			continue;
		if (from_len == m->root_len &&
		    (!strcmp(name, "upper") || !strcmp(name, "work") ||
		     !strcmp(name, RESTORE_REQUEST) || !strcmp(name, MIGRATION_PENDING) ||
		     !strcmp(name, MIGRATION_PENDING_TMP)))
			continue;
		if (from_len + len + 2 > sizeof(m->from) || to_len + len + 2 > sizeof(m->to)) {
			migration_note(m, "path below this directory exceeds PATH_MAX: ", m->from + m->root_len);
			m->failed = 1;
			continue;
		}
		m->from[from_len] = m->to[to_len] = '/';
		memcpy(m->from + from_len + 1, name, len + 1);
		memcpy(m->to + to_len + 1, name, len + 1);
		if (m->translate_wh && !strcmp(name, UNIONFS_WH_OPAQUE)) {
			migrate_unionfs_opaque(m, to_len);
		} else if (m->translate_wh && !strncmp(name, UNIONFS_WH_PREFIX, 4) &&
			   name[4] != '\0' && strcmp(name + 4, ".") && strcmp(name + 4, "..") &&
			   strncmp(name + 4, UNIONFS_WH_PREFIX, 4)) {
			migrate_unionfs_whiteout(m, from_len, to_len, name + 4);
		} else {
			migrate_entry(m, from_len + len + 1, to_len + len + 1, len);
		}
		m->from[from_len] = m->to[to_len] = '\0';
		if (m->apply && m->failed)
			break;
	}
	if (rc)
		migration_error(m, "directory read failed: ");
	closedir(dir);
}

static int migration_dir(const char *path, int report)
{
	struct statx st;
	int found = lookup_entry(path, &st);

	if (found == 0 || (found == 1 && S_ISDIR(st.stx_mode)))
		return found;
	dprintf(report, "not a readable directory: %s\n", path);
	return -1;
}

static int migration_space(struct migration *m)
{
	struct statfs fs;
	char message[128];
	unsigned int free, required = m->need + MIGRATION_HEADROOM;

	if (!m->need)
		return 0;
	if (my_syscall2(__NR_statfs, m->from, &fs) < 0 || fs.f_type != JFFS2_SUPER_MAGIC ||
	    fs.f_bsize <= 0 || fs.f_bavail < 0) {
		migration_error(m, "cannot measure free mtd4 space: ");
		return -1;
	}
	free = fs.f_bavail * fs.f_bsize;
	snprintf(message, sizeof(message), "data migration: %u bytes free, %u required", free, required);
	log_message(message);
	if (free >= required)
		return 0;
	migration_note(m, "", message);
	return -1;
}

/* 0 = no resolver transaction, otherwise the positive archive number. The
 * selector is committed before any archive writes, and remains until the
 * raw layout is verified empty. Never guess which archive a torn run used. */
static int pending_archive(const char *path)
{
	char buf[10];
	int length, i, value = 0, fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);

	if (fd < 0)
		return errno == ENOENT ? 0 : -1;
	length = read(fd, buf, sizeof(buf));
	close(fd);
	if (length <= 1 || length >= (int)sizeof(buf) || buf[length - 1] != '\n')
		return -1;
	for (i = 0; i < length - 1; i++) {
		if (buf[i] < '0' || buf[i] > '9')
			return -1;
		value = value * 10 + buf[i] - '0';
	}
	return value ? value : -1;
}

static int start_archive(const char *path, int number)
{
	char buf[12], temporary[80];
	int fd, length, rc = -1;

	snprintf(temporary, sizeof(temporary), "%s.new", path);
	if (unlink(temporary) < 0 && errno != ENOENT)
		return -1;
	fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
	if (fd < 0)
		return -1;
	length = snprintf(buf, sizeof(buf), "%d\n", number);
	if (write(fd, buf, length) == length && my_syscall1(__NR_fsync, fd) == 0)
		rc = __sysret(my_syscall5(__NR_renameat2, AT_FDCWD, temporary,
					 AT_FDCWD, path, 1 /* RENAME_NOREPLACE */));
	close(fd);
	unlink(temporary);
	return rc;
}

static int move_data_layout(const char *raw, const char *destination, const char *pending,
			    int new_archive, int report)
{
	static struct migration m;
	char upper[64], work[64];
	int have_upper, have_work, have_dst, reported;
	size_t length = strlen(destination);
	mode_t mask;

	snprintf(upper, sizeof(upper), "%s/upper", raw);
	snprintf(work, sizeof(work), "%s/work", raw);
	have_upper = migration_dir(upper, report);
	have_work = migration_dir(work, report);
	have_dst = migration_dir(destination, report);
	if (have_upper < 0 || have_work < 0 || have_dst < 0)
		return MIGRATION_ERROR;

	memset(&m, 0, sizeof(m));
	m.report = report;
	m.root_len = strlen(raw);
	m.report_conflicts = 1;
	m.translate_wh = !strcmp(destination, upper);
	memcpy(m.from, raw, m.root_len + 1);
	memcpy(m.to, destination, length + 1);
	m.need = 256 * (!have_upper + !have_work + (strcmp(destination, upper) && !have_dst));
	if (new_archive)
		m.need += 256;
	migrate_directory(&m, m.root_len, length);
	if (m.failed || migration_space(&m) < 0)
		return MIGRATION_ERROR;
	if (!m.need)
		return m.conflicts ? MIGRATION_CONFLICTS : MIGRATION_OK;
	if (new_archive && start_archive(pending, new_archive) < 0) {
		migration_note(&m, "cannot start resolver transaction: ", pending);
		return MIGRATION_ERROR;
	}
	if ((!have_upper && mkdir(upper, 0755) < 0) || (!have_work && mkdir(work, 0700) < 0) ||
	    (strcmp(destination, upper) && !have_dst && mkdir(destination, 0700) < 0)) {
		migration_note(&m, "cannot create layout directories at ", raw);
		return MIGRATION_ERROR;
	}

	reported = m.conflicts;
	m.apply = 1;
	m.report_conflicts = 0;
	mask = umask(0);
	migrate_directory(&m, m.root_len, length);
	umask(mask);
	if (m.failed)
		return MIGRATION_ERROR;

	/* Reopen all directories before handoff. A changed getdents cursor must
	 * never make a skipped raw entry disappear under a successful overlay. */
	m.apply = 0;
	m.need = m.conflicts = 0;
	m.report_conflicts = !reported;
	migrate_directory(&m, m.root_len, length);
	if (m.failed)
		return MIGRATION_ERROR;
	if (m.conflicts)
		return MIGRATION_CONFLICTS;
	if (m.need) {
		migration_note(&m, "entries remain after migration; retry on next boot: ", raw);
		return MIGRATION_ERROR;
	}
	if (m.moved)
		log_message("data migration complete");
	return MIGRATION_OK;
}


/* Translate Unionfs markers that already live inside upper/ (Hub 2 has 44
 * .wh.__dir_opaque there). The flat migrator above skips upper/ at the data
 * root, so those markers never passed through the translators. Every marker
 * is preserved until its overlayfs replacement exists and verifies: set the
 * opaque xattr or create the 0:0 char whiteout first, verify it, and only
 * then unlink the marker. A marker is never dropped because of what the
 * lowerdir holds; the marker itself records the intended masking. A live
 * upper entry where a whiteout belongs is a conflict: stop, keep the marker. */
static void translate_upper_dir(struct migration *m, size_t dir_len);

static void translate_upper_opaque(struct migration *m, size_t dir_len)
{
	struct statx source;
	char value[4];
	long got;

	if (lookup_entry(m->from, &source) != 1 || !S_ISREG(source.stx_mode)) {
		migration_error(m, "cannot read unionfs opaque marker in upper: ");
		return;
	}
	m->need += 256;
	if (!m->apply)
		return;
	m->from[dir_len] = '\0';
	/* Set and verify the xattr before unlinking the marker. */
	if (my_syscall5(__NR_lsetxattr, m->from, OVERLAY_XATTR_OPAQUE, "y", 1, 0) < 0) {
		migration_error(m, "cannot mark overlayfs opaque directory in upper: ");
		return;
	}
	got = my_syscall4(__NR_lgetxattr, m->from, OVERLAY_XATTR_OPAQUE, value, sizeof(value));
	if (got != 1 || value[0] != 'y') {
		migration_error(m, "cannot verify overlayfs opaque directory in upper: ");
		return;
	}
	m->from[dir_len] = '/';
	if (unlink(m->from) < 0) {
		migration_error(m, "cannot remove unionfs opaque marker in upper: ");
		return;
	}
	migration_did_move(m);
}

static void translate_upper_whiteout(struct migration *m, size_t dir_len, const char *target_name)
{
	struct statx source, target;
	char saved[PATH_MAX];
	size_t name_len = strlen(target_name);
	int found;

	if (lookup_entry(m->from, &source) != 1 || !S_ISREG(source.stx_mode)) {
		migration_error(m, "cannot read unionfs whiteout in upper: ");
		return;
	}
	if (!strcmp(target_name, ".") || !strcmp(target_name, "..") ||
	    dir_len + name_len + 2 > sizeof(saved)) {
		migration_error(m, "bad unionfs whiteout target in upper: ");
		return;
	}
	memcpy(saved, m->from, dir_len);
	saved[dir_len] = '/';
	memcpy(saved + dir_len + 1, target_name, name_len + 1);
	found = lookup_entry(saved, &target);
	if (found < 0) {
		migration_error(m, "cannot check unionfs whiteout target in upper: ");
		return;
	}
	if (found == 1 && !is_overlay_whiteout(&target)) {
		m->conflicts++;
		migration_note(m, "conflict: ", m->from + m->root_len);
		return;
	}
	m->need += 256 + 2 * name_len;
	if (!m->apply)
		return;
	/* Create and verify the 0:0 char whiteout before unlinking the marker. */
	if (!found && my_syscall3(__NR_mknod, saved, S_IFCHR | 0, 0) < 0) {
		migration_error(m, "cannot create overlayfs whiteout in upper: ");
		return;
	}
	if (lookup_entry(saved, &target) != 1 || !is_overlay_whiteout(&target)) {
		migration_error(m, "cannot verify overlayfs whiteout in upper: ");
		return;
	}
	if (unlink(m->from) < 0) {
		migration_error(m, "cannot remove unionfs whiteout in upper: ");
		return;
	}
	migration_did_move(m);
}

static void translate_upper_dir(struct migration *m, size_t dir_len)
{
	DIR *dir = opendir(m->from);
	struct dirent entry, *result;
	int rc;

	if (!dir) {
		migration_error(m, "cannot read upper directory: ");
		return;
	}
	while (!(rc = readdir_r(dir, &entry, &result)) && result) {
		const char *name = entry.d_name;
		size_t len = strlen(name);
		struct statx source;

		if (!strcmp(name, ".") || !strcmp(name, ".."))
			continue;
		if (dir_len + len + 2 > sizeof(m->from)) {
			migration_note(m, "path below this directory exceeds PATH_MAX: ", m->from + m->root_len);
			m->failed = 1;
			continue;
		}
		m->from[dir_len] = '/';
		memcpy(m->from + dir_len + 1, name, len + 1);
		if (!strcmp(name, UNIONFS_WH_OPAQUE)) {
			translate_upper_opaque(m, dir_len);
		} else if (!strncmp(name, UNIONFS_WH_PREFIX, 4) && name[4] != '\0' &&
			   strncmp(name + 4, UNIONFS_WH_PREFIX, 4)) {
			translate_upper_whiteout(m, dir_len, name + 4);
		} else if (lookup_entry(m->from, &source) == 1 && S_ISDIR(source.stx_mode)) {
			translate_upper_dir(m, dir_len + len + 1);
		}
		m->from[dir_len] = '\0';
		if (m->apply && m->failed)
			break;
	}
	if (rc)
		migration_error(m, "upper directory read failed: ");
	closedir(dir);
}

static int translate_existing_upper_whiteouts(const char *raw, int report)
{
	static struct migration m;
	char upper[64];
	struct statx st;
	int found;
	size_t length;

	snprintf(upper, sizeof(upper), "%s/upper", raw);
	found = lookup_entry(upper, &st);
	if (found == 0)
		return MIGRATION_OK;
	if (found < 0 || !S_ISDIR(st.stx_mode)) {
		dprintf(report, "existing upper is not a readable directory: %s\n", upper);
		return MIGRATION_ERROR;
	}
	memset(&m, 0, sizeof(m));
	m.report = report;
	m.root_len = strlen(raw);
	length = strlen(upper);
	memcpy(m.from, upper, length + 1);

	/* Count and check first, then apply, then prove nothing remains. */
	translate_upper_dir(&m, length);
	if (m.failed)
		return MIGRATION_ERROR;
	if (m.conflicts) {
		migration_note(&m, "upper whiteout conflicts remain; markers preserved: ", upper);
		return MIGRATION_ERROR;
	}
	if (!m.need)
		return MIGRATION_OK;
	if (migration_space(&m) < 0)
		return MIGRATION_ERROR;
	m.apply = 1;
	translate_upper_dir(&m, length);
	if (m.failed)
		return MIGRATION_ERROR;
	m.apply = 0;
	m.need = 0;
	m.conflicts = 0;
	translate_upper_dir(&m, length);
	if (m.failed || m.conflicts || m.need) {
		migration_note(&m, "upper whiteout translation did not finish; markers preserved: ", upper);
		return MIGRATION_ERROR;
	}
	if (m.moved)
		log_message("upper whiteout translation complete");
	return MIGRATION_OK;
}

static int migrate_data(const char *raw, int resolve)
{
	char upper[64], pending[64], archive[80];
	int report, number, next = 0, rc = MIGRATION_ERROR;
	struct statx st;

	snprintf(upper, sizeof(upper), "%s/upper", raw);
	snprintf(pending, sizeof(pending), "%s/" MIGRATION_PENDING, raw);
	report = open(MIGRATION_REPORT, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	if (report < 0)
		return MIGRATION_ERROR;

	if (translate_existing_upper_whiteouts(raw, report) != MIGRATION_OK)
		goto done;

	number = pending_archive(pending);
	if (number < 0) {
		dprintf(report, "invalid resolver selector: %s\n", pending);
		goto done;
	}
	if (!number) {
		rc = move_data_layout(raw, upper, pending, 0, report);
		if (rc != MIGRATION_CONFLICTS || !resolve)
			goto done;
		/* Safe entries have already been merged. Archive the remainder
		 * at the same relative paths, away from the live stock runtime. */
		for (number = 1; number <= 10000; number++) {
			int found;

			snprintf(archive, sizeof(archive), "%s/" MIGRATION_ARCHIVE "%d", upper, number);
			found = lookup_entry(archive, &st);
			if (!found)
				break;
			if (found < 0)
				goto done;
		}
		if (number > 10000)
			goto done;
		next = number;
	}

	snprintf(archive, sizeof(archive), "%s/" MIGRATION_ARCHIVE "%d", upper, number);
	rc = move_data_layout(raw, archive, pending, next, report);
	if (rc == MIGRATION_OK) {
		my_syscall0(__NR_sync);
		if (unlink(pending) < 0 && errno != ENOENT) {
			dprintf(report, "cannot finish resolver transaction: %s\n", pending);
			rc = MIGRATION_ERROR;
		} else {
			printf("Flat copies saved at /" MIGRATION_ARCHIVE "%d; upper copies stay active.\n", number);
		}
	}
done:
	close(report);
	if (rc == MIGRATION_OK)
		unlink(MIGRATION_REPORT);
	return rc;
}

static int resolve_data_conflicts(void)
{
	int lock = open(DATA_UNAVAILABLE, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

	if (lock < 0 || access(MIGRATION_REPORT, F_OK) ||
	    my_syscall2(__NR_flock, lock, 6 /* LOCK_EX | LOCK_NB */) < 0) {
		fprintf(stderr, "Resolver requires an offline data-migration recovery boot.\n");
		return 1;
	}
	if (migrate_data(RAW_DATA, 1) != MIGRATION_OK) {
		fprintf(stderr, "Migration is incomplete. Read " MIGRATION_REPORT ".\n");
		return 1;
	}
	puts("Reboot to use the repaired data layout.");
	return 0;
}
