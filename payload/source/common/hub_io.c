/*
 * hub_io.c — one copy of the monotonic clock, the poll/EINTR deadline I/O,
 * the atomic temp-file replace, and the lock/PID-file primitives the hub
 * binaries used to carry separately.  No global state; caller buffers only.
 */
#include "hub_io.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

long long hub_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int hub_wait_fd(int fd, short events, long long deadline_ms) {
    long long remaining = deadline_ms - hub_now_ms();
    struct pollfd pfd;
    int n;
    if (remaining <= 0) return -ETIMEDOUT;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    n = poll(&pfd, 1, (int)(remaining > 500 ? 500 : remaining));
    if (n < 0) {
        if (errno == EINTR) return 0;
        return -errno;
    }
    return 1;
}

int hub_read_deadline(int fd, void *buf, size_t len, long long deadline_ms) {
    size_t got = 0;
    while (got < len) {
        int ready = hub_wait_fd(fd, POLLIN, deadline_ms);
        ssize_t n;
        if (ready < 0) return ready;
        if (ready == 0) continue;
        n = read(fd, (unsigned char *)buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -errno;
        }
        if (n == 0) return -EIO;
        got += (size_t)n;
    }
    return 0;
}

int hub_write_deadline(int fd, const void *buf, size_t len, long long deadline_ms) {
    size_t sent = 0;
    while (sent < len) {
        int ready = hub_wait_fd(fd, POLLOUT, deadline_ms);
        ssize_t n;
        if (ready < 0) return ready;
        if (ready == 0) continue;
        n = write(fd, (const unsigned char *)buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -errno;
        }
        if (n == 0) return -EIO;
        sent += (size_t)n;
    }
    return 0;
}

static int write_plain(FILE *f, void *ctx) {
    (void)f;
    (void)ctx;
    return 0;
}

int hub_write_atomic_stream(const char *path, int mode, const char *tmp_suffix,
                            int append_newline, int fsync_before, int sync_after,
                            int mode_required,
                            hub_atomic_write_fn write_fn, void *ctx) {
    char tmp[256];
    int fd, rc = -1, ok = 1;
    FILE *f;
    if (snprintf(tmp, sizeof(tmp), "%s%s", path, tmp_suffix ? tmp_suffix : "") >= (int)sizeof(tmp)) {
        return -ENAMETOOLONG;
    }
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode >= 0 ? (mode_t)mode : 0666);
    if (fd < 0) return -errno;
    if (mode >= 0 && fchmod(fd, (mode_t)mode) != 0 && mode_required) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        return -saved;
    }
    f = fdopen(fd, "wb");
    if (!f) {
        int saved = errno;
        close(fd);
        unlink(tmp);
        return -saved;
    }
    if (write_fn && write_fn(f, ctx) != 0) ok = 0;
    if (ok && append_newline && fputc('\n', f) == EOF) ok = 0;
    if (ok && fflush(f) != 0) ok = 0;
    if (ok && fsync_before && fsync(fileno(f)) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok) {
        unlink(tmp);
        return -EIO;
    }
    if (rename(tmp, path) != 0) {
        int saved = errno;
        unlink(tmp);
        return -saved;
    }
    if (sync_after) sync();
    rc = 0;
    return rc;
}

struct hub_plain_write {
    const void *data;
    size_t len;
};

static int hub_plain_write_fn(FILE *f, void *ctx) {
    struct hub_plain_write *w = ctx;
    if (w->len && fwrite(w->data, 1, w->len, f) != w->len) return -1;
    return 0;
}

int hub_write_atomic_ex(const char *path, const void *data, size_t len,
                        int mode, const char *tmp_suffix,
                        int append_newline, int fsync_before, int sync_after) {
    struct hub_plain_write w;
    w.data = data;
    w.len = len;
    return hub_write_atomic_stream(path, mode, tmp_suffix, append_newline,
                                   fsync_before, sync_after, 0,
                                   len ? hub_plain_write_fn : write_plain,
                                   &w);
}

int hub_write_atomic(const char *path, const void *data, size_t len,
                     int mode, const char *tmp_suffix) {
    return hub_write_atomic_ex(path, data, len, mode, tmp_suffix, 0, 1, 0);
}

int hub_lock_acquire(const char *path, int *fd) {
    int f, rc;
    if (!fd) return -EINVAL;
    f = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (f < 0) return -errno;
    while (flock(f, LOCK_EX) != 0) {
        if (errno != EINTR) {
            rc = -errno;
            close(f);
            return rc;
        }
    }
    *fd = f;
    return 0;
}

int hub_lock_acquire_deadline(const char *path, long long deadline_ms, int *fd) {
    int f, rc;
    if (!fd) return -EINVAL;
    f = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (f < 0) return -errno;
    for (;;) {
        if (flock(f, LOCK_EX | LOCK_NB) == 0) break;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            rc = -errno;
            close(f);
            return rc;
        }
        if (deadline_ms > 0 && hub_now_ms() >= deadline_ms) {
            close(f);
            return -ETIMEDOUT;
        }
        usleep(10000);
    }
    *fd = f;
    return 0;
}

int hub_lock_release(int fd) {
    int rc = 0;
    if (fd < 0) return 0;
    if (flock(fd, LOCK_UN) != 0) rc = -errno;
    if (close(fd) != 0 && rc == 0) rc = -errno;
    return rc;
}

static int pid_alive(long pid) {
    if (pid <= 1) return 0;
    if (kill((pid_t)pid, 0) == 0) return 1;
    return errno == EPERM;
}

int hub_pidfile_acquire(const char *path, int *fd) {
    int attempt;
    if (!path || !fd) return -EINVAL;
    for (attempt = 0; attempt < 3; attempt++) {
        int f = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (f >= 0) {
            char buf[32];
            int n = snprintf(buf, sizeof(buf), "%ld\n", (long)getpid());
            ssize_t written = write(f, buf, (size_t)n);
            if (n < 0 || written != n) {
                int saved = errno;
                close(f);
                unlink(path);
                return saved ? -saved : -EIO;
            }
            close(f);
            *fd = -1; /* the caller owns the path, not an open descriptor */
            return 0;
        }
        if (errno != EEXIST) return -errno;
        {
            FILE *f2 = fopen(path, "r");
            long pid = 0;
            if (f2) {
                if (fscanf(f2, "%ld", &pid) != 1) pid = 0;
                fclose(f2);
            }
            if (pid_alive(pid)) return 1;
        }
        unlink(path);
    }
    return -EEXIST;
}