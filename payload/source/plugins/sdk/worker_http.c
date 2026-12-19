/*
 * worker_http.c — Non-blocking HTTP/1.1 (and HTTP/1.0) client registered onto
 * worker_watch_fd(), with optional BearSSL TLS (-DWORKER_HTTP_TLS).
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "worker_http.h"
#include "worker_json.h"
#include "worker_util.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

static int hdr_lookup(const char *headers, size_t hdr_len, const char *name,
                      char *out, size_t cap) {
	if (!headers || !name || !name[0] || !cap) return -1;
	size_t nlen = strlen(name);
	const char *p = headers;
	const char *end = headers + hdr_len;
	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		const char *line_end = nl ? nl : end;
		const char *val_end = line_end;
		if (val_end > p && val_end[-1] == '\r') val_end--;
		size_t llen = (size_t)(val_end - p);
		if (llen > nlen && p[nlen] == ':' && strncasecmp(p, name, nlen) == 0) {
			const char *v = p + nlen + 1;
			while (v < val_end && (*v == ' ' || *v == '\t')) v++;
			while (val_end > v && (val_end[-1] == ' ' || val_end[-1] == '\t')) val_end--;
			size_t vlen = (size_t)(val_end - v);
			if (vlen >= cap) vlen = cap - 1;
			memcpy(out, v, vlen);
			out[vlen] = 0;
			return 0;
		}
		p = nl ? nl + 1 : end;
	}
	return -1;
}

int worker_http_header(const struct worker_http_resp *resp, const char *name,
                       char *out, size_t cap) {
	if (!resp || !resp->headers) return -1;
	return hdr_lookup(resp->headers, resp->hdr_len, name, out, cap);
}

static int hdr_contains_ci(const char *val, const char *needle) {
	size_t nlen = strlen(needle);
	for (const char *p = val; *p; p++) {
		if (strncasecmp(p, needle, nlen) == 0) return 1;
	}
	return 0;
}

static void http_parse_headers(struct worker_http *h) {
	if (h->hdr_parsed || !h->resp || h->resp_len < 4) return;
	const char *he = strstr(h->resp, "\r\n\r\n");
	size_t sep = 4;
	if (!he) {
		he = strstr(h->resp, "\n\n");
		sep = 2;
		if (!he) return;
	}
	h->hdr_parsed = 1;
	h->hdr_len = (size_t)(he - h->resp);
	h->body_off = h->hdr_len + sep;
	h->status = 0;
	h->content_length = -1;
	h->chunked = 0;

	if (!strncmp(h->resp, "HTTP/", 5)) {
		const char *sp = memchr(h->resp, ' ', h->hdr_len);
		const char *end = h->resp + h->hdr_len;
		if (sp) {
			while (sp < end && (*sp == ' ' || *sp == '\t')) sp++;
			if (sp < end && *sp >= '0' && *sp <= '9') {
				int status = 0;
				while (sp < end && *sp >= '0' && *sp <= '9' && status < 10000)
					status = status * 10 + (*sp++ - '0');
				h->status = status;
			}
		}
	}

	if (!h->eof_only) {
		char val[64];
		if (hdr_lookup(h->resp, h->hdr_len, "Content-Length", val, sizeof val) == 0) {
			char *e = NULL;
			long cl = strtol(val, &e, 10);
			if (e != val && cl >= 0 && cl <= 0x7fffffffL)
				h->content_length = (int)cl;
		}
		if (hdr_lookup(h->resp, h->hdr_len, "Transfer-Encoding", val, sizeof val) == 0) {
			if (hdr_contains_ci(val, "chunked")) h->chunked = 1;
		}
	}
}

static int http_chunks_complete(const struct worker_http *h) {
	const char *p = h->resp + h->body_off;
	const char *end = h->resp + h->resp_len;
	while (p < end) {
		const char *nl = strstr(p, "\r\n");
		if (!nl) return 0;
		char *e = NULL;
		long sz = strtol(p, &e, 16);
		if (e == p || sz < 0) return 1;
		p = nl + 2;
		if (sz == 0) return 1;
		if (end - p < sz + 2) return 0;
		p += sz + 2;
	}
	return 0;
}

static int http_body_ready(struct worker_http *h) {
	http_parse_headers(h);
	if (!h->hdr_parsed || h->eof_only) return 0;
	if (h->chunked) return http_chunks_complete(h);
	if (h->content_length >= 0) {
		size_t avail = h->resp_len > h->body_off ? h->resp_len - h->body_off : 0;
		return avail >= (size_t)h->content_length;
	}
	return 0;
}

static size_t http_dechunk_inplace(char *dst, const char *src, size_t len) {
	const char *p = src;
	const char *end = src + len;
	size_t out = 0;
	while (p < end) {
		const char *nl = strstr(p, "\r\n");
		if (!nl) break;
		char *e = NULL;
		long sz = strtol(p, &e, 16);
		if (e == p || sz <= 0) break;
		p = nl + 2;
		size_t avail = (size_t)(end - p);
		size_t take = (size_t)sz < avail ? (size_t)sz : avail;
		memmove(dst + out, p, take);
		out += take;
		p += take;
		if (p + 2 <= end && p[0] == '\r' && p[1] == '\n') p += 2;
		else break;
	}
	dst[out] = 0;
	return out;
}

static void http_cleanup_io(struct worker_http *h) {
	if (h->ctx && h->fd >= 0) {
		worker_unwatch_fd(h->ctx, h->fd);
		close(h->fd);
	}
	h->ctx = NULL;
	h->fd = -1;
	h->active = 0;
	h->connecting = 0;
	h->tls_up = 0;
	if (h->req) {
		w_secure_zero(h->req, h->req_len);
		free(h->req);
		h->req = NULL;
	}
	h->req_len = h->req_sent = 0;
#ifdef WORKER_HTTP_TLS
	if (h->tls) {
		w_secure_zero(h->tls, sizeof *h->tls);
		free(h->tls);
		h->tls = NULL;
	}
#endif
}

void worker_http_abort(struct worker_http *h) {
	if (!h) return;
	http_cleanup_io(h);
	if (h->resp) {
		free(h->resp);
		h->resp = NULL;
	}
	h->resp_len = h->resp_cap = 0;
	h->on_done = NULL;
	h->owner = NULL;
}

int worker_http_active(const struct worker_http *h) {
	return h && h->active;
}

static void http_finish(struct worker_http *h, int err) {
	worker_http_cb cb = h->on_done;
	void *owner = h->owner;
	char *buf = h->resp;
	size_t raw_len = h->resp_len;
	int hdr_parsed = h->hdr_parsed;
	size_t hdr_len = h->hdr_len;
	size_t body_off = h->body_off;
	int status = h->status;
	int chunked = h->chunked;
	int content_length = h->content_length;
	int truncated = h->truncated;
	int eof_only = h->eof_only;

	h->resp = NULL;
	h->resp_len = h->resp_cap = 0;
	h->on_done = NULL;
	h->owner = NULL;
	http_cleanup_io(h);

	struct worker_http_resp r;
	memset(&r, 0, sizeof r);
	r.err = err;
	r.status = hdr_parsed ? status : 0;
	r.raw = buf ? buf : "";
	r.raw_len = raw_len;
	r.headers = r.raw;
	r.hdr_len = hdr_parsed ? hdr_len : 0;
	r.body = "";
	r.body_len = 0;
	r.chunked = chunked;
	r.content_length = content_length;
	r.truncated = truncated;

	if (buf && hdr_parsed && body_off <= raw_len) {
		if (err == WORKER_HTTP_OK || err == WORKER_HTTP_ERR_TOO_LARGE || err == WORKER_HTTP_ERR_TIMEOUT) {
			if (!eof_only && chunked) {
				r.body_len = http_dechunk_inplace(buf + body_off, buf + body_off, raw_len - body_off);
				r.body = buf + body_off;
			} else {
				size_t blen = raw_len - body_off;
				if (!eof_only && content_length >= 0 && blen > (size_t)content_length)
					blen = (size_t)content_length;
				buf[body_off + blen] = 0;
				r.body = buf + body_off;
				r.body_len = blen;
			}
		}
	}

	if (cb) cb(owner, &r);
	if (buf) w_secure_zero(buf, raw_len);
	free(buf);
}

static int http_resp_append(struct worker_http *h, const void *data, size_t len) {
	if (!len) return 0;
	if (h->resp_len >= h->max_resp) {
		h->truncated = 1;
		return h->error_on_overflow ? -1 : 1;
	}
	size_t room = h->max_resp - h->resp_len;
	size_t take = len;
	int hit_cap = 0;
	if (take > room) {
		if (h->error_on_overflow) {
			h->truncated = 1;
			return -1;
		}
		take = room;
		h->truncated = 1;
		hit_cap = 1;
	}
	if (h->resp_len + take + 1 > h->resp_cap) {
		size_t cap = h->resp_cap ? h->resp_cap : 4096;
		while (cap < h->resp_len + take + 1) cap *= 2;
		if (cap > h->max_resp + 1) cap = h->max_resp + 1;
		char *nb = realloc(h->resp, cap);
		if (!nb) return -2;
		h->resp = nb;
		h->resp_cap = cap;
	}
	memcpy(h->resp + h->resp_len, data, take);
	h->resp_len += take;
	h->resp[h->resp_len] = 0;
	return hit_cap ? 1 : 0;
}

static short http_events(const struct worker_http *h) {
	if (!h || !h->active || h->fd < 0) return 0;
	if (h->connecting) return POLLOUT;
	if (!h->use_tls) {
		return (h->req_sent < h->req_len ? POLLOUT : 0) | POLLIN;
	}
#ifdef WORKER_HTTP_TLS
	if (h->tls) {
		unsigned st = br_ssl_engine_current_state(&h->tls->cc.eng);
		short ev = 0;
		if (st & BR_SSL_SENDREC) ev |= POLLOUT;
		if (st & BR_SSL_RECVREC) ev |= POLLIN;
		if ((st & BR_SSL_SENDAPP) && h->req_sent < h->req_len) ev |= POLLOUT;
		return ev ? ev : POLLIN;
	}
#endif
	return POLLIN;
}

static void http_io_cb(struct worker_ctx *ctx, int fd, short revents, void *user);

static void http_sync_watch(struct worker_http *h) {
	if (h->active && h->ctx && h->fd >= 0) {
		worker_watch_fd(h->ctx, h->fd, http_events(h), http_io_cb, h);
	}
}

static void http_step_plain(struct worker_http *h) {
	if (h->req_sent < h->req_len) {
		ssize_t w = send(h->fd, h->req + h->req_sent, h->req_len - h->req_sent, MSG_NOSIGNAL);
		if (w > 0) {
			h->req_sent += (size_t)w;
		} else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
			http_finish(h, WORKER_HTTP_ERR_IO);
			return;
		}
	}
	for (int guard = 0; guard < 64; guard++) {
		char buf[4096];
		ssize_t r = recv(h->fd, buf, sizeof buf, 0);
		if (r > 0) {
			int ar = http_resp_append(h, buf, (size_t)r);
			if (ar == -1) { http_finish(h, WORKER_HTTP_ERR_TOO_LARGE); return; }
			if (ar == -2) { http_finish(h, WORKER_HTTP_ERR_OOM); return; }
			if (http_body_ready(h) || ar == 1) {
				http_parse_headers(h);
				http_finish(h, (!h->hdr_parsed || h->status == 0)
				                   ? WORKER_HTTP_ERR_BAD_STATUS
				                   : WORKER_HTTP_OK);
				return;
			}
		} else if (r == 0) {
			http_parse_headers(h);
			http_finish(h, h->resp_len == 0
			                   ? WORKER_HTTP_ERR_IO
			                   : ((!h->hdr_parsed || h->status == 0)
			                          ? WORKER_HTTP_ERR_BAD_STATUS
			                          : WORKER_HTTP_OK));
			return;
		} else if (errno == EINTR) {
			continue;
		} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
			break;
		} else {
			http_finish(h, WORKER_HTTP_ERR_IO);
			return;
		}
	}
	http_sync_watch(h);
}

#ifdef WORKER_HTTP_TLS
static void http_step_tls(struct worker_http *h) {
	br_ssl_engine_context *eng = &h->tls->cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			http_parse_headers(h);
			if (h->tls_up && h->hdr_parsed && h->status > 0 &&
			    (http_body_ready(h) || h->eof_only || (h->content_length < 0 && !h->chunked))) {
				http_finish(h, WORKER_HTTP_OK);
			} else if (!h->tls_up || e) {
				http_finish(h, WORKER_HTTP_ERR_TLS);
			} else if (!h->hdr_parsed) {
				http_finish(h, WORKER_HTTP_ERR_IO);
			} else {
				http_finish(h, WORKER_HTTP_ERR_BAD_STATUS);
			}
			return;
		}
		if (!h->tls_up && (st & BR_SSL_SENDAPP)) h->tls_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len = 0;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(h->fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
				http_sync_watch(h);
				return;
			}
			http_finish(h, WORKER_HTTP_ERR_IO);
			return;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len = 0;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			int ar = http_resp_append(h, buf, len);
			br_ssl_engine_recvapp_ack(eng, len);
			if (ar == -1) { http_finish(h, WORKER_HTTP_ERR_TOO_LARGE); return; }
			if (ar == -2) { http_finish(h, WORKER_HTTP_ERR_OOM); return; }
			if (http_body_ready(h) || ar == 1) {
				http_parse_headers(h);
				http_finish(h, (!h->hdr_parsed || h->status == 0)
				                   ? WORKER_HTTP_ERR_BAD_STATUS
				                   : WORKER_HTTP_OK);
				return;
			}
			continue;
		}
		if (h->tls_up && (st & BR_SSL_SENDAPP) && h->req_sent < h->req_len) {
			size_t len = 0;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			size_t rem = h->req_len - h->req_sent;
			if (len > rem) len = rem;
			memcpy(buf, h->req + h->req_sent, len);
			h->req_sent += len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len = 0;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t r = recv(h->fd, buf, len, 0);
			if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); continue; }
			if (r == 0) {
				/* Peer closed without close_notify: treat as EOF. */
				http_parse_headers(h);
				if (h->tls_up && h->hdr_parsed && h->status > 0 &&
				    (http_body_ready(h) || h->eof_only || (h->content_length < 0 && !h->chunked))) {
					http_finish(h, WORKER_HTTP_OK);
				} else if (!h->tls_up) {
					http_finish(h, WORKER_HTTP_ERR_TLS);
				} else if (h->hdr_parsed) {
					http_finish(h, WORKER_HTTP_ERR_BAD_STATUS);
				} else {
					http_finish(h, WORKER_HTTP_ERR_IO);
				}
				return;
			}
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
				http_sync_watch(h);
				return;
			}
			http_finish(h, WORKER_HTTP_ERR_IO);
			return;
		}
		break;
	}
	http_sync_watch(h);
}
#endif

static void http_io_cb(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)ctx;
	(void)fd;
	struct worker_http *h = user;
	if (!h || !h->active || h->fd < 0) return;

	if (h->connecting) {
		int err = 0;
		socklen_t elen = sizeof err;
		if (getsockopt(h->fd, SOL_SOCKET, SO_ERROR, &err, &elen) < 0 || err != 0) {
			http_finish(h, WORKER_HTTP_ERR_CONNECT);
			return;
		}
		h->connecting = 0;
	}

	if (h->use_tls) {
#ifdef WORKER_HTTP_TLS
		http_step_tls(h);
#else
		http_finish(h, WORKER_HTTP_ERR_TLS);
#endif
		return;
	}

	if (revents & (POLLOUT | POLLIN | POLLHUP | POLLERR)) {
		http_step_plain(h);
	}
}

void worker_http_tick(struct worker_http *h, int64_t now) {
	if (!h || !h->active) return;
	if (h->connecting && now >= h->connect_deadline) {
		http_finish(h, WORKER_HTTP_ERR_TIMEOUT);
		return;
	}
	if (now >= h->deadline) {
		http_parse_headers(h);
		http_finish(h, WORKER_HTTP_ERR_TIMEOUT);
	}
}

static char *build_request(const struct worker_http_req *req, size_t *out_len) {
	const char *method = req->method && req->method[0] ? req->method : "GET";
	const char *path = req->path && req->path[0] ? req->path : "/";
	const char *ver = req->http_version && req->http_version[0] ? req->http_version : "HTTP/1.1";
	const char *host = req->host_hdr && req->host_hdr[0] ? req->host_hdr : req->addr;

	size_t cap = 256 + strlen(method) + strlen(path) + strlen(ver) + strlen(host) + req->body_len;
	if (req->content_type) cap += strlen(req->content_type) + 32;
	for (size_t i = 0; i < req->nheaders; i++) {
		if (!req->headers[i].name || !req->headers[i].value) continue;
		cap += strlen(req->headers[i].name) + strlen(req->headers[i].value) + 8;
	}
	if (cap > WORKER_HTTP_REQ_MAX + 1024) return NULL;

	char *buf = malloc(cap);
	if (!buf) return NULL;
	struct wbuf s;
	wbuf_init_fixed(&s, buf, cap);
	wbuf_printf(&s, "%s %s %s\r\nHost: %s\r\n", method, path, ver, host);
	for (size_t i = 0; i < req->nheaders; i++) {
		if (!req->headers[i].name || !req->headers[i].value || !req->headers[i].value[0]) continue;
		wbuf_printf(&s, "%s: %s\r\n", req->headers[i].name, req->headers[i].value);
	}
	if (req->content_type && req->content_type[0])
		wbuf_printf(&s, "Content-Type: %s\r\n", req->content_type);
	if (req->body_len > 0 || req->send_content_length)
		wbuf_printf(&s, "Content-Length: %zu\r\n", req->body_len);
	wbuf_printf(&s, "Connection: close\r\n\r\n");
	if (s.over || s.n + req->body_len >= cap) {
		w_secure_zero(buf, s.n);
		free(buf);
		return NULL;
	}
	if (req->body_len > 0 && req->body) {
		memcpy(buf + s.n, req->body, req->body_len);
		s.n += req->body_len;
	}
	buf[s.n] = 0;
	*out_len = s.n;
	return buf;
}

int worker_http_start(struct worker_http *h, struct worker_ctx *ctx,
                      const struct worker_http_req *req,
                      worker_http_cb on_done, void *owner) {
	if (!h || !ctx || !req || !req->addr || req->port <= 0 || req->port > 65535) return -1;
	worker_http_abort(h);
	if (req->use_tls) {
#ifndef WORKER_HTTP_TLS
		return -1;
#endif
	}

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)req->port);
	if (inet_pton(AF_INET, req->addr, &sa.sin_addr) != 1) return -1;

	size_t req_len = 0;
	char *req_buf = build_request(req, &req_len);
	if (!req_buf) return -1;

#ifdef WORKER_HTTP_TLS
	struct worker_tls *tls = NULL;
	if (req->use_tls) {
		tls = calloc(1, sizeof *tls);
		if (!tls) {
			w_secure_zero(req_buf, req_len);
			free(req_buf);
			return -1;
		}
		const char *sni = (req->tls_sni && req->tls_sni[0] && strlen(req->tls_sni) < 120)
		                      ? req->tls_sni
		                      : NULL;
		if (worker_tls_init(tls, (enum worker_tls_mode)req->tls_mode,
		                    req->tls_pin_sha256, worker_prng(ctx), sni) < 0) {
			w_secure_zero(tls, sizeof *tls);
			free(tls);
			w_secure_zero(req_buf, req_len);
			free(req_buf);
			return -1;
		}
	}
#endif

	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
#ifdef WORKER_HTTP_TLS
		if (tls) { w_secure_zero(tls, sizeof *tls); free(tls); }
#endif
		w_secure_zero(req_buf, req_len);
		free(req_buf);
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

	int connecting = 0;
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		if (errno != EINPROGRESS) {
			close(fd);
#ifdef WORKER_HTTP_TLS
			if (tls) { w_secure_zero(tls, sizeof *tls); free(tls); }
#endif
			w_secure_zero(req_buf, req_len);
			free(req_buf);
			return -1;
		}
		connecting = 1;
	}

	int64_t now = w_now_ms();
	int tmo = req->timeout_ms > 0 ? req->timeout_ms : WORKER_HTTP_DEFAULT_TIMEOUT_MS;
	int ctmo = req->connect_timeout_ms > 0 ? req->connect_timeout_ms : tmo;

	memset(h, 0, sizeof *h);
	h->ctx = ctx;
	h->fd = fd;
	h->active = 1;
	h->connecting = connecting;
	h->use_tls = req->use_tls ? 1 : 0;
	h->eof_only = req->eof_only ? 1 : 0;
	h->error_on_overflow = req->error_on_overflow ? 1 : 0;
	h->content_length = -1;
	h->max_resp = req->max_resp > 0 ? (size_t)req->max_resp : WORKER_HTTP_DEFAULT_MAX_RESP;
	h->deadline = now + tmo;
	h->connect_deadline = now + ctmo;
	h->req = req_buf;
	h->req_len = req_len;
#ifdef WORKER_HTTP_TLS
	h->tls = tls;
#endif
	h->on_done = on_done;
	h->owner = owner;

	http_sync_watch(h);
	return 0;
}
