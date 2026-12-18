/* Roku (ECP) device plugin worker for com.melodious.roku.
 *
 * One worker serves every Roku in the hub's set. Devices speak the Roku
 * External Control Protocol: plain HTTP on port 8060 (GET queries, POST
 * keypress/keydown/keyup/launch). Discovery is SSDP (ST: roku:ecp). There
 * is no pairing secret: the only device-side gate is the Roku OS setting
 * "Control by mobile apps", which the add flow tells the user about.
 *
 * Written new for Melodious from Roku's public ECP documentation; the
 * Home Assistant rokuecp library was read for protocol facts only (key
 * names, endpoints, power-mode values) - no code was taken from it.
 *
 * The hub speaks framed JSON on fd 3 (docs/PLUGINS.md). Everything here
 * is a single poll loop: one hub job at a time, each job a small state
 * machine over one non-blocking HTTP transaction or one brokered call
 * (vault / Wake-on-LAN / ARP), so health and discovery always answer.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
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
#define MAX_ROKUS 8
#define MAX_APPS 128
#define ROKU_PORT 8060
#define FRAME_MAX 32768
#define HTTP_REQ_MAX 512
#define HTTP_RESP_MAX (24 * 1024)
#define DEVICES_KEY "devices.v1"
#define HEALTH_HOLD_MS 300
#define BROKER_TIMEOUT_MS 4000
#define HTTP_TIMEOUT_MS 2000
#define POWERON_TIMEOUT_MS 1200
#define DISCOVER_MS 2500
#define QUEUE_MAX 16

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "roku: %s\n", buf);
	fflush(stderr);
}

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- xorshift PRNG, seeded from the hello entropy ---- */
static uint32_t rng_state = 0x9e3779b9u;
static void rng_seed(const unsigned char *seed, size_t len) {
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < len; i++) { h ^= seed[i]; h *= 16777619u; }
	if (!h) h = 0x9e3779b9u;
	rng_state ^= h;
	for (int i = 0; i < 16; i++) rng_state ^= rng_state << 13, rng_state ^= rng_state >> 17, rng_state ^= rng_state << 5;
}
static uint32_t rng_next(void) {
	uint32_t x = rng_state;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	rng_state = x;
	return x;
}
static void secure_zero(void *p, size_t n) {
	volatile unsigned char *q = (volatile unsigned char *)p;
	while (n--) *q++ = 0;
}
static int hex_nibble(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}
static int hex_decode32(const char *hex, unsigned char out[32]) {
	if (strlen(hex) != 64) return -1;
	for (int i = 0; i < 32; i++) {
		int hi = hex_nibble((unsigned char)hex[2 * i]), lo = hex_nibble((unsigned char)hex[2 * i + 1]);
		if (hi < 0 || lo < 0) return -1;
		out[i] = (unsigned char)((hi << 4) | lo);
	}
	return 0;
}
static uint32_t fnv1a(const char *s) {
	uint32_t h = 2166136261u;
	while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
	return h;
}
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
/* Encode into out (NUL-terminated); caller sizes it ((len+2)/3)*4+1. */
static void b64_encode(char *out, const unsigned char *in, size_t len) {
	size_t o = 0;
	for (size_t i = 0; i < len; i += 3) {
		unsigned v = (unsigned)in[i] << 16;
		int left = (int)(len - i);
		if (left > 1) v |= (unsigned)in[i + 1] << 8;
		if (left > 2) v |= in[i + 2];
		out[o++] = B64[(v >> 18) & 63];
		out[o++] = B64[(v >> 12) & 63];
		out[o++] = left > 1 ? B64[(v >> 6) & 63] : '=';
		out[o++] = left > 2 ? B64[v & 63] : '=';
	}
	out[o] = 0;
}
static int b64_val(int c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}
/* Decode base64 text into out; returns length or -1. */
static int b64_decode(const char *in, unsigned char *out, size_t cap) {
	size_t o = 0;
	unsigned acc = 0;
	int nbits = 0;
	for (const char *p = in; *p && *p != '='; p++) {
		int v = b64_val((unsigned char)*p);
		if (v < 0) continue;
		acc = (acc << 6) | (unsigned)v;
		nbits += 6;
		if (nbits >= 8) {
			nbits -= 8;
			if (o >= cap) return -1;
			out[o++] = (unsigned char)(acc >> nbits);
		}
	}
	if (o >= cap) return -1;
	out[o] = 0;
	return (int)o;
}

/* ---- bounded string builder ---- */
struct sbuf { char *b; size_t n, cap; int over; };
static void sb_init(struct sbuf *s, size_t cap) {
	memset(s, 0, sizeof *s);
	s->b = (char *)malloc(cap ? cap : 64);
	if (s->b) s->cap = cap; else s->over = 1;
}
static void sb_free(struct sbuf *s) { free(s->b); memset(s, 0, sizeof *s); }
static void sb(struct sbuf *s, const char *fmt, ...) {
	if (s->over || !s->b) { s->over = 1; return; }
	va_list ap;
	va_start(ap, fmt);
	int want = vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap);
	va_end(ap);
	if (want < 0 || (size_t)want >= s->cap - s->n) { s->over = 1; return; }
	s->n += (size_t)want;
}
static void sb_str(struct sbuf *s, const char *v) {
	sb(s, "\"");
	for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++) {
		unsigned char c = *p;
		if (c == '"' || c == '\\') sb(s, "\\%c", c);
		else if (c == '\n') sb(s, "\\n");
		else if (c == '\r') sb(s, "\\r");
		else if (c == '\t') sb(s, "\\t");
		else if (c < 0x20) sb(s, "\\u%04x", c);
		else sb(s, "%c", c);
	}
	sb(s, "\"");
}

/* ---- minimal JSON readers (escape-free key matching, full unescape) ---- */
static const char *j_skip_ws(const char *p, const char *end) {
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
	return p;
}
static const char *j_skip_str(const char *p, const char *end) {
	if (p >= end || *p != '"') return p;
	p++;
	while (p < end && *p != '"') { if (*p == '\\' && p + 1 < end) p++; p++; }
	return p < end ? p + 1 : p;
}
static const char *j_skip_val(const char *p, const char *end) {
	p = j_skip_ws(p, end);
	if (p >= end) return p;
	if (*p == '"') return j_skip_str(p, end);
	if (*p == '{' || *p == '[') {
		char open = *p, close = (*p == '{') ? '}' : ']';
		int depth = 0;
		while (p < end) {
			if (*p == '"') { p = j_skip_str(p, end); continue; }
			if (*p == open) depth++;
			else if (*p == close && --depth == 0) return p + 1;
			p++;
		}
		return p;
	}
	while (p < end && *p != ',' && *p != '}' && *p != ']') p++;
	return p;
}
static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
	size_t n = 0;
	if (!cap) return -1;
	out[0] = 0;
	p = j_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	while (p < end && *p != '"') {
		unsigned int cp = (unsigned char)*p++;
		if (cp == '\\' && p < end) {
			char e = *p++;
			switch (e) {
				case 'n': cp = '\n'; break;
				case 't': cp = '\t'; break;
				case 'r': cp = '\r'; break;
				case 'b': cp = '\b'; break;
				case 'f': cp = '\f'; break;
				case 'u': {
					unsigned v = 0;
					int ok = 1;
					for (int i = 0; i < 4; i++) {
						int h = (p < end) ? hex_nibble((unsigned char)*p) : -1;
						if (h < 0) { ok = 0; break; }
						v = v * 16 + (unsigned)h; p++;
					}
					if (!ok) return -1;
					cp = v < 0x80 ? v : '?';
					break;
				}
				default: cp = (unsigned char)e; break;
			}
		}
		if (n + 1 >= cap) return -1;
		out[n++] = (char)cp;
	}
	out[n] = 0;
	return 0;
}
/* Find "key" in the object at obj (which starts at '{'); returns the value
 * start, and *val_end_out past the value. NULL when absent. */
static const char *j_obj_find(const char *obj, const char *end, const char *key, const char **val_end_out) {
	const char *p = j_skip_ws(obj, end);
	size_t klen = strlen(key);
	if (p >= end || *p != '{') return NULL;
	p++;
	for (;;) {
		p = j_skip_ws(p, end);
		if (p >= end || *p == '}') return NULL;
		if (*p != '"') return NULL;
		const char *kend = j_skip_str(p, end);
		const char *colon = j_skip_ws(kend, end);
		if (colon >= end || *colon != ':') return NULL;
		const char *val = j_skip_ws(colon + 1, end);
		const char *vend = j_skip_val(val, end);
		if ((size_t)(kend - p - 2) == klen && !strncmp(p + 1, key, klen)) {
			if (val_end_out) *val_end_out = vend;
			return val;
		}
		p = j_skip_ws(vend, end);
		if (p < end && *p == ',') { p++; continue; }
		return NULL;
	}
}
static int j_obj_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}
static int j_obj_bool(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
	if (!v || (size_t)(ve - v) < 4) return -1;
	if (!strncmp(v, "true", 4)) { *out = 1; return 0; }
	if ((size_t)(ve - v) >= 5 && !strncmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}
static int j_obj_int(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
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
/* params lookup: top level, then the "values" object inside it. */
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
static void p_dev_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (p_str(params, pend, "deviceId", id, cap) < 0 || !id[0]) p_str(params, pend, "id", id, cap);
}
/* configuration.values.<key> (generic plugin path), then plain params. */
static int cfg_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *cve = NULL, *cfg = j_obj_find(params, pend, "configuration", &cve);
	if (cfg) {
		const char *vve = NULL, *vals = j_obj_find(cfg, cve, "values", &vve);
		if (vals && j_obj_str(vals, vve, key, out, cap) == 0) return 0;
		if (j_obj_str(cfg, cve, key, out, cap) == 0) return 0;
	}
	return p_str(params, pend, key, out, cap);
}

/* ---- device records ---- */
#define APPS_MAX 128
struct app { char id[24]; char title[64]; char cmd[64]; };
struct roku {
	int used;
	char id[24];
	char host[16];
	char mac[18];
	char name[80];
	char serial[40];
	char vendor[48];
	char model[64];
	char power[12];		/* on | off | standby | unknown */
	char app_name[64];
	char app_id[24];
	int reachable;
	int is_tv;		/* -1 unknown, 0 player, 1 TV */
	unsigned long keys_sent;
	char last_err[160];
	struct app apps[APPS_MAX];
	int napps;
	char held[8][24];
	int nheld;
};
static struct roku roks[MAX_ROKUS];
static unsigned cfg_revision;
static int minor_ver = -1;
static int vault_loaded;
static int stopping;

static int valid_ipv4(const char *s) {
	struct in_addr a;
	return s && inet_pton(AF_INET, s, &a) == 1;
}
static int normalize_mac(const char *s, char out[18]) {
	int vals[6];
	const char *p = s;
	for (int i = 0; i < 6; i++) {
		char tmp[3];
		int hi = p[0] ? hex_nibble((unsigned char)p[0]) : -1;
		int lo = p[1] ? hex_nibble((unsigned char)p[1]) : -1;
		if (hi < 0 || lo < 0) return -1;
		tmp[0] = p[0]; tmp[1] = p[1]; tmp[2] = 0;
		vals[i] = (int)strtol(tmp, NULL, 16);
		p += 2;
		if (i < 5) { if (*p != ':' && *p != '-') return -1; p++; }
		else if (*p) return -1;
	}
	int allzero = 1, allff = 1;
	for (int i = 0; i < 6; i++) { if (vals[i]) allzero = 0; if (vals[i] != 255) allff = 0; }
	if (allzero || allff) return -1;
	snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", vals[0], vals[1], vals[2], vals[3], vals[4], vals[5]);
	return 0;
}
static void sanitize_text(char *s, size_t cap) {
	size_t n = strlen(s);
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c < 0x20 || c == '"' || c == '\\' || c == '\t') s[i] = ' ';
	}
	/* collapse runs of spaces, trim ends */
	size_t o = 0; int last_space = 1;
	for (size_t i = 0; i < n && o + 1 < cap; i++) {
		if (s[i] == ' ' && last_space) continue;
		s[o++] = s[i];
		last_space = (s[i] == ' ');
	}
	while (o && s[o - 1] == ' ') o--;
	s[o] = 0;
}
static struct roku *roku_by_id(const char *id) {
	if (!id || !id[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++) if (roks[i].used && !strcmp(roks[i].id, id)) return &roks[i];
	return NULL;
}
static struct roku *roku_by_host(const char *host) {
	if (!host || !host[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++) if (roks[i].used && !strcmp(roks[i].host, host)) return &roks[i];
	return NULL;
}
static struct roku *roku_by_serial(const char *serial) {
	if (!serial || !serial[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++) if (roks[i].used && !strcmp(roks[i].serial, serial)) return &roks[i];
	return NULL;
}
static int roku_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_ROKUS; i++) n += roks[i].used ? 1 : 0;
	return n;
}
static void make_roku_id(const char *serial, char out[24]) {
	uint32_t h = serial && serial[0] ? fnv1a(serial) : rng_next();
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "roku%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct roku *t = roku_by_id(out);
		if (!t) return;
		if (serial && serial[0] && !strcmp(t->serial, serial)) return;
		if (tries > 60) { snprintf(out, 24, "roku%08x", (unsigned)rng_next()); return; }
	}
}
static void format_app_cmd(const char *title, char out[64], const struct app *existing_apps, int existing) {
	char clean[48];
	size_t o = 0; int last_space = 1;
	for (const char *p = title; *p && o < 38; p++) {
		unsigned char ch = (unsigned char)*p;
		int ok = isalnum(ch) || ch == '_' || ch == '.' || ch == '+' || ch == '-';
		if (ok) { clean[o++] = (char)ch; last_space = 0; }
		else if (ch == ' ' && !last_space) { clean[o++] = ' '; last_space = 1; }
	}
	while (o && clean[o - 1] == ' ') o--;
	clean[o] = 0;
	if (!clean[0]) snprintf(clean, sizeof clean, "App");
	char base[48];
	snprintf(base, sizeof base, "App %s", clean);
	snprintf(out, 64, "%s", base);
	int suffix = 2;
	for (;;) {
		int dup = 0;
		for (int i = 0; i < existing; i++) if (!strcasecmp(existing_apps[i].cmd, out)) { dup = 1; break; }
		if (!dup) break;
		snprintf(out, 64, "%.40s %d", base, suffix++);
	}
}
static void apps_key(const struct roku *r, char *out, size_t cap) {
	snprintf(out, cap, "apps-%s", r->id);
}
static void set_err(struct roku *r, const char *msg) {
	snprintf(r->last_err, sizeof r->last_err, "%s", msg ? msg : "");
}
static void sb_roku(struct sbuf *s, const struct roku *r, int apps_limit) {
	sb(s, "{\"id\":\"%s\",\"name\":", r->id);
	sb_str(s, r->name);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"serial\":", r->host, r->mac);
	sb_str(s, r->serial);
	sb(s, ",\"paired\":true,\"connected\":%s,\"reachable\":%s,\"isTv\":%s,\"power\":",
	   r->reachable ? "true" : "false", r->reachable ? "true" : "false",
	   r->is_tv > 0 ? "true" : "false");
	sb_str(s, r->power);
	sb(s, ",\"app\":");
	sb_str(s, r->app_name);
	sb(s, ",\"appId\":\"%s\",\"appCount\":%d,\"keysSent\":%lu,\"vendor\":", r->app_id, r->napps,
	   r->keys_sent);
	sb_str(s, r->vendor);
	sb(s, ",\"model\":");
	sb_str(s, r->model);
	sb(s, ",\"error\":");
	sb_str(s, r->last_err);
	sb(s, ",\"apps\":[");
	for (int i = 0; i < r->napps && i < apps_limit; i++) {
		sb(s, "%s{\"id\":\"%s\",\"title\":", i ? "," : "", r->apps[i].id);
		sb_str(s, r->apps[i].title);
		sb(s, ",\"command\":");
		sb_str(s, r->apps[i].cmd);
		sb(s, "}");
	}
	sb(s, "]}");
}

/* ---- IPC on fd 3 ---- */
#define IPC_FD 3
static unsigned char *in_buf;
static size_t in_len, in_cap;
static char *out_buf;
static size_t out_len, out_cap, out_sent;

static int buf_append(unsigned char **buf, size_t *len, size_t *cap, const void *data, size_t n) {
	if (*len + n > *cap) {
		size_t nc = (*cap ? *cap * 2 : 8192);
		while (nc < *len + n) nc *= 2;
		unsigned char *nb = (unsigned char *)realloc(*buf, nc);
		if (!nb) return 0;
		*buf = nb; *cap = nc;
	}
	memcpy(*buf + *len, data, n);
	*len += n;
	return 1;
}
static int ipc_queue(const char *json) {
	size_t len = strlen(json);
	unsigned char hdr[4] = {(unsigned char)(len >> 24), (unsigned char)(len >> 16),
	                        (unsigned char)(len >> 8), (unsigned char)len};
	if (!buf_append((unsigned char **)&out_buf, &out_len, &out_cap, hdr, 4)) return 0;
	return buf_append((unsigned char **)&out_buf, &out_len, &out_cap, json, len);
}
static void ipc_flush(void) {
	while (out_sent < out_len) {
		ssize_t n = write(IPC_FD, out_buf + out_sent, out_len - out_sent);
		if (n > 0) { out_sent += (size_t)n; continue; }
		if (n < 0 && errno == EINTR) continue;
		break;	/* EAGAIN: poll will call again */
	}
	if (out_sent == out_len) { out_len = 0; out_sent = 0; }
	else if (out_sent > 65536) {
		memmove(out_buf, out_buf + out_sent, out_len - out_sent);
		out_len -= out_sent; out_sent = 0;
	}
}
static void reply_result(const char *id_raw, const char *result_obj) {
	size_t rl = strlen(result_obj), need = rl + 64;
	char *frame = (char *)malloc(need);
	if (!frame) return;
	snprintf(frame, need, "{\"id\":%s,\"result\":%s}", id_raw, result_obj);
	ipc_queue(frame);
	free(frame);
}
static void reply_error(const char *id_raw, const char *code, const char *message) {
	struct sbuf s;
	sb_init(&s, 512);
	sb(&s, "{\"id\":%s,\"error\":{\"code\":\"%s\",\"message\":", id_raw, code);
	sb_str(&s, message);
	sb(&s, "}}");
	if (!s.over) ipc_queue(s.b);
	sb_free(&s);
}
static void reply_result_buf(const char *id_raw, struct sbuf *s) {
	if (s->over || !s->b) { reply_error(id_raw, "failed", "The list is too large to send."); return; }
	reply_result(id_raw, s->b);
}
static void emit_state_changed(const struct roku *r) {
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"power\":",
	   r->id, r->reachable ? "true" : "false");
	sb_str(&s, r->power);
	sb(&s, ",\"app\":");
	sb_str(&s, r->app_name);
	sb(&s, ",\"appCount\":%d,\"keysSent\":%lu,\"error\":", r->napps, r->keys_sent);
	sb_str(&s, r->last_err);
	sb(&s, "}}");
	if (!s.over) ipc_queue(s.b);
	sb_free(&s);
}

/* ---- brokered calls (minor 1): one outstanding at a time ---- */
static unsigned broker_seq = 700000;
static unsigned broker_outstanding;
static int broker_purpose;	/* 0 none (job), 1 vault load, 2 arp fill handled by job */
static long long broker_sent_at;
static char broker_reply[FRAME_MAX];
static int broker_timed_out;

static void broker_send(const char *method, const char *params) {
	size_t need = strlen(method) + strlen(params) + 64;
	char *frame = (char *)malloc(need);
	if (!frame) return;
	snprintf(frame, need, "{\"id\":%u,\"method\":\"%s\",\"params\":%s}", ++broker_seq, method, params);
	ipc_queue(frame);
	free(frame);
	broker_outstanding = broker_seq;
	broker_sent_at = now_ms();
	broker_timed_out = 0;
	broker_reply[0] = 0;
}
/* The data text of a vault.get result, base64-decoded when the hub says so. */
static int vault_result_text(const char *res, size_t rl, char *out, size_t cap) {
	char enc[16] = "";
	j_obj_str(res, res + rl, "encoding", enc, sizeof enc);
	if (!strcmp(enc, "base64")) {
		char b64[FRAME_MAX];
		if (j_obj_str(res, res + rl, "data", b64, sizeof b64) < 0) return -1;
		return b64_decode(b64, (unsigned char *)out, cap) < 0 ? -1 : 0;
	}
	return j_obj_str(res, res + rl, "data", out, cap);
}
static void vault_params_str(struct sbuf *s, const char *key, const char *data) {
	sb(s, "{\"key\":");
	sb_str(s, key);
	if (data) { sb(s, ",\"data\":"); sb_str(s, data); }
	sb(s, "}");
	(void)s;
}
/* Serialize the device table (no apps) as TSV lines. */
static char *devices_serialize(size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 8192);
	for (int i = 0; i < MAX_ROKUS; i++) {
		if (!roks[i].used) continue;
		sb(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", roks[i].id, roks[i].host, roks[i].mac,
		   roks[i].name, roks[i].serial, roks[i].vendor, roks[i].model);
	}
	if (s.over) { sb_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}
/* Serialize one device's apps as TSV lines. */
static char *apps_serialize(const struct roku *r, size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 16384);
	for (int i = 0; i < r->napps; i++)
		sb(&s, "%s\t%s\n", r->apps[i].id, r->apps[i].title);
	if (s.over) { sb_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

/* ---- HTTP client (one transaction at a time, non-blocking) ---- */
struct http {
	int fd;
	int active;
	int done;
	int status;		/* 0 = transport failure/timeout */
	char req[HTTP_REQ_MAX];
	size_t req_len, req_sent;
	char resp[HTTP_RESP_MAX + 1];
	size_t resp_len;
	long long deadline;
	int content_length;	/* -1 unknown */
	int chunked;
	int connected;
	size_t body_off;
};
static struct http H;
static char http_body[HTTP_RESP_MAX + 1];

static void http_abort(void) {
	if (H.fd >= 0) close(H.fd);
	H.fd = -1; H.active = 0;
}
static void http_start(const char *host, const char *request, size_t req_len, int timeout_ms) {
	http_abort();
	memset(&H, 0, sizeof H);
	H.fd = -1;
	H.content_length = -1;
	memcpy(H.req, request, req_len < sizeof H.req ? req_len : sizeof H.req - 1);
	H.req_len = req_len < sizeof H.req ? req_len : sizeof H.req - 1;
	H.deadline = now_ms() + timeout_ms;
	struct sockaddr_in sin;
	memset(&sin, 0, sizeof sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(ROKU_PORT);
	if (inet_pton(AF_INET, host, &sin.sin_addr) != 1) { H.done = 1; return; }
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) { H.done = 1; return; }
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	if (connect(fd, (struct sockaddr *)&sin, sizeof sin) != 0 && errno != EINPROGRESS) {
		close(fd); H.done = 1; return;
	}
	H.fd = fd;
	H.active = 1;
}
static int http_make_request(char *out, size_t cap, const char *method, const char *path) {
	return snprintf(out, cap, "%s %s HTTP/1.1\r\nHost: roku\r\nUser-Agent: Melodious/%s\r\n"
	                        "Accept: */*\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
	                method, path, VERSION);
}
static int header_end_is(const char *b, size_t n, size_t *body_off) {
	for (size_t i = 0; i + 3 < n; i++)
		if (b[i] == '\r' && b[i + 1] == '\n' && b[i + 2] == '\r' && b[i + 3] == '\n') { *body_off = i + 4; return 1; }
	for (size_t i = 0; i + 1 < n; i++)
		if (b[i] == '\n' && b[i + 1] == '\n') { *body_off = i + 2; return 1; }
	return 0;
}
static void http_parse_headers(void) {
	if (H.body_off) return;
	size_t off = 0;
	if (!header_end_is(H.resp, H.resp_len, &off)) return;
	H.body_off = off;
	char head[1024];
	size_t hn = off < sizeof head ? off : sizeof head - 1;
	memcpy(head, H.resp, hn); head[hn] = 0;
	H.status = 0;
	sscanf(head, "HTTP/%*s %d", &H.status);
	for (char *p = head; *p; p++) *p = (char)tolower((unsigned char)*p);
	const char *cl = strstr(head, "\r\ncontent-length:");
	if (!cl) cl = strstr(head, "\ncontent-length:");
	if (cl) H.content_length = atoi(cl + strlen("\r\ncontent-length:"));
	if (strstr(head, "transfer-encoding:") && strstr(head, "chunked")) H.chunked = 1;
}
static int http_complete_body_ready(void) {
	if (!H.body_off) return 0;
	if (H.chunked) {
		/* terminal 0-chunk */
		const char *end = H.resp + H.resp_len;
		const char *p = H.resp + H.body_off;
		while (p < end) {
			char *nl = strstr((char *)p, "\r\n");
			if (!nl) break;
			long sz = strtol(p, NULL, 16);
			if (sz == 0) return 1;
			p = nl + 2 + sz + 2;
			if (p >= end) return 0;
		}
		return 0;
	}
	if (H.content_length >= 0)
		return (int)(H.resp_len - H.body_off) >= H.content_length;
	return 0;
}
static void http_finish(int timed_out) {
	(void)timed_out;
	http_body[0] = 0;
	if (H.body_off && H.status) {
		const char *src = H.resp + H.body_off;
		size_t avail = H.resp_len - H.body_off;
		if (H.content_length >= 0 && avail > (size_t)H.content_length) avail = (size_t)H.content_length;
		if (H.chunked) {
			size_t o = 0;
			const char *p = src, *end = src + avail;
			while (p < end && o < HTTP_RESP_MAX) {
				const char *nl = strstr((char *)p, "\r\n");
				if (!nl) break;
				long sz = strtol(p, NULL, 16);
				if (sz <= 0) break;
				p = nl + 2;
				size_t take = (size_t)sz;
				if (p + take > end) take = (size_t)(end - p);
				if (o + take > HTTP_RESP_MAX) take = HTTP_RESP_MAX - o;
				memcpy(http_body + o, p, take);
				o += take;
				p += sz + 2;
			}
			http_body[o] = 0;
		} else {
			size_t take = avail > HTTP_RESP_MAX ? HTTP_RESP_MAX : avail;
			memcpy(http_body, src, take);
			http_body[take] = 0;
		}
	}
	http_abort();
	H.done = 1;
	H.active = 0;
}
static void http_poll(short events) {
	if (!H.active) return;
	if (now_ms() >= H.deadline) { http_finish(1); return; }
	if (H.fd < 0) return;
	if (!H.connected) {
		if (!(events & POLLOUT)) return;	/* still connecting (deadline above) */
		int err = 0; socklen_t el = sizeof err;
		if (getsockopt(H.fd, SOL_SOCKET, SO_ERROR, &err, &el) != 0 || err) {
			H.status = 0; http_finish(0); return;
		}
		H.connected = 1;
	}
	if (events & POLLNVAL) { http_finish(0); return; }
	if (H.req_sent < H.req_len) {
		ssize_t n = write(H.fd, H.req + H.req_sent, H.req_len - H.req_sent);
		if (n > 0) H.req_sent += (size_t)n;
		else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) { http_finish(0); return; }
	}
	if (H.req_sent >= H.req_len) {
		char buf[4096];
		for (;;) {
			ssize_t n = recv(H.fd, buf, sizeof buf, 0);
			if (n > 0) {
				size_t room = HTTP_RESP_MAX - H.resp_len;
				size_t take = (size_t)n < room ? (size_t)n : room;
				memcpy(H.resp + H.resp_len, buf, take);
				H.resp_len += take;
				H.resp[H.resp_len] = 0;
				http_parse_headers();
				if (http_complete_body_ready()) { http_finish(0); return; }
				if (take < (size_t)n) { http_finish(0); return; }
				continue;
			}
			if (n == 0) { http_parse_headers(); http_finish(0); return; }
			if (errno == EINTR) continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) break;
			http_finish(0); return;
		}
	}
}
static short http_events(void) {
	if (!H.active || H.fd < 0) return 0;
	return (H.req_sent < H.req_len ? POLLOUT : 0) | POLLIN;
}
static void http_get(const char *host, const char *path, int timeout_ms) {
	char req[HTTP_REQ_MAX];
	int n = http_make_request(req, sizeof req, "GET", path);
	http_start(host, req, (size_t)n, timeout_ms);
}
static void http_post(const char *host, const char *path, int timeout_ms) {
	char req[HTTP_REQ_MAX];
	int n = http_make_request(req, sizeof req, "POST", path);
	http_start(host, req, (size_t)n, timeout_ms);
}

/* ---- XML helpers ---- */
static void xml_unescape(char *s) {
	char *r = s, *w = s;
	while (*r) {
		if (*r == '&') {
			const char *semi = strchr(r, ';');
			if (semi && (size_t)(semi - r) <= 10) {
				char ent[16];
				size_t el = (size_t)(semi - r) - 1;
				memcpy(ent, r + 1, el); ent[el] = 0;
				char rep = 0;
				if (!strcmp(ent, "amp")) rep = '&';
				else if (!strcmp(ent, "lt")) rep = '<';
				else if (!strcmp(ent, "gt")) rep = '>';
				else if (!strcmp(ent, "quot")) rep = '"';
				else if (!strcmp(ent, "apos")) rep = '\'';
				else if (ent[0] == '#') { long v = strtol(ent + 1, NULL, ent[1] == 'x' || ent[1] == 'X' ? 16 : 10); if (v > 0 && v < 128) rep = (char)v; }
				if (rep) { *w++ = rep; r = (char *)semi + 1; continue; }
			}
		}
		*w++ = *r++;
	}
	*w = 0;
}
/* Text of <tag>...</tag>, unescaped; 0 when found. */
static int xml_field(const char *xml, const char *tag, char *out, size_t cap) {
	char open[48];
	snprintf(open, sizeof open, "<%s>", tag);
	const char *p = strstr(xml, open);
	if (!p) return -1;
	p += strlen(open);
	char close[48];
	snprintf(close, sizeof close, "</%s>", tag);
	const char *e = strstr(p, close);
	if (!e) return -1;
	size_t n = (size_t)(e - p);
	if (n >= cap) n = cap - 1;
	memcpy(out, p, n); out[n] = 0;
	xml_unescape(out);
	return 0;
}
static void parse_device_info(struct roku *r, const char *xml) {
	char v[128];
	if (xml_field(xml, "serial-number", v, sizeof v) == 0 && v[0]) snprintf(r->serial, sizeof r->serial, "%s", v);
	if (xml_field(xml, "vendor-name", v, sizeof v) == 0) snprintf(r->vendor, sizeof r->vendor, "%s", v);
	if (xml_field(xml, "model-name", v, sizeof v) == 0) snprintf(r->model, sizeof r->model, "%s", v);
	char pm[32] = "";
	if (xml_field(xml, "power-mode", v, sizeof v) == 0) snprintf(pm, sizeof pm, "%s", v);
	if (!strcasecmp(pm, "PowerOn")) snprintf(r->power, sizeof r->power, "on");
	else if (!strcasecmp(pm, "Standby")) snprintf(r->power, sizeof r->power, "standby");
	else if (pm[0]) snprintf(r->power, sizeof r->power, "off");
	r->reachable = 1;
	/* TV or player: Roku TVs report device-type tv on newer OS; other
	 * brands (TCL, Hisense...) make Roku TVs under their own vendor name. */
	char dt[32] = "";
	if (xml_field(xml, "device-type", dt, sizeof dt) == 0 && dt[0])
		r->is_tv = !strcasecmp(dt, "tv") ? 1 : 0;
	else if (r->vendor[0] && strcasecmp(r->vendor, "Roku"))
		r->is_tv = 1;
	else if (strstr(r->model, " TV") || strstr(r->model, "TV "))
		r->is_tv = 1;
	if (!r->mac[0]) {
		if (xml_field(xml, "wifi-mac", v, sizeof v) == 0 && v[0]) {
			char norm[18];
			if (normalize_mac(v, norm) == 0) snprintf(r->mac, sizeof r->mac, "%s", norm);
		}
	}
	char user_name[80] = "";
	if (xml_field(xml, "user-device-name", user_name, sizeof user_name) == 0 && user_name[0]) {
		sanitize_text(user_name, sizeof user_name);
		if (!r->name[0] || !strcmp(r->name, "Roku")) snprintf(r->name, sizeof r->name, "%s", user_name);
	}
}
static int parse_apps(struct roku *r, const char *xml) {
	int n = 0;
	const char *p = xml;
	struct app fresh[APPS_MAX];
	(void)0;
	memset(fresh, 0, sizeof fresh);
	while (n < APPS_MAX) {
		const char *a = strstr(p, "<app ");
		if (!a) break;
		const char *gt = strchr(a, '>');
		if (!gt) break;
		char idbuf[32] = "";
		const char *idq = strstr(a, "id=\"");
		if (idq && idq < gt) {
			const char *q = idq + 4;
			size_t il = 0;
			while (*q && *q != '"' && il < sizeof idbuf - 1) idbuf[il++] = *q++;
			idbuf[il] = 0;
		}
		const char *end = strstr(gt, "</app>");
		if (!end) break;
		char title[80];
		size_t tl = (size_t)(end - (gt + 1));
		if (tl >= sizeof title) tl = sizeof title - 1;
		memcpy(title, gt + 1, tl); title[tl] = 0;
		xml_unescape(title);
		sanitize_text(title, sizeof title);
		p = end + 6;
		if (!idbuf[0] || !title[0]) continue;
		if (idbuf[0] == '0' && !idbuf[1]) continue;	/* placeholder rows */
		int dup = 0;
		for (int i = 0; i < n; i++) if (!strcmp(fresh[i].id, idbuf)) { dup = 1; break; }
		if (dup) continue;
		snprintf(fresh[n].id, sizeof fresh[n].id, "%s", idbuf);
		snprintf(fresh[n].title, sizeof fresh[n].title, "%s", title);
		format_app_cmd(title, fresh[n].cmd, fresh, n);
		n++;
	}
	if (n) {
		memcpy(r->apps, fresh, sizeof fresh);
		r->napps = n;
	}
	return n;
}
static void parse_active_app(struct roku *r, const char *xml) {
	const char *a = strstr(xml, "<app ");
	if (!a) return;
	const char *gt = strchr(a, '>');
	if (!gt) return;
	char idbuf[32] = "";
	const char *idq = strstr(a, "id=\"");
	if (idq && idq < gt) {
		const char *q = idq + 4;
		size_t il = 0;
		while (*q && *q != '"' && il < sizeof idbuf - 1) idbuf[il++] = *q++;
		idbuf[il] = 0;
	}
	const char *end = strstr(gt, "</app>");
	if (!end) return;
	char title[80];
	size_t tl = (size_t)(end - (gt + 1));
	if (tl >= sizeof title) tl = sizeof title - 1;
	memcpy(title, gt + 1, tl); title[tl] = 0;
	xml_unescape(title);
	sanitize_text(title, sizeof title);
	if (idbuf[0]) snprintf(r->app_id, sizeof r->app_id, "%s", idbuf);
	if (title[0]) snprintf(r->app_name, sizeof r->app_name, "%s", title);
}

/* ---- ECP keys ---- */
struct ecp_key { const char *id; const char *key; int phased; };
static const struct ecp_key ECP_KEYS[] = {
	{ "poweron", "PowerOn", 0 },
	{ "poweroff", "PowerOff", 0 },
	{ "home", "Home", 0 },
	{ "back", "Back", 0 },
	{ "select", "Select", 1 },
	{ "directionup", "Up", 1 },
	{ "directiondown", "Down", 1 },
	{ "directionleft", "Left", 1 },
	{ "directionright", "Right", 1 },
	{ "info", "Info", 0 },
	{ "search", "Search", 0 },
	{ "instantreplay", "InstantReplay", 0 },
	{ "backspace", "Backspace", 0 },
	{ "enter", "Enter", 0 },
	{ "playpause", "Play", 0 },
	{ "fastforward", "Fwd", 1 },
	{ "rewind", "Rev", 1 },
	{ "channelup", "ChannelUp", 1 },
	{ "channeldown", "ChannelDown", 1 },
	{ "volumeup", "VolumeUp", 1 },
	{ "volumedown", "VolumeDown", 1 },
	{ "mute", "VolumeMute", 0 },
	{ "findremote", "FindRemote", 0 },
	{ "inputtuner", "InputTuner", 0 },
	{ "inputhdmi1", "InputHDMI1", 0 },
	{ "inputhdmi2", "InputHDMI2", 0 },
	{ "inputhdmi3", "InputHDMI3", 0 },
	{ "inputhdmi4", "InputHDMI4", 0 },
	{ "inputav1", "InputAV1", 0 },
};
static const struct ecp_key *key_lookup(const char *norm_id) {
	for (size_t i = 0; i < sizeof ECP_KEYS / sizeof ECP_KEYS[0]; i++)
		if (!strcmp(ECP_KEYS[i].id, norm_id)) return &ECP_KEYS[i];
	return NULL;
}
/* "PowerOn" / "Input HDMI 1" / "directionup" -> "poweron" / "inputhdmi1" */
static void normalize_cmd(const char *in, char *out, size_t cap) {
	size_t o = 0;
	for (const char *p = in; *p && o + 1 < cap; p++) {
		unsigned char c = (unsigned char)*p;
		if (c == ' ' || c == '-') continue;
		out[o++] = (char)tolower(c);
	}
	out[o] = 0;
}
static void held_add(struct roku *r, const char *norm) {
	for (int i = 0; i < r->nheld; i++) if (!strcmp(r->held[i], norm)) return;
	if (r->nheld >= 8) return;
	snprintf(r->held[r->nheld++], sizeof r->held[0], "%s", norm);
}
static int held_has(const struct roku *r, const char *norm) {
	for (int i = 0; i < r->nheld; i++) if (!strcmp(r->held[i], norm)) return 1;
	return 0;
}
static void held_del(struct roku *r, const char *norm) {
	for (int i = 0; i < r->nheld; i++)
		if (!strcmp(r->held[i], norm)) { memmove(&r->held[i], &r->held[i + 1], sizeof r->held[0] * (r->nheld - i - 1)); r->nheld--; i--; }
}

static const char *MSG_BLOCKED =
	"The Roku rejected the key. On the Roku, turn on Settings > System > "
	"Advanced system settings > Control by mobile apps, then try again.";
static const char *MSG_UNREACHABLE =
	"The Roku isn't answering. Check it is on and on the same network as the hub.";
static const char *MSG_WAKE =
	"The Roku isn't answering. Wake it with its remote, or set its MAC address "
	"in the device settings so the hub can wake it over the network.";

/* ---- pair state ---- */
enum { P_IDLE, P_CONNECTING, P_PAIRED, P_FAILED };
static struct {
	int state;
	char tv_id[24];
	char host[32];
	char name[80];
	char error[200];
	int cancelled;
} pair_st;

/* ---- SSDP discovery ---- */
#define MAX_FOUND 16
static struct {
	int fd;
	long long until;
	long long next_probe;
	int searching;
	struct { char name[80]; char host[16]; char serial[40]; } found[MAX_FOUND];
	int nfound;
} disc;
static void found_add(const char *host, const char *serial) {
	for (int i = 0; i < disc.nfound; i++)
		if (!strcmp(disc.found[i].host, host)) return;
	if (disc.nfound >= MAX_FOUND) return;
	__typeof__(disc.found[0]) *f = &disc.found[disc.nfound];
	snprintf(f->host, sizeof f->host, "%s", host);
	snprintf(f->serial, sizeof f->serial, "%s", serial);
	if (serial[0]) {
		char tail[16];
		size_t sl = strlen(serial);
		snprintf(tail, sizeof tail, "%s", sl > 4 ? serial + sl - 4 : serial);
		snprintf(f->name, sizeof f->name, "Roku …%s", tail);
	} else snprintf(f->name, sizeof f->name, "Roku at %s", host);
	disc.nfound++;
}
static void ssdp_send_probe(void) {
	if (disc.fd < 0) return;
	static const char req[] =
		"M-SEARCH * HTTP/1.1\r\n"
		"Host: 239.255.255.250:1900\r\n"
		"Man: \"ssdp:discover\"\r\n"
		"MX: 2\r\n"
		"ST: roku:ecp\r\n\r\n";
	struct sockaddr_in sin;
	memset(&sin, 0, sizeof sin);
	sin.sin_family = AF_INET;
	sin.sin_port = htons(1900);
	inet_pton(AF_INET, "239.255.255.250", &sin.sin_addr);
	sendto(disc.fd, req, strlen(req), 0, (struct sockaddr *)&sin, sizeof sin);
}
static int header_value_ci(const char *msg, size_t len, const char *name, char *out, size_t cap) {
	size_t nlen = strlen(name);
	for (size_t i = 0; i + nlen < len; i++) {
		if (i && msg[i - 1] != '\n') continue;
		if (strncasecmp(msg + i, name, nlen)) continue;
		const char *v = msg + i + nlen;
		if (*v != ':') continue;
		v++;
		while (v < msg + len && (*v == ' ' || *v == '\t')) v++;
		size_t o = 0;
		while (v < msg + len && *v != '\r' && *v != '\n' && v[-0] && o + 1 < cap) out[o++] = *v++;
		out[o] = 0;
		return 0;
	}
	return -1;
}
static void ssdp_read(void) {
	char buf[2048];
	for (;;) {
		struct sockaddr_in from;
		socklen_t fl = sizeof from;
		ssize_t n = recvfrom(disc.fd, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
		if (n <= 0) break;
		buf[n] = 0;
		char st[64] = "", usn[128] = "", loc[128] = "";
		if (header_value_ci(buf, (size_t)n, "ST", st, sizeof st) < 0 &&
		    header_value_ci(buf, (size_t)n, "NT", st, sizeof st) < 0) continue;
		if (strcasecmp(st, "roku:ecp")) continue;
		char host[16] = "";
		if (header_value_ci(buf, (size_t)n, "LOCATION", loc, sizeof loc) == 0) {
			const char *p = strstr(loc, "://");
			if (p) {
				p += 3;
				size_t o = 0;
				while (*p && *p != ':' && *p != '/' && o < sizeof host - 1) host[o++] = *p++;
				host[o] = 0;
			}
		}
		if (!valid_ipv4(host)) {
			/* fall back to the sender address */
			snprintf(host, sizeof host, "%s", inet_ntoa(from.sin_addr));
		}
		char serial[40] = "";
		if (header_value_ci(buf, (size_t)n, "USN", usn, sizeof usn) == 0) {
			const char *p = strstr(usn, "roku:ecp:");
			if (p) snprintf(serial, sizeof serial, "%s", p + strlen("roku:ecp:"));
		}
		found_add(host, serial);
	}
}
static void discover_tick(long long now) {
	if (!disc.searching) return;
	if (disc.fd < 0) {
		disc.fd = socket(AF_INET, SOCK_DGRAM, 0);
		if (disc.fd >= 0) {
			int one = 1;
			setsockopt(disc.fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
			int flags = fcntl(disc.fd, F_GETFL, 0);
			fcntl(disc.fd, F_SETFL, flags | O_NONBLOCK);
			struct sockaddr_in sin;
			memset(&sin, 0, sizeof sin);
			sin.sin_family = AF_INET;
			sin.sin_addr.s_addr = htonl(INADDR_ANY);
			sin.sin_port = 0;
			if (bind(disc.fd, (struct sockaddr *)&sin, sizeof sin) != 0) { close(disc.fd); disc.fd = -1; }
		}
	}
	if (disc.fd >= 0 && now >= disc.next_probe) {
		ssdp_send_probe();
		disc.next_probe = now + 900;
	}
	if (disc.fd >= 0) ssdp_read();
	if (now >= disc.until) {
		disc.searching = 0;
		if (disc.fd >= 0) { close(disc.fd); disc.fd = -1; }
	}
}
static void reply_discover(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "{\"searching\":%s,\"found\":[", disc.searching ? "true" : "false");
	int first = 1;
	for (int i = 0; i < disc.nfound; i++) {
		const char *paired = "";
		/* a serial match outranks a host match */
		for (int k = 0; k < MAX_ROKUS; k++)
			if (roks[k].used && disc.found[i].serial[0] && !strcmp(roks[k].serial, disc.found[i].serial))
				paired = roks[k].id;
		if (!paired[0])
			for (int k = 0; k < MAX_ROKUS; k++)
				if (roks[k].used && !strcmp(roks[k].host, disc.found[i].host))
					paired = roks[k].id;
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, disc.found[i].name);
		sb(&s, ",\"host\":\"%s\",\"serial\":", disc.found[i].host);
		sb_str(&s, disc.found[i].serial);
		sb(&s, ",\"paired\":\"%s\"}", paired);
		first = 0;
	}
	sb(&s, "]}");
	reply_result_buf(id_raw, &s);
	sb_free(&s);
}

/* ---- jobs: one hub request at a time ---- */
enum { J_NONE, J_SEND, J_STATE_ONE, J_PAIR, J_REFRESH, J_SETTINGS_APPLY, J_UNPAIR };
enum { ST_START, ST_HTTP1, ST_HTTP2, ST_BROKER1, ST_BROKER2, ST_BROKER3, ST_ACT };
struct job {
	int kind;
	int stage;
	char id_raw[24];
	char dev[24];
	char cmd[160];
	char phase[16];
	char host[32];
	char mac[18];
	char name[80];
	char cfg_host[16];
	char cfg_mac[18];
	char cfg_name[80];
	int has_mac_field;
	int has_host_field;
	int revision;		/* -1 = absent */
	char scratch_host[16];
};
static struct job job;
static char *queue_frames[QUEUE_MAX];
static int queue_n;
static char health_wait_id[24];
static long long health_wait_until;
static int health_held_sent;

static void job_clear(void) { memset(&job, 0, sizeof job); job.kind = J_NONE; job.stage = ST_START; job.revision = -1; }
static void job_reply_error(const char *code, const char *msg) { reply_error(job.id_raw, code, msg); }
static void job_reply_result(const char *obj) { reply_result(job.id_raw, obj); }

static void save_chain_start(int also_apps_for_dev);
static void job_step(void);

/* vault.set for "devices" then (optionally) one device's apps; the job's
 * stage machine continues in ST_BROKER1/ST_BROKER2 via broker replies. */
static int also_apps_pending;
static void save_chain_start(int also_apps_for_dev) {
	also_apps_pending = also_apps_for_dev;
	if (minor_ver < 1) {
		/* No brokered calls at minor 0: persistence is best-effort only,
		 * so walk the job past its save stages right away. */
		broker_timed_out = 1;
		broker_reply[0] = 0;
		job_step();
		broker_timed_out = 0;
		return;
	}
	size_t len = 0;
	char *data = devices_serialize(&len);
	if (!data) { broker_timed_out = 1; broker_reply[0] = 0; job_step(); broker_timed_out = 0; return; }
	struct sbuf s;
	sb_init(&s, 2048 + len * 2 + 64);
	sb(&s, "{\"key\":\"" DEVICES_KEY "\",\"encoding\":\"base64\",\"data\":\"");
	{
		char *b64 = (char *)malloc(((len + 2) / 3) * 4 + 1);
		if (b64) { b64_encode(b64, (const unsigned char *)data, len); sb(&s, "%s", b64); free(b64); }
	}
	sb(&s, "\"}");
	free(data);
	if (s.over) { sb_free(&s); broker_timed_out = 1; broker_reply[0] = 0; job_step(); broker_timed_out = 0; return; }
	broker_send("vault.set", s.b);
	sb_free(&s);
}
/* Called from a job's ST_BROKER1 stage when the devices save answers:
 * sends the apps save when one is pending (returns 0, stage becomes
 * ST_BROKER2) or reports the chain done (returns 1). */
static int save_advance(void) {
	if (also_apps_pending) {
		also_apps_pending = 0;
		struct roku *r = roku_by_id(job.dev);
		if (r && minor_ver >= 1) {
			char key[40];
			apps_key(r, key, sizeof key);
			size_t len = 0;
			char *data = apps_serialize(r, &len);
			struct sbuf s;
			sb_init(&s, 2048 + len * 2 + 64);
			sb(&s, "{\"key\":");
			sb_str(&s, key);
			sb(&s, ",\"encoding\":\"base64\",\"data\":\"");
			{
				char *b64 = (char *)malloc(((len + 2) / 3) * 4 + 1);
				if (b64) { b64_encode(b64, (const unsigned char *)(data ? data : ""), len); sb(&s, "%s", b64); free(b64); }
			}
			sb(&s, "\"}");
			free(data);
			if (!s.over) broker_send("vault.set", s.b);
			sb_free(&s);
			job.stage = ST_BROKER2;
			return 0;
		}
	}
	return 1;
}
/* broker reply helpers: result object range inside broker_reply */
static const char *broker_result_obj(size_t *len_out) {
	const char *ve = NULL;
	const char *v = j_obj_find(broker_reply, broker_reply + strlen(broker_reply), "result", &ve);
	if (!v) { *len_out = 0; return NULL; }
	*len_out = (size_t)(ve - v);
	return v;
}
static int broker_was_ok(void) {
	if (broker_timed_out) return 0;
	return strstr(broker_reply, "\"result\"") != NULL;
}

/* ---- per-kind job steps ---- */
static void send_step(void);
static void pair_step(void);
static void refresh_step(void);
static void state_one_step(void);
static void settings_apply_step(void);
static void unpair_step(void);

static void job_step(void) {
	if (job.kind == J_NONE) return;
	switch (job.kind) {
		case J_SEND: send_step(); break;
		case J_PAIR: pair_step(); break;
		case J_REFRESH: refresh_step(); break;
		case J_STATE_ONE: state_one_step(); break;
		case J_SETTINGS_APPLY: settings_apply_step(); break;
		case J_UNPAIR: unpair_step(); break;
		default: job_clear(); break;
	}
}

/* Send: resolve device+command, run one HTTP post (plus the WoL detour
 * for Power On against a device that is not answering). */
static void send_step(void) {
	struct roku *r = roku_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && valid_ipv4(job.cfg_host)) {
			/* Generic-path device this worker has never paired: adopt
			 * the configuration the hub sent with the command. */
			if (roku_count() >= MAX_ROKUS) { job_reply_error("failed", "This hub already has 8 Rokus."); job_clear(); return; }
			for (int i = 0; i < MAX_ROKUS; i++) if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			snprintf(r->id, sizeof r->id, "%s", job.dev);
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.cfg_mac);
			if (job.cfg_name[0]) { snprintf(r->name, sizeof r->name, "%s", job.cfg_name); sanitize_text(r->name, sizeof r->name); }
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Roku");
			job.stage = ST_BROKER1;
			save_chain_start(0);
			return;
		}
		if (!r) { job_reply_error("invalid", "No such Roku device."); job_clear(); return; }
		job.stage = ST_HTTP1;
		/* fall through */
	} else if (job.stage == ST_BROKER1) {
		/* adoption save finished (best effort); continue to the HTTP */
		job.stage = ST_HTTP1;
	} else if (job.stage != ST_HTTP1) {
		job_clear();
		return;
	}
	/* ST_HTTP1 entry: build and start the request once. */
	if (job.scratch_host[0]) { job_clear(); return; }	/* already started */
	char base[160];
	snprintf(base, sizeof base, "%s", job.cmd);
	char *colon = strchr(base, ':');
	int dir = 0;	/* 0 fire (keypress), 1 press/hold (keydown), 2 release (keyup) */
	if (colon && strncmp(base, "app:", 4)) {
		*colon = 0;
		dir = !strcasecmp(colon + 1, "start") ? 1 : !strcasecmp(colon + 1, "end") ? 2 : 0;
	} else if (!strcmp(job.phase, "press") || !strcmp(job.phase, "hold")) dir = 1;
	else if (!strcmp(job.phase, "release")) dir = 2;
	char norm[64];
	normalize_cmd(base, norm, sizeof norm);
	snprintf(job.scratch_host, sizeof job.scratch_host, "%s", norm);
	if (!strncmp(job.cmd, "app:", 4)) {
		const char *aid = job.cmd + 4;
		int ok = aid[0] != 0;
		for (const char *q = aid; *q; q++) if (!isalnum((unsigned char)*q) && *q != '_' && *q != '-') ok = 0;
		if (!ok || strlen(aid) > 31) { job_reply_error("invalid", "Unknown Roku command."); job_clear(); return; }
		char path[128];
		snprintf(path, sizeof path, "/launch/%s", aid);
		http_post(r->host, path, HTTP_TIMEOUT_MS);
	} else {
		const struct ecp_key *ek = key_lookup(norm);
		if (!ek) { job_reply_error("invalid", "Unknown Roku command."); job_clear(); return; }
		if (dir == 1 && held_has(r, norm) && !strcmp(job.phase, "hold")) {
			job_reply_result("{\"outcome\":\"sent\"}");
			job_clear();
			return;
		}
		if (dir == 2 && !held_has(r, norm)) {
			job_reply_result("{\"outcome\":\"sent\"}");
			job_clear();
			return;
		}
		const char *verb = dir == 1 ? "keydown" : dir == 2 ? "keyup" : "keypress";
		char path[128];
		snprintf(path, sizeof path, "/%s/%s", verb, ek->key);
		int is_on = !strcmp(norm, "poweron");
		http_post(r->host, path, is_on && dir == 0 ? POWERON_TIMEOUT_MS : HTTP_TIMEOUT_MS);
		if (dir == 1) held_add(r, norm);
		if (dir == 2) held_del(r, norm);
	}
	job.stage = ST_HTTP2;
}
static void send_http_done(void) {
	struct roku *r = roku_by_id(job.dev);
	char norm[64];
	snprintf(norm, sizeof norm, "%s", job.scratch_host);
	const struct ecp_key *ek = key_lookup(norm);
	int is_launch = !strncmp(job.cmd, "app:", 4);
	int status = H.status;
	if (!r) { job_clear(); return; }
	if (status >= 200 && status < 300) {
		r->reachable = 1;
		r->keys_sent++;
		r->last_err[0] = 0;
		if (ek && !strcmp(norm, "poweron")) snprintf(r->power, sizeof r->power, "on");
		if (ek && !strcmp(norm, "poweroff")) snprintf(r->power, sizeof r->power, "off");
		if (is_launch) {
			const char *aid = job.cmd + 4;
			snprintf(r->app_id, sizeof r->app_id, "%s", aid);
			r->app_name[0] = 0;
			for (int i = 0; i < r->napps; i++)
				if (!strcmp(r->apps[i].id, aid)) { snprintf(r->app_name, sizeof r->app_name, "%s", r->apps[i].title); break; }
		}
		job_reply_result("{\"outcome\":\"sent\"}");
		emit_state_changed(r);
		job_clear();
		return;
	}
	if (status == 401 || status == 403) {
		set_err(r, MSG_BLOCKED);
		job_reply_error("unavailable", MSG_BLOCKED);
		job_clear();
		return;
	}
	/* transport failure (status 0) or other HTTP error */
	if (ek && !strcmp(norm, "poweron") && status == 0 && r->mac[0] && minor_ver >= 1) {
		/* Wake-on-LAN detour: queue the magic packet via the broker. */
		struct sbuf s;
		sb_init(&s, 256);
		sb(&s, "{\"mac\":");
		sb_str(&s, r->mac);
		sb(&s, "}");
		broker_send("system.wol", s.b);
		sb_free(&s);
		job.stage = ST_BROKER2;
		return;
	}
	r->reachable = 0;
	if (ek && !strcmp(norm, "poweron")) set_err(r, MSG_WAKE);
	else set_err(r, MSG_UNREACHABLE);
	if (is_launch && status == 404) set_err(r, "That app is no longer installed on the Roku.");
	job_reply_error("unavailable", r->last_err);
	job_clear();
}
static void wol_done(void) {
	struct roku *r = roku_by_id(job.dev);
	if (r) {
		r->keys_sent++;
		snprintf(r->power, sizeof r->power, "on");
		r->last_err[0] = 0;
	}
	job_reply_result("{\"outcome\":\"sent\"}");
	if (r) emit_state_changed(r);
	job_clear();
}

/* state.get for one device: refresh from /query/device-info. */
static void state_one_step(void) {
	struct roku *r = roku_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Roku device."); job_clear(); return; }
		http_get(r->host, "/query/device-info", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (H.status >= 200 && H.status < 300 && strstr(http_body, "<device-info")) {
			parse_device_info(r, http_body);
			http_get(r->host, "/query/active-app", 1200);
			job.stage = ST_HTTP2;
			return;
		}
		r->reachable = 0;
		set_err(r, MSG_UNREACHABLE);
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb_roku(&s, r, 0);
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (H.status >= 200 && H.status < 300) parse_active_app(r, http_body);
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb_roku(&s, r, APPS_MAX);
		if (s.over) { s.n = 0; s.over = 0; if (s.b) s.b[0] = 0; sb_roku(&s, r, 0); }
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	job_clear();
}

/* pair.start: probe /query/device-info, then /query/apps, then save. */
static struct roku pair_probe;
static void pair_step(void) {
	struct roku *r = NULL;
	if (job.stage == ST_START) {
		http_get(job.scratch_host, "/query/device-info", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (!(H.status >= 200 && H.status < 300) || !strstr(http_body, "<device-info")) {
			pair_st.state = P_FAILED;
			if (H.status == 0)
				snprintf(pair_st.error, sizeof pair_st.error,
					"The Roku at %s isn't answering. Check it is on, on the same network as the hub, and the address is right.", job.scratch_host);
			else
				snprintf(pair_st.error, sizeof pair_st.error,
					"That address doesn't answer like a Roku. Check the IPv4 address.");
			job_clear();
			return;
		}
		memset(&pair_probe, 0, sizeof pair_probe);
		pair_probe.is_tv = -1;
		snprintf(pair_probe.power, sizeof pair_probe.power, "unknown");
		snprintf(pair_probe.host, sizeof pair_probe.host, "%s", job.scratch_host);
		if (job.mac[0]) snprintf(pair_probe.mac, sizeof pair_probe.mac, "%s", job.mac);
		parse_device_info(&pair_probe, http_body);
		http_get(pair_probe.host, "/query/apps", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		r = roku_by_serial(pair_probe.serial);
		if (!r) r = roku_by_host(pair_probe.host);
		if (!r) {
			if (roku_count() >= MAX_ROKUS) {
				pair_st.state = P_FAILED;
				snprintf(pair_st.error, sizeof pair_st.error, "This hub already has 8 Rokus.");
				job_clear();
				return;
			}
			for (int i = 0; i < MAX_ROKUS; i++) if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			make_roku_id(pair_probe.serial, r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", pair_probe.host);
		if (pair_probe.serial[0]) snprintf(r->serial, sizeof r->serial, "%s", pair_probe.serial);
		if (pair_probe.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", pair_probe.mac);
		if (pair_probe.vendor[0]) snprintf(r->vendor, sizeof r->vendor, "%s", pair_probe.vendor);
		if (pair_probe.model[0]) snprintf(r->model, sizeof r->model, "%s", pair_probe.model);
		if (pair_probe.is_tv >= 0) r->is_tv = pair_probe.is_tv;
		snprintf(r->power, sizeof r->power, "%s", pair_probe.power);
		if (H.status >= 200 && H.status < 300) parse_apps(r, http_body);
		/* name: what the user typed, else the Roku's own name, else keep */
		if (job.name[0] && strcmp(job.name, "Roku"))
			snprintf(r->name, sizeof r->name, "%s", job.name);
		else if (pair_probe.name[0])
			snprintf(r->name, sizeof r->name, "%s", pair_probe.name);
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Roku");
		sanitize_text(r->name, sizeof r->name);
		r->reachable = 1;
		r->last_err[0] = 0;
		snprintf(job.dev, sizeof job.dev, "%s", r->id);
		if (!r->mac[0] && minor_ver >= 1) {
			struct sbuf s;
			sb_init(&s, 256);
			sb(&s, "{\"ip\":");
			sb_str(&s, r->host);
			sb(&s, "}");
			broker_send("system.arp", s.b);
			sb_free(&s);
			job.stage = ST_BROKER3;
			return;
		}
		job.stage = ST_BROKER1;
		save_chain_start(1);
		return;
	}
	if (job.stage == ST_BROKER3) {
		/* ARP answer: fill the MAC when the hub knows it */
		struct roku *rr = roku_by_id(job.dev);
		if (rr && broker_was_ok()) {
			size_t rl = 0;
			const char *res = broker_result_obj(&rl);
			if (res) {
				char mac[32] = "", norm[18];
				int found = 0;
				j_obj_bool(res, res + rl, "found", &found);
				if (found && j_obj_str(res, res + rl, "mac", mac, sizeof mac) == 0 &&
				    normalize_mac(mac, norm) == 0)
					snprintf(rr->mac, sizeof rr->mac, "%s", norm);
			}
		}
		job.stage = ST_BROKER1;
		save_chain_start(1);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance()) return;	/* apps save in flight */
		struct roku *rr = roku_by_id(job.dev);
		pair_st.cancelled = 0;
		if (rr) {
			pair_st.state = P_PAIRED;
			snprintf(pair_st.tv_id, sizeof pair_st.tv_id, "%s", rr->id);
			snprintf(pair_st.name, sizeof pair_st.name, "%s", rr->name);
			pair_st.error[0] = 0;
			logmsg("paired %s (%s) at %s, %d app(s)", rr->id, rr->name, rr->host, rr->napps);
		} else pair_st.state = P_IDLE;
		job_clear();
		return;
	}
	if (job.stage == ST_BROKER2) {
		struct roku *rr = roku_by_id(job.dev);
		pair_st.cancelled = 0;
		if (rr) {
			pair_st.state = P_PAIRED;
			snprintf(pair_st.tv_id, sizeof pair_st.tv_id, "%s", rr->id);
			snprintf(pair_st.name, sizeof pair_st.name, "%s", rr->name);
			pair_st.error[0] = 0;
			logmsg("paired %s (%s) at %s, %d app(s)", rr->id, rr->name, rr->host, rr->napps);
		} else pair_st.state = P_IDLE;
		job_clear();
		return;
	}
	job_clear();
}

/* action refresh_choices: device-info + apps, persist apps. */
static void refresh_step(void) {
	struct roku *r = roku_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Roku device."); job_clear(); return; }
		http_get(r->host, "/query/device-info", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (!(H.status >= 200 && H.status < 300) || !strstr(http_body, "<device-info")) {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
			job_reply_error("unavailable", MSG_UNREACHABLE);
			job_clear();
			return;
		}
		parse_device_info(r, http_body);
		http_get(r->host, "/query/apps", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (H.status >= 200 && H.status < 300) parse_apps(r, http_body);
		job.stage = ST_BROKER1;
		save_chain_start(1);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance()) return;	/* apps save in flight */
	}
	if (job.stage == ST_BROKER2) {
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb(&s, "{\"roku\":");
		sb_roku(&s, r, APPS_MAX);
		if (s.over) { s.n = 0; s.over = 0; if (s.b) s.b[0] = 0; sb(&s, "{\"roku\":"); sb_roku(&s, r, 0); }
		sb(&s, "}");
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	job_clear();
}

/* settings.apply: update host/mac/name, save devices. */
static void settings_apply_step(void) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(0);
		return;
	}
	if (job.stage == ST_BROKER1) {
		/* answer whether or not the save confirmed: the write is queued
		 * with the hub either way, and the next read shows the truth */
		reply_result(job.id_raw, "{}");
		job_clear();
		return;
	}
	job_clear();
}
static void unpair_step(void) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(0);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (minor_ver < 1) { reply_result(job.id_raw, "{}"); job_clear(); return; }
		char key[40];
		snprintf(key, sizeof key, "apps-%s", job.dev);
		struct sbuf s;
		sb_init(&s, 256);
		vault_params_str(&s, key, NULL);
		broker_send("vault.delete", s.b);
		sb_free(&s);
		job.stage = ST_BROKER2;
		return;
	}
	if (job.stage == ST_BROKER2) {
		reply_result(job.id_raw, "{}");
		job_clear();
		return;
	}
	job_clear();
}

/* HTTP completion dispatch to the active job. */
static void http_done_dispatch(void) {
	if (job.kind == J_SEND && job.stage == ST_HTTP2) { send_http_done(); return; }
	if (job.kind == J_NONE) return;
	job_step();
}

/* broker reply dispatch: the vault load or the active job. */
static int load_stage;	/* 0 = devices, 1.. = apps per index, -1 = done */
static void vault_load_continue(void);
static void broker_reply_dispatch(void) {
	if (broker_purpose == 1) { broker_purpose = 0; vault_load_continue(); return; }
	if (job.kind == J_SEND && job.stage == ST_BROKER2) { wol_done(); return; }
	if (job.kind != J_NONE) job_step();
	/* stray replies are dropped */
}

/* ---- vault load ---- */
static void devices_parse(const char *text) {
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[512];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len); line[len] = 0;
		char *fields[7];
		int nf = 0;
		fields[nf++] = line;
		for (char *q = line; *q && nf < 7; q++)
			if (*q == '\t') { *q = 0; fields[nf++] = q + 1; }
		if (nf >= 3 && roku_count() < MAX_ROKUS) {
			struct roku *r = NULL;
			for (int i = 0; i < MAX_ROKUS; i++) if (!roks[i].used) { r = &roks[i]; break; }
			if (r) {
				memset(r, 0, sizeof *r);
				r->used = 1;
				r->is_tv = -1;
				snprintf(r->power, sizeof r->power, "unknown");
				snprintf(r->id, sizeof r->id, "%s", fields[0]);
				snprintf(r->host, sizeof r->host, "%s", fields[1]);
				snprintf(r->mac, sizeof r->mac, "%s", nf > 2 ? fields[2] : "");
				snprintf(r->name, sizeof r->name, "%s", nf > 3 ? fields[3] : "Roku");
				snprintf(r->serial, sizeof r->serial, "%s", nf > 4 ? fields[4] : "");
				snprintf(r->vendor, sizeof r->vendor, "%s", nf > 5 ? fields[5] : "");
				snprintf(r->model, sizeof r->model, "%s", nf > 6 ? fields[6] : "");
				sanitize_text(r->name, sizeof r->name);
				if (!valid_ipv4(r->host)) r->used = 0;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
}
static void apps_parse(struct roku *r, const char *text) {
	r->napps = 0;
	const char *p = text;
	while (*p && r->napps < APPS_MAX) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[192];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len); line[len] = 0;
		char *tab = strchr(line, '\t');
		if (tab) {
			*tab = 0;
			struct app *a = &r->apps[r->napps];
			snprintf(a->id, sizeof a->id, "%s", line);
			snprintf(a->title, sizeof a->title, "%s", tab + 1);
			sanitize_text(a->title, sizeof a->title);
			if (a->id[0] && a->title[0]) {
				format_app_cmd(a->title, a->cmd, r->apps, r->napps);
				r->napps++;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
}
static void vault_load_start(void) {
	if (minor_ver < 1) { vault_loaded = 1; return; }
	load_stage = 0;
	struct sbuf s;
	sb_init(&s, 256);
	sb(&s, "{\"key\":\"" DEVICES_KEY "\",\"encoding\":\"base64\"}");
	broker_purpose = 1;
	broker_send("vault.get", s.b);
	sb_free(&s);
}
static int load_apps_idx = -1;	/* slot whose apps fetch is in flight, -1 none */
static void vault_load_apps_next(void) {
	while (load_apps_idx + 1 < MAX_ROKUS && !roks[load_apps_idx + 1].used) load_apps_idx++;
	load_apps_idx++;
	if (load_apps_idx >= MAX_ROKUS) {
		load_apps_idx = -1;
		load_stage = -1;
		vault_loaded = 1;
		if (health_wait_id[0] && !health_held_sent) {
			reply_result(health_wait_id, "{\"ready\":true}");
			health_held_sent = 1;
			health_wait_id[0] = 0;
		}
		return;
	}
	char key[40];
	apps_key(&roks[load_apps_idx], key, sizeof key);
	struct sbuf s;
	sb_init(&s, 256);
	sb(&s, "{\"key\":");
	sb_str(&s, key);
	sb(&s, ",\"encoding\":\"base64\"}");
	broker_purpose = 1;
	broker_send("vault.get", s.b);
	sb_free(&s);
}
static void vault_load_continue(void) {
	if (load_stage == 0) {
		if (broker_was_ok()) {
			size_t rl = 0;
			const char *res = broker_result_obj(&rl);
			char data[FRAME_MAX];
			if (res && vault_result_text(res, rl, data, sizeof data) == 0 && data[0])
				devices_parse(data);
		}
		load_stage = 1;
		load_apps_idx = -1;
		vault_load_apps_next();
		return;
	}
	/* apps reply for load_apps_idx */
	if (load_apps_idx >= 0 && roks[load_apps_idx].used && broker_was_ok()) {
		size_t rl = 0;
		const char *res = broker_result_obj(&rl);
		char data[FRAME_MAX];
		if (res && vault_result_text(res, rl, data, sizeof data) == 0)
			apps_parse(&roks[load_apps_idx], data);
	}
	vault_load_apps_next();
}

/* ---- hub request handling ---- */
static void handle_state_all(const char *id_raw) {
	static const int limits[] = { APPS_MAX, 24, 8, 0 };
	struct sbuf s;
	sb_init(&s, FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		s.n = 0; s.over = 0; if (s.b) s.b[0] = 0;
		sb(&s, "{\"version\":\"%s\",\"roks\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_ROKUS; i++) {
			if (!roks[i].used) continue;
			if (!first) sb(&s, ",");
			sb_roku(&s, &roks[i], limits[pass]);
			first = 0;
		}
		sb(&s, "]}");
		if (!s.over) break;
	}
	reply_result_buf(id_raw, &s);
	sb_free(&s);
}
static void pair_json_reply(const char *id_raw) {
	static const char *PSTATE[] = { "idle", "connecting", "paired", "failed" };
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair_st.state], pair_st.tv_id, pair_st.host);
	sb_str(&s, pair_st.name);
	sb(&s, ",\"paired\":%s,\"error\":", pair_st.tv_id[0] && roku_by_id(pair_st.tv_id) ? "true" : "false");
	sb_str(&s, pair_st.error);
	sb(&s, "}");
	reply_result_buf(id_raw, &s);
	sb_free(&s);
}
static void on_hello(const char *id_raw, const char *params, const char *pend) {
	int major = 0, max_minor = 0;
	char entropy[80] = "";
	j_obj_int(params, pend, "major", &major);
	j_obj_int(params, pend, "maxMinor", &max_minor);
	if (major != 1) { reply_error(id_raw, "unsupported", "Protocol major 1 only."); return; }
	minor_ver = max_minor >= 1 ? 1 : 0;
	if (minor_ver >= 1 && j_obj_str(params, pend, "entropy", entropy, sizeof entropy) == 0) {
		unsigned char seed[32];
		if (hex_decode32(entropy, seed) == 0) rng_seed(seed, sizeof seed);
		secure_zero(seed, sizeof seed);
		secure_zero(entropy, sizeof entropy);
	}
	char res[48];
	snprintf(res, sizeof res, "{\"major\":1,\"minor\":%d}", minor_ver);
	reply_result(id_raw, res);
	vault_load_start();
}
/* settings validation shared by validate/apply: fills job fields from the
 * device named in dev when present (host/mac/name fall back to stored). */
static const char *read_job_values(struct job *j, const char *params, const char *pend, struct roku *existing) {
	j->host[0] = 0; j->mac[0] = 0; j->name[0] = 0;
	p_str(params, pend, "host", j->host, sizeof j->host);
	j->has_host_field = j->host[0] != 0;
	j->has_mac_field = p_find(params, pend, "mac", NULL) != NULL;
	if (j->has_mac_field) p_str(params, pend, "mac", j->mac, sizeof j->mac);
	p_str(params, pend, "name", j->name, sizeof j->name);
	if (existing) {
		if (!j->host[0]) snprintf(j->host, sizeof j->host, "%s", existing->host);
		if (!j->has_mac_field) snprintf(j->mac, sizeof j->mac, "%s", existing->mac);
		if (!j->name[0]) snprintf(j->name, sizeof j->name, "%s", existing->name);
	}
	if (!valid_ipv4(j->host)) return "Enter the Roku's IPv4 address, such as 192.168.1.40.";
	char norm[18];
	if (j->mac[0] && normalize_mac(j->mac, norm) < 0)
		return "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
	if (j->mac[0]) snprintf(j->mac, sizeof j->mac, "%s", norm);
	return NULL;
}
static int enqueue_frame(const char *frame, size_t len) {
	if (queue_n >= QUEUE_MAX) return 0;
	char *copy = (char *)malloc(len + 1);
	if (!copy) return 0;
	memcpy(copy, frame, len);
	copy[len] = 0;
	queue_frames[queue_n++] = copy;
	return 1;
}
static void start_job_from_frame(char *frame) {
	const char *end = frame + strlen(frame);
	const char *ve = NULL, *iv = j_obj_find(frame, end, "id", &ve);
	char id_raw[24] = "";
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
	}
	const char *pend = NULL;
	const char *params = j_obj_find(frame, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }
	char method[40] = "";
	j_obj_str(frame, end, "method", method, sizeof method);

	job_clear();
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	p_dev_id(params, pend, job.dev, sizeof job.dev);

	if (!strcmp(method, "send")) {
		job.kind = J_SEND;
		j_obj_str(params, pend, "commandId", job.cmd, sizeof job.cmd);
		if (!job.cmd[0]) j_obj_str(params, pend, "command", job.cmd, sizeof job.cmd);
		j_obj_str(params, pend, "phase", job.phase, sizeof job.phase);
		if (!job.phase[0]) snprintf(job.phase, sizeof job.phase, "fire");
		cfg_str(params, pend, "host", job.cfg_host, sizeof job.cfg_host);
		cfg_str(params, pend, "mac", job.cfg_mac, sizeof job.cfg_mac);
		cfg_str(params, pend, "name", job.cfg_name, sizeof job.cfg_name);
		job_step();
	} else if (!strcmp(method, "state.get")) {
		/* deviceId present here (no-id handled immediately) */
		job.kind = J_STATE_ONE;
		job_step();
	} else if (!strcmp(method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", mac[32] = "", name[80] = "";
		p_str(params, pend, "host", host, sizeof host);
		p_str(params, pend, "mac", mac, sizeof mac);
		p_str(params, pend, "name", name, sizeof name);
		if (!valid_ipv4(host)) {
			reply_error(id_raw, "invalid", "Enter the Roku's IPv4 address, such as 192.168.1.40.");
			job_clear();
			return;
		}
		char norm[18];
		if (mac[0] && normalize_mac(mac, norm) < 0) {
			reply_error(id_raw, "invalid", "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.");
			job_clear();
			return;
		}
		pair_st.state = P_CONNECTING;
		pair_st.cancelled = 0;
		pair_st.error[0] = 0;
		pair_st.tv_id[0] = 0;
		snprintf(pair_st.host, sizeof pair_st.host, "%s", host);
		snprintf(pair_st.name, sizeof pair_st.name, "%s", name[0] ? name : "Roku");
		sanitize_text(pair_st.name, sizeof pair_st.name);
		snprintf(job.scratch_host, sizeof job.scratch_host, "%s", host);
		snprintf(job.mac, sizeof job.mac, "%s", mac[0] ? norm : "");
		snprintf(job.name, sizeof job.name, "%s", pair_st.name);
		pair_json_reply(id_raw);	/* connecting; pair.status carries the outcome */
		job_step();
	} else if (!strcmp(method, "action")) {
		char action[24] = "";
		j_obj_str(params, pend, "action", action, sizeof action);
		if (action[0] && strcmp(action, "refresh_choices")) {
			reply_error(id_raw, "unsupported", "Unknown action.");
			job_clear();
			return;
		}
		job.kind = J_REFRESH;
		job_step();
	} else if (!strcmp(method, "settings.apply")) {
		struct roku *existing = roku_by_id(job.dev);
		int rev = 0;
		if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			reply_error(id_raw, "conflict", "The Roku settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { reply_error(id_raw, "invalid", bad); job_clear(); return; }
		struct roku *r = existing;
		if (!r) {
			if (roku_count() >= MAX_ROKUS) { reply_error(id_raw, "conflict", "This hub already has 8 Rokus."); job_clear(); return; }
			for (int i = 0; i < MAX_ROKUS; i++) if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			if (job.dev[0]) snprintf(r->id, sizeof r->id, "%s", job.dev);
			else make_roku_id("", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.has_mac_field) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		else if (!r->mac[0] && job.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		if (job.name[0]) { snprintf(r->name, sizeof r->name, "%s", job.name); sanitize_text(r->name, sizeof r->name); }
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Roku");
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step();
	} else if (!strcmp(method, "unpair")) {
		job.kind = J_UNPAIR;
		struct roku *r = roku_by_id(job.dev);
		if (!r) { reply_result(id_raw, "{\"note\":\"no such Roku\"}"); job_clear(); return; }
		memset(r, 0, sizeof *r);
		cfg_revision++;
		job_step();
	} else {
		reply_error(id_raw, "unsupported", "Unknown method.");
		job_clear();
	}
}
static void handle_request_frame(char *frame, size_t len) {
	const char *end = frame + len;
	const char *ve = NULL, *iv = j_obj_find(frame, end, "id", &ve);
	char id_raw[24] = "";
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
		for (const char *p = id_raw; *p; p++)
			if (*p < '0' || *p > '9') { id_raw[0] = 0; break; }
	}
	char method[40] = "";
	int has_method = j_obj_str(frame, end, "method", method, sizeof method) == 0;
	if (!has_method) {
		/* broker reply */
		if (id_raw[0] && broker_outstanding && strtoul(id_raw, NULL, 10) == broker_outstanding) {
			snprintf(broker_reply, sizeof broker_reply, "%s", frame);
			broker_outstanding = 0;
			broker_reply_dispatch();
		}
		return;
	}
	if (!id_raw[0]) return;
	const char *pend = NULL;
	const char *params = j_obj_find(frame, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }

	if (!strcmp(method, "hello")) { on_hello(id_raw, params, pend); return; }
	if (minor_ver < 0) { reply_error(id_raw, "unsupported", "hello must come first."); return; }
	if (!strcmp(method, "health")) {
		if (vault_loaded) reply_result(id_raw, "{\"ready\":true}");
		else if (!health_wait_id[0]) {
			snprintf(health_wait_id, sizeof health_wait_id, "%s", id_raw);
			health_wait_until = now_ms() + HEALTH_HOLD_MS;
		} else reply_result(id_raw, "{\"ready\":false}");
		return;
	}
	if (!strcmp(method, "stop")) { reply_result(id_raw, "{}"); stopping = 1; return; }
	if (!strcmp(method, "discover.start")) {
		disc.searching = 1;
		disc.until = now_ms() + DISCOVER_MS;
		disc.next_probe = 0;
		reply_discover(id_raw);
		return;
	}
	if (!strcmp(method, "discover.status")) { reply_discover(id_raw); return; }
	if (!strcmp(method, "discover.cancel")) {
		disc.searching = 0;
		if (disc.fd >= 0) { close(disc.fd); disc.fd = -1; }
		reply_discover(id_raw);
		return;
	}
	if (!strcmp(method, "pair.status")) { pair_json_reply(id_raw); return; }
	if (!strcmp(method, "pair.cancel")) {
		pair_st.state = P_IDLE;
		pair_st.cancelled = 1;
		pair_st.error[0] = 0;
		pair_json_reply(id_raw);
		return;
	}
	if (!strcmp(method, "pair.submit")) {
		reply_error(id_raw, "unsupported", "A Roku has no pairing code to enter. Add it by its address.");
		return;
	}
	if (!strcmp(method, "state.get")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		if (!dev[0]) { handle_state_all(id_raw); return; }
		/* fall through to the queue as a one-device refresh */
	}
	if (!strcmp(method, "settings.get")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		struct roku *r = roku_by_id(dev);
		if (!r) { reply_error(id_raw, "invalid", "No such Roku device."); return; }
		struct sbuf s;
		sb_init(&s, 1024);
		sb(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
		   r->id, cfg_revision, r->host, r->mac);
		sb_str(&s, r->name);
		sb(&s, "}}");
		reply_result_buf(id_raw, &s);
		sb_free(&s);
		return;
	}
	if (!strcmp(method, "settings.validate")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		struct job tmp;
		memset(&tmp, 0, sizeof tmp);
		const char *bad = read_job_values(&tmp, params, pend, roku_by_id(dev));
		if (bad) reply_error(id_raw, "invalid", bad);
		else reply_result(id_raw, "{\"valid\":true}");
		return;
	}
	/* everything else runs as a queued job */
	if (!enqueue_frame(frame, len))
		reply_error(id_raw, "busy", "The Roku plugin is busy; try again in a moment.");
}
static void ipc_read(void) {
	char buf[16384];
	for (;;) {
		ssize_t n = read(IPC_FD, buf, sizeof buf);
		if (n > 0) {
			if (!buf_append(&in_buf, &in_len, &in_cap, buf, (size_t)n)) return;
			continue;
		}
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
		break;
	}
	/* extract and handle every complete frame now buffered */
	for (;;) {
		if (in_len < 4) break;
		size_t flen = ((size_t)in_buf[0] << 24) | ((size_t)in_buf[1] << 16) | ((size_t)in_buf[2] << 8) | in_buf[3];
		if (flen == 0 || flen > FRAME_MAX) {
			/* unrecoverable framing: drop the buffer */
			in_len = 0;
			break;
		}
		if (in_len < 4 + flen) break;
		char *copy = (char *)malloc(flen + 1);
		if (!copy) break;
		memcpy(copy, in_buf + 4, flen);
		copy[flen] = 0;
		memmove(in_buf, in_buf + 4 + flen, in_len - 4 - flen);
		in_len -= 4 + flen;
		handle_request_frame(copy, flen);
		free(copy);
	}
}
static void broker_tick(long long now) {
	if (!broker_outstanding) return;
	if (now - broker_sent_at < BROKER_TIMEOUT_MS) return;
	broker_outstanding = 0;
	broker_timed_out = 1;
	broker_reply[0] = 0;
	broker_reply_dispatch();
	broker_timed_out = 0;
}
static void health_tick(long long now) {
	if (!health_wait_id[0]) return;
	if (vault_loaded) {
		if (!health_held_sent) {
			reply_result(health_wait_id, "{\"ready\":true}");
			health_held_sent = 1;
		}
		health_wait_id[0] = 0;
		return;
	}
	if (now >= health_wait_until) {
		reply_result(health_wait_id, "{\"ready\":false}");
		health_wait_id[0] = 0;
	}
}

int main(void) {
	memset(roks, 0, sizeof roks);
	memset(&disc, 0, sizeof disc);
	disc.fd = -1;
	H.fd = -1;
	job_clear();
	rng_seed((const unsigned char *)&(time_t){0}, 0);
	{
		time_t t = time(NULL);
		rng_seed((const unsigned char *)&t, sizeof t);
		unsigned pid = (unsigned)getpid();
		rng_seed((const unsigned char *)&pid, sizeof pid);
	}
	int flags = fcntl(IPC_FD, F_GETFL, 0);
	fcntl(IPC_FD, F_SETFL, flags | O_NONBLOCK);

	for (;;) {
		struct pollfd pfds[3];
		int nf = 0;
		pfds[nf].fd = IPC_FD;
		pfds[nf].events = POLLIN | (out_len > out_sent ? POLLOUT : 0);
		pfds[nf].revents = 0;
		int http_idx = -1, ssdp_idx = -1;
		nf++;
		if (H.active && H.fd >= 0) {
			http_idx = nf;
			pfds[nf].fd = H.fd;
			pfds[nf].events = http_events();
			pfds[nf].revents = 0;
			nf++;
		}
		if (disc.searching && disc.fd >= 0) {
			ssdp_idx = nf;
			pfds[nf].fd = disc.fd;
			pfds[nf].events = POLLIN;
			pfds[nf].revents = 0;
			nf++;
		}
		int timeout_ms = 100;
		if (H.active) {
			long longleft = H.deadline - now_ms();
			if (longleft < timeout_ms) timeout_ms = longleft > 0 ? (int)longleft : 0;
		}
		int pr = poll(pfds, nf, timeout_ms);
		long long now = now_ms();
		if (pr > 0) {
			if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) ipc_read();
			if (ssdp_idx >= 0 && (pfds[ssdp_idx].revents & POLLIN)) ssdp_read();
		}
		if (H.active) {
			http_poll(http_idx >= 0 ? pfds[http_idx].revents : 0);
			if (H.done) { H.done = 0; http_done_dispatch(); }
		}
		ipc_flush();
		discover_tick(now);
		broker_tick(now);
		health_tick(now);
		/* start the next queued job when idle */
		if (vault_loaded && job.kind == J_NONE && queue_n > 0 && !H.active && !broker_outstanding) {
			char *frame = queue_frames[0];
			memmove(&queue_frames[0], &queue_frames[1], sizeof queue_frames[0] * (queue_n - 1));
			queue_n--;
			start_job_from_frame(frame);
			free(frame);
		}
		if (stopping && out_len == out_sent) break;
	}
	http_abort();
	return 0;
}
