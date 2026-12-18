/*
 * melodious-usbd: the USB device-side HID bridge of Melodious 3.0 (Linux 6.18).
 *
 * Written from re/reports/usbhid-spec.md (behaviour only; no Logitech code).
 * It replaces the stock /usr/bin/usbhid: a transparent 64-byte-frame bridge
 * between a vendor HID gadget (EP1 IN / EP2 OUT, interrupt, 64 B) and one TCP
 * connection to hal (127.0.0.1:16716) that identifies itself as LTCP source 6.
 * It parses nothing and frames nothing: hal's fixed-64 negotiation needs the
 * host's zero padding to arrive untouched.
 *
 * Differences from stock, all owner-approved (D32, D33):
 *   - gadgetfs on 6.18: the UDC node is found by listing /dev/gadget, the daemon
 *     waits for role "gadget" and the UDC before it mounts, and it exits 0 when
 *     ep0 fails (the role went to host). usb_port_service.sh restarts it.
 *   - the wedge fix (spec 7.2): when hal closes the connection, or an I/O thread
 *     dies, ep0 reconnects to hal and restarts the I/O threads without a
 *     disconnect or replug. A repeated SET_CONFIGURATION(1) recovers a dead link
 *     instead of acknowledging and doing nothing.
 *   - no per-byte descriptor log lines, only valid syslog levels.
 * Anything else the spec records (ordering, timing, stalls) is kept.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sched.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

#ifdef USBD_HOST_TEST
#include "usbd_host_shim.h"
#else
#define U_PATH(p)		(p)
#define U_HAL_PORT		HAL_PORT
#define U_MOUNT			mount
#define GFS_OPEN		open
#define GFS_READ		read
#define GFS_WRITE		write
#define GFS_IOCTL		ioctl
#define GFS_CLOSE		close
#endif

#define GADGET_DIR	"/dev/gadget"
#define HAL_ADDR	"127.0.0.1"
#define HAL_PORT	16716
#define ROLE_FILE	"/sys/bus/platform/devices/1b000000.usb/ci_hdrc.0/role"
#define UDC_CLASS_DIR	"/sys/class/udc"
#define READY_WAIT_S	60
#define REPORT		64
#define RETRY_MIN_MS	1000
#define RETRY_MAX_MS	30000

#ifndef EL2HLT
#define EL2HLT 51
#endif

#define GADGETFS_FIFO_STATUS	_IO('g', 1)
#define GADGETFS_FIFO_FLUSH	_IO('g', 2)
#define GADGETFS_CLEAR_HALT	_IO('g', 3)

enum { EV_NOP, EV_CONNECT, EV_DISCONNECT, EV_SETUP, EV_SUSPEND };

static int verbose, use_syslog;
static volatile sig_atomic_t s_sig;
static int vendor_id = 0x046d, product_id = 0xc129, skin = 0x97;
static int hal_sock = -1;
static int configured;
static pthread_t source_tid, sink_tid;
static int source_up, sink_up;
static atomic_int link_dead;
static int wake_r = -1, wake_w = -1;

static const uint8_t hid_desc[9] = { 0x09, 0x21, 0x00, 0x01, 0x00, 0x01, 0x22, 0x21, 0x00 };
static const uint8_t report_desc[33] = {
	0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0xa1, 0x02,
	0x09, 0x02, 0x95, 0x40, 0x81, 0x06, 0xc0, 0xa1, 0x02, 0x09, 0x05, 0x95, 0x40, 0x91, 0x02, 0xc0,
	0xc0
};
static const struct { uint8_t id; const char *s; } strings[] = {
	{ 1, "Logitech" }, { 2, "Harmony Remote" }, { 4, "Harmony Link V1.0" },
	{ 5, "HID: Ep1 IN, Ep2 OUT" },
};

static void say(int pri, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	if (use_syslog) {
		vsyslog(pri, fmt, ap);
	} else {
		vfprintf(stderr, fmt, ap);
		fputc('\n', stderr);
	}
	va_end(ap);
}

static void dump(const char *tag, const uint8_t *b, size_t n)
{
	char line[16 * 3 + 1];
	size_t i, k;

	for (i = 0; i < n; i += 16) {
		for (k = 0; k < 16 && i + k < n; k++)
			snprintf(line + k * 3, 4, "%02x ", b[i + k]);
		say(LOG_DEBUG, "%s %s", tag, line);
	}
}

static void on_signal(int sig)
{
	s_sig = sig;
}

/* ---- hal ------------------------------------------------------------- */

/* One attempt. Returns the connected socket, with the source byte sent, or -1. */
static int hal_try_connect(void)
{
	static int failed_logged;
	struct sockaddr_in sa;
	int one = 1, s;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(U_HAL_PORT);
	inet_pton(AF_INET, HAL_ADDR, &sa.sin_addr);
	s = socket(AF_INET, SOCK_STREAM, 0);
	if (s < 0) {
		say(LOG_ERR, "socket error: %s", strerror(errno));
		return -1;
	}
	if (setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0)
		say(LOG_WARNING, "setsockopt TCP_NODELAY: %s", strerror(errno));
	if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) < 0 || send(s, "\x06", 1, 0) != 1) {
		if (!failed_logged)
			say(LOG_WARNING, "hal failed to connect: %s", strerror(errno));
		failed_logged = 1;
		close(s);
		return -1;
	}
	failed_logged = 0;
	say(LOG_INFO, "hal connected to %s", HAL_ADDR);
	return s;
}

/* Blocks, one second between attempts, until hal accepts (spec 2.2). Returns -1
 * only when SIGINT/SIGQUIT asks the daemon to stop. */
static int hal_connect(void)
{
	int s;

	while ((s = hal_try_connect()) < 0) {
		if (s_sig && s_sig != SIGUSR1)
			return -1;
		sleep(1);
	}
	hal_sock = s;
	return 0;
}

static void hal_close(void)
{
	if (hal_sock >= 0)
		close(hal_sock);
	hal_sock = -1;
}

/* ---- identity -------------------------------------------------------- */

static long mfg_hex(const uint8_t *v, uint32_t n)
{
	char tmp[32];

	if (n >= sizeof(tmp))
		n = sizeof(tmp) - 1;
	memcpy(tmp, v, n);
	tmp[n] = 0;
	return strtol(tmp, NULL, 16);
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* VID, PID and skin overrides from the read-only mfg partition (spec 6). */
static void read_mfgdata(void)
{
	char proc[1024], path[24], *line, *save;
	uint8_t buf[1000];
	size_t off = 8, got = 0;
	ssize_t r;
	int fd, n;

	if ((fd = open(U_PATH("/proc/mtd"), O_RDONLY)) < 0)
		return;
	r = read(fd, proc, sizeof(proc) - 1);
	close(fd);
	if (r <= 0)
		return;
	proc[r] = 0;
	for (line = strtok_r(proc, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
		if (!strncmp(line, "mtd", 3) && strstr(line, "mfg"))
			break;
	if (!line)
		return;
	n = atoi(line + 3);
	snprintf(path, sizeof(path), "/dev/mtd%d", n);
	if ((fd = open(U_PATH(path), O_RDONLY)) < 0)
		return;
	if (lseek(fd, 0x9000, SEEK_SET) < 0) {
		close(fd);
		return;
	}
	while (got < sizeof(buf) && (r = read(fd, buf + got, sizeof(buf) - got)) > 0)
		got += (size_t)r;
	close(fd);
	if (got < 8 || memcmp(buf, "harmony!", 8))
		return;
	/* records: u32be klen, key, u32be vlen, value; klen 0 ends. Bounded by what was read. */
	while (off + 4 <= got) {
		uint32_t klen = be32(buf + off), vlen;
		const uint8_t *key, *val;

		if (klen == 0 || klen > got - off - 4)
			break;
		key = buf + off + 4;
		off += 4 + klen;
		if (off + 4 > got)
			break;
		vlen = be32(buf + off);
		off += 4;
		if (vlen > got - off)
			break;
		val = buf + off;
		off += vlen;
		if (vlen == 0)
			continue;
		if (klen >= 4 && !memcmp(key, "skin", 4)) {
			char dec[16];

			snprintf(dec, sizeof(dec), "%d", (int)mfg_hex(val, vlen));
			skin = (int)strtol(dec, NULL, 16);
		} else if (klen >= 13 && !memcmp(key, "usb_vendor_id", 13)) {
			vendor_id = (int)mfg_hex(val, vlen);
		} else if (klen >= 14 && !memcmp(key, "usb_product_id", 14)) {
			product_id = (int)mfg_hex(val, vlen);
		}
	}
}

/* 0 for the language list, else the string descriptor length, or -EINVAL. */
static int get_string(int id, uint8_t *out)
{
	size_t i, k, n;

	if (id == 0) {
		out[0] = 4; out[1] = 3; out[2] = 0x09; out[3] = 0x04;
		return 4;
	}
	for (i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
		if (strings[i].id != id)
			continue;
		n = strlen(strings[i].s);
		if (n > 126)
			n = 126;
		for (k = 0; k < n; k++) {
			if ((uint8_t)strings[i].s[k] > 0x7f)
				return -EINVAL;
			out[2 + 2 * k] = (uint8_t)strings[i].s[k];
			out[3 + 2 * k] = 0;
		}
		out[0] = (uint8_t)(2 + 2 * n);
		out[1] = 3;
		return out[0];
	}
	return -EINVAL;
}

/* ---- gadgetfs setup -------------------------------------------------- */

static size_t build_config(uint8_t *p)
{
	static const uint8_t cfg[] = {
		0x09, 0x02, 0x29, 0x00, 0x01, 0x01, 0x04, 0x80, 0xfa,
		0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x05,
		0x09, 0x21, 0x00, 0x01, 0x00, 0x01, 0x22, 0x21, 0x00,
		0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x01,
		0x07, 0x05, 0x02, 0x03, 0x40, 0x00, 0x01,
	};

	memcpy(p, cfg, sizeof(cfg));
	if (product_id == 0xc12b)
		p[7] = 0xc0;
	return sizeof(cfg);
}

/* Opens the UDC node in the current directory and writes the descriptors. */
static int init_device(void)
{
	uint8_t buf[4 + 41 + 41 + 18], *p = buf;
	uint32_t tag = 0;
	DIR *d;
	struct dirent *e;
	char name[64] = "";
	int fd, tries;
	ssize_t w;

	for (tries = 0; tries < 50 && !name[0]; tries++) {
		if ((d = opendir("."))) {
			while ((e = readdir(d)))
				if (e->d_name[0] != '.' && strlen(e->d_name) < sizeof(name)) {
					strcpy(name, e->d_name);
					break;
				}
			closedir(d);
		}
		if (!name[0])
			usleep(100000);
	}
	if (!name[0]) {
		say(LOG_ERR, "no UDC node in %s", GADGET_DIR);
		return -ENODEV;
	}
	if (!strcmp(name, "musb-hdrc")) {
		product_id = 0xc12b;
		skin = 0x99;
	}
	say(LOG_INFO, "UDC %s", name);
	vendor_id = 0x046d;
	read_mfgdata();
	if ((fd = GFS_OPEN(name, O_RDWR)) < 0) {
		say(LOG_ERR, "%s: open error: %s", name, strerror(errno));
		return -errno;
	}
	memcpy(p, &tag, 4);
	p += 4;
	p += build_config(p);
	p += build_config(p);
	{
		uint8_t dev[18] = { 0x12, 0x01, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0, 0, 0, 0, 0, 0,
				    0x01, 0x02, 0x00, 0x01 };
		unsigned bcd = 0x1000 | ((unsigned)skin & 0xffff);

		dev[8] = vendor_id & 0xff; dev[9] = (vendor_id >> 8) & 0xff;
		dev[10] = product_id & 0xff; dev[11] = (product_id >> 8) & 0xff;
		dev[12] = bcd & 0xff; dev[13] = (bcd >> 8) & 0xff;
		memcpy(p, dev, sizeof(dev));
		p += sizeof(dev);
	}
	w = GFS_WRITE(fd, buf, sizeof(buf));
	say(LOG_INFO, "device descriptors: wrote %d of %d", (int)w, (int)sizeof(buf));
	if (w != (ssize_t)sizeof(buf)) {
		GFS_CLOSE(fd);
		return -EIO;
	}
	return fd;
}

/* ---- I/O threads ----------------------------------------------------- */

static int ep_config(const char *name, uint8_t addr)
{
	uint8_t buf[4 + 7 + 7];
	uint32_t tag = 1;
	int fd;

	if ((fd = GFS_OPEN(name, O_RDWR)) < 0) {
		say(LOG_ERR, "%s open error %d (%s)", name, errno, strerror(errno));
		return -1;
	}
	memcpy(buf, &tag, 4);
	buf[4] = 0x07; buf[5] = 0x05; buf[6] = addr; buf[7] = 0x03; buf[8] = 0x40; buf[9] = 0x00; buf[10] = 0x01;
	memcpy(buf + 11, buf + 4, 7);
	if (GFS_WRITE(fd, buf, sizeof(buf)) < 0) {
		say(LOG_ERR, "%s config error %d (%s)", name, errno, strerror(errno));
		GFS_CLOSE(fd);
		return -1;
	}
	return fd;
}

static void ep_cleanup(void *arg)
{
	int *pfd = arg, fd = *pfd, st, old;

	/* ep0 may cancel a thread that is already closing its endpoint; close() must still happen. */
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	*pfd = -1;
	st = GFS_IOCTL(fd, GADGETFS_FIFO_STATUS);
	if (st < 0 && errno != ENODEV)
		say(LOG_NOTICE, "get fifo status: %s", strerror(errno));
	else if (st > 0) {
		say(LOG_NOTICE, "fd %d, unclaimed = %d", fd, st);
		if (GFS_IOCTL(fd, GADGETFS_FIFO_FLUSH) < 0)
			say(LOG_NOTICE, "fifo flush: %s", strerror(errno));
	}
	if (GFS_CLOSE(fd) < 0)
		say(LOG_NOTICE, "close: %s", strerror(errno));
}

/* An I/O thread that ends by itself tells ep0; a cancelled one does not. */
static void link_died(void)
{
	int old;

	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	atomic_store(&link_dead, 1);
	if (write(wake_w, "x", 1) < 0)
		;
	pthread_setcancelstate(old, NULL);
}

/* EP2 OUT -> hal. Collects one 64-byte report (across short reads), then sends it. */
static void *sink_thread(void *arg)
{
	int s = *(int *)arg, fd, old;
	uint8_t buf[REPORT];

	/* A cancel between open() and the cleanup handler would leak the endpoint
	 * and every restart after it would fail with EBUSY. */
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	fd = ep_config("ep2out", 0x02);
	if (fd < 0) {
		link_died();
		return NULL;
	}
	pthread_cleanup_push(ep_cleanup, &fd);
	pthread_setcancelstate(old, NULL);
	for (;;) {
		size_t total = 0, sent = 0;

		pthread_testcancel();
		while (total < REPORT) {
			ssize_t r = GFS_READ(fd, buf + total, REPORT - total);

			if (r < 0) {
				say(LOG_ERR, "Error in read: %s", strerror(errno));
				goto out;
			}
			total += (size_t)r;
		}
		if (verbose >= 3)
			dump(">", buf, total);
		while (sent < total) {
			ssize_t r = send(s, buf + sent, total - sent, 0);

			if (r < 0) {
				say(LOG_ERR, "Error in send: %s", strerror(errno));
				goto out;
			}
			if (r == 0)
				break;
			sent += (size_t)r;
		}
	}
out:
	link_died();
	pthread_cleanup_pop(1);
	return NULL;
}

/* hal -> EP1 IN. Exactly 64 bytes per report, never a short one. */
static void *source_thread(void *arg)
{
	int s = *(int *)arg, fd, old;
	uint8_t buf[REPORT];

	/* A cancel between open() and the cleanup handler would leak the endpoint
	 * and every restart after it would fail with EBUSY. */
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
	fd = ep_config("ep1in", 0x81);
	if (fd < 0) {
		link_died();
		return NULL;
	}
	pthread_cleanup_push(ep_cleanup, &fd);
	pthread_setcancelstate(old, NULL);
	for (;;) {
		size_t got = 0, sent = 0;

		pthread_testcancel();
		while (got < REPORT) {
			ssize_t r = recv(s, buf + got, REPORT - got, 0);

			if (r < 0) {
				say(LOG_ERR, "recv: %s", strerror(errno));
				goto out;
			}
			if (r == 0) {
				say(LOG_NOTICE, "hal closed the connection");
				goto out;
			}
			got += (size_t)r;
		}
		if (verbose >= 3)
			dump("<", buf, got);
		while (sent < REPORT) {
			ssize_t r = GFS_WRITE(fd, buf + sent, REPORT - sent);

			if (r < 0) {
				if (errno == EINTR)
					continue;
				if (errno != ESHUTDOWN || verbose >= 3)
					say(LOG_ERR, "Error in write: %s", strerror(errno));
				goto out;
			}
			sent += (size_t)r;
		}
	}
out:
	link_died();
	pthread_cleanup_pop(1);
	return NULL;
}

static void stop_one(pthread_t *t, int *up)
{
	if (!*up)
		return;
	pthread_cancel(*t);
	if (pthread_join(*t, NULL))
		say(LOG_ERR, "pthread_join failed");
	*up = 0;
}

static void stop_io_threads(void)
{
	char drain[16];

	stop_one(&source_tid, &source_up);
	stop_one(&sink_tid, &sink_up);
	atomic_store(&link_dead, 0);
	while (read(wake_r, drain, sizeof(drain)) > 0)
		;
}

/* Starts source, then sink, with every signal blocked in them (spec 4.3). */
static int start_io_threads(void)
{
	sigset_t all, old;
	int rc = 0;

	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	if (pthread_create(&source_tid, NULL, source_thread, &hal_sock)) {
		say(LOG_ERR, "can't create source thread");
		rc = -1;
	} else {
		source_up = 1;
		if (pthread_create(&sink_tid, NULL, sink_thread, &hal_sock)) {
			say(LOG_ERR, "can't create sink thread");
			stop_one(&source_tid, &source_up);
			rc = -1;
		} else {
			sink_up = 1;
			sched_yield();
		}
	}
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	return rc;
}

static int role_is_gadget(void)
{
	char b[16] = "";
	int fd = open(U_PATH(ROLE_FILE), O_RDONLY);

	if (fd < 0)
		return 1;	/* no role file: not a ChipIdea port, nothing to wait for */
	if (read(fd, b, sizeof(b) - 1) < 0)
		b[0] = 0;
	close(fd);
	return !strncmp(b, "gadget", 6);
}

/* ---- ep0 -------------------------------------------------------------- */

static void ep0_ack(int fd)
{
	char c;

	if (GFS_READ(fd, &c, 0) != 0)
		say(LOG_ERR, "ack failed");
}

/* Stall by a zero-length transfer against the data direction (spec 4.5). */
static void ep0_stall(int fd, uint8_t bm, uint8_t req)
{
	char c = 0;
	ssize_t r;

	if (verbose)
		say(LOG_DEBUG, "protocol stall %02x.%02x", bm, req);
	r = (bm & 0x80) ? GFS_READ(fd, &c, 0) : GFS_WRITE(fd, &c, 0);
	if (r == -1) {
		if (errno != EL2HLT)
			say(LOG_ERR, "ep0 stall: %s", strerror(errno));
	} else {
		say(LOG_ERR, "can't stall ep0 for %02x.%02x", bm, req);
	}
}

static void ep0_reply(int fd, const void *buf, size_t n, const char *what)
{
	ssize_t r = GFS_WRITE(fd, buf, n);

	if (r < 0)
		say(LOG_ERR, errno == EIDRM ? "%s: request aborted" : "%s: write failed", what);
	else if ((size_t)r != n && verbose)
		say(LOG_DEBUG, "short %s write, %d", what, (int)r);
}

/* Link recovery (the wedge fix): ep0 rebuilds the hal connection and the I/O
 * threads. A failed attempt backs off 1 s, 2 s ... 30 s; a link that lasted
 * 2 s or more starts again at 1 s. */
static int retry_delay_ms = RETRY_MIN_MS;
static int retry_pending;
static long retry_at_ms, io_started_ms;

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void io_restart_failed(void)
{
	retry_at_ms = now_ms() + retry_delay_ms;
	if (retry_delay_ms < RETRY_MAX_MS)
		retry_delay_ms *= 2;
}

static void io_restart_begin(void)
{
	int flapping = now_ms() - io_started_ms < 2000;

	stop_io_threads();
	hal_close();
	retry_pending = 1;
	retry_at_ms = now_ms();
	if (!flapping)
		retry_delay_ms = RETRY_MIN_MS;
	else
		io_restart_failed();
}

static void io_restart_try(void)
{
	int s = hal_try_connect();

	if (s < 0)
		return io_restart_failed();
	hal_sock = s;
	retry_pending = 0;
	io_started_ms = now_ms();
	if (start_io_threads() < 0)
		io_restart_begin();
}

static void set_configuration(int fd, unsigned value)
{
	if (value == 0) {
		if (configured) {
			stop_io_threads();
			configured = 0;
		}
		retry_pending = 0;
	} else if (!configured) {
		configured = 1;
		stop_io_threads();
		hal_close();
		retry_pending = 0;
		if (hal_connect() < 0)
			return;
		io_started_ms = now_ms();
		if (start_io_threads() < 0)
			io_restart_begin();
#ifndef USBD_STOCK_LATCH
	} else if (atomic_load(&link_dead) || retry_pending) {
		/* the wedge: configured, but the link is gone. Rebuild it now. */
		say(LOG_NOTICE, "SET_CONFIGURATION on a dead link: reconnecting");
		stop_io_threads();
		hal_close();
		retry_pending = 0;
		if (hal_connect() < 0)
			return;
		io_started_ms = now_ms();
		if (start_io_threads() < 0)
			io_restart_begin();
#endif
	}
	ep0_ack(fd);
}

static void handle_setup(int fd, const uint8_t *s)
{
	uint8_t bm = s[0], req = s[1], buf[256];
	unsigned wvalue = s[2] | s[3] << 8, windex = s[4] | s[5] << 8, wlength = s[6] | s[7] << 8;
	unsigned type = wvalue >> 8, id = wvalue & 0xff;
	int n;

	if (verbose)
		say(LOG_DEBUG, "SETUP %02x.%02x v%04x i%04x %u", bm, req, wvalue, windex, wlength);
	if (bm & 0x60)
		return ep0_stall(fd, bm, req);
	if (req == 9) {
		if (bm != 0)
			return ep0_stall(fd, bm, req);
		if (wvalue > 1) {
			/* 6.18 gadgetfs forbids stalling SET_CONFIGURATION: acknowledge. */
			say(LOG_WARNING, "illegal config %u; acknowledged", wvalue);
			return ep0_ack(fd);
		}
		return set_configuration(fd, wvalue);
	}
	if (req == 6 && (bm & 0x80)) {
		if (type == 0x21 || type == 0x22) {
			if (id != 0 && windex != 0)
				return ep0_stall(fd, bm, req);
			if (type == 0x21)
				ep0_reply(fd, hid_desc, sizeof(hid_desc), "HID descriptor");
			else
				ep0_reply(fd, report_desc, sizeof(report_desc), "report descriptor");
			return;
		}
		if (type == 3 && (id == 0 || windex == 0x0409) && (n = get_string((int)id, buf)) >= 0) {
			ep0_reply(fd, buf, (unsigned)n < wlength ? (size_t)n : wlength, "string");
			return;
		}
	} else if (req == 10) {
		if (bm == 0x81 && windex == 0 && wlength < 2) {
			buf[0] = 0;
			return ep0_reply(fd, buf, wlength, "GET_INTERFACE");
		}
	} else if (req == 11) {
		if (bm == 1 && windex == 0 && wvalue == 0) {
			if (GFS_IOCTL(fd, GADGETFS_CLEAR_HALT) < 0) {
				if (verbose)
					say(LOG_DEBUG, "SET_INTERFACE: clear halt: %s", strerror(errno));
				return ep0_stall(fd, bm, req);
			}
			return ep0_ack(fd);
		}
	}
	ep0_stall(fd, bm, req);
}

/* Returns when ep0 is gone (the role went to host) or on SIGINT/SIGQUIT. */
static void ep0_events(int fd, int *leave)
{
	uint8_t ev[60];
	ssize_t n = GFS_READ(fd, ev, sizeof(ev));
	int count, i;

	if (n < 0) {
		if (errno == EAGAIN || errno == EIDRM) {
			usleep(1000);
			return;
		}
		say(LOG_NOTICE, "ep0 read: %s; leaving", strerror(errno));
		*leave = 1;
		return;
	}
	count = (int)(n / 12);
	if (count != 1 && verbose)
		say(LOG_DEBUG, "read %d ep0 events", count);
	for (i = 0; i < count; i++) {
		const uint8_t *e = ev + 12 * i;
		uint32_t type, speed;

		memcpy(&type, e + 8, 4);
		switch (type) {
		case EV_CONNECT:
			memcpy(&speed, e, 4);
			if (verbose)
				say(LOG_DEBUG, "CONNECT speed %u", speed);
			break;
		case EV_DISCONNECT:
			configured = 0;
			retry_pending = 0;
			if (verbose)
				say(LOG_DEBUG, "DISCONNECT");
			stop_io_threads();
			break;
		case EV_SETUP:
			handle_setup(fd, e);
			break;
		case EV_NOP:
		case EV_SUSPEND:
			break;
		default:
			say(LOG_NOTICE, "unhandled ep0 event %u", type);
		}
	}
}

/* Returns when ep0 is gone, the role left gadget, or on SIGINT/SIGQUIT. The poll
 * wakes once a second so a role switch to host is noticed even if the kernel
 * raises no event for it. */
static void ep0_loop(int fd)
{
	struct pollfd pfd[2] = { { fd, POLLIN | POLLPRI | POLLHUP, 0 }, { wake_r, POLLIN, 0 } };
	int leave = 0;

	while (!leave && !(s_sig && s_sig != SIGUSR1)) {
		long wait = 1000;
		int r;

		if (retry_pending && retry_at_ms - now_ms() < wait)
			wait = retry_at_ms - now_ms() < 0 ? 0 : retry_at_ms - now_ms();
		r = poll(pfd, 2, (int)wait);
		if (r < 0) {
			if (errno == EINTR && s_sig == SIGUSR1) {
				s_sig = 0;
				continue;
			}
			if (errno != EINTR || s_sig)
				break;
			continue;
		}
		if (!role_is_gadget()) {
			say(LOG_NOTICE, "role is no longer gadget; leaving");
			break;
		}
		if (pfd[1].revents & POLLIN) {
			char drain[16];

			if (read(wake_r, drain, sizeof(drain)) < 0)
				;
		}
		if (pfd[0].revents)
			ep0_events(fd, &leave);
		if (leave)
			break;
#ifndef USBD_STOCK_LATCH
		if (configured && atomic_load(&link_dead))
			io_restart_begin();
		if (retry_pending && now_ms() >= retry_at_ms)
			io_restart_try();
#endif
	}
}

/* ---- start-up --------------------------------------------------------- */

static int udc_present(void)
{
	DIR *d = opendir(U_PATH(UDC_CLASS_DIR));
	struct dirent *e;
	int found = 0;

	if (!d)
		return 0;
	while ((e = readdir(d)))
		if (e->d_name[0] != '.')
			found = 1;
	closedir(d);
	return found;
}

static int wait_ready(void)
{
	int t, said = 0;

	for (t = 0; t < READY_WAIT_S; t++) {
		if (role_is_gadget() && udc_present())
			return 0;
		if (!said)
			say(LOG_INFO, "waiting for role gadget and a UDC");
		said = 1;
		sleep(1);
	}
	return -1;
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	int c, fd, pipefd[2];

	while ((c = getopt(argc, argv, "vs")) != -1) {
		if (c == 'v')
			verbose++;
		else if (c == 's') {
			openlog("melodious-usbd", LOG_PID, LOG_DAEMON);
			use_syslog++;
		} else {
			fprintf(stderr, "usage: %s [-v] [-s]\n", argv[0]);
			return 1;
		}
	}
#ifdef __linux__
	/* rcS starts this through the /usr/bin/usbhid link; usb_port_service.sh finds it by this name */
	prctl(PR_SET_NAME, "melodious-usbd", 0, 0, 0);
#endif
	if (pipe(pipefd) < 0)
		return 1;
	wake_r = pipefd[0];
	wake_w = pipefd[1];
	fcntl(wake_r, F_SETFL, O_NONBLOCK);
	signal(SIGPIPE, SIG_IGN);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigfillset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGQUIT, &sa, NULL);
	sigaction(SIGUSR1, &sa, NULL);

	if (hal_connect() < 0)
		return 0;
	if (wait_ready() < 0) {
		say(LOG_ERR, "no gadget role and UDC after %d s; exiting", READY_WAIT_S);
		return 1;
	}
	if (mkdir(U_PATH(GADGET_DIR), 0700) < 0 && errno != EEXIST) {
		say(LOG_ERR, "can't mkdir %s: %s", GADGET_DIR, strerror(errno));
		return 1;
	}
	if (U_MOUNT("gadgetfs", U_PATH(GADGET_DIR), "gadgetfs", 0, NULL) < 0 && errno != EBUSY) {
		say(LOG_ERR, "can't mount %s: %s", GADGET_DIR, strerror(errno));
		return 1;
	}
	if (chdir(U_PATH(GADGET_DIR)) < 0) {
		say(LOG_ERR, "can't chdir %s: %s", GADGET_DIR, strerror(errno));
		return 1;
	}
	if ((fd = init_device()) < 0)
		return 1;
	say(LOG_INFO, "ep0 initialized");
	ep0_loop(fd);
	say(LOG_INFO, "done");
	stop_io_threads();
	GFS_CLOSE(fd);
	hal_close();
	return 0;
}
