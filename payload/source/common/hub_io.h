#ifndef HUB_IO_H
#define HUB_IO_H

/*
 * Small primitives shared by the hub binaries.  Stack/caller-buffer only,
 * zero global state, negative errno returns.  Behaviour matches the copies
 * this replaced.
 */

#include <stddef.h>
#include <stdio.h>

/* Monotonic milliseconds, 0 when the clock is unavailable. */
long long hub_now_ms(void);

/* poll/EINTR-bounded exact I/O against an absolute hub_now_ms() deadline.
   0 on success; -errno on failure (-ETIMEDOUT when the deadline passed). */
int hub_read_deadline(int fd, void *buf, size_t len, long long deadline_ms);
int hub_write_deadline(int fd, const void *buf, size_t len, long long deadline_ms);

/*
 * Atomic replace.  The temp file is "<path><tmp_suffix>"; mode < 0 opens
 * 0666 (umask applies), otherwise the temp file is opened with that mode and
 * fchmod'ed to it.  On success the temp file is renamed over path.  On every
 * failure the temp file is removed and the old path is left as it was.
 *
 * _ex keeps the legacy durability shapes used by callers: append_newline
 * adds one '\n', fsync_before=0 skips the file fsync, sync_after=1 calls
 * sync() after the rename.
 */
int hub_write_atomic_ex(const char *path, const void *data, size_t len,
                        int mode, const char *tmp_suffix,
                        int append_newline, int fsync_before, int sync_after);

/* The plain form: write the temp, fsync it, rename it over path. */
int hub_write_atomic(const char *path, const void *data, size_t len,
                     int mode, const char *tmp_suffix);

/* Streaming form of the same write: write_fn fills the open temp FILE. */
typedef int (*hub_atomic_write_fn)(FILE *f, void *ctx);
int hub_write_atomic_stream(const char *path, int mode, const char *tmp_suffix,
                            int append_newline, int fsync_before, int sync_after,
                            int mode_required,
                            hub_atomic_write_fn write_fn, void *ctx);

/*
 * Lock files.  The file is opened O_CREAT|O_RDWR|O_CLOEXEC 0600.  Acquire
 * waits for an exclusive flock (EINTR retried).  The deadline form polls
 * until deadline_ms and returns -ETIMEDOUT.  Both store the descriptor in
 * *fd on success.
 */
int hub_lock_acquire(const char *path, int *fd);
int hub_lock_acquire_deadline(const char *path, long long deadline_ms, int *fd);
int hub_lock_release(int fd);

/*
 * PID file lock.  Creates path with O_EXCL and writes our PID.  Returns 0
 * on success, 1 when a live process already owns it, or -errno.  On success
 * the caller owns the path and unlinks it on exit; *fd is set to -1.
 */
int hub_pidfile_acquire(const char *path, int *fd);

#endif /* HUB_IO_H */