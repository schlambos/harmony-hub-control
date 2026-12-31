/*
 * engine_req.h — collect local HTTP requests without blocking the daemon loop.
 *
 * Shared by codex_androidtv and codex_webos. Include it after logmsg() and
 * now_ms() are defined, and define REQ_MAX (the largest request, in bytes) first.
 *
 * Why: the engine's HTTP client (luaworks) sends a request's headers and its
 * body in separate writes, and yields to its other tasks before each one.
 * While it is busy (a burst of remote presses) the body can follow the
 * headers by well over 300 ms. The daemons used to read each request in one
 * blocking go with a 300 ms deadline and answer 200 "arrived incomplete"
 * when the body was late, so the engine counted the press as sent and the
 * key was lost without a log line anywhere. Now a request stays pending,
 * polled with everything else, until it is complete or REQ_WAIT_MS have
 * passed (past the engine's own 2 s socket timeout, so the engine gives up
 * first). The daemon keeps serving the TVs meanwhile.
 *
 * Use: req_listen_setup(lfd) once; each loop add req_poll_fds() to the poll
 * set and cap the timeout with req_timeout_ms(); after poll, call
 * req_accept(lfd, handler) when the listener is readable and req_service(handler)
 * every pass. The handler gets a blocking fd and the request, NUL-terminated,
 * and must answer it; the fd is closed afterwards.
 */
#ifndef ENGINE_REQ_H
#define ENGINE_REQ_H

#ifndef REQ_MAX
#error "define REQ_MAX before including engine_req.h"
#endif

#define REQ_SLOTS 8
#define REQ_WAIT_MS 2500
/* Requests slower than this are logged: before this file they were lost. */
#define REQ_SLOW_MS 300

typedef void (*req_handler)(int fd, char *req, size_t n);

struct pending_req {
	int fd;
	size_t n;
	long long started;
	char *buf;          /* REQ_MAX + 1 bytes while pending */
};

static struct pending_req preq[REQ_SLOTS] = {
	{ -1, 0, 0, NULL }, { -1, 0, 0, NULL }, { -1, 0, 0, NULL }, { -1, 0, 0, NULL },
	{ -1, 0, 0, NULL }, { -1, 0, 0, NULL }, { -1, 0, 0, NULL }, { -1, 0, 0, NULL },
};

/* Headers seen and the body as long as Content-Length says, or the buffer full. */
static int req_complete(const char *buf, size_t n) {
	if (n >= REQ_MAX) return 1;
	const char *he = strstr(buf, "\r\n\r\n");
	if (!he) return 0;
	const char *cl = strcasestr(buf, "\r\nContent-Length:");
	size_t want = cl && cl < he ? (size_t)strtoul(cl + 17, NULL, 10) : 0;
	return (size_t)(buf + n - (he + 4)) >= want;
}

static void req_finish(struct pending_req *r, req_handler handler, const char *why) {
	long long took = now_ms() - r->started;
	r->buf[r->n] = 0;
	char line[64] = "";
	sscanf(r->buf, "%63[^\r\n]", line);
	if (!r->n && !strcmp(why, "closed by the client"))
		;   /* a connect-and-close probe (codex_webui checks the daemon is up) */
	else if (!req_complete(r->buf, r->n))
		logmsg("request arrived incomplete after %lld ms (%s, %lu bytes): \"%s\"", took, why,
		       (unsigned long)r->n, line);
	else if (took > REQ_SLOW_MS)
		logmsg("request took %lld ms to arrive (%lu bytes): \"%s\"", took, (unsigned long)r->n, line);
	/* The handler writes its reply in one go: give it a blocking socket. */
	fcntl(r->fd, F_SETFL, fcntl(r->fd, F_GETFL, 0) & ~O_NONBLOCK);
	if (r->n) handler(r->fd, r->buf, r->n);
	close(r->fd);
	free(r->buf);
	r->fd = -1;
	r->buf = NULL;
	r->n = 0;
}

/* Read what has arrived. 1: finished (complete, closed or timed out). */
static int req_pump(struct pending_req *r, req_handler handler, long long now) {
	for (;;) {
		if (req_complete(r->buf, r->n)) { req_finish(r, handler, "complete"); return 1; }
		ssize_t got = read(r->fd, r->buf + r->n, REQ_MAX - r->n);
		if (got > 0) { r->n += (size_t)got; r->buf[r->n] = 0; continue; }
		if (got == 0) { req_finish(r, handler, "closed by the client"); return 1; }
		if (errno == EINTR) continue;
		if (errno != EAGAIN && errno != EWOULDBLOCK) { req_finish(r, handler, "read failed"); return 1; }
		break;
	}
	if (now - r->started >= REQ_WAIT_MS) { req_finish(r, handler, "timed out"); return 1; }
	return 0;
}

static void req_listen_setup(int lfd) {
	fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL, 0) | O_NONBLOCK);
}

/* Take every connection waiting on the listener. */
static void req_accept(int lfd, req_handler handler) {
	for (;;) {
		int fd = accept(lfd, NULL, NULL);
		if (fd < 0) return;   /* EAGAIN: none left */
		fcntl(fd, F_SETFD, FD_CLOEXEC);
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
		struct pending_req *r = NULL, *oldest = NULL;
		for (int i = 0; i < REQ_SLOTS; i++) {
			if (preq[i].fd < 0) { r = &preq[i]; break; }
			if (!oldest || preq[i].started < oldest->started) oldest = &preq[i];
		}
		if (!r) {
			/* All slots waiting: answer the oldest with what it has. */
			req_finish(oldest, handler, "too many pending requests");
			r = oldest;
		}
		r->buf = malloc(REQ_MAX + 1);
		if (!r->buf) { logmsg("request dropped: out of memory"); close(fd); continue; }
		r->fd = fd;
		r->n = 0;
		r->buf[0] = 0;
		r->started = now_ms();
		req_pump(r, handler, r->started);
	}
}

static void req_service(req_handler handler) {
	long long now = now_ms();
	for (int i = 0; i < REQ_SLOTS; i++)
		if (preq[i].fd >= 0) req_pump(&preq[i], handler, now);
}

static int req_poll_fds(struct pollfd *p, int np) {
	for (int i = 0; i < REQ_SLOTS; i++) {
		if (preq[i].fd < 0) continue;
		p[np].fd = preq[i].fd;
		p[np].events = POLLIN;
		p[np].revents = 0;
		np++;
	}
	return np;
}

/* Shorten a poll timeout so a pending request's deadline isn't overslept. */
static int req_timeout_ms(int timeout) {
	long long now = now_ms();
	for (int i = 0; i < REQ_SLOTS; i++) {
		if (preq[i].fd < 0) continue;
		long long left = preq[i].started + REQ_WAIT_MS - now;
		if (left < 0) left = 0;
		if (left < timeout) timeout = (int)left;
	}
	return timeout;
}

#endif
