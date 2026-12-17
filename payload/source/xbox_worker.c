/*
 * xbox_worker — Xbox One / Xbox Series wake and status for Melodious, as a device-plugin
 * worker (docs/PLUGINS.md, package com.melodious.xbox).
 *
 * Copyright (c) 2026 Josh Lukens. MIT License (see LICENSE, section 2 terms; this file is
 * contributed under the MIT License).
 *
 * This is deliberately a small plugin. On the home network, over UDP port 5050, it can:
 *
 *   - discover a console that is awake (DiscoveryRequest 0xDD00 / DiscoveryResponse
 *     0xDD01), learning its name and its Xbox Live ID, which is the CN of the
 *     SmartGlass certificate carried in the response;
 *   - turn a console in Instant-On / Sleep standby on (PowerOnRequest 0xDD02 carrying
 *     that Live ID, sent to broadcast, multicast and the console's address, several
 *     times, as the SmartGlass reference clients do);
 *   - tell awake from asleep: an awake console answers discovery, a sleeping one
 *     does not, so activities need not send Power On to a console that is already on.
 *
 * Everything else stays on IR, which every Xbox model still accepts (Series consoles
 * keep a hidden IR receiver in the bind button). Turning an Xbox Series off over the
 * network only works through Xbox Live, so this worker never tries: Power Off is
 * reported as unavailable, plainly. The encrypted SmartGlass channel (input, media
 * keys, launch) is out of scope, and no Microsoft or Xbox Live service is ever
 * contacted. Packet formats follow the public SmartGlass documentation and the
 * reference project named in docs/XBOX.md; all code here is new.
 *
 * Worker contract: the same v1.1 IPC on fd 3 as the other first-party workers,
 * with the consoles (id, address, Live ID, name) kept in one vault record
 * (consoles.tsv). The console must have its power mode set to "Sleep" (called
 * "Instant-on" on older consoles) to accept network power-on.
 *
 * Test hooks (the supervisor passes no arguments): --udp-port N -v.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0.0"
#define MAX_CONSOLES 8
#define CONSOLE_ID_PREFIX "xbox"
#define CONSOLE_ID_MAX 24
#define UDP_PORT 5050
#define SG_DISCOVERY_REQ 0xDD00
#define SG_DISCOVERY_RESP 0xDD01
#define SG_POWERON_REQ 0xDD02
#define SG_CLIENT_ANDROID 0x08	/* the reference discovery client's type */

static int opt_udp_port = UDP_PORT;
static int opt_verbose = 0;

static void logmsg(const char *fmt, ...) {
	if (!opt_verbose) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("xbox_worker: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define DBG(...) logmsg(__VA_ARGS__)

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void secure_zero(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--) *v++ = 0;
}

static void hex_encode(char *out, const unsigned char *in, size_t len) {
	static const char hx[] = "0123456789abcdef";
	for (size_t i = 0; i < len; i++) { out[2 * i] = hx[in[i] >> 4]; out[2 * i + 1] = hx[in[i] & 15]; }
	out[2 * len] = 0;
}

static int valid_ipv4(const char *s) {
	struct in_addr a;
	return inet_pton(AF_INET, s, &a) == 1;
}

static unsigned be16(const unsigned char *p) {
	return ((unsigned)p[0] << 8) | p[1];
}

static void put_be16(unsigned char *p, unsigned v) {
	p[0] = (unsigned char)(v >> 8);
	p[1] = (unsigned char)v;
}

/* ================================================================== base64 */

static size_t b64_encode(char *out, const unsigned char *in, size_t len) {
	static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		unsigned v = (unsigned)in[i] << 16;
		if (i + 1 < len) v |= (unsigned)in[i + 1] << 8;
		if (i + 2 < len) v |= in[i + 2];
		out[o++] = b64[v >> 18];
		out[o++] = b64[(v >> 12) & 63];
		out[o++] = i + 1 < len ? b64[(v >> 6) & 63] : '=';
		out[o++] = i + 2 < len ? b64[v & 63] : '=';
	}
	out[o] = 0;
	return o;
}

static int b64_val(int c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+' ) return 62;
	if (c == '/') return 63;
	return -1;
}

static int b64_decode(const char *in, size_t len, unsigned char *out, size_t cap, size_t *outlen) {
	size_t o = 0;
	unsigned acc = 0;
	int bits = 0;
	for (size_t i = 0; i < len; i++) {
		if (in[i] == '=') break;
		int v = b64_val((unsigned char)in[i]);
		if (v < 0) return -1;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (o >= cap) return -1;
			out[o++] = (unsigned char)((acc >> bits) & 0xff);
		}
	}
	*outlen = o;
	return 0;
}

/* ================================================================== lightweight JSON scanner */

static const char *j_skip_ws(const char *p, const char *end) {
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
	return p;
}

static const char *j_skip_str(const char *p, const char *end) {
	if (p >= end || *p != '"') return p;
	p++;
	while (p < end) {
		if (*p == '\\' && p + 1 < end) { p += 2; continue; }
		if (*p == '"') return p + 1;
		p++;
	}
	return end;
}

static const char *j_skip_val(const char *p, const char *end) {
	p = j_skip_ws(p, end);
	if (p >= end) return end;
	if (*p == '"') return j_skip_str(p, end);
	if (*p == '{' || *p == '[') {
		int depth = 0;
		while (p < end) {
			if (*p == '"') { p = j_skip_str(p, end); continue; }
			if (*p == '{' || *p == '[') depth++;
			else if (*p == '}' || *p == ']') { if (--depth <= 0) return p + 1; }
			p++;
		}
		return end;
	}
	while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		p++;
	return p;
}

static int hex_nibble(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
	p = j_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	size_t o = 0;
	while (p < end && *p != '"') {
		char ch = *p++;
		if (ch == '\\' && p < end) {
			char esc = *p++;
			switch (esc) {
			case '"': ch = '"'; break;
			case '\\': ch = '\\'; break;
			case '/': ch = '/'; break;
			case 'n': ch = '\n'; break;
			case 'r': ch = '\r'; break;
			case 't': ch = '\t'; break;
			case 'u':
				if (p + 4 <= end) {
					unsigned v = 0;
					int ok = 1;
					for (int i = 0; i < 4; i++) {
						int h = hex_nibble((unsigned char)p[i]);
						if (h < 0) ok = 0;
						else v = (v << 4) | (unsigned)h;
					}
					p += 4;
					ch = (ok && v >= 0x20 && v < 0x7f) ? (char)v : ' ';
				} else ch = ' ';
				break;
			default: ch = esc; break;
			}
		}
		if (o + 1 < cap) out[o++] = ch;
	}
	if (cap) out[o] = 0;
	return (p < end && *p == '"') ? 0 : -1;
}

static const char *j_obj_find(const char *obj, const char *end, const char *key, const char **val_end_out) {
	const char *p = j_skip_ws(obj, end);
	if (p >= end || *p != '{') return NULL;
	p++;
	while (p < end) {
		p = j_skip_ws(p, end);
		if (p >= end || *p == '}') return NULL;
		if (*p == ',') { p++; continue; }
		if (*p != '"') return NULL;
		char kbuf[64];
		if (j_decode_str(p, end, kbuf, sizeof kbuf) < 0) return NULL;
		p = j_skip_str(p, end);
		p = j_skip_ws(p, end);
		if (p >= end || *p != ':') return NULL;
		p = j_skip_ws(p + 1, end);
		const char *ve = j_skip_val(p, end);
		if (!strcmp(kbuf, key)) {
			if (val_end_out) *val_end_out = ve;
			return p;
		}
		p = ve;
	}
	return NULL;
}

static int j_obj_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v) return -1;
	return j_decode_str(v, ve, out, cap);
}

static int j_obj_bool(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v) return -1;
	if (ve - v == 4 && !memcmp(v, "true", 4)) { *out = 1; return 0; }
	if (ve - v == 5 && !memcmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}

static int j_obj_int(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = j_obj_find(obj, end, key, &ve);
	if (!v || v >= ve) return -1;
	char buf[32];
	size_t n = (size_t)(ve - v);
	if (n >= sizeof buf) return -1;
	memcpy(buf, v, n);
	buf[n] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e != 0) return -1;
	*out = (int)val;
	return 0;
}

/* ================================================================== JSON output + hub IPC */

struct sbuf { char *b; size_t n, cap; int over; };

static void sb_init(struct sbuf *s, size_t cap) {
	s->b = malloc(cap);
	s->n = 0;
	s->over = 0;
	s->cap = s->b ? cap : 0;
	if (s->b) s->b[0] = 0;
}

static void sb_free(struct sbuf *s) { free(s->b); s->b = NULL; s->n = s->cap = 0; }

static void sb(struct sbuf *s, const char *fmt, ...) {
	if (!s->b || s->over) return;
	va_list ap;
	va_start(ap, fmt);
	int w = vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap);
	va_end(ap);
	if (w < 0 || (size_t)w >= s->cap - s->n) { s->over = 1; return; }
	s->n += (size_t)w;
}

static void sb_str(struct sbuf *s, const char *v) {
	sb(s, "\"");
	for (; *v; v++) {
		if (*v == '"' || *v == '\\') sb(s, "\\%c", *v);
		else if ((unsigned char)*v < 0x20) sb(s, "%c", *v);
		else sb(s, "%c", *v);
	}
	sb(s, "\"");
}

#define IPC_FD 3
#define FRAME_MAX 32768
#define OUT_CAP (96 * 1024)
#define CALL_SLOTS 16
#define VWRITE_SLOTS 16
#define EVENT_MIN_MS 250
#define EVENT_BEAT_MS 10000
#define SAVE_WAIT_MS 3500

static unsigned char in_buf[4 + FRAME_MAX];
static size_t in_n;
static unsigned char out_buf[OUT_CAP];
static size_t out_n, out_off;
static int ipc_alive = 1;
static int stopping;
static int minor_ver = -1;
static int ready_sent;

static void be32(unsigned char *p, uint32_t v) {
	p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
	p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v;
}

static int ipc_queue(const char *json, size_t len) {
	if (!ipc_alive || len == 0 || len >= FRAME_MAX) return -1;
	size_t pending = out_n - out_off;
	if (pending + 4 + len > OUT_CAP) return -1;
	if (out_n + 4 + len > OUT_CAP) {
		memmove(out_buf, out_buf + out_off, pending);
		out_n = pending;
		out_off = 0;
	}
	be32(out_buf + out_n, (uint32_t)len);
	memcpy(out_buf + out_n + 4, json, len);
	out_n += 4 + len;
	return 0;
}

static void ipc_flush(void) {
	while (ipc_alive && out_off < out_n) {
		ssize_t w = send(IPC_FD, out_buf + out_off, out_n - out_off, MSG_NOSIGNAL);
		if (w > 0) { out_off += (size_t)w; continue; }
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		ipc_alive = 0;
		break;
	}
	if (out_off == out_n) out_off = out_n = 0;
}

static void reply_result(const char *id_raw, const char *result_obj) {
	char *buf = malloc(strlen(result_obj) + 64);
	if (!buf) return;
	int n = snprintf(buf, strlen(result_obj) + 64, "{\"id\":%s,\"result\":%s}", id_raw, result_obj);
	if (n > 0) ipc_queue(buf, (size_t)n);
	free(buf);
}

static void reply_error(const char *id_raw, const char *code, const char *message) {
	char buf[640];
	struct sbuf s = { buf, 0, sizeof buf, 0 };
	sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
	sb_str(&s, message ? message : "");
	sb(&s, "}}");
	if (!s.over) ipc_queue(buf, s.n);
}

/* ================================================================== brokered vault calls */

enum { K_NONE, K_VAULT_GET, K_VAULT_SET, K_VAULT_DELETE };
struct call {
	unsigned long id;
	int kind;
	unsigned gen;
	char key[80];
	long long sent;
};
static struct call calls[CALL_SLOTS];
static unsigned long next_call_id = 1000000UL;
static int vault_loaded;

static struct call *call_start_sized(int kind, const char *method, const char *params);

static struct call *call_start(int kind, const char *method, const char *params) {
	return call_start_sized(kind, method, params);
}

struct call *call_start_sized(int kind, const char *method, const char *params) {
	if (minor_ver < 1) return NULL;
	struct call *c = NULL;
	for (int i = 0; i < CALL_SLOTS && !c; i++) if (calls[i].kind == K_NONE) c = &calls[i];
	if (!c) return NULL;
	size_t cap = strlen(params) + 96;
	char *buf = malloc(cap);
	if (!buf) return NULL;
	unsigned long id = next_call_id++;
	int n = snprintf(buf, cap, "{\"id\":%lu,\"method\":\"%s\",\"params\":%s}", id, method, params);
	int rc = (n > 0 && (size_t)n < cap) ? ipc_queue(buf, (size_t)n) : -1;
	free(buf);
	if (rc < 0) return NULL;
	memset(c, 0, sizeof *c);
	c->id = id;
	c->kind = kind;
	c->sent = now_ms();
	return c;
}

/* ---- vault writes: one at a time, in order --- */

struct vwrite {
	int used;
	char key[80];
	unsigned char *data;
	size_t len;
	int del;
	unsigned seq;
};
static struct vwrite vwrites[VWRITE_SLOTS];
static unsigned write_seq, acked_seq;
static int write_inflight, write_tries;
static long long write_retry_at;

/* the one waiter (settings/unpair/pair save) */
static struct {
	int used;
	char id_raw[24];
	unsigned seq;
	long long deadline;
	int kind;	/* 1 settings, 2 unpair, 3 pair-save */
	char console_id[CONSOLE_ID_MAX];
} waiter;

static void waiter_finish(int ok);

static unsigned vault_write(const char *key, const void *data, size_t len) {
	write_seq++;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (vwrites[i].used) continue;
		vwrites[i].used = 1;
		snprintf(vwrites[i].key, sizeof vwrites[i].key, "%s", key);
		vwrites[i].data = malloc(len ? len : 1);
		if (vwrites[i].data) memcpy(vwrites[i].data, data, len);
		vwrites[i].len = len;
		vwrites[i].del = 0;
		vwrites[i].seq = write_seq;
		return write_seq;
	}
	return write_seq;
}

static unsigned vault_delete(const char *key) {
	write_seq++;
	for (int i = 0; i < VWRITE_SLOTS; i++) {
		if (vwrites[i].used) continue;
		vwrites[i].used = 1;
		snprintf(vwrites[i].key, sizeof vwrites[i].key, "%s", key);
		vwrites[i].data = NULL;
		vwrites[i].len = 0;
		vwrites[i].del = 1;
		vwrites[i].seq = write_seq;
		return write_seq;
	}
	return write_seq;
}

static void kick_write(void) {
	if (write_inflight || minor_ver < 1 || now_ms() < write_retry_at) return;
	struct vwrite *w = NULL;
	for (int i = 0; i < VWRITE_SLOTS && !w; i++)
		if (vwrites[i].used && (!w || vwrites[i].seq < w->seq)) w = &vwrites[i];
	if (!w) return;
	if (w->del) {
		char params[160];
		snprintf(params, sizeof params, "{\"key\":\"%s\"}", w->key);
		struct call *c = call_start(K_VAULT_DELETE, "vault.delete", params);
		if (!c) { write_retry_at = now_ms() + 500; return; }
		snprintf(c->key, sizeof c->key, "%s", w->key);
		c->gen = w->seq;
		write_inflight = 1;
		return;
	}
	size_t b64cap = (w->len + 2) / 3 * 4 + 4;
	size_t pcap = b64cap + 128;
	char *b64 = malloc(b64cap), *params = malloc(pcap);
	if (!b64 || !params) { free(b64); free(params); write_retry_at = now_ms() + 500; return; }
	b64_encode(b64, w->data, w->len);
	snprintf(params, pcap, "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", w->key, b64);
	struct call *c = call_start(K_VAULT_SET, "vault.set", params);
	free(b64);
	free(params);
	if (!c) { write_retry_at = now_ms() + 500; return; }
	snprintf(c->key, sizeof c->key, "%s", w->key);
	c->gen = w->seq;
	write_inflight = 1;
}

/* ================================================================== consoles */

struct console {
	int used;
	char id[CONSOLE_ID_MAX], host[16], liveid[33], name[65];
	unsigned long sends;	/* power-on packets sent */
	char error[128];
	int on, power_known;	/* last discovery answer: awake or not */
	long long last_ok, last_poll, last_event;
	int dirty;
	int po_active, po_round;	/* a power-on packet set is being sent */
	long long po_next;
	char last_snap[640];
};

static struct console consoles[MAX_CONSOLES];

static struct console *console_by_id(const char *id) {
	for (int i = 0; i < MAX_CONSOLES; i++)
		if (consoles[i].used && !strcmp(consoles[i].id, id)) return &consoles[i];
	return NULL;
}

static struct console *console_by_host(const char *host) {
	for (int i = 0; i < MAX_CONSOLES; i++)
		if (consoles[i].used && !strcmp(consoles[i].host, host)) return &consoles[i];
	return NULL;
}

static struct console *console_by_liveid(const char *liveid) {
	if (!liveid[0]) return NULL;
	for (int i = 0; i < MAX_CONSOLES; i++)
		if (consoles[i].used && consoles[i].liveid[0] && !strcasecmp(consoles[i].liveid, liveid)) return &consoles[i];
	return NULL;
}

static int console_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_CONSOLES; i++) n += consoles[i].used;
	return n;
}

static void sanitize(char *s) {
	for (; *s; s++)
		if (*s == '\t' || *s == '\n' || *s == '\r' || *s == '"' || *s == '\\' || (unsigned char)*s < 0x20) *s = ' ';
}

static int consoles_serialize(char *buf, size_t cap) {
	size_t n = 0;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (!t->used) continue;
		int w = snprintf(buf + n, cap - n, "%s\t%s\t%s\t%s\n", t->id, t->host, t->liveid, t->name);
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	return (int)n;
}

static unsigned vault_save_consoles(void) {
	char buf[MAX_CONSOLES * 192];
	int n = consoles_serialize(buf, sizeof buf);
	return vault_write("consoles.tsv", buf, (size_t)(n > 0 ? n : 0));
}

static void consoles_parse(char *text) {
	char *save = NULL;
	for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *f[4] = {0};
		int nf = 0;
		char *s2 = NULL;
		for (char *tok = strtok_r(line, "\t", &s2); tok && nf < 4; tok = strtok_r(NULL, "\t", &s2)) f[nf++] = tok;
		if (nf < 3) continue;
		struct console *t = NULL;
		for (int i = 0; i < MAX_CONSOLES && !t; i++) if (!consoles[i].used) t = &consoles[i];
		if (!t) break;
		memset(t, 0, sizeof *t);
		snprintf(t->id, sizeof t->id, "%s", f[0]);
		snprintf(t->host, sizeof t->host, "%s", f[1]);
		snprintf(t->liveid, sizeof t->liveid, "%s", f[2]);
		if (nf > 3) snprintf(t->name, sizeof t->name, "%s", f[3]);
		if (!t->name[0]) snprintf(t->name, sizeof t->name, "Xbox");
		t->used = 1;
		t->dirty = 1;
		logmsg("console %s (%s) at %s", t->id, t->name, t->host);
	}
}

static uint32_t fnv1a(const char *s) {
	uint32_t h = 2166136261u;
	for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
	return h;
}

/* The hub-facing id is derived from the Live ID, so removing and re-adding the
 * same console lands on the same id. */
static void console_id_for(const char *liveid, const char *host, char *out, size_t cap) {
	unsigned char sum[4];
	uint32_t h = fnv1a(liveid);
	be32(sum, h);
	for (int tries = 0; ; tries++) {
		char cand[CONSOLE_ID_MAX];
		snprintf(cand, sizeof cand, "%s%08x", CONSOLE_ID_PREFIX, h);
		struct console *t = console_by_id(cand);
		if (!t || !strcasecmp(t->liveid, liveid)) { snprintf(out, cap, "%s", cand); return; }
		char material[160];
		snprintf(material, sizeof material, "%s|%s|%d", liveid, host, tries + 1);
		h = fnv1a(material);
	}
}

static int console_reachable(const struct console *t) {
	return t->used && t->last_ok && now_ms() - t->last_ok < 30000;
}

static const char *power_of(const struct console *t) {
	if (console_reachable(t)) return t->on ? "on" : "standby";
	/* No answer: the console is asleep (or off, or gone). Like the other
	 * workers, an untouched console is unknown rather than guessed. */
	return t->power_known ? "standby" : "unknown";
}

/* ---- vault load ---- */

static const char *load_keys[1] = { "consoles.tsv" };
static int load_i, load_inflight;
static long long load_retry_at;

static void load_next(void) {
	if (load_inflight || minor_ver < 1 || load_i >= 1) return;
	if (now_ms() < load_retry_at) return;
	char params[160];
	snprintf(params, sizeof params, "{\"key\":\"%s\",\"encoding\":\"base64\"}", load_keys[load_i]);
	struct call *c = call_start(K_VAULT_GET, "vault.get", params);
	if (!c) { load_retry_at = now_ms() + 500; return; }
	snprintf(c->key, sizeof c->key, "%s", load_keys[load_i]);
	load_inflight = 1;
}

static void load_record(const char *key, unsigned char *data, size_t len) {
	(void)len;
	if (!strcmp(key, "consoles.tsv")) { consoles_parse((char *)data); free(data); return; }
	free(data);
}

static void write_done(unsigned seq, int ok);

static void handle_call_reply(struct call *c, const char *msg, size_t len) {
	const char *end = msg + len;
	const char *rend = NULL, *res = j_obj_find(msg, end, "result", &rend);
	int is_err = (res == NULL);
	int kind = c->kind;
	unsigned gen = c->gen;
	char key[80];
	snprintf(key, sizeof key, "%s", c->key);
	memset(c, 0, sizeof *c);

	if (kind == K_VAULT_GET) {
		load_inflight = 0;
		if (is_err) { load_retry_at = now_ms() + 2000; return; }
		int found = 0;
		j_obj_bool(res, rend, "found", &found);
		if (found) {
			const char *dv = NULL, *de = NULL;
			dv = j_obj_find(res, rend, "data", &de);
			if (dv && de > dv) {
				size_t blen = (size_t)(de - dv);
				char *b64 = malloc(blen + 1);
				if (b64 && j_decode_str(dv, de, b64, blen + 1) == 0) {
					size_t cap = blen / 4 * 3 + 8, got = 0;
					unsigned char *raw = malloc(cap + 1);
					if (raw && b64_decode(b64, strlen(b64), raw, cap, &got) == 0) {
						raw[got] = 0;
						load_record(key, raw, got);
						raw = NULL;
					}
					if (raw) free(raw);
				}
				if (b64) { secure_zero(b64, blen + 1); free(b64); }
			}
		}
		load_i++;
		if (load_i >= 1) vault_loaded = 1;
		return;
	}
	if (kind == K_VAULT_SET || kind == K_VAULT_DELETE) {
		write_inflight = 0;
		if (is_err) {
			if (++write_tries < 3) { write_retry_at = now_ms() + 2000; return; }
			write_tries = 0;
			write_done(gen, 0);
		} else {
			write_tries = 0;
			write_done(gen, 1);
		}
		return;
	}
}

static void calls_expire(long long now) {
	for (int i = 0; i < CALL_SLOTS; i++) {
		struct call *c = &calls[i];
		if (c->kind == K_NONE || now - c->sent < 4000) continue;
		int kind = c->kind;
		unsigned gen = c->gen;
		memset(c, 0, sizeof *c);
		if (kind == K_VAULT_GET) { load_inflight = 0; load_retry_at = now + 2000; }
		if (kind == K_VAULT_SET || kind == K_VAULT_DELETE) { write_inflight = 0; write_done(gen, 0); }
	}
	if (waiter.used && now >= waiter.deadline) waiter_finish(0);
}

static void write_done(unsigned seq, int ok) {
	for (int i = 0; i < VWRITE_SLOTS; i++)
		if (vwrites[i].used && vwrites[i].seq == seq) {
			free(vwrites[i].data);
			memset(&vwrites[i], 0, sizeof vwrites[i]);
		}
	if (ok) acked_seq = seq;
	if (waiter.used && seq >= waiter.seq) waiter_finish(ok);
}

/* ================================================================== SmartGlass UDP (port 5050)

 * Plaintext packets only: discovery and power-on. All multi-byte fields are
 * big-endian. A "SGString" is a uint16 length, the bytes, then a NUL. The
 * discovery response carries the console's certificate (uint16 length, DER);
 * the Live ID is the CN of its subject — the value the power-on packet needs.
 * (The issuer CN, "XBL Smart Glass Issuing CA", contains spaces and is longer
 * than a Live ID, so it never matches the hex check below.)
 */

static int udp_fd = -1;

struct disc_info {
	char host[16], name[65], liveid[33];
};

static int sg_string(const unsigned char *b, size_t len, size_t off, char *out, size_t cap, size_t *next) {
	if (cap == 0 || off + 2 > len) return -1;
	unsigned n = be16(b + off);
	off += 2;
	if (off + n + 1 > len) return -1;
	size_t c = n < cap - 1 ? n : cap - 1;
	memcpy(out, b + off, c);
	out[c] = 0;
	*next = off + n + 1;
	return 0;
}

static int cert_liveid(const unsigned char *cert, size_t len, char *out, size_t cap) {
	static const unsigned char oid_cn[] = { 0x06, 0x03, 0x55, 0x04, 0x03 };	/* OID 2.5.4.3 */
	for (size_t i = 0; i + sizeof oid_cn <= len; i++) {
		if (memcmp(cert + i, oid_cn, sizeof oid_cn)) continue;
		size_t p = i + sizeof oid_cn;
		if (p + 2 > len) continue;
		unsigned tag = cert[p++];
		if (tag != 0x0c && tag != 0x13 && tag != 0x16 && tag != 0x14) continue;	/* UTF8/Printable/IA5/T61 */
		unsigned slen = cert[p++];
		if (slen & 0x80) {
			if (slen != 0x81 || p >= len) continue;
			slen = cert[p++];
		}
		if (slen < 8 || slen > 32 || slen >= cap || p + slen > len) continue;
		int ok = 1;
		for (unsigned k = 0; k < slen; k++)
			if (!isxdigit(cert[p + k])) { ok = 0; break; }
		if (!ok) continue;
		memcpy(out, cert + p, slen);
		out[slen] = 0;
		return 0;
	}
	return -1;
}

static int parse_discovery(const unsigned char *b, size_t len, const char *src_ip, struct disc_info *di) {
	if (len < 6 || be16(b) != SG_DISCOVERY_RESP) { DBG("discovery reply: bad type/length (%zu bytes)", len); return -1; }
	size_t elen = len;
	unsigned uplen = be16(b + 2);
	if (uplen && 6u + uplen < elen) elen = 6u + uplen;
	if (elen < 12) { DBG("discovery reply: payload too short (%zu)", elen); return -1; }
	/* flags (4) + client type (2), then the name SGString. */
	size_t next = 0;
	memset(di, 0, sizeof *di);
	if (sg_string(b, elen, 12, di->name, sizeof di->name, &next) < 0) { DBG("discovery reply: bad name string"); return -1; }
	sanitize(di->name);
	/* UUID (16) + last error (4) + certificate length (2) + certificate. */
	if (next + 16 + 4 + 2 > elen) { DBG("discovery reply: truncated before certificate"); return -1; }
	size_t off = next + 16 + 4;
	unsigned clen = be16(b + off);
	off += 2;
	if (off > elen) { DBG("discovery reply: certificate overruns packet"); return -1; }
	if (clen > elen - off) clen = elen - off;
	if (cert_liveid(b + off, clen, di->liveid, sizeof di->liveid) < 0) { DBG("discovery reply: no Live ID in certificate (%u bytes)", clen); return -1; }
	snprintf(di->host, sizeof di->host, "%s", src_ip);
	if (!di->name[0]) snprintf(di->name, sizeof di->name, "Xbox");
	return 0;
}

static size_t build_discovery_req(unsigned char *out, size_t cap) {
	if (cap < 16) return 0;
	memset(out, 0, 16);
	put_be16(out, SG_DISCOVERY_REQ);
	put_be16(out + 2, 10);	/* unprotected payload: flags, client type, min/max version */
	put_be16(out + 4, 0);	/* version: discovery uses 0 */
	/* flags at 6..9 = 0 */
	put_be16(out + 10, SG_CLIENT_ANDROID);
	put_be16(out + 12, 0);	/* minimum version */
	put_be16(out + 14, 2);	/* maximum version */
	return 16;
}

static size_t build_poweron_req(unsigned char *out, size_t cap, const char *liveid) {
	size_t n = strlen(liveid);
	if (cap < 6 + 2 + n + 1) return 0;
	put_be16(out, SG_POWERON_REQ);
	put_be16(out + 2, (unsigned)(2 + n + 1));
	put_be16(out + 4, 0);	/* version, as the reference clients send */
	put_be16(out + 6, (unsigned)n);
	memcpy(out + 8, liveid, n);
	out[8 + n] = 0;
	return 9 + n;
}

static void udp_dest(const char *ip, struct sockaddr_in *addr) {
	memset(addr, 0, sizeof *addr);
	addr->sin_family = AF_INET;
	addr->sin_port = htons((uint16_t)opt_udp_port);
	inet_pton(AF_INET, ip, &addr->sin_addr);
}

/* The reference clients send to broadcast, multicast and (when known) the
 * console itself. Multicast is best-effort: not every network carries it. */
static int send_discovery_set(const char *host) {
	if (udp_fd < 0) return 0;
	unsigned char pkt[16];
	size_t n = build_discovery_req(pkt, sizeof pkt);
	if (!n) return 0;
	int sent = 0;
	struct sockaddr_in addr;
	static const char *const dests[] = { "255.255.255.255", "239.255.255.250" };
	for (size_t i = 0; i < sizeof dests / sizeof dests[0]; i++) {
		udp_dest(dests[i], &addr);
		if (sendto(udp_fd, pkt, n, 0, (struct sockaddr *)&addr, sizeof addr) >= 0) sent++;
	}
	if (host && host[0]) {
		udp_dest(host, &addr);
		if (sendto(udp_fd, pkt, n, 0, (struct sockaddr *)&addr, sizeof addr) >= 0) sent++;
	}
	return sent;
}

static int send_poweron_set(struct console *t) {
	if (udp_fd < 0 || !t->liveid[0]) return 0;
	unsigned char pkt[64];
	size_t n = build_poweron_req(pkt, sizeof pkt, t->liveid);
	if (!n) return 0;
	int sent = 0;
	struct sockaddr_in addr;
	static const char *const dests[] = { "255.255.255.255", "239.255.255.250" };
	for (size_t i = 0; i < sizeof dests / sizeof dests[0]; i++) {
		udp_dest(dests[i], &addr);
		if (sendto(udp_fd, pkt, n, 0, (struct sockaddr *)&addr, sizeof addr) >= 0) sent++;
	}
	if (t->host[0]) {
		udp_dest(t->host, &addr);
		if (sendto(udp_fd, pkt, n, 0, (struct sockaddr *)&addr, sizeof addr) >= 0) sent++;
	}
	return sent;
}

static int udp_open(void) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		logmsg("no UDP socket: %s", strerror(errno));
		return -1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
	/* Bind an ephemeral port, not 5050: consoles reply to the sender's
	 * address, and a fixed port would make the worker hear its own broadcast
	 * requests come back on a shared LAN (and collide with anything else
	 * listening on 5050). opt_udp_port is the destination port. */
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof addr);
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = 0;
	if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0)
		logmsg("cannot bind a UDP socket (%s); the first send will still bind one", strerror(errno));
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
	return fd;
}

/* ---- one UDP operation at a time: pair probe, discovery session, or poll ---- */

enum { UOP_NONE, UOP_PAIR, UOP_DISCOVER, UOP_POLL };
#define FOUND_MAX 16

static struct {
	int kind;
	char host[16];			/* pair/poll target */
	char console_id[CONSOLE_ID_MAX];/* poll target */
	long long deadline, next_send;
	int sends;
	int got;
	struct disc_info got_info;
	struct disc_info found[FOUND_MAX];
	int nfound;
} uop;

static void uop_start(int kind, const char *host, const char *console_id, long long window_ms) {
	memset(&uop, 0, sizeof uop);
	uop.kind = kind;
	if (host) snprintf(uop.host, sizeof uop.host, "%s", host);
	if (console_id) snprintf(uop.console_id, sizeof uop.console_id, "%s", console_id);
	long long now = now_ms();
	uop.deadline = now + window_ms;
	uop.next_send = now;
	uop.sends = 0;
}

static void udp_recv_drain(void) {
	if (udp_fd < 0 || uop.kind == UOP_NONE) return;
	for (int guard = 0; guard < 32; guard++) {
		unsigned char buf[4096];
		struct sockaddr_in from;
		socklen_t flen = sizeof from;
		ssize_t r = recvfrom(udp_fd, buf, sizeof buf, 0, (struct sockaddr *)&from, &flen);
		if (r <= 0) return;
		char ip[16] = "";
		if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip)) continue;
		struct disc_info di;
		if (parse_discovery(buf, (size_t)r, ip, &di) < 0) {
			logmsg("ignored a malformed discovery reply from %s", ip);
			continue;
		}
		if (uop.kind == UOP_DISCOVER) {
			int seen = 0;
			for (int i = 0; i < uop.nfound; i++)
				if (!strcmp(uop.found[i].host, di.host)) seen = 1;
			if (!seen && uop.nfound < FOUND_MAX) uop.found[uop.nfound++] = di;
		} else {
			/* Pairing and polling only accept the console they asked about. */
			if (uop.host[0] && strcmp(ip, uop.host)) continue;
			uop.got = 1;
			uop.got_info = di;
		}
	}
}

/* ================================================================== pairing */

enum { P_IDLE, P_CONNECTING, P_VERIFY, P_PAIRED, P_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "checking", "paired", "failed" };

static struct {
	int state;
	char host[16], name[80], error[160], console_id[CONSOLE_ID_MAX];
	long long started;
	int saving;
} pair;

static int pair_active(void) { return pair.state == P_CONNECTING || pair.state == P_VERIFY; }

static void pair_json(struct sbuf *s) {
	sb(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.host);
	sb_str(s, pair.name);
	sb(s, ",\"error\":");
	sb_str(s, pair.error);
	sb(s, ",\"consoleId\":\"%s\"}", pair.console_id);
}

static void pair_fail(const char *msg) {
	if (uop.kind == UOP_PAIR) uop.kind = UOP_NONE;
	pair.state = P_FAILED;
	pair.saving = 0;
	snprintf(pair.error, sizeof pair.error, "%s", msg ? msg : "Adding the Xbox failed.");
	logmsg("pairing failed: %s", pair.error);
}

/* A discovery answer arrived for the pairing probe: save (or refresh) the console. */
static void pair_got_reply(void) {
	struct disc_info *di = &uop.got_info;
	uop.kind = UOP_NONE;
	struct console *t = console_by_liveid(di->liveid);
	if (!t) t = console_by_host(pair.host);
	if (!t) {
		for (int i = 0; i < MAX_CONSOLES && !t; i++) if (!consoles[i].used) t = &consoles[i];
	}
	if (!t) { pair_fail("This hub already has 8 Xbox consoles. Remove one first."); return; }
	if (!t->used) {
		memset(t, 0, sizeof *t);
		t->used = 1;
		t->dirty = 1;
	}
	snprintf(t->host, sizeof t->host, "%s", pair.host);
	snprintf(t->liveid, sizeof t->liveid, "%s", di->liveid);
	if (pair.name[0]) snprintf(t->name, sizeof t->name, "%s", pair.name);
	else snprintf(t->name, sizeof t->name, "%s", di->name);
	sanitize(t->name);
	if (!t->name[0]) snprintf(t->name, sizeof t->name, "Xbox");
	/* Keep the hub-facing id stable for this Live ID. */
	if (!t->id[0]) {
		console_id_for(t->liveid, t->host, t->id, sizeof t->id);
	} else {
		struct console *other = console_by_id(t->id);
		if (other && other != t) {
			char nid[CONSOLE_ID_MAX];
			console_id_for(t->liveid, t->host, nid, sizeof nid);
			snprintf(t->id, sizeof t->id, "%s", nid);
		}
	}
	long long now = now_ms();
	t->last_ok = now;
	t->last_poll = now;
	t->power_known = 1;
	t->on = 1;
	t->error[0] = 0;
	t->dirty = 1;
	snprintf(pair.console_id, sizeof pair.console_id, "%s", t->id);
	unsigned seq = vault_save_consoles();
	pair.saving = 1;
	pair.state = P_VERIFY;	/* "checking" until the hub confirms the save */
	waiter.used = 1;
	waiter.id_raw[0] = 0;
	waiter.kind = 3;
	waiter.seq = seq;
	waiter.deadline = now + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", t->id);
}

static void udp_finish(void) {
	int kind = uop.kind;
	uop.kind = UOP_NONE;
	long long now = now_ms();
	if (kind == UOP_PAIR) {
		if (uop.got) {
			pair_got_reply();	/* reads uop.got_info, clears the operation */
			return;
		}
		pair_fail("No Xbox answered at that address. Turn the Xbox on first, and check the "
		          "address in its Settings > General > Network settings.");
		return;
	}
	if (kind == UOP_POLL) {
		struct console *t = console_by_id(uop.console_id);
		if (t) {
			t->power_known = 1;
			t->dirty = 1;
			if (uop.got) {
				t->on = 1;
				t->last_ok = now;
				t->error[0] = 0;
				if (uop.got_info.liveid[0] && strcasecmp(uop.got_info.liveid, t->liveid)) {
					snprintf(t->liveid, sizeof t->liveid, "%s", uop.got_info.liveid);
					vault_save_consoles();
				}
			} else {
				t->on = 0;
			}
		}
		return;
	}
	/* UOP_DISCOVER: the found list stays for discover replies until the next search. */
}

static void udp_step(long long now) {
	if (uop.kind == UOP_NONE) return;
	if (pair.state == P_CONNECTING && uop.kind == UOP_PAIR && uop.got) {
		/* Answer in hand: finish the probe now instead of waiting out the window. */
		udp_finish();
		return;
	}
	if (now >= uop.next_send) {
		/* Polls ask one console; pair probes and discovery ask the network too. */
		send_discovery_set(uop.kind == UOP_DISCOVER ? "" : uop.host);
		uop.sends++;
		uop.next_send = now + (uop.kind == UOP_PAIR ? 600 : 500);
	}
	if (now >= uop.deadline) udp_finish();
}

/* ================================================================== hub requests */

static const char *p_find(const char *params, const char *pend, const char *key, const char **ve) {
	const char *vals = NULL, *vend = NULL;
	const char *v = j_obj_find(params, pend, key, ve);
	if (v) return v;
	vals = j_obj_find(params, pend, "values", &vend);
	return vals ? j_obj_find(vals, vend, key, ve) : NULL;
}

static int p_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}

static int p_int(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	char buf[32];
	if (!v || v >= ve || (size_t)(ve - v) >= sizeof buf) return -1;
	memcpy(buf, v, (size_t)(ve - v));
	buf[ve - v] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e) return -1;
	*out = (int)val;
	return 0;
}

static void p_console_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (p_str(params, pend, "deviceId", id, cap) < 0 || !id[0]) p_str(params, pend, "id", id, cap);
	if (!id[0]) p_str(params, pend, "device", id, cap);
}

static unsigned cfg_revision = 1;

static void sb_console(struct sbuf *s, const struct console *t) {
	sb(s, "{\"id\":\"%s\",\"name\":", t->id);
	sb_str(s, t->name);
	sb(s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"connected\":%s,\"on\":%s,\"power\":\"%s\","
	       "\"paired\":%s,\"sends\":%lu,\"error\":",
	   t->host, t->liveid, console_reachable(t) ? "true" : "false",
	   console_reachable(t) && t->on ? "true" : "false", power_of(t),
	   t->liveid[0] ? "true" : "false", t->sends);
	sb_str(s, t->error);
	sb(s, "}");
}

static const char *identity_state(void) {
	return vault_loaded ? "ready" : "preparing";
}

static void status_json(struct sbuf *s) {
	sb(s, "{\"version\":\"%s\",\"identity\":\"%s\",\"consoles\":[", VERSION, identity_state());
	int first = 1;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		if (!consoles[i].used) continue;
		sb(s, "%s", first ? "" : ",");
		sb_console(s, &consoles[i]);
		first = 0;
	}
	sb(s, "]}");
}

static void reply_pair(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 1024);
	pair_json(&s);
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

static void on_send(const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "", name[220] = "", phase[16] = "fire";
	p_console_id(params, pend, dev, sizeof dev);
	j_obj_str(params, pend, "commandId", name, sizeof name);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	if (!name[0]) p_str(params, pend, "command", name, sizeof name);
	struct console *t = console_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such Xbox."); return; }

	/* Manifest id or a Harmony-style name ("PowerOn"): compare case-insensitively,
	 * ignoring spaces. There is no network Power Off for an Xbox (see the header
	 * comment), so that command answers plainly instead of pretending. */
	char norm[64];
	size_t nn = 0;
	for (const char *p = name; *p && nn < sizeof norm - 1; p++)
		if (*p != ' ') norm[nn++] = (char)tolower((unsigned char)*p);
	norm[nn] = 0;

	if (!strcmp(norm, "poweroff") || !strcmp(norm, "sleep")) {
		reply_error(id_raw, "unavailable",
			"Turning off over the network isn't available for this Xbox. "
			"Use the IR Xbox device to turn it off.");
		return;
	}
	if (strcmp(norm, "poweron") && strcmp(norm, "wake")) {
		logmsg("unknown command: %s %s", dev, name);
		reply_error(id_raw, "invalid", "unknown Xbox or command");
		return;
	}
	if (!strcmp(phase, "release")) {
		/* Power-on packets are one-shot; there is nothing to release. */
		reply_result(id_raw, "{\"outcome\":\"queued\"}");
		return;
	}
	if (!t->liveid[0]) {
		reply_error(id_raw, "unavailable",
			"This Xbox hasn't been found since it was added, so the hub doesn't know "
			"how to wake it. Turn it on and check its status, or remove and re-add it.");
		return;
	}
	long long now = now_ms();
	if (!t->po_active && t->on && t->last_ok && now - t->last_ok < 15000) {
		/* Already awake: activities check status first, and a wake packet to an
		 * awake console does nothing anyway. Say so by succeeding quietly. */
		reply_result(id_raw, "{\"outcome\":\"queued\"}");
		return;
	}
	if (!t->po_active) {
		t->po_active = 1;
		t->po_round = 0;
		t->po_next = 0;
	}
	reply_result(id_raw, "{\"outcome\":\"queued\"}");
}

static void console_po_step(struct console *t, long long now) {
	if (!t->po_active) return;
	if (t->po_round == 0 || now >= t->po_next) {
		int sent = send_poweron_set(t);
		t->sends += (unsigned long)(sent > 0 ? sent : 0);
		if (sent == 0)
			snprintf(t->error, sizeof t->error, "couldn't send the wake-up packets");
		else
			t->error[0] = 0;
		t->dirty = 1;
		t->po_round++;
		if (t->po_round >= 3) t->po_active = 0;
		else t->po_next = now + 100;	/* the reference clients space the tries out */
	}
}

static void on_state_get(const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct sbuf s;
	sb_init(&s, 8192);
	if (dev[0]) {
		struct console *t = console_by_id(dev);
		if (!t) { sb_free(&s); reply_error(id_raw, "invalid", "No such Xbox."); return; }
		sb_console(&s, t);
	} else {
		status_json(&s);
	}
	if (s.over || !s.b) reply_error(id_raw, "failed", "The Xbox list is too large to send.");
	else reply_result(id_raw, s.b);
	sb_free(&s);
}

static void reply_discover(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 8192);
	sb(&s, "{\"searching\":%s,\"found\":[", uop.kind == UOP_DISCOVER ? "true" : "false");
	int first = 1;
	/* Paired consoles first, then anything else the search heard. */
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (!t->used) continue;
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, t->name);
		sb(&s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"paired\":\"%s\"}", t->host, t->liveid, t->id);
		first = 0;
	}
	for (int i = 0; i < uop.nfound; i++) {
		struct disc_info *di = &uop.found[i];
		if (console_by_host(di->host) || console_by_liveid(di->liveid)) continue;
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, di->name);
		sb(&s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"paired\":\"\"}", di->host, di->liveid);
		first = 0;
	}
	sb(&s, "]}");
	if (!s.over) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The Xbox list is too large to send.");
	sb_free(&s);
}

static void on_discover_start(const char *id_raw) {
	if (uop.kind == UOP_DISCOVER) { reply_discover(id_raw); return; }
	if (uop.kind != UOP_NONE) { reply_discover(id_raw); return; }	/* a probe is running; report what we have */
	uop.nfound = 0;
	uop_start(UOP_DISCOVER, "", NULL, 2500);
	reply_discover(id_raw);
}

static void on_pair_start(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "", name[80] = "";
	p_str(params, pend, "host", host, sizeof host);
	p_str(params, pend, "name", name, sizeof name);
	if (!host[0]) p_str(params, pend, "candidateId", host, sizeof host);
	if (!valid_ipv4(host)) { reply_error(id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40."); return; }
	struct console *known = console_by_host(host);
	if (!known && console_count() >= MAX_CONSOLES) {
		reply_error(id_raw, "conflict", "This hub already has 8 Xbox consoles.");
		return;
	}
	memset(&pair, 0, sizeof pair);
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name);
	sanitize(pair.name);
	pair.started = now_ms();
	if (known && known->name[0] && !pair.name[0]) snprintf(pair.name, sizeof pair.name, "%s", known->name);
	uop_start(UOP_PAIR, pair.host, NULL, 4000);
	pair.state = P_CONNECTING;
	reply_pair(id_raw);
}

static void on_pair_cancel(const char *id_raw) {
	if (uop.kind == UOP_PAIR) uop.kind = UOP_NONE;
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
	pair.console_id[0] = 0;
	reply_pair(id_raw);
}

static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such Xbox."); return; }
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"name\":",
	   t->id, cfg_revision, t->host);
	sb_str(&s, t->name);
	sb(&s, "}}");
	if (!s.over) reply_result(id_raw, s.b);
	sb_free(&s);
}

static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "";
	if (p_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !valid_ipv4(host)) {
		reply_error(id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40.");
		return;
	}
	reply_result(id_raw, "{\"valid\":true}");
}

static void on_settings_apply(const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "", host[40] = "", name[80] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { reply_error(id_raw, "invalid", "No such Xbox."); return; }
	int rev = 0;
	if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The Xbox settings changed; reload and try again.");
		return;
	}
	int has_host = p_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	int has_name = p_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	if (has_host && !valid_ipv4(host)) { reply_error(id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40."); return; }
	if (waiter.used) { reply_error(id_raw, "busy", "The hub is still saving the last change."); return; }
	if (has_host) { snprintf(t->host, sizeof t->host, "%s", host); t->last_ok = 0; t->power_known = 0; t->last_poll = 0; }
	if (has_name) { snprintf(t->name, sizeof t->name, "%s", name); sanitize(t->name); }
	t->dirty = 1;
	cfg_revision++;
	unsigned seq = vault_save_consoles();
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 1;
	waiter.seq = seq;
	waiter.deadline = now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", dev);
}

static void on_unpair(const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { reply_result(id_raw, "{\"note\":\"no such Xbox\"}"); return; }
	if (waiter.used) { reply_error(id_raw, "busy", "The hub is still saving the last change."); return; }
	logmsg("forgot Xbox %s (%s)", t->id, t->name);
	memset(t, 0, sizeof *t);
	unsigned seq = vault_save_consoles();
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 2;
	waiter.seq = seq;
	waiter.deadline = now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", dev);
}

static void waiter_finish(int ok) {
	if (!waiter.used) return;
	int kind = waiter.kind;
	char id_raw[24];
	snprintf(id_raw, sizeof id_raw, "%s", waiter.id_raw);
	waiter.used = 0;
	if (kind == 3) {
		/* pair save: paired only once the hub confirms the record is stored. */
		pair.saving = 0;
		if (ok) pair.state = P_PAIRED;
		else if (pair.state == P_VERIFY) pair_fail("Couldn't save the Xbox on the hub.");
		return;
	}
	if (!id_raw[0]) return;
	if (!ok) reply_error(id_raw, "failed", "Couldn't save the settings on the hub.");
	else reply_result(id_raw, "{}");
}

static void on_hello(const char *id_raw, const char *params, const char *pend) {
	int major = 0, max_minor = 0;
	j_obj_int(params, pend, "major", &major);
	j_obj_int(params, pend, "maxMinor", &max_minor);
	if (major != 1) { reply_error(id_raw, "unsupported", "Protocol major 1 only."); return; }
	minor_ver = max_minor >= 1 ? 1 : 0;
	/* The hello entropy is ignored: this worker needs no randomness. */
	char res[48];
	snprintf(res, sizeof res, "{\"major\":1,\"minor\":%d}", minor_ver);
	reply_result(id_raw, res);
	if (minor_ver >= 1) {
		load_i = 0;
		load_next();
	} else {
		vault_loaded = 1;
	}
}

#define HEALTH_HOLD_MS 300
static char health_wait_id[24];
static long long health_wait_until;

static void handle_request(const char *id_raw, const char *method, const char *msg, const char *end) {
	const char *pend = NULL;
	const char *params = j_obj_find(msg, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }

	if (!strcmp(method, "hello")) { on_hello(id_raw, params, pend); return; }
	if (minor_ver < 0) { reply_error(id_raw, "unsupported", "hello must come first."); return; }
	if (!strcmp(method, "health")) {
		if (vault_loaded) {
			reply_result(id_raw, "{\"ready\":true}");
			ready_sent = 1;
		} else if (!health_wait_id[0]) {
			snprintf(health_wait_id, sizeof health_wait_id, "%s", id_raw);
			health_wait_until = now_ms() + HEALTH_HOLD_MS;
		} else {
			reply_result(id_raw, "{\"ready\":false}");
		}
	} else if (!strcmp(method, "stop")) {
		reply_result(id_raw, "{}");
		stopping = 1;
	} else if (!strcmp(method, "send")) on_send(id_raw, params, pend);
	else if (!strcmp(method, "state.get")) on_state_get(id_raw, params, pend);
	else if (!strcmp(method, "discover.start")) on_discover_start(id_raw);
	else if (!strcmp(method, "discover.status")) reply_discover(id_raw);
	else if (!strcmp(method, "discover.cancel")) {
		if (uop.kind == UOP_DISCOVER) uop.kind = UOP_NONE;
		reply_discover(id_raw);
	} else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(id_raw);
	else if (!strcmp(method, "pair.submit")) reply_pair(id_raw);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(id_raw, params, pend);
	else reply_error(id_raw, "unsupported", "Unknown method.");
}

static void handle_frame(const char *msg, size_t len) {
	const char *end = msg + len;
	char method[40] = "", id_raw[24] = "";
	const char *ve = NULL, *iv = j_obj_find(msg, end, "id", &ve);
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
		for (const char *p = id_raw; *p; p++) if (*p < '0' || *p > '9') { id_raw[0] = 0; break; }
	}
	if (j_obj_str(msg, end, "method", method, sizeof method) == 0 && id_raw[0]) {
		handle_request(id_raw, method, msg, end);
		return;
	}
	if (id_raw[0]) {
		unsigned long id = strtoul(id_raw, NULL, 10);
		for (int i = 0; i < CALL_SLOTS; i++)
			if (calls[i].kind != K_NONE && calls[i].id == id) { handle_call_reply(&calls[i], msg, len); return; }
	}
}

static int ipc_read(void) {
	for (int guard = 0; guard < 64; guard++) {
		ssize_t r = recv(IPC_FD, in_buf + in_n, sizeof in_buf - in_n, 0);
		if (r > 0) in_n += (size_t)r;
		else if (r == 0) return 0;
		else if (errno == EINTR) continue;
		else if (errno == EAGAIN || errno == EWOULDBLOCK) break;
		else return 0;
		while (in_n >= 4) {
			uint32_t flen = ((uint32_t)in_buf[0] << 24) | ((uint32_t)in_buf[1] << 16) |
			                ((uint32_t)in_buf[2] << 8) | in_buf[3];
			if (flen == 0 || flen > FRAME_MAX) return 0;
			if (in_n < 4 + (size_t)flen) break;
			char *msg = malloc((size_t)flen + 1);
			if (msg) {
				memcpy(msg, in_buf + 4, flen);
				msg[flen] = 0;
				handle_frame(msg, flen);
				secure_zero(msg, flen);
				free(msg);
			}
			memmove(in_buf, in_buf + 4 + flen, in_n - 4 - flen);
			in_n -= 4 + flen;
		}
	}
	return 1;
}

/* ================================================================== state.changed events */

static void emit_states(long long now) {
	if (!ready_sent || minor_ver < 1) return;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (!t->used) continue;
		if (now - t->last_event < EVENT_MIN_MS) continue;
		char buf[640];
		struct sbuf s = { buf, 0, sizeof buf, 0 };
		sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		       "\"on\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\",\"keys_sent\":%lu,\"host\":\"%s\"",
		   t->id, console_reachable(t) ? "true" : "false", console_reachable(t) ? "true" : "false",
		   console_reachable(t) && t->on ? "true" : "false",
		   t->liveid[0] ? "true" : "false", console_reachable(t) ? "true" : "false",
		   power_of(t), t->sends, t->host);
		sb(&s, ",\"name\":");
		sb_str(&s, t->name);
		sb(&s, ",\"error\":");
		sb_str(&s, t->error);
		sb(&s, "}}");
		if (s.over) continue;
		if (!t->dirty && now - t->last_event < EVENT_BEAT_MS && !strcmp(buf, t->last_snap)) continue;
		if (ipc_queue(buf, s.n) == 0) {
			t->last_event = now;
			t->dirty = 0;
			snprintf(t->last_snap, sizeof t->last_snap, "%s", buf);
		}
	}
}

/* ================================================================== main loop */

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--udp-port") && i + 1 < argc) opt_udp_port = atoi(argv[++i]);
	}
	signal(SIGPIPE, SIG_IGN);
	fcntl(IPC_FD, F_SETFL, fcntl(IPC_FD, F_GETFL, 0) | O_NONBLOCK);
	memset(&pair, 0, sizeof pair);
	udp_fd = udp_open();
	long long stop_at = 0;

	while (ipc_alive) {
		long long now = now_ms();

		udp_step(now);

		for (int i = 0; i < MAX_CONSOLES; i++) {
			struct console *t = &consoles[i];
			if (!t->used) continue;
			console_po_step(t, now);
		}

		/* One status poll at a time, every 15 s per console, when nothing else
		 * is using the socket. A sleeping console's silence is its answer. */
		if (vault_loaded && uop.kind == UOP_NONE) {
			for (int i = 0; i < MAX_CONSOLES; i++) {
				struct console *t = &consoles[i];
				if (!t->used || t->po_active) continue;
				if (!t->last_poll || now - t->last_poll >= 15000) {
					t->last_poll = now;
					uop_start(UOP_POLL, t->host, t->id, 1300);
					break;
				}
			}
		}

		load_next();
		kick_write();
		if (health_wait_id[0] && (vault_loaded || now >= health_wait_until)) {
			reply_result(health_wait_id, vault_loaded ? "{\"ready\":true}" : "{\"ready\":false}");
			if (vault_loaded) ready_sent = 1;
			health_wait_id[0] = 0;
		}
		calls_expire(now);
		emit_states(now);
		ipc_flush();
		if (stopping) {
			if (!stop_at) stop_at = now + 100;
			if (out_off == out_n || now >= stop_at) break;
		}

		struct pollfd p[2];
		p[0].fd = IPC_FD;
		p[0].events = POLLIN | (out_off < out_n ? POLLOUT : 0);
		p[0].revents = 0;
		int nfds = 1;
		int udp_i = -1;
		if (udp_fd >= 0 && uop.kind != UOP_NONE) {
			udp_i = nfds++;
			p[udp_i].fd = udp_fd;
			p[udp_i].events = POLLIN;
			p[udp_i].revents = 0;
		}
		if (poll(p, nfds, 50) < 0 && errno != EINTR) { logmsg("poll: %s", strerror(errno)); continue; }
		if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
			if (!ipc_read()) break;	/* the hub is gone: so are we */
		}
		if (p[0].revents & POLLOUT) ipc_flush();
		if (udp_i >= 0 && (p[udp_i].revents & (POLLIN | POLLERR))) udp_recv_drain();
	}
	ipc_flush();
	return 0;
}
