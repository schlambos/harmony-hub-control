/*
 * Host-test shim for melodious_usbd.c (built with -DUSBD_HOST_TEST).
 *
 * The daemon's filesystem paths move under $USBD_ROOT, the hal port comes from
 * $USBD_HAL_PORT, and every gadgetfs file operation (open/read/write/ioctl/
 * close on the UDC node and the endpoint files) becomes a request to the fake
 * gadgetfs in harness.py over the Unix socket $USBD_FAKE_SOCK. The ep0 file has a
 * second socket that only carries wake-up bytes, so poll() on it behaves like
 * poll() on the real ep0.
 */
#ifndef USBD_HOST_SHIM_H
#define USBD_HOST_SHIM_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* The target is MIPS Linux, where _IOC_NONE is 1, unlike x86 Linux. */
#undef _IO
#define _IO(type, nr) (0x20000000 | ((type) << 8) | (nr))

static inline const char *u_path(const char *p)
{
	static __thread char b[512];

	snprintf(b, sizeof(b), "%s%s", getenv("USBD_ROOT"), p);
	return b;
}
#define U_PATH(p)	u_path(p)
#define U_HAL_PORT	(getenv("USBD_HAL_PORT") ? atoi(getenv("USBD_HAL_PORT")) : 16716)
#define U_MOUNT(a, b, c, d, e)	(0)

#define SHIM_MAXFD 1024
static int shim_ctl[SHIM_MAXFD], shim_is_ep0[SHIM_MAXFD];

static int shim_connect(void)
{
	struct sockaddr_un sa;
	int s = socket(AF_UNIX, SOCK_STREAM, 0);

	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", getenv("USBD_FAKE_SOCK"));
	if (s < 0 || connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0)
		return -1;
	return s;
}

static int shim_full(int s, void *buf, size_t n, int out)
{
	size_t done = 0;

	while (done < n) {
		ssize_t r = out ? write(s, (char *)buf + done, n - done) : read(s, (char *)buf + done, n - done);

		if (r <= 0)
			return -1;
		done += (size_t)r;
	}
	return 0;
}

/* A thread cancelled while its request is blocked in the fake kernel is the host
 * analogue of a signal interrupting a blocked read(): the cleanup handler sends
 * an abort and drains replies up to the abort's own, so the socket stays in step. */
struct shim_pending { int s; };

static void shim_abort(void *arg)
{
	struct shim_pending *p = arg;
	uint8_t hdr[9] = { 5 }, tmp[65536];
	int32_t res = 0;
	uint32_t n;

	if (shim_full(p->s, hdr, 9, 1))
		return;
	while (res != (int32_t)0x80000000) {
		if (shim_full(p->s, &res, 4, 0) || shim_full(p->s, &n, 4, 0))
			return;
		if (n && n <= sizeof(tmp))
			shim_full(p->s, tmp, n, 0);
	}
}

/* Request: u8 op, u32 arg, u32 len, payload. Reply: i32 result, u32 len, payload. */
static long shim_rpc(int fd, uint8_t op, uint32_t arg, const void *out, uint32_t outlen, void *in, uint32_t inmax)
{
	uint8_t hdr[9], tmp[65536];
	int32_t res;
	uint32_t n;
	struct shim_pending pend = { shim_ctl[fd] };
	struct pollfd pf = { pend.s, POLLIN, 0 };
	int s = pend.s, old, bad;

	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	hdr[0] = op;
	memcpy(hdr + 1, &arg, 4);
	memcpy(hdr + 5, &outlen, 4);
	if (shim_full(s, hdr, 9, 1) || (outlen && shim_full(s, (void *)out, outlen, 1))) {
		pthread_setcancelstate(old, NULL);
		return errno = EIO, -1;
	}
	pthread_setcancelstate(old, NULL);
	pthread_cleanup_push(shim_abort, &pend);
	poll(&pf, 1, -1);
	pthread_cleanup_pop(0);
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	bad = shim_full(s, &res, 4, 0) || shim_full(s, &n, 4, 0);
	if (!bad && n) {
		if (n > sizeof(tmp) || shim_full(s, tmp, n, 0))
			bad = 1;
		else if (in)
			memcpy(in, tmp, n < inmax ? n : inmax);
	}
	pthread_setcancelstate(old, NULL);
	if (bad)
		return errno = EIO, -1;
	if (res < 0)
		return errno = -res, -1;
	return res;
}

static int u_gfs_open(const char *name, int flags)
{
	char hello[128];
	int c = shim_connect(), res = 0;
	int32_t id;

	(void)flags;
	if (c < 0)
		return -1;
	snprintf(hello, sizeof(hello), "OPEN %s\n", name);
	if (shim_full(c, hello, strlen(hello), 1) || shim_full(c, &res, 4, 0)) {
		close(c);
		return errno = EIO, -1;
	}
	if (res < 0) {
		close(c);
		return errno = -res, -1;
	}
	id = res;
	shim_ctl[c] = c;
	shim_is_ep0[c] = 0;
	if (strncmp(name, "ep", 2)) {
		/* ep0: the returned fd is the wake socket; the control socket is the first one */
		int w = shim_connect();

		snprintf(hello, sizeof(hello), "WAKE %d\n", (int)id);
		if (w < 0 || shim_full(w, hello, strlen(hello), 1)) {
			close(c);
			return errno = EIO, -1;
		}
		shim_ctl[w] = c;
		shim_is_ep0[w] = 1;
		return w;
	}
	return c;
}

static ssize_t u_gfs_read(int fd, void *buf, size_t len)
{
	if (shim_is_ep0[fd] && len >= 12) {
		char junk[64];
		int fl;

		/* take the wake-up bytes before asking, so a later event wakes poll() again */
		fl = fcntl(fd, F_GETFL);
		fcntl(fd, F_SETFL, fl | O_NONBLOCK);
		while (recv(fd, junk, sizeof(junk), 0) > 0)
			;
		fcntl(fd, F_SETFL, fl);
	}
	return (ssize_t)shim_rpc(fd, 1, (uint32_t)len, NULL, 0, buf, (uint32_t)len);
}

static ssize_t u_gfs_write(int fd, const void *buf, size_t len)
{
	return (ssize_t)shim_rpc(fd, 2, (uint32_t)len, buf, (uint32_t)len, NULL, 0);
}

static int u_gfs_ioctl(int fd, unsigned long code)
{
	return (int)shim_rpc(fd, 3, (uint32_t)code, NULL, 0, NULL, 0);
}

static int u_gfs_close(int fd)
{
	int c = shim_ctl[fd];

	shim_rpc(fd, 4, 0, NULL, 0, NULL, 0);
	if (c != fd)
		close(c);
	return close(fd);
}

#define GFS_OPEN	u_gfs_open
#define GFS_READ	u_gfs_read
#define GFS_WRITE	u_gfs_write
#define GFS_IOCTL	u_gfs_ioctl
#define GFS_CLOSE	u_gfs_close

#endif
