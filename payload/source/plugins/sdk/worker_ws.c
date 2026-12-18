/*
 * worker_ws.c — Non-blocking RFC 6455 WebSocket client (ws & wss via BearSSL).
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "worker_ws.h"
#include "worker_util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static short ws_events(const struct worker_ws *c) {
	if (!c || c->fd < 0) return 0;
	if (c->connecting) return POLLOUT;
	short ev = POLLIN;
	if (!c->use_tls) {
		if (c->txn) ev |= POLLOUT;
		return ev;
	}
	unsigned st = br_ssl_engine_current_state(&c->tls.cc.eng);
	if (st & BR_SSL_SENDREC) ev |= POLLOUT;
	if (c->txn && (st & BR_SSL_SENDAPP)) ev |= POLLOUT;
	return ev;
}

static int ws_pump(struct worker_ws *c);

static void ws_io_cb(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)ctx;
	(void)fd;
	(void)revents;
	struct worker_ws *c = user;
	if (!c || c->fd < 0) return;
	if (ws_pump(c) < 0) {
		if (c->on_close) c->on_close(c->owner, c->error);
		return;
	}
	if (c->ctx && c->fd >= 0) {
		worker_watch_fd(c->ctx, c->fd, ws_events(c), ws_io_cb, c);
	}
}

static void ws_sync_watch(struct worker_ws *c) {
	if (c && c->ctx && c->fd >= 0) {
		worker_watch_fd(c->ctx, c->fd, ws_events(c), ws_io_cb, c);
	}
}

void worker_ws_close(struct worker_ws *c, const char *why) {
	if (!c) return;
	if (c->ctx && c->fd >= 0) worker_unwatch_fd(c->ctx, c->fd);
	if (c->fd >= 0) close(c->fd);
	c->fd = -1;
	c->connecting = c->transport_up = c->ws_up = 0;
	c->txn = c->rxn = c->fragn = 0;
	c->frag_op = 0;
	c->skip = 0;
	free(c->rx);
	c->rx = NULL;
	c->rxcap = 0;
	free(c->frag);
	c->frag = NULL;
	c->fragcap = 0;
	snprintf(c->error, sizeof c->error, "%s", why ? why : "");
}

static int ws_tx_append(struct worker_ws *c, const void *data, size_t len) {
	if (!c || c->fd < 0 || c->txn + len > sizeof c->tx) return -1;
	memcpy(c->tx + c->txn, data, len);
	c->txn += len;
	return 0;
}

static int ws_send_frame(struct worker_ws *c, unsigned char opcode, const void *payload, size_t len) {
	if (!c || !c->ws_up || c->fd < 0) return -1;
	unsigned char hdr[14];
	size_t hn = 0;
	hdr[hn++] = (unsigned char)(0x80 | (opcode & 0x0f));
	if (len < 126) {
		hdr[hn++] = (unsigned char)(0x80 | len);
	} else if (len < 65536) {
		hdr[hn++] = 0x80 | 126;
		hdr[hn++] = (unsigned char)(len >> 8);
		hdr[hn++] = (unsigned char)(len & 0xff);
	} else {
		return -1;
	}
	unsigned char mask[4];
	w_prng_bytes(c->ctx ? worker_prng(c->ctx) : NULL, mask, sizeof mask);
	memcpy(hdr + hn, mask, 4);
	hn += 4;
	if (c->txn + hn + len > sizeof c->tx) return -1;
	memcpy(c->tx + c->txn, hdr, hn);
	const unsigned char *src = payload;
	unsigned char *dst = c->tx + c->txn + hn;
	for (size_t i = 0; i < len; i++) dst[i] = src[i] ^ mask[i & 3];
	c->txn += hn + len;
	ws_sync_watch(c);
	return 0;
}

int worker_ws_send_text(struct worker_ws *c, const char *text, size_t len) {
	return ws_send_frame(c, 0x1, text, len);
}

int worker_ws_send_ping(struct worker_ws *c, const void *payload, size_t len) {
	return ws_send_frame(c, 0x9, payload, len);
}

int worker_ws_open(struct worker_ws *c, struct worker_ctx *ctx,
                   const char *host, int port, const char *path, int use_tls,
                   worker_ws_up_cb on_up, worker_ws_text_cb on_text,
                   worker_ws_close_cb on_close, void *owner) {
	worker_ws_close(c, "");
	c->ctx = ctx;
	c->on_up = on_up;
	c->on_text = on_text;
	c->on_close = on_close;
	c->owner = owner;

	struct sockaddr_in sa;
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((uint16_t)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) {
		worker_ws_close(c, "invalid IPv4 address");
		return -1;
	}
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) {
		worker_ws_close(c, "socket failed");
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		char why[96];
		snprintf(why, sizeof why, "connect: %s", strerror(errno));
		close(fd);
		worker_ws_close(c, why);
		return -1;
	}
	c->rx = malloc(WORKER_WS_RX_INIT);
	if (!c->rx) {
		close(fd);
		worker_ws_close(c, "out of memory");
		return -1;
	}
	c->rxcap = WORKER_WS_RX_INIT;
	c->rxn = 0;
	c->skip = 0;
	c->fd = fd;
	c->use_tls = use_tls;
	c->connecting = 1;
	c->transport_up = 0;
	c->ws_up = 0;
	c->started = c->last_rx = c->last_ping = w_now_ms();

	unsigned char nonce[16];
	char key_b64[32], concat[80];
	unsigned char sha1[20];
	if (ctx) {
		w_prng_bytes(worker_prng(ctx), nonce, sizeof nonce);
	} else {
		struct w_prng tmp;
		w_prng_init(&tmp);
		w_prng_bytes(&tmp, nonce, sizeof nonce);
	}
	w_b64_encode(key_b64, nonce, sizeof nonce);
	snprintf(concat, sizeof concat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key_b64);
	br_sha1_context s1;
	br_sha1_init(&s1);
	br_sha1_update(&s1, concat, strlen(concat));
	br_sha1_out(&s1, sha1);
	w_b64_encode(c->expected_accept, sha1, sizeof sha1);

	char req[512];
	int rlen = snprintf(req, sizeof req,
	                    "GET %s HTTP/1.1\r\n"
	                    "Host: %s:%d\r\n"
	                    "Upgrade: websocket\r\n"
	                    "Connection: Upgrade\r\n"
	                    "Sec-WebSocket-Key: %s\r\n"
	                    "Sec-WebSocket-Version: 13\r\n\r\n",
	                    path && path[0] ? path : "/", host, port, key_b64);
	if (rlen <= 0 || (size_t)rlen >= sizeof req || ws_tx_append(c, req, (size_t)rlen) < 0) {
		worker_ws_close(c, "upgrade request too large");
		return -1;
	}

	if (use_tls) {
		if (worker_tls_init(&c->tls, WORKER_TLS_SELF_SIGNED, NULL,
		                    ctx ? worker_prng(ctx) : NULL, NULL) < 0) {
			worker_ws_close(c, "TLS reset failed");
			return -1;
		}
	}
	ws_sync_watch(c);
	return 0;
}

static int ws_rx_ensure(struct worker_ws *c, size_t extra) {
	if (c->rxn + extra <= c->rxcap) return 0;
	size_t ncap = c->rxcap ? c->rxcap * 2 : WORKER_WS_RX_INIT;
	while (ncap < c->rxn + extra) ncap *= 2;
	if (ncap > WORKER_WS_RX_BUF_MAX) return -1;
	unsigned char *nb = realloc(c->rx, ncap);
	if (!nb) return -1;
	c->rx = nb;
	c->rxcap = ncap;
	return 0;
}

static int ws_process_rx(struct worker_ws *c) {
	if (!c->ws_up) {
		unsigned char *he = NULL;
		for (size_t i = 0; i + 4 <= c->rxn; i++) {
			if (c->rx[i] == '\r' && c->rx[i + 1] == '\n' &&
			    c->rx[i + 2] == '\r' && c->rx[i + 3] == '\n') {
				he = c->rx + i;
				break;
			}
		}
		if (!he) {
			if (c->rxn > 4096) {
				worker_ws_close(c, "oversized WebSocket upgrade response");
				return -1;
			}
			return 0;
		}
		size_t hlen = (size_t)(he - c->rx);
		char *hdrs = malloc(hlen + 1);
		if (!hdrs) {
			worker_ws_close(c, "out of memory");
			return -1;
		}
		memcpy(hdrs, c->rx, hlen);
		hdrs[hlen] = 0;
		int status_ok = (strncmp(hdrs, "HTTP/1.", 7) == 0 && strstr(hdrs, " 101 ") != NULL);
		int accept_ok = 0;
		char *acc = strcasestr(hdrs, "\r\nSec-WebSocket-Accept:");
		if (acc) {
			acc += 23;
			while (*acc == ' ' || *acc == '\t') acc++;
			char *eol = strstr(acc, "\r\n");
			size_t alen = eol ? (size_t)(eol - acc) : strlen(acc);
			while (alen && (acc[alen - 1] == ' ' || acc[alen - 1] == '\t')) alen--;
			if (alen == strlen(c->expected_accept) && !memcmp(acc, c->expected_accept, alen))
				accept_ok = 1;
		}
		free(hdrs);
		if (!status_ok || !accept_ok) {
			worker_ws_close(c, status_ok ? "WebSocket accept mismatch" : "WebSocket upgrade refused");
			return -1;
		}
		size_t used = hlen + 4;
		memmove(c->rx, c->rx + used, c->rxn - used);
		c->rxn -= used;
		c->ws_up = 1;
		c->last_ping = w_now_ms();
		if (c->on_up) {
			c->on_up(c->owner);
			if (c->fd < 0) return -1;
		}
	}

	for (;;) {
		if (c->skip) {
			size_t drop = (uint64_t)c->rxn < c->skip ? c->rxn : (size_t)c->skip;
			memmove(c->rx, c->rx + drop, c->rxn - drop);
			c->rxn -= drop;
			c->skip -= drop;
			if (c->skip) return 0;
		}
		if (c->rxn < 2) return 0;
		unsigned char b0 = c->rx[0], b1 = c->rx[1];
		int fin = (b0 & 0x80) != 0;
		int opcode = b0 & 0x0f;
		int masked = (b1 & 0x80) != 0;
		uint64_t plen = b1 & 0x7f;
		size_t hlen = 2;
		if (plen == 126) {
			if (c->rxn < 4) return 0;
			plen = ((uint64_t)c->rx[2] << 8) | c->rx[3];
			hlen = 4;
		} else if (plen == 127) {
			if (c->rxn < 10) return 0;
			plen = 0;
			for (int i = 0; i < 8; i++) plen = (plen << 8) | c->rx[2 + i];
			hlen = 10;
		}
		if (masked) hlen += 4;
		if (plen > WORKER_WS_RX_MAX) {
			if (worker_verbose())
				fprintf(stderr, "worker_ws: dropped an oversized WebSocket frame (%llu bytes, opcode %d)\n",
				        (unsigned long long)plen, opcode);
			if (opcode == 0x0 || (opcode == 0x1 && !fin)) { c->fragn = 0; c->frag_op = 0; }
			c->skip = (uint64_t)hlen + plen;
			continue;
		}
		if (c->rxn < hlen + (size_t)plen) return 0;

		unsigned char *payload = malloc((size_t)plen + 1);
		if (!payload) {
			worker_ws_close(c, "out of memory");
			return -1;
		}
		if (plen) memcpy(payload, c->rx + hlen, (size_t)plen);
		if (masked) {
			const unsigned char *mk = c->rx + hlen - 4;
			for (size_t i = 0; i < (size_t)plen; i++) payload[i] ^= mk[i & 3];
		}
		payload[plen] = 0;
		size_t total = hlen + (size_t)plen;
		memmove(c->rx, c->rx + total, c->rxn - total);
		c->rxn -= total;

		if (opcode == 0x8) {
			free(payload);
			worker_ws_close(c, "closed by the TV");
			return -1;
		} else if (opcode == 0x9) {
			ws_send_frame(c, 0xA, payload, (size_t)plen);
			free(payload);
		} else if (opcode == 0xA) {
			free(payload);
		} else if (opcode == 0x1 || opcode == 0x0) {
			if (opcode == 0x1 && fin && c->fragn == 0) {
				if (c->on_text) c->on_text(c->owner, (const char *)payload, (size_t)plen);
				free(payload);
				if (c->fd < 0) return -1;
			} else {
				if (opcode == 0x1) { c->fragn = 0; c->frag_op = 0x1; }
				if (c->frag_op == 0x1) {
					if (c->fragn + (size_t)plen + 1 > WORKER_WS_RX_MAX) {
						if (worker_verbose())
							fprintf(stderr, "worker_ws: dropped an oversized fragmented WebSocket message\n");
						free(payload);
						c->fragn = 0;
						c->frag_op = 0;
						continue;
					}
					if (c->fragn + (size_t)plen + 1 > c->fragcap) {
						size_t nc = c->fragcap ? c->fragcap * 2 : 16384;
						while (nc < c->fragn + (size_t)plen + 1) nc *= 2;
						unsigned char *nf = realloc(c->frag, nc);
						if (!nf) {
							free(payload);
							worker_ws_close(c, "out of memory");
							return -1;
						}
						c->frag = nf;
						c->fragcap = nc;
					}
					if (plen) memcpy(c->frag + c->fragn, payload, (size_t)plen);
					c->fragn += (size_t)plen;
					c->frag[c->fragn] = 0;
					free(payload);
					if (fin) {
						char *msg = malloc(c->fragn + 1);
						size_t mlen = c->fragn;
						c->fragn = 0;
						c->frag_op = 0;
						if (msg) {
							memcpy(msg, c->frag, mlen + 1);
							if (c->on_text) c->on_text(c->owner, msg, mlen);
							free(msg);
							if (c->fd < 0) return -1;
						}
					}
				} else {
					free(payload);
				}
			}
		} else {
			free(payload);
		}
	}
}

static int ws_pump(struct worker_ws *c) {
	if (!c || c->fd < 0) return -1;
	if (c->connecting) {
		int err = 0;
		socklen_t el = sizeof err;
		struct pollfd p = { .fd = c->fd, .events = POLLOUT };
		if (poll(&p, 1, 0) != 1) return 0;
		getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &el);
		if (err) {
			char why[96];
			snprintf(why, sizeof why, "connect: %s", strerror(err));
			worker_ws_close(c, why);
			return -1;
		}
		c->connecting = 0;
		if (!c->use_tls) c->transport_up = 1;
	}

	if (!c->use_tls) {
		for (int guard = 0; guard < 64; guard++) {
			int did = 0;
			if (c->txn) {
				ssize_t w = send(c->fd, c->tx, c->txn, MSG_NOSIGNAL);
				if (w > 0) {
					memmove(c->tx, c->tx + w, c->txn - (size_t)w);
					c->txn -= (size_t)w;
					did = 1;
				} else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
					worker_ws_close(c, "send failed");
					return -1;
				}
			}
			unsigned char tmp[4096];
			ssize_t r = recv(c->fd, tmp, sizeof tmp, 0);
			if (r > 0) {
				if (ws_rx_ensure(c, (size_t)r) < 0) {
					worker_ws_close(c, "receive buffer overflow");
					return -1;
				}
				memcpy(c->rx + c->rxn, tmp, (size_t)r);
				c->rxn += (size_t)r;
				c->last_rx = w_now_ms();
				if (ws_process_rx(c) < 0) return -1;
				did = 1;
			} else if (r == 0) {
				worker_ws_close(c, "closed by the TV");
				return -1;
			} else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
				worker_ws_close(c, "receive failed");
				return -1;
			}
			if (!did) break;
		}
		return 0;
	}

	br_ssl_engine_context *eng = &c->tls.cc.eng;
	for (int guard = 0; guard < 256; guard++) {
		unsigned st = br_ssl_engine_current_state(eng);
		if (st & BR_SSL_CLOSED) {
			int e = br_ssl_engine_last_error(eng);
			char why[96];
			snprintf(why, sizeof why, e ? "TLS error %d" : "closed by the TV", e);
			worker_ws_close(c, why);
			return -1;
		}
		if (!c->transport_up && (st & BR_SSL_SENDAPP)) c->transport_up = 1;
		if (st & BR_SSL_SENDREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendrec_buf(eng, &len);
			ssize_t w = send(c->fd, buf, len, MSG_NOSIGNAL);
			if (w > 0) { br_ssl_engine_sendrec_ack(eng, (size_t)w); continue; }
			if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
			worker_ws_close(c, "send failed");
			return -1;
		}
		if (st & BR_SSL_RECVAPP) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvapp_buf(eng, &len);
			if (ws_rx_ensure(c, len) < 0) {
				worker_ws_close(c, "receive buffer overflow");
				return -1;
			}
			memcpy(c->rx + c->rxn, buf, len);
			c->rxn += len;
			br_ssl_engine_recvapp_ack(eng, len);
			c->last_rx = w_now_ms();
			if (ws_process_rx(c) < 0) return -1;
			continue;
		}
		if (c->transport_up && (st & BR_SSL_SENDAPP) && c->txn) {
			size_t len;
			unsigned char *buf = br_ssl_engine_sendapp_buf(eng, &len);
			if (len > c->txn) len = c->txn;
			memcpy(buf, c->tx, len);
			memmove(c->tx, c->tx + len, c->txn - len);
			c->txn -= len;
			br_ssl_engine_sendapp_ack(eng, len);
			br_ssl_engine_flush(eng, 0);
			continue;
		}
		if (st & BR_SSL_RECVREC) {
			size_t len;
			unsigned char *buf = br_ssl_engine_recvrec_buf(eng, &len);
			ssize_t r = recv(c->fd, buf, len, 0);
			if (r > 0) { br_ssl_engine_recvrec_ack(eng, (size_t)r); c->last_rx = w_now_ms(); continue; }
			if (r == 0) { worker_ws_close(c, "closed by the TV"); return -1; }
			if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
			worker_ws_close(c, "receive failed");
			return -1;
		}
		return 0;
	}
	return 0;
}
