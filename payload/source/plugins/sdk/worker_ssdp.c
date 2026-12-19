/*
 * worker_ssdp.c — Non-blocking SSDP M-SEARCH discovery over UDP multicast and
 * lightweight XML tag/attribute extraction for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "worker_ssdp.h"
#include "worker_util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define SSDP_ADDR "239.255.255.250"
#define SSDP_PORT 1900

int worker_ssdp_header(const char *msg, const char *name, char *out, size_t cap) {
	if (!msg || !name || !name[0] || !cap) return -1;
	size_t nlen = strlen(name);
	const char *p = msg;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t llen = nl ? (size_t)(nl - p) : strlen(p);
		if (llen > nlen && p[nlen] == ':' && strncasecmp(p, name, nlen) == 0) {
			const char *v = p + nlen + 1;
			const char *end = p + llen;
			while (v < end && (*v == ' ' || *v == '\t')) v++;
			while (end > v && (end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t')) end--;
			size_t n = (size_t)(end - v);
			if (n >= cap) n = cap - 1;
			memcpy(out, v, n);
			out[n] = 0;
			return 0;
		}
		if (!nl) break;
		p = nl + 1;
	}
	return -1;
}

static void ssdp_send_probes(struct worker_ssdp *s) {
	struct sockaddr_in dst;
	memset(&dst, 0, sizeof dst);
	dst.sin_family = AF_INET;
	dst.sin_port = htons(SSDP_PORT);
	inet_pton(AF_INET, SSDP_ADDR, &dst.sin_addr);

	for (size_t i = 0; i < s->ntargets; i++) {
		char probe[384];
		int n = snprintf(probe, sizeof probe,
		                 "M-SEARCH * HTTP/1.1\r\n"
		                 "HOST: %s:%d\r\n"
		                 "MAN: \"ssdp:discover\"\r\n"
		                 "MX: %d\r\n"
		                 "ST: %s\r\n\r\n",
		                 SSDP_ADDR, SSDP_PORT, s->mx, s->targets[i]);
		if (n > 0 && (size_t)n < sizeof probe) {
			sendto(s->fd, probe, (size_t)n, 0, (struct sockaddr *)&dst, sizeof dst);
		}
	}
}

static void location_host_ip(const char *location, const char *from_ip, char out[16]) {
	snprintf(out, 16, "%s", from_ip);
	const char *sl = location ? strstr(location, "://") : NULL;
	if (!sl) return;
	sl += 3;
	char host[64];
	size_t n = 0;
	while (sl[n] && sl[n] != ':' && sl[n] != '/' && n + 1 < sizeof host) {
		host[n] = sl[n];
		n++;
	}
	host[n] = 0;
	if (w_valid_ipv4(host)) snprintf(out, 16, "%s", host);
}

static void ssdp_io_cb(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)ctx;
	(void)revents;
	struct worker_ssdp *s = user;
	if (!s || !s->active || s->fd != fd) return;

	for (int guard = 0; guard < 64 && s->active; guard++) {
		char buf[2048];
		struct sockaddr_in from;
		socklen_t flen = sizeof from;
		ssize_t r = recvfrom(s->fd, buf, sizeof buf - 1, 0,
		                     (struct sockaddr *)&from, &flen);
		if (r <= 0) break;
		buf[r] = 0;

		char st[128] = "", loc[256] = "", usn[160] = "", server[128] = "";
		if (worker_ssdp_header(buf, "ST", st, sizeof st) < 0)
			worker_ssdp_header(buf, "NT", st, sizeof st);
		worker_ssdp_header(buf, "LOCATION", loc, sizeof loc);
		worker_ssdp_header(buf, "USN", usn, sizeof usn);
		worker_ssdp_header(buf, "SERVER", server, sizeof server);

		if (s->require_location && !loc[0]) continue;
		if (s->match_st) {
			int matched = 0;
			for (size_t i = 0; i < s->ntargets; i++) {
				if (strcasecmp(st, s->targets[i]) == 0) {
					matched = 1;
					break;
				}
			}
			if (!matched) continue;
		}

		char from_ip[16] = "";
		inet_ntop(AF_INET, &from.sin_addr, from_ip, sizeof from_ip);
		char loc_ip[16] = "";
		location_host_ip(loc, from_ip, loc_ip);

		struct worker_ssdp_reply rep;
		rep.raw = buf;
		rep.raw_len = (size_t)r;
		rep.from_ip = from_ip;
		rep.location = loc;
		rep.location_ip = loc_ip;
		rep.st = st;
		rep.usn = usn;
		rep.server = server;
		if (s->on_reply) s->on_reply(s->owner, &rep);
	}
}

void worker_ssdp_stop(struct worker_ssdp *s) {
	if (!s) return;
	if (s->ctx && s->fd >= 0) {
		worker_unwatch_fd(s->ctx, s->fd);
		close(s->fd);
	}
	s->ctx = NULL;
	s->fd = -1;
	s->active = 0;
	s->on_reply = NULL;
	s->on_done = NULL;
	s->owner = NULL;
}

int worker_ssdp_active(const struct worker_ssdp *s) {
	return s && s->active;
}

void worker_ssdp_tick(struct worker_ssdp *s, int64_t now) {
	if (!s || !s->active) return;
	if (now >= s->until) {
		worker_ssdp_done_cb done = s->on_done;
		void *owner = s->owner;
		worker_ssdp_stop(s);
		if (done) done(owner);
		return;
	}
	if (s->repeat_ms > 0 && now >= s->next_probe) {
		ssdp_send_probes(s);
		s->next_probe = now + s->repeat_ms;
	}
}

int worker_ssdp_start(struct worker_ssdp *s, struct worker_ctx *ctx,
                      const struct worker_ssdp_cfg *cfg,
                      worker_ssdp_reply_cb on_reply, worker_ssdp_done_cb on_done,
                      void *owner) {
	if (!s || !ctx || !cfg || !cfg->targets || cfg->ntargets == 0 ||
	    cfg->ntargets > WORKER_SSDP_MAX_TARGETS)
		return -1;
	worker_ssdp_stop(s);

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return -1;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	struct sockaddr_in bind_addr;
	memset(&bind_addr, 0, sizeof bind_addr);
	bind_addr.sin_family = AF_INET;
	bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
	bind_addr.sin_port = 0;
	if (bind(fd, (struct sockaddr *)&bind_addr, sizeof bind_addr) < 0) {
		close(fd);
		return -1;
	}

	int64_t now = w_now_ms();
	memset(s, 0, sizeof *s);
	s->ctx = ctx;
	s->fd = fd;
	s->active = 1;
	s->ntargets = cfg->ntargets;
	for (size_t i = 0; i < cfg->ntargets; i++) s->targets[i] = cfg->targets[i];
	s->mx = cfg->mx > 0 ? cfg->mx : 2;
	s->repeat_ms = cfg->repeat_ms > 0 ? cfg->repeat_ms : 0;
	s->match_st = cfg->match_st ? 1 : 0;
	s->require_location = cfg->require_location ? 1 : 0;
	s->until = now + (cfg->window_ms > 0 ? cfg->window_ms : 2500);
	s->next_probe = s->repeat_ms > 0 ? now + s->repeat_ms : 0;
	s->on_reply = on_reply;
	s->on_done = on_done;
	s->owner = owner;

	ssdp_send_probes(s);
	if (worker_watch_fd(ctx, fd, POLLIN, ssdp_io_cb, s) < 0) {
		worker_ssdp_stop(s);
		return -1;
	}
	return 0;
}

/* ---- Lightweight XML tag / attribute helpers ---- */

void wxml_unescape(char *s) {
	if (!s) return;
	char *r = s, *w = s;
	while (*r) {
		if (*r == '&') {
			char *semi = strchr(r + 1, ';');
			if (semi && semi - r <= 10) {
				size_t len = (size_t)(semi - r - 1);
				if (len == 3 && !memcmp(r + 1, "amp", 3)) { *w++ = '&'; r = semi + 1; continue; }
				if (len == 2 && !memcmp(r + 1, "lt", 2)) { *w++ = '<'; r = semi + 1; continue; }
				if (len == 2 && !memcmp(r + 1, "gt", 2)) { *w++ = '>'; r = semi + 1; continue; }
				if (len == 4 && !memcmp(r + 1, "quot", 4)) { *w++ = '"'; r = semi + 1; continue; }
				if (len == 4 && !memcmp(r + 1, "apos", 4)) { *w++ = '\''; r = semi + 1; continue; }
				if (r[1] == '#') {
					long v = (r[2] == 'x' || r[2] == 'X')
					             ? strtol(r + 3, NULL, 16)
					             : strtol(r + 2, NULL, 10);
					if (v > 0 && v < 128) { *w++ = (char)v; r = semi + 1; continue; }
				}
			}
		}
		*w++ = *r++;
	}
	*w = 0;
}

int wxml_field(const char *xml, const char *tag, char *out, size_t cap) {
	if (!xml || !tag || !cap) return -1;
	char open[64], close[64];
	int on = snprintf(open, sizeof open, "<%s>", tag);
	int cn = snprintf(close, sizeof close, "</%s>", tag);
	if (on <= 0 || (size_t)on >= sizeof open || cn <= 0 || (size_t)cn >= sizeof close) return -1;
	const char *a = strstr(xml, open);
	if (!a) return -1;
	a += on;
	const char *b = strstr(a, close);
	if (!b) return -1;
	size_t n = (size_t)(b - a);
	if (n >= cap) n = cap - 1;
	memcpy(out, a, n);
	out[n] = 0;
	wxml_unescape(out);
	return 0;
}

int wxml_field_trimmed(const char *xml, const char *tag, char *out, size_t cap) {
	if (wxml_field(xml, tag, out, cap) < 0) return -1;
	char *s = out;
	while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
	size_t n = strlen(s);
	while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
	memmove(out, s, n);
	out[n] = 0;
	return 0;
}

int wxml_attr(const char *tag_start, const char *tag_end, const char *name, char *out, size_t cap) {
	if (!tag_start || !tag_end || !name || !cap) return -1;
	char pat[48];
	int pn = snprintf(pat, sizeof pat, "%s=\"", name);
	if (pn <= 0 || (size_t)pn >= sizeof pat) return -1;
	const char *p = tag_start;
	while (p < tag_end) {
		const char *m = strstr(p, pat);
		if (!m || m >= tag_end) return -1;
		if (m > tag_start && m[-1] != ' ' && m[-1] != '\t' && m[-1] != '\n' && m[-1] != '<') {
			p = m + 1;
			continue;
		}
		const char *v = m + pn;
		const char *q = v;
		while (q < tag_end && *q != '"' && *q != '\'') q++;
		if (q >= tag_end) return -1;
		size_t n = (size_t)(q - v);
		if (n >= cap) n = cap - 1;
		memcpy(out, v, n);
		out[n] = 0;
		wxml_unescape(out);
		return 0;
	}
	return -1;
}

const char *wxml_find_open(const char *p, const char *end, const char *tag) {
	if (!p || !end || !tag) return NULL;
	char pat[48];
	int pn = snprintf(pat, sizeof pat, "<%s", tag);
	if (pn <= 0 || (size_t)pn >= sizeof pat) return NULL;
	while (p < end) {
		const char *m = strstr(p, pat);
		if (!m || m >= end) return NULL;
		char c = m[pn];
		if (c == ' ' || c == '\t' || c == '\n' || c == '>' || c == '/') return m;
		p = m + 1;
	}
	return NULL;
}
