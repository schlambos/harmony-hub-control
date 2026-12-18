/* Sony Bravia device plugin worker for com.melodious.sony.
 *
 * One worker serves every Bravia in the hub's set. The TV speaks plain
 * HTTP on port 80: JSON-RPC POSTs to /sony/system, /sony/avContent and
 * /sony/audio for discrete power, inputs, volume and mute, and SOAP
 * IRCC POSTs to /sony/ircc for remote buttons, all carrying the
 * pre-shared key the user sets on the TV in the X-Auth-PSK header.
 * Discovery is SSDP (ST: urn:schemas-sony-com:service:ScalarWebAPI:1).
 * Power On from standby sends Wake-on-LAN (brokered) to the MAC the TV
 * itself reported at pairing, then setPowerStatus.
 *
 * Written new for Melodious from Sony's public Bravia control
 * documentation; Home Assistant's braviatv integration and its pybravia
 * library (MIT) were read for protocol facts only (endpoints, method
 * and key names, error strings) - no code was taken from them. The older
 * PIN pairing mode is not implemented: it needs a session cookie store
 * and a TV-displayed PIN, while the PSK covers 2019+ models; say so in
 * the docs instead of half-supporting it.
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
#define MAX_TVS 8
#define SONY_PORT 80
#define FRAME_MAX 32768
#define HTTP_REQ_MAX 4096
#define HTTP_RESP_MAX (24 * 1024)
#define MAX_CODES 80
#define MAX_INPUTS 8
#define PSK_MAX 64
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
	fprintf(stderr, "sony: %s\n", buf);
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
/* A secret field: a plain string, or the hub's {"secret":"…"} wrapper.
 * {"configured":true} leaves out empty (keep the stored secret). */
static int secret_from(const char *obj, const char *oend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = j_obj_find(obj, oend, key, &ve);
	if (!v) return -1;
	if (*v == '"') return j_decode_str(v, ve, out, cap);
	if (*v == '{') return j_obj_str(v, ve, "secret", out, cap);
	return -1;
}
static int cfg_secret(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *cve = NULL, *cfg = j_obj_find(params, pend, "configuration", &cve);
	if (cfg) {
		const char *vve = NULL, *vals = j_obj_find(cfg, cve, "values", &vve);
		if (vals && secret_from(vals, vve, key, out, cap) == 0) return 0;
		if (secret_from(cfg, cve, key, out, cap) == 0) return 0;
	}
	return secret_from(params, pend, key, out, cap);
}

/* ---- device records ---- */
struct ircc_code { char name[32]; char code[40]; };
struct ext_input { char slot[16]; char uri[96]; char title[64]; };
struct sony {
	int used;
	char id[24];
	char host[16];
	char mac[18];
	char name[80];
	char serial[48];
	char model[64];
	char psk[PSK_MAX + 1];
	char power[12];		/* on | off | standby | unknown */
	char input[64];		/* current input label, as the TV reports it */
	char input_uri[96];
	int volume;		/* -1 unknown */
	int muted;		/* -1 unknown, 0/1 */
	int reachable;
	unsigned long keys_sent;
	char last_err[160];
	struct ircc_code codes[MAX_CODES];
	int ncodes;
	struct ext_input inputs[MAX_INPUTS];
	int ninputs;
};
static struct sony tvs[MAX_TVS];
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
static struct sony *sony_by_id(const char *id) {
	if (!id || !id[0]) return NULL;
	for (int i = 0; i < MAX_TVS; i++) if (tvs[i].used && !strcmp(tvs[i].id, id)) return &tvs[i];
	return NULL;
}
static struct sony *sony_by_host(const char *host) {
	if (!host || !host[0]) return NULL;
	for (int i = 0; i < MAX_TVS; i++) if (tvs[i].used && !strcmp(tvs[i].host, host)) return &tvs[i];
	return NULL;
}
static struct sony *sony_by_serial(const char *serial) {
	if (!serial || !serial[0]) return NULL;
	for (int i = 0; i < MAX_TVS; i++) if (tvs[i].used && !strcmp(tvs[i].serial, serial)) return &tvs[i];
	return NULL;
}
static int sony_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_TVS; i++) n += tvs[i].used ? 1 : 0;
	return n;
}
static void make_sony_id(const char *serial, char out[24]) {
	uint32_t h = serial && serial[0] ? fnv1a(serial) : rng_next();
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "sony%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct sony *t = sony_by_id(out);
		if (!t) return;
		if (serial && serial[0] && !strcmp(t->serial, serial)) return;
		if (tries > 60) { snprintf(out, 24, "sony%08x", (unsigned)rng_next()); return; }
	}
}
static void codes_key(const struct sony *r, char *out, size_t cap) {
	snprintf(out, cap, "codes-%s", r->id);
}
static void inputs_key(const struct sony *r, char *out, size_t cap) {
	snprintf(out, cap, "inputs-%s", r->id);
}
static const char *code_for(const struct sony *r, const char *name) {
	for (int i = 0; i < r->ncodes; i++)
		if (!strcmp(r->codes[i].name, name)) return r->codes[i].code;
	return NULL;
}
static const struct ext_input *input_for(const struct sony *r, const char *slot) {
	for (int i = 0; i < r->ninputs; i++)
		if (!strcmp(r->inputs[i].slot, slot)) return &r->inputs[i];
	return NULL;
}
/* A PSK the user typed: printable, no tabs/newlines (it rides in an HTTP
 * header and in a tab-separated vault record). */
static int valid_psk(const char *s) {
	if (!s || !s[0] || strlen(s) > PSK_MAX) return 0;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++)
		if (*p < 0x20 || *p > 0x7e) return 0;
	return 1;
}
static void set_err(struct sony *r, const char *msg) {
	snprintf(r->last_err, sizeof r->last_err, "%s", msg ? msg : "");
}
static void sb_sony(struct sbuf *s, const struct sony *r, int with_inputs) {
	sb(s, "{\"id\":\"%s\",\"name\":", r->id);
	sb_str(s, r->name);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"serial\":", r->host, r->mac);
	sb_str(s, r->serial);
	sb(s, ",\"paired\":%s,\"connected\":%s,\"reachable\":%s,\"power\":",
	   r->psk[0] ? "true" : "false",
	   r->reachable ? "true" : "false", r->reachable ? "true" : "false");
	sb_str(s, r->power);
	sb(s, ",\"input\":");
	sb_str(s, r->input);
	sb(s, ",\"volume\":%d,\"muted\":%s,\"keysSent\":%lu,\"vendor\":\"Sony\",\"model\":",
	   r->volume, r->muted > 0 ? "true" : "false", r->keys_sent);
	sb_str(s, r->model);
	sb(s, ",\"error\":");
	sb_str(s, r->last_err);
	sb(s, ",\"inputCount\":%d,\"inputs\":[", r->ninputs);
	if (with_inputs) {
		for (int i = 0; i < r->ninputs; i++) {
			sb(s, "%s{\"slot\":\"%s\",\"uri\":", i ? "," : "", r->inputs[i].slot);
			sb_str(s, r->inputs[i].uri);
			sb(s, ",\"title\":");
			sb_str(s, r->inputs[i].title);
			sb(s, "}");
		}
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
static void emit_state_changed(const struct sony *r) {
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"power\":",
	   r->id, r->reachable ? "true" : "false");
	sb_str(&s, r->power);
	sb(&s, ",\"input\":");
	sb_str(&s, r->input);
	sb(&s, ",\"volume\":%d,\"muted\":%s,\"keysSent\":%lu,\"error\":",
	   r->volume, r->muted > 0 ? "true" : "false", r->keys_sent);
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
/* Serialize the device table as TSV lines. Field order is the vault
 * format: id, host, mac, name, serial, model, psk ("-" when unset). The
 * vault record itself is the hub's 0600 store; the PSK is never logged
 * or returned over IPC except as {"configured":…}. */
static char *devices_serialize(size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 8192);
	for (int i = 0; i < MAX_TVS; i++) {
		if (!tvs[i].used) continue;
		sb(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", tvs[i].id, tvs[i].host, tvs[i].mac,
		   tvs[i].name, tvs[i].serial, tvs[i].model,
		   tvs[i].psk[0] ? tvs[i].psk : "-");
	}
	if (s.over) { sb_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}
static char *codes_serialize(const struct sony *r, size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 8192);
	for (int i = 0; i < r->ncodes; i++)
		sb(&s, "%s\t%s\n", r->codes[i].name, r->codes[i].code);
	if (s.over) { sb_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}
static char *inputs_serialize(const struct sony *r, size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 4096);
	for (int i = 0; i < r->ninputs; i++)
		sb(&s, "%s\t%s\t%s\n", r->inputs[i].slot, r->inputs[i].uri, r->inputs[i].title);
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
	sin.sin_port = htons(SONY_PORT);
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
/* One Sony HTTP transaction: POST with the PSK header. For REST the
 * body is JSON-RPC; for IRCC it is the SOAP envelope and content_type /
 * soapaction describe it. The PSK goes only into this request buffer,
 * never into a log line. */
static void http_post_sony(const char *host, const char *path, const char *body,
                           const char *content_type, const char *soapaction,
                           const char *psk, int timeout_ms) {
	char req[HTTP_REQ_MAX];
	size_t blen = strlen(body);
	int n = snprintf(req, sizeof req, "POST %s HTTP/1.1\r\nHost: sony\r\nUser-Agent: Melodious/%s\r\n"
	                 "Accept: */*\r\nConnection: close\r\nContent-Length: %zu\r\n"
	                 "Content-Type: %s\r\n",
	                 path, VERSION, blen, content_type);
	if (soapaction && n > 0 && (size_t)n < sizeof req)
		n += snprintf(req + n, sizeof req - (size_t)n, "SOAPACTION: %s\r\n", soapaction);
	if (psk && psk[0] && n > 0 && (size_t)n < sizeof req)
		n += snprintf(req + n, sizeof req - (size_t)n, "X-Auth-PSK: %s\r\n", psk);
	if (n <= 0 || (size_t)n + blen + 2 >= sizeof req) { http_start(host, req, 0, 1); return; }
	n += snprintf(req + n, sizeof req - (size_t)n, "\r\n");
	memcpy(req + n, body, blen);
	n += (int)blen;
	req[n++] = '\r'; req[n++] = '\n';
	http_start(host, req, (size_t)n, timeout_ms);
}
/* JSON-RPC POST to /sony/<service>. params_json is the params array
 * contents already built by the caller (e.g. "[{\"status\":true}]"). */
static void sony_rest(const char *host, const char *psk, const char *service,
                      const char *method, const char *params_json, int timeout_ms) {
	char body[1024];
	char path[64];
	snprintf(path, sizeof path, "/sony/%s", service);
	snprintf(body, sizeof body, "{\"method\":\"%s\",\"params\":%s,\"id\":1,\"version\":\"1.0\"}",
	         method, params_json && params_json[0] ? params_json : "[]");
	http_post_sony(host, path, body, "application/json", NULL, psk, timeout_ms);
}
/* IRCC button press: POST /sony/ircc with the base64 code the TV itself
 * reported from getRemoteControllerInfo. Path case matters on some
 * models; the lowercase form is the documented one. */
static void sony_ircc(const char *host, const char *psk, const char *code, int timeout_ms) {
	char body[512];
	snprintf(body, sizeof body,
	         "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	         "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	         "<s:Body><u:X_SendIRCC xmlns:u=\"urn:schemas-sony-com:service:IRCC:1\">"
	         "<IRCCCode>%s</IRCCCode></u:X_SendIRCC></s:Body></s:Envelope>", code);
	http_post_sony(host, "/sony/ircc", body, "text/xml; charset=UTF-8",
	               "\"urn:schemas-sony-com:service:IRCC:1#X_SendIRCC\"", psk, timeout_ms);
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
	char req[512];
	int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: sony\r\nUser-Agent: Melodious/%s\r\n"
	               "Accept: */*\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", path, VERSION);
	http_start(host, req, n > 0 ? (size_t)n : 0, timeout_ms);
}

/* ---- IRCC command table ----
 * The manifest declares these commands; the code each one sends is the
 * one the TV itself reported from getRemoteControllerInfo at pairing
 * (codes vary by model family, so nothing is hardcoded). A real Bravia
 * reports ~146 names including aliases (the same code under several
 * names) and demo/partner-app junk; the manifest's 64-command limit
 * means the useful, deduped set below is what ships, and a command the
 * TV did not report answers with a plain "not reported" error. */
struct ircc_cmd { const char *id; const char *ircc; };
static const struct ircc_cmd IRCC_CMDS[] = {
	{ "powertoggle", "TvPower" },
	{ "directionup", "Up" }, { "directiondown", "Down" },
	{ "directionleft", "Left" }, { "directionright", "Right" },
	{ "select", "Confirm" },
	{ "back", "Return" }, { "home", "Home" }, { "exit", "Exit" },
	{ "menu", "Options" }, { "display", "Display" }, { "guide", "GGuide" },
	{ "source", "Input" },
	{ "number0", "Num0" }, { "number1", "Num1" }, { "number2", "Num2" },
	{ "number3", "Num3" }, { "number4", "Num4" }, { "number5", "Num5" },
	{ "number6", "Num6" }, { "number7", "Num7" }, { "number8", "Num8" },
	{ "number9", "Num9" },
	{ "enter", "Enter" },
	{ "channelup", "ChannelUp" }, { "channeldown", "ChannelDown" },
	{ "previouschannel", "Jump" },
	{ "play", "Play" }, { "pause", "Pause" }, { "stop", "Stop" },
	{ "fastforward", "Forward" }, { "rewind", "Rewind" },
	{ "next", "Next" }, { "previous", "Prev" },
	{ "record", "Rec" },
	{ "red", "Red" }, { "green", "Green" }, { "yellow", "Yellow" }, { "blue", "Blue" },
	{ "subtitles", "SubTitle" }, { "closedcaptions", "ClosedCaption" },
	{ "audiotrack", "Audio" }, { "dot", "DOT" }, { "help", "Help" },
	{ "netflix", "Netflix" }, { "youtube", "YouTube" },
	{ "pictureoff", "PictureOff" }, { "wide", "Wide" }, { "tenkey", "TenKey" },
	{ "apps", "ApplicationLauncher" }, { "topmenu", "TopMenu" },
	{ "sleeptimer", "SleepTimer" }, { "assistant", "Assists" },
};
/* Codes kept only as fallbacks (wake, volume/mute, tuner, HDMI by IRCC
 * when the REST call is refused); never declared as commands. */
static const char *const INTERNAL_IRCC[] = {
	"WakeUp", "VolumeUp", "VolumeDown", "Mute", "MuteOn", "MuteOff",
	"TvAntennaCable", "Tv", "Digital", "Hdmi1", "Hdmi2", "Hdmi3", "Hdmi4",
	"PowerOff", "MediaAudioTrack", "DpadCenter",
};
static const struct ircc_cmd *ircc_lookup(const char *norm_id) {
	for (size_t i = 0; i < sizeof IRCC_CMDS / sizeof IRCC_CMDS[0]; i++)
		if (!strcmp(IRCC_CMDS[i].id, norm_id)) return &IRCC_CMDS[i];
	return NULL;
}
static int ircc_wanted(const char *name) {
	for (size_t i = 0; i < sizeof IRCC_CMDS / sizeof IRCC_CMDS[0]; i++)
		if (!strcmp(IRCC_CMDS[i].ircc, name)) return 1;
	for (size_t i = 0; i < sizeof INTERNAL_IRCC / sizeof INTERNAL_IRCC[0]; i++)
		if (!strcmp(INTERNAL_IRCC[i], name)) return 1;
	return 0;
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
static int is_rest_cmd(const char *norm) {
	return !strcmp(norm, "poweron") || !strcmp(norm, "poweroff") ||
	       !strcmp(norm, "volumeup") || !strcmp(norm, "volumedown") ||
	       !strcmp(norm, "mute") || !strcmp(norm, "inputtuner") ||
	       !strcmp(norm, "inputhdmi1") || !strcmp(norm, "inputhdmi2") ||
	       !strcmp(norm, "inputhdmi3") || !strcmp(norm, "inputhdmi4");
}

static const char *MSG_AUTH =
	"The TV rejected the pre-shared key. On the TV, set IP control "
	"authentication to \"Normal and Pre-Shared Key\" and check the key "
	"you entered matches the one on the TV, then try again.";
static const char *MSG_UNREACHABLE =
	"The TV isn't answering. Check it is on and on the same network as the hub.";
static const char *MSG_WAKE =
	"The TV isn't answering, so it may be fully off. Turn on \"Remote start\" "
	"in the TV's network settings (so the hub can wake it), and set the TV's "
	"MAC address in the device settings if Power On still doesn't wake it.";
static const char *MSG_OFF =
	"The TV is off. Use Power On first, then try again.";
static const char *MSG_NOCODE =
	"This TV hasn't reported that button yet. Open the device, choose "
	"Refresh buttons and inputs, then try again.";

/* ---- Bravia REST reply scraping (flat objects, string-aware) ---- */
/* Next {...} object at or after p; *end_out is past its closing brace. */
static const char *obj_next(const char *p, const char **end_out) {
	const char *o = strchr(p, '{');
	if (!o) return NULL;
	int depth = 0, in_str = 0;
	for (const char *q = o; *q; q++) {
		if (in_str) {
			if (*q == '\\' && q[1]) q++;
			else if (*q == '"') in_str = 0;
			continue;
		}
		if (*q == '"') in_str = 1;
		else if (*q == '{') depth++;
		else if (*q == '}' && --depth == 0) { *end_out = q + 1; return o; }
	}
	return NULL;
}
static const char *result_from(const char *body) {
	const char *r = strstr(body, "\"result\"");
	return r ? r : body;
}
static int rest_ok(const char *body) {
	const char *res = strstr(body, "\"result\"");
	const char *err = strstr(body, "\"error\"");
	if (!res) return 0;
	return !err || res < err;
}
static int rest_auth_fail(int status) {
	return status == 401 || status == 403;
}
/* getSystemInformation: result[0] carries macAddr/serial/model. */
static void parse_system_info(struct sony *r, const char *body, int keep_name) {
	(void)keep_name;
	const char *end = NULL, *o = obj_next(result_from(body), &end);
	if (!o) return;
	char v[128];
	if (j_obj_str(o, end, "macAddr", v, sizeof v) == 0 && v[0]) {
		char norm[18];
		if (normalize_mac(v, norm) == 0) snprintf(r->mac, sizeof r->mac, "%s", norm);
	}
	if (j_obj_str(o, end, "serial", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		snprintf(r->serial, sizeof r->serial, "%s", v);
	}
	if (j_obj_str(o, end, "model", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		snprintf(r->model, sizeof r->model, "%s", v);
	} else if (j_obj_str(o, end, "product", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		if (!r->model[0]) snprintf(r->model, sizeof r->model, "%s", v);
	}
}
/* getRemoteControllerInfo: result[1] is [{"name":…,"value":…}, …].
 * Only wanted names are kept, first report wins (aliases share codes). */
static int parse_remote_info(struct sony *r, const char *body) {
	const char *p = result_from(body);
	int n = 0;
	while (n < MAX_CODES) {
		const char *np = strstr(p, "\"name\"");
		if (!np) break;
		const char *colon = strchr(np + 6, ':');
		if (!colon) break;
		char name[32];
		const char *vend = NULL;
		if (j_decode_str(j_skip_ws(colon + 1, body + strlen(body)), body + strlen(body), name, sizeof name) < 0) break;
		const char *vp = strstr(colon, "\"value\"");
		const char *next_name = strstr(colon, "\"name\"");
		if (!vp || (next_name && next_name < vp)) { p = colon + 1; continue; }
		const char *vcolon = strchr(vp + 7, ':');
		if (!vcolon) break;
		char code[40];
		if (j_decode_str(j_skip_ws(vcolon + 1, body + strlen(body)), body + strlen(body), code, sizeof code) < 0) { p = vcolon + 1; continue; }
		p = vcolon + 1;
		(void)vend;
		if (!name[0] || !code[0] || !ircc_wanted(name)) continue;
		int dup = 0;
		for (int i = 0; i < n; i++) if (!strcmp(r->codes[i].name, name)) { dup = 1; break; }
		if (dup) continue;
		snprintf(r->codes[n].name, sizeof r->codes[n].name, "%s", name);
		snprintf(r->codes[n].code, sizeof r->codes[n].code, "%s", code);
		n++;
	}
	if (n) { r->ncodes = n; return n; }
	return 0;
}
static int uri_hdmi_port(const char *uri) {
	if (!uri || strstr(uri, "hdmi") == NULL) return 0;
	const char *p = strstr(uri, "port=");
	if (!p) return 0;
	return atoi(p + 5);
}
/* getCurrentExternalInputsStatus: learn slot -> uri/title for the
 * declared inputs (HDMI 1-4 by port; a tuner entry when reported). */
static int parse_external_inputs(struct sony *r, const char *body) {
	const char *p = result_from(body);
	struct ext_input fresh[MAX_INPUTS];
	int nfresh = 0;
	memset(fresh, 0, sizeof fresh);
	for (;;) {
		const char *end = NULL, *o = obj_next(p, &end);
		if (!o) break;
		p = end;
		char uri[96] = "", title[64] = "", label[64] = "";
		j_obj_str(o, end, "uri", uri, sizeof uri);
		j_obj_str(o, end, "title", title, sizeof title);
		j_obj_str(o, end, "label", label, sizeof label);
		if (!uri[0]) continue;
		char slot[16] = "";
		int port = uri_hdmi_port(uri);
		if (port >= 1 && port <= 4) snprintf(slot, sizeof slot, "hdmi%d", port);
		else if (!strncmp(uri, "tv:", 3) || strstr(uri, "dvb") ||
		         strstr(title, "TV") == title || !strcasecmp(label, "TV") ||
		         strstr(uri, "extInput:tv") || strstr(uri, "antenna"))
			snprintf(slot, sizeof slot, "tuner");
		else continue;
		char show[64];
		snprintf(show, sizeof show, "%s", label[0] ? label : title);
		sanitize_text(show, sizeof show);
		int dup = 0;
		for (int i = 0; i < nfresh; i++) if (!strcmp(fresh[i].slot, slot)) { dup = 1; break; }
		if (dup || nfresh >= MAX_INPUTS) continue;
		snprintf(fresh[nfresh].slot, sizeof fresh[nfresh].slot, "%s", slot);
		snprintf(fresh[nfresh].uri, sizeof fresh[nfresh].uri, "%s", uri);
		snprintf(fresh[nfresh].title, sizeof fresh[nfresh].title, "%s", show);
		nfresh++;
	}
	if (nfresh) {
		memcpy(r->inputs, fresh, sizeof fresh);
		r->ninputs = nfresh;
	}
	return nfresh;
}
/* getPowerStatus: result[0].status is active | standby | off. Returns
 * 1 when a status was read. */
static int parse_power_status(const char *body, char *out, size_t cap) {
	const char *end = NULL, *o = obj_next(result_from(body), &end);
	if (!o) return 0;
	char v[32] = "";
	if (j_obj_str(o, end, "status", v, sizeof v) < 0 || !v[0]) return 0;
	if (!strcasecmp(v, "active")) snprintf(out, cap, "on");
	else if (!strcasecmp(v, "standby")) snprintf(out, cap, "standby");
	else snprintf(out, cap, "off");
	return 1;
}
/* getVolumeInformation: result[0] lists outputs; the speaker entry is
 * the TV's own volume (fall back to the first entry). */
static void parse_volume_info(struct sony *r, const char *body) {
	const char *p = result_from(body);
	int have = 0;
	for (;;) {
		const char *end = NULL, *o = obj_next(p, &end);
		if (!o) break;
		p = end;
		char target[32] = "";
		int vol = -1, mute = -1;
		j_obj_str(o, end, "target", target, sizeof target);
		j_obj_int(o, end, "volume", &vol);
		j_obj_bool(o, end, "mute", &mute);
		if (vol < 0 && mute < 0) continue;
		if (!have || !strcasecmp(target, "speaker")) {
			if (vol >= 0) r->volume = vol;
			if (mute >= 0) r->muted = mute;
			have = 1;
			if (!strcasecmp(target, "speaker")) break;
		}
	}
}
/* getPlayingContentInfo: result[0] uri/title names the current input. */
static void parse_playing_info(struct sony *r, const char *body) {
	const char *end = NULL, *o = obj_next(result_from(body), &end);
	if (!o) return;
	char uri[96] = "", title[64] = "";
	j_obj_str(o, end, "uri", uri, sizeof uri);
	j_obj_str(o, end, "title", title, sizeof title);
	if (!uri[0] && !title[0]) return;
	if (uri[0]) snprintf(r->input_uri, sizeof r->input_uri, "%s", uri);
	sanitize_text(title, sizeof title);
	int port = uri_hdmi_port(uri);
	if (port >= 1 && port <= 4) {
		char slot[16];
		snprintf(slot, sizeof slot, "hdmi%d", port);
		const struct ext_input *ei = input_for(r, slot);
		if (ei && ei->title[0]) snprintf(r->input, sizeof r->input, "%s", ei->title);
		else if (title[0]) snprintf(r->input, sizeof r->input, "%s", title);
		else snprintf(r->input, sizeof r->input, "HDMI %d", port);
	} else if (uri[0] && !strncmp(uri, "tv:", 3)) {
		snprintf(r->input, sizeof r->input, "%s", title[0] ? title : "TV (tuner)");
	} else if (title[0]) {
		snprintf(r->input, sizeof r->input, "%s", title);
	}
}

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
	snprintf(f->name, sizeof f->name, "Sony Bravia at %s", host);
	disc.nfound++;
}
static void ssdp_send_probe(void) {
	if (disc.fd < 0) return;
	static const char req[] =
		"M-SEARCH * HTTP/1.1\r\n"
		"Host: 239.255.255.250:1900\r\n"
		"Man: \"ssdp:discover\"\r\n"
		"MX: 2\r\n"
		"ST: urn:schemas-sony-com:service:ScalarWebAPI:1\r\n\r\n";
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
		if (strcasecmp(st, "urn:schemas-sony-com:service:ScalarWebAPI:1")) continue;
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
		(void)usn;
		found_add(host, "");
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
		for (int k = 0; k < MAX_TVS; k++)
			if (tvs[k].used && disc.found[i].serial[0] && !strcmp(tvs[k].serial, disc.found[i].serial))
				paired = tvs[k].id;
		if (!paired[0])
			for (int k = 0; k < MAX_TVS; k++)
				if (tvs[k].used && !strcmp(tvs[k].host, disc.found[i].host)) {
					paired = tvs[k].id;
					break;
				}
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
enum { ST_START, ST_HTTP1, ST_HTTP2, ST_HTTP3, ST_HTTP4, ST_BROKER1, ST_BROKER3, ST_SAVE };
struct job {
	int kind;
	int stage;
	int sub;			/* send sequence step */
	int wol_sent;
	char id_raw[24];
	char dev[24];
	char cmd[160];
	char cmd_norm[64];
	char phase[16];
	char host[32];
	char mac[18];
	char name[80];
	char psk[PSK_MAX + 1];
	char cfg_host[16];
	char cfg_mac[18];
	char cfg_name[80];
	char cfg_psk[PSK_MAX + 1];
	int has_mac_field;
	int has_psk_field;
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

static void job_step(void);
static void save_chain_start(const char *dev, const int *ops, int nops);

/* Vault save chain: a short op list run one brokered call at a time in
 * ST_SAVE; when it drains, the owning job finishes (save_done below). */
enum { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS, DEL_CODES, DEL_INPUTS };
static int save_ops[4];
static int save_nops, save_idx;
static char save_dev[24];
static void save_chain_start(const char *dev, const int *ops, int nops) {
	snprintf(save_dev, sizeof save_dev, "%s", dev);
	save_nops = nops > 4 ? 4 : nops;
	for (int i = 0; i < save_nops; i++) save_ops[i] = ops[i];
	save_idx = 0;
	job.stage = ST_SAVE;
	job_step();
}
static void vault_set_b64(const char *key, const char *data, size_t len) {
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
	if (!s.over) broker_send("vault.set", s.b);
	sb_free(&s);
}
static void save_send_op(int op) {
	struct sony *r = sony_by_id(save_dev);
	size_t len = 0;
	char *data = NULL;
	char key[40] = "";
	switch (op) {
		case SAVE_DEVICES:
			data = devices_serialize(&len);
			vault_set_b64(DEVICES_KEY, data, len);
			break;
		case SAVE_CODES:
			if (!r) return;
			codes_key(r, key, sizeof key);
			data = codes_serialize(r, &len);
			vault_set_b64(key, data, len);
			break;
		case SAVE_INPUTS:
			if (!r) return;
			inputs_key(r, key, sizeof key);
			data = inputs_serialize(r, &len);
			vault_set_b64(key, data, len);
			break;
		case DEL_CODES:
		case DEL_INPUTS: {
			struct sony tmp;
			memset(&tmp, 0, sizeof tmp);
			snprintf(tmp.id, sizeof tmp.id, "%s", save_dev);
			if (op == DEL_CODES) codes_key(&tmp, key, sizeof key);
			else inputs_key(&tmp, key, sizeof key);
			struct sbuf s;
			sb_init(&s, 256);
			vault_params_str(&s, key, NULL);
			broker_send("vault.delete", s.b);
			sb_free(&s);
			break;
		}
	}
	free(data);
}
static void pair_finish(void);
static void refresh_reply(void);
static void save_done_dispatch(void) {
	switch (job.kind) {
		case J_PAIR: pair_finish(); return;
		case J_REFRESH: refresh_reply(); return;
		case J_SEND:
			/* adoption save finished; restart the send */
			job.stage = ST_START;
			job_step();
			return;
		case J_SETTINGS_APPLY:
		case J_UNPAIR:
			job_reply_result("{}");
			job_clear();
			return;
		default:
			job_clear();
			return;
	}
}
static void save_step(void) {
	if (minor_ver < 1 || save_idx >= save_nops) {
		save_nops = 0;
		save_done_dispatch();
		return;
	}
	save_send_op(save_ops[save_idx++]);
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
static void tv_defaults(struct sony *r) {
	snprintf(r->power, sizeof r->power, "unknown");
	r->volume = -1;
	r->muted = -1;
}
static struct sony *tv_new(const char *id) {
	if (sony_count() >= MAX_TVS) return NULL;
	for (int i = 0; i < MAX_TVS; i++) {
		if (tvs[i].used) continue;
		memset(&tvs[i], 0, sizeof tvs[i]);
		tvs[i].used = 1;
		tv_defaults(&tvs[i]);
		if (id && id[0]) snprintf(tvs[i].id, sizeof tvs[i].id, "%s", id);
		return &tvs[i];
	}
	return NULL;
}

/* ---- per-kind job steps ---- */
static void send_step(void);
static void pair_step(void);
static void refresh_step(void);
static void state_one_step(void);

static void job_step(void) {
	if (job.kind == J_NONE) return;
	if (job.stage == ST_SAVE) { save_step(); return; }
	switch (job.kind) {
		case J_SEND: send_step(); break;
		case J_PAIR: pair_step(); break;
		case J_REFRESH: refresh_step(); break;
		case J_STATE_ONE: state_one_step(); break;
		case J_SETTINGS_APPLY: {
			static const int ops[] = { SAVE_DEVICES };
			save_chain_start(job.dev, ops, 1);
			break;
		}
		case J_UNPAIR: {
			static const int ops[] = { SAVE_DEVICES, DEL_CODES, DEL_INPUTS };
			save_chain_start(job.dev, ops, 3);
			break;
		}
		default: job_clear(); break;
	}
}

static void send_sent(struct sony *r) {
	r->reachable = 1;
	r->keys_sent++;
	r->last_err[0] = 0;
	job_reply_result("{\"outcome\":\"sent\"}");
	emit_state_changed(r);
	job_clear();
}
static void send_fail(struct sony *r, const char *code, const char *msg) {
	if (r) set_err(r, msg);
	job_reply_error(code, msg);
	job_clear();
}
static void send_start_ircc(struct sony *r, const char *ircc_name) {
	const char *code = code_for(r, ircc_name);
	if (!code || !code[0]) {
		send_fail(r, "unavailable", MSG_NOCODE);
		return;
	}
	sony_ircc(r->host, r->psk, code, HTTP_TIMEOUT_MS);
	job.stage = ST_HTTP2;
}
/* One send sequence. job.sub walks multi-call commands:
 *   poweron: 0 wol (broker) -> 1 getPowerStatus -> 2 setPowerStatus -> 3 IRCC WakeUp
 *   mute:    0 getVolumeInformation -> 1 setAudioMute -> 2 IRCC Mute
 *   volume:  0 setAudioVolume -> 1 IRCC VolumeUp/Down
 *   inputs:  0 setPlayContent -> 1 IRCC fallback
 *   ircc:    0 IRCC */
static void send_step(void) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && valid_ipv4(job.cfg_host)) {
			r = tv_new(job.dev);
			if (!r) { job_reply_error("failed", "This hub already has 8 Sony TVs."); job_clear(); return; }
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.cfg_mac);
			if (valid_psk(job.cfg_psk)) snprintf(r->psk, sizeof r->psk, "%s", job.cfg_psk);
			if (job.cfg_name[0]) { snprintf(r->name, sizeof r->name, "%s", job.cfg_name); sanitize_text(r->name, sizeof r->name); }
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sony Bravia");
			static const int ops[] = { SAVE_DEVICES };
			save_chain_start(job.dev, ops, 1);
			return;
		}
		if (!r) { job_reply_error("invalid", "No such Sony TV device."); job_clear(); return; }
		if (!strcmp(job.phase, "release")) { send_sent(r); return; }
		/* fall through to ST_HTTP1 entry below */
	} else if (job.stage == ST_BROKER1) {
		/* Wake-on-LAN answer (or timeout): now probe power. */
		job.wol_sent = broker_was_ok();
		job.sub = 1;
	} else if (job.stage != ST_HTTP1) {
		job_clear();
		return;
	}
	/* ST_HTTP1 entry: start this step's HTTP call once. */
	if (job.scratch_host[0]) { job_clear(); return; }
	snprintf(job.scratch_host, sizeof job.scratch_host, "1");
	const char *norm = job.cmd_norm;
	if (!strcmp(norm, "poweron")) {
		if (job.sub == 0 && r->mac[0] && minor_ver >= 1) {
			struct sbuf s;
			sb_init(&s, 256);
			sb(&s, "{\"mac\":");
			sb_str(&s, r->mac);
			sb(&s, "}");
			broker_send("system.wol", s.b);
			sb_free(&s);
			job.stage = ST_BROKER1;
			job.scratch_host[0] = 0;
			return;
		}
		job.sub = 1;
		sony_rest(r->host, r->psk, "system", "getPowerStatus", "[]", POWERON_TIMEOUT_MS);
	} else if (!strcmp(norm, "poweroff")) {
		sony_rest(r->host, r->psk, "system", "setPowerStatus", "[{\"status\":false}]", HTTP_TIMEOUT_MS);
	} else if (!strcmp(norm, "volumeup") || !strcmp(norm, "volumedown")) {
		char params[96];
		snprintf(params, sizeof params, "[{\"target\":\"speaker\",\"volume\":\"%s1\"}]",
		         norm[6] == 'u' ? "+" : "-");
		sony_rest(r->host, r->psk, "audio", "setAudioVolume", params, HTTP_TIMEOUT_MS);
	} else if (!strcmp(norm, "mute")) {
		sony_rest(r->host, r->psk, "audio", "getVolumeInformation", "[]", HTTP_TIMEOUT_MS);
	} else if (!strcmp(job.cmd_norm, "inputtuner") || !strncmp(norm, "inputhdmi", 9)) {
		char slot[16];
		if (!strcmp(norm, "inputtuner")) snprintf(slot, sizeof slot, "tuner");
		else snprintf(slot, sizeof slot, "hdmi%c", norm[9]);
		const struct ext_input *ei = input_for(r, slot);
		char uri[96] = "";
		if (ei && ei->uri[0]) snprintf(uri, sizeof uri, "%s", ei->uri);
		else if (slot[5] && slot[0] == 'h') snprintf(uri, sizeof uri, "extInput:hdmi?port=%c", slot[5]);
		if (!uri[0]) {
			/* No tuner URI learned: the TV-tuner IRCC code is the switch. */
			send_start_ircc(r, code_for(r, "TvAntennaCable") ? "TvAntennaCable" :
			                     code_for(r, "Tv") ? "Tv" : "Digital");
			return;
		}
		snprintf(job.scratch_host, sizeof job.scratch_host, "%s", uri);
		char params[160];
		snprintf(params, sizeof params, "[{\"uri\":");
		{
			struct sbuf s;
			sb_init(&s, sizeof params);
			sb(&s, "[{\"uri\":");
			sb_str(&s, uri);
			sb(&s, "}]");
			if (!s.over) snprintf(params, sizeof params, "%s", s.b);
			sb_free(&s);
		}
		sony_rest(r->host, r->psk, "avContent", "setPlayContent", params, HTTP_TIMEOUT_MS);
	} else {
		const struct ircc_cmd *ic = ircc_lookup(norm);
		if (!ic) { job_reply_error("invalid", "Unknown Sony command."); job_clear(); return; }
		send_start_ircc(r, ic->ircc);
		return;
	}
	job.stage = ST_HTTP2;
}
static void send_http_done(void) {
	struct sony *r = sony_by_id(job.dev);
	const char *norm = job.cmd_norm;
	int status = H.status;
	if (!r) { job_clear(); return; }
	int http_ok = status >= 200 && status < 300;
	if (rest_auth_fail(status)) { send_fail(r, "unavailable", MSG_AUTH); return; }
	/* IRCC completion (no REST envelope to check) */
	if (job.sub == 9 || (ircc_lookup(norm) && job.sub == 0 && !is_rest_cmd(norm))) {
		if (http_ok) send_sent(r);
		else if (status == 0) { r->reachable = 0; send_fail(r, "unavailable", MSG_UNREACHABLE); }
		else send_fail(r, "failed", "The TV didn't accept that button. It may not be available right now.");
		return;
	}
	if (!strcmp(norm, "poweron")) {
		char pw[12] = "";
		if (job.sub == 1) {
			if (parse_power_status(http_body, pw, sizeof pw) && !strcmp(pw, "on")) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(r);
				return;
			}
			job.sub = 2;
			job.scratch_host[0] = 0;
			sony_rest(r->host, r->psk, "system", "setPowerStatus", "[{\"status\":true}]", POWERON_TIMEOUT_MS);
			job.stage = ST_HTTP2;
			return;
		}
		if (job.sub == 2) {
			if (http_ok && rest_ok(http_body)) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(r);
				return;
			}
			if (code_for(r, "WakeUp")) {
				job.sub = 3;
				job.scratch_host[0] = 0;
				send_start_ircc(r, "WakeUp");
				return;
			}
			if (job.wol_sent) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(r);
				return;
			}
			send_fail(r, "unavailable", MSG_WAKE);
			return;
		}
		/* sub 3: IRCC WakeUp answered */
		if (http_ok || job.wol_sent) {
			snprintf(r->power, sizeof r->power, "on");
			send_sent(r);
			return;
		}
		send_fail(r, "unavailable", MSG_WAKE);
		return;
	}
	if (!strcmp(norm, "poweroff")) {
		if ((http_ok && rest_ok(http_body)) || strstr(http_body, "not power-on")) {
			snprintf(r->power, sizeof r->power, "off");
			send_sent(r);
			return;
		}
		if (status == 0) r->reachable = 0;
		send_fail(r, "unavailable", MSG_UNREACHABLE);
		return;
	}
	if (!strcmp(norm, "volumeup") || !strcmp(norm, "volumedown")) {
		if (job.sub == 0) {
			if (http_ok && rest_ok(http_body)) {
				if (r->volume >= 0) {
					r->volume += norm[6] == 'u' ? 1 : -1;
					if (r->volume > 100) r->volume = 100;
					if (r->volume < 0) r->volume = 0;
				}
				send_sent(r);
				return;
			}
			const char *fb = norm[6] == 'u' ? "VolumeUp" : "VolumeDown";
			if (code_for(r, fb)) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(r, fb);
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(r, "unavailable", MSG_UNREACHABLE);
			return;
		}
		send_sent(r);
		return;
	}
	if (!strcmp(norm, "mute")) {
		if (job.sub == 0) {
			if (http_ok && rest_ok(http_body)) parse_volume_info(r, http_body);
			if (r->muted >= 0) {
				job.sub = 1;
				job.scratch_host[0] = 0;
				sony_rest(r->host, r->psk, "audio", "setAudioMute",
				          r->muted ? "[{\"status\":false}]" : "[{\"status\":true}]",
				          HTTP_TIMEOUT_MS);
				job.stage = ST_HTTP2;
				return;
			}
			if (code_for(r, "Mute")) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(r, "Mute");
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(r, "unavailable", MSG_UNREACHABLE);
			return;
		}
		if (job.sub == 1 && http_ok && rest_ok(http_body)) {
			r->muted = r->muted ? 0 : 1;
			send_sent(r);
			return;
		}
		/* toggle code fallback after a refused REST mute, else sent */
		if (job.sub == 1 && code_for(r, "Mute")) {
			job.sub = 9;
			job.scratch_host[0] = 0;
			send_start_ircc(r, "Mute");
			return;
		}
		send_sent(r);
		return;
	}
	/* inputs */
	{
		char uri[96];
		snprintf(uri, sizeof uri, "%s", job.scratch_host);
		if (job.sub == 0 && http_ok && rest_ok(http_body)) {
			snprintf(r->input_uri, sizeof r->input_uri, "%s", uri);
			char slot[16];
			if (!strcmp(norm, "inputtuner")) {
				const struct ext_input *ei = input_for(r, "tuner");
				snprintf(r->input, sizeof r->input, "%s",
				         ei && ei->title[0] ? ei->title : "TV (tuner)");
			} else {
				snprintf(slot, sizeof slot, "hdmi%c", norm[9]);
				const struct ext_input *ei = input_for(r, slot);
				if (ei && ei->title[0]) snprintf(r->input, sizeof r->input, "%s", ei->title);
				else snprintf(r->input, sizeof r->input, "HDMI %c", norm[9]);
			}
			send_sent(r);
			return;
		}
		if (job.sub == 0 && strstr(http_body, "not power-on")) {
			send_fail(r, "unavailable", MSG_OFF);
			return;
		}
		if (job.sub == 0) {
			const char *fb = NULL;
			if (!strcmp(norm, "inputtuner"))
				fb = code_for(r, "TvAntennaCable") ? "TvAntennaCable" :
				     code_for(r, "Tv") ? "Tv" : "Digital";
			else {
				char nm[16];
				snprintf(nm, sizeof nm, "Hdmi%c", norm[9]);
				fb = code_for(r, nm) ? nm : NULL;
				if (fb) {
					job.sub = 9;
					job.scratch_host[0] = 0;
					send_start_ircc(r, fb);
					return;
				}
			}
			if (fb && code_for(r, fb)) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(r, fb);
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(r, "unavailable", status == 0 ? MSG_UNREACHABLE :
			          "The TV refused that input. It may be off; use Power On first.");
			return;
		}
		send_sent(r);
		return;
	}
}

/* state.get for one device: power, then (when on) volume and input. */
static void state_one_step(void) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Sony TV device."); job_clear(); return; }
		sony_rest(r->host, r->psk, "system", "getPowerStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		char pw[12] = "";
		if (rest_auth_fail(H.status)) {
			r->reachable = 0;
			set_err(r, MSG_AUTH);
		} else if (H.status >= 200 && H.status < 300 && parse_power_status(http_body, pw, sizeof pw)) {
			r->reachable = 1;
			r->last_err[0] = 0;
			snprintf(r->power, sizeof r->power, "%s", pw);
			if (!strcmp(pw, "on")) {
				sony_rest(r->host, r->psk, "audio", "getVolumeInformation", "[]", 1200);
				job.stage = ST_HTTP2;
				return;
			}
		} else {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
		}
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb_sony(&s, r, 1);
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (H.status >= 200 && H.status < 300) parse_volume_info(r, http_body);
		sony_rest(r->host, r->psk, "avContent", "getPlayingContentInfo", "[]", 1200);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (H.status >= 200 && H.status < 300) parse_playing_info(r, http_body);
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb_sony(&s, r, 1);
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	job_clear();
}

/* pair.start: PSK in, system info, button codes, inputs, then save. */
static struct sony pair_probe;
static void pair_probe_fail(const char *msg) {
	pair_st.state = P_FAILED;
	snprintf(pair_st.error, sizeof pair_st.error, "%s", msg);
	job_clear();
}
static void pair_commit_and_save(void) {
	struct sony *r = sony_by_serial(pair_probe.serial);
	if (!r) r = sony_by_host(pair_probe.host);
	if (!r) {
		r = tv_new(NULL);
		if (!r) { pair_probe_fail("This hub already has 8 Sony TVs."); return; }
		make_sony_id(pair_probe.serial[0] ? pair_probe.serial : pair_probe.mac, r->id);
	}
	snprintf(r->host, sizeof r->host, "%s", pair_probe.host);
	snprintf(r->psk, sizeof r->psk, "%s", pair_probe.psk);
	if (pair_probe.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", pair_probe.mac);
	if (pair_probe.serial[0]) snprintf(r->serial, sizeof r->serial, "%s", pair_probe.serial);
	if (pair_probe.model[0]) snprintf(r->model, sizeof r->model, "%s", pair_probe.model);
	if (pair_probe.ncodes) {
		memcpy(r->codes, pair_probe.codes, sizeof r->codes);
		r->ncodes = pair_probe.ncodes;
	}
	if (pair_probe.ninputs) {
		memcpy(r->inputs, pair_probe.inputs, sizeof r->inputs);
		r->ninputs = pair_probe.ninputs;
	}
	if (job.name[0] && strcmp(job.name, "Sony Bravia"))
		snprintf(r->name, sizeof r->name, "%s", job.name);
	if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sony Bravia");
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
	static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
	save_chain_start(job.dev, ops, 3);
}
static void pair_finish(void) {
	struct sony *r = sony_by_id(job.dev);
	pair_st.cancelled = 0;
	if (r) {
		pair_st.state = P_PAIRED;
		snprintf(pair_st.tv_id, sizeof pair_st.tv_id, "%s", r->id);
		snprintf(pair_st.name, sizeof pair_st.name, "%s", r->name);
		pair_st.error[0] = 0;
		logmsg("paired %s (%s) at %s, %d button code(s), %d input(s)",
		       r->id, r->name, r->host, r->ncodes, r->ninputs);
	} else pair_st.state = P_IDLE;
	job_clear();
}
static void pair_step(void) {
	if (job.stage == ST_START) {
		sony_rest(job.host, job.psk, "system", "getSystemInformation", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_BROKER3) {
		struct sony *r = sony_by_id(job.dev);
		if (r && broker_was_ok()) {
			size_t rl = 0;
			const char *res = broker_result_obj(&rl);
			if (res) {
				char mac[32] = "", norm[18];
				int found = 0;
				j_obj_bool(res, res + rl, "found", &found);
				if (found && j_obj_str(res, res + rl, "mac", mac, sizeof mac) == 0 &&
				    normalize_mac(mac, norm) == 0)
					snprintf(r->mac, sizeof r->mac, "%s", norm);
			}
		}
		static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
		save_chain_start(job.dev, ops, 3);
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (rest_auth_fail(H.status)) { pair_probe_fail(MSG_AUTH); return; }
		if (!(H.status >= 200 && H.status < 300) || !rest_ok(http_body)) {
			char msg[220];
			if (H.status == 0)
				snprintf(msg, sizeof msg,
					"The TV at %s isn't answering. Turn the TV on, check it is on the "
					"same network as the hub, and that the address is right.", job.host);
			else
				snprintf(msg, sizeof msg,
					"That address doesn't answer like a Sony Bravia. Check the IPv4 address.");
			pair_probe_fail(msg);
			return;
		}
		memset(&pair_probe, 0, sizeof pair_probe);
		tv_defaults(&pair_probe);
		snprintf(pair_probe.host, sizeof pair_probe.host, "%s", job.host);
		snprintf(pair_probe.psk, sizeof pair_probe.psk, "%s", job.psk);
		if (job.mac[0]) snprintf(pair_probe.mac, sizeof pair_probe.mac, "%s", job.mac);
		parse_system_info(&pair_probe, http_body, 0);
		sony_rest(pair_probe.host, pair_probe.psk, "system", "getRemoteControllerInfo", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		if (H.status >= 200 && H.status < 300) parse_remote_info(&pair_probe, http_body);
		sony_rest(pair_probe.host, pair_probe.psk, "avContent", "getCurrentExternalInputsStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		if (H.status >= 200 && H.status < 300) parse_external_inputs(&pair_probe, http_body);
		pair_commit_and_save();
		return;
	}
	job_clear();
}

/* action refresh_choices: re-learn button codes and inputs. */
static void refresh_reply(void) {
	struct sony *r = sony_by_id(job.dev);
	if (!r) { job_clear(); return; }
	struct sbuf s;
	sb_init(&s, FRAME_MAX - 128);
	sb(&s, "{\"sony\":");
	sb_sony(&s, r, 1);
	if (s.over) { s.n = 0; s.over = 0; if (s.b) s.b[0] = 0; sb(&s, "{\"sony\":"); sb_sony(&s, r, 0); }
	sb(&s, "}");
	reply_result_buf(job.id_raw, &s);
	sb_free(&s);
	job_clear();
}
static void refresh_step(void) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Sony TV device."); job_clear(); return; }
		sony_rest(r->host, r->psk, "system", "getSystemInformation", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (rest_auth_fail(H.status)) { job_reply_error("unavailable", MSG_AUTH); job_clear(); return; }
		if (!(H.status >= 200 && H.status < 300) || !rest_ok(http_body)) {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
			job_reply_error("unavailable", MSG_UNREACHABLE);
			job_clear();
			return;
		}
		r->reachable = 1;
		parse_system_info(r, http_body, 0);
		sony_rest(r->host, r->psk, "system", "getRemoteControllerInfo", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (H.status >= 200 && H.status < 300) parse_remote_info(r, http_body);
		sony_rest(r->host, r->psk, "avContent", "getCurrentExternalInputsStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (H.status >= 200 && H.status < 300) parse_external_inputs(r, http_body);
		static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
		save_chain_start(job.dev, ops, 3);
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
static int load_stage;	/* 0 = devices, 1.. = per-device codes/inputs, -1 = done */
static void vault_load_continue(void);
static void broker_reply_dispatch(void) {
	if (broker_purpose == 1) { broker_purpose = 0; vault_load_continue(); return; }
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
		if (nf >= 3 && sony_count() < MAX_TVS) {
			struct sony *r = NULL;
			for (int i = 0; i < MAX_TVS; i++) if (!tvs[i].used) { r = &tvs[i]; break; }
			if (r) {
				memset(r, 0, sizeof *r);
				r->used = 1;
				tv_defaults(r);
				snprintf(r->id, sizeof r->id, "%s", fields[0]);
				snprintf(r->host, sizeof r->host, "%s", fields[1]);
				snprintf(r->mac, sizeof r->mac, "%s", nf > 2 ? fields[2] : "");
				snprintf(r->name, sizeof r->name, "%s", nf > 3 ? fields[3] : "Sony Bravia");
				snprintf(r->serial, sizeof r->serial, "%s", nf > 4 ? fields[4] : "");
				snprintf(r->model, sizeof r->model, "%s", nf > 5 ? fields[5] : "");
				const char *psk = nf > 6 ? fields[6] : "";
				if (psk[0] && strcmp(psk, "-") && valid_psk(psk))
					snprintf(r->psk, sizeof r->psk, "%s", psk);
				sanitize_text(r->name, sizeof r->name);
				if (!valid_ipv4(r->host)) r->used = 0;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
}
static void codes_parse(struct sony *r, const char *text) {
	r->ncodes = 0;
	const char *p = text;
	while (*p && r->ncodes < MAX_CODES) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[128];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len); line[len] = 0;
		char *tab = strchr(line, '\t');
		if (tab) {
			*tab = 0;
			struct ircc_code *c = &r->codes[r->ncodes];
			snprintf(c->name, sizeof c->name, "%s", line);
			snprintf(c->code, sizeof c->code, "%s", tab + 1);
			if (c->name[0] && c->code[0]) r->ncodes++;
		}
		if (!nl) break;
		p = nl + 1;
	}
}
static void inputs_parse(struct sony *r, const char *text) {
	r->ninputs = 0;
	const char *p = text;
	while (*p && r->ninputs < MAX_INPUTS) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[256];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len); line[len] = 0;
		char *t1 = strchr(line, '\t');
		char *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
		if (t1 && t2) {
			*t1 = 0; *t2 = 0;
			struct ext_input *ei = &r->inputs[r->ninputs];
			snprintf(ei->slot, sizeof ei->slot, "%s", line);
			snprintf(ei->uri, sizeof ei->uri, "%s", t1 + 1);
			snprintf(ei->title, sizeof ei->title, "%s", t2 + 1);
			sanitize_text(ei->title, sizeof ei->title);
			if (ei->slot[0] && ei->uri[0]) r->ninputs++;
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
static int load_idx = -1;	/* slot whose codes/inputs fetch is in flight */
static int load_which;		/* 0 codes, 1 inputs */
static void vault_load_next(void) {
	for (;;) {
		if (load_idx < 0) { load_idx = 0; load_which = 0; }
		while (load_idx < MAX_TVS && !tvs[load_idx].used) load_idx++;
		if (load_idx >= MAX_TVS) {
			load_idx = -1;
			load_stage = -1;
			vault_loaded = 1;
			if (health_wait_id[0] && !health_held_sent) {
				reply_result(health_wait_id, "{\"ready\":true}");
				health_held_sent = 1;
				health_wait_id[0] = 0;
			}
			return;
		}
		break;
	}
	char key[40];
	if (load_which == 0) codes_key(&tvs[load_idx], key, sizeof key);
	else inputs_key(&tvs[load_idx], key, sizeof key);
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
		load_idx = -1;
		load_which = 0;
		vault_load_next();
		return;
	}
	/* codes or inputs reply for load_idx */
	if (load_idx >= 0 && load_idx < MAX_TVS && tvs[load_idx].used && broker_was_ok()) {
		size_t rl = 0;
		const char *res = broker_result_obj(&rl);
		char data[FRAME_MAX];
		if (res && vault_result_text(res, rl, data, sizeof data) == 0) {
			if (load_which == 0) codes_parse(&tvs[load_idx], data);
			else inputs_parse(&tvs[load_idx], data);
		}
	}
	if (load_which == 0) {
		load_which = 1;
		vault_load_next();
	} else {
		load_which = 0;
		load_idx++;
		vault_load_next();
	}
}


/* ---- hub request handling ---- */
static void handle_state_all(const char *id_raw) {
	static const int limits[] = { 1, 0 };
	struct sbuf s;
	sb_init(&s, FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		s.n = 0; s.over = 0; if (s.b) s.b[0] = 0;
		sb(&s, "{\"version\":\"%s\",\"tvs\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_TVS; i++) {
			if (!tvs[i].used) continue;
			if (!first) sb(&s, ",");
			sb_sony(&s, &tvs[i], limits[pass]);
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
	sb(&s, ",\"paired\":%s,\"error\":", pair_st.tv_id[0] && sony_by_id(pair_st.tv_id) ? "true" : "false");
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
static const char *read_job_values(struct job *j, const char *params, const char *pend, struct sony *existing) {
	j->host[0] = 0; j->mac[0] = 0; j->name[0] = 0; j->psk[0] = 0;
	p_str(params, pend, "host", j->host, sizeof j->host);
	j->has_host_field = j->host[0] != 0;
	j->has_mac_field = p_find(params, pend, "mac", NULL) != NULL;
	if (j->has_mac_field) p_str(params, pend, "mac", j->mac, sizeof j->mac);
	p_str(params, pend, "name", j->name, sizeof j->name);
	j->has_psk_field = p_find(params, pend, "psk", NULL) != NULL;
	if (j->has_psk_field) {
		const char *vve = NULL, *vals = j_obj_find(params, pend, "values", &vve);
		if (secret_from(params, pend, "psk", j->psk, sizeof j->psk) < 0 &&
		    vals && secret_from(vals, vve, "psk", j->psk, sizeof j->psk) < 0)
			j->psk[0] = 0;	/* {"configured":true}: keep the stored key */
	}
	if (existing) {
		if (!j->host[0]) snprintf(j->host, sizeof j->host, "%s", existing->host);
		if (!j->has_mac_field) snprintf(j->mac, sizeof j->mac, "%s", existing->mac);
		if (!j->name[0]) snprintf(j->name, sizeof j->name, "%s", existing->name);
		if (!j->psk[0]) snprintf(j->psk, sizeof j->psk, "%s", existing->psk);
	}
	if (!valid_ipv4(j->host)) return "Enter the TV's IPv4 address, such as 192.168.1.40.";
	char norm[18];
	if (j->mac[0] && normalize_mac(j->mac, norm) < 0)
		return "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
	if (j->mac[0]) snprintf(j->mac, sizeof j->mac, "%s", norm);
	if (!valid_psk(j->psk))
		return "Enter the TV's pre-shared key, the one you set on the TV under "
		       "Network > IP control authentication.";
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
		cfg_secret(params, pend, "psk", job.cfg_psk, sizeof job.cfg_psk);
		normalize_cmd(job.cmd, job.cmd_norm, sizeof job.cmd_norm);
		job_step();
	} else if (!strcmp(method, "state.get")) {
		/* deviceId present here (no-id handled immediately) */
		job.kind = J_STATE_ONE;
		job_step();
	} else if (!strcmp(method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", mac[32] = "", name[80] = "", psk[PSK_MAX + 1] = "";
		p_str(params, pend, "host", host, sizeof host);
		p_str(params, pend, "mac", mac, sizeof mac);
		p_str(params, pend, "name", name, sizeof name);
		secret_from(params, pend, "psk", psk, sizeof psk);
		if (!valid_ipv4(host)) {
			reply_error(id_raw, "invalid", "Enter the TV's IPv4 address, such as 192.168.1.40.");
			job_clear();
			return;
		}
		if (!valid_psk(psk)) {
			/* Re-checking a known TV at the same address may leave the
			 * key blank: reuse the stored one (never echoed back). */
			struct sony *known = sony_by_host(host);
			if (known && known->psk[0]) snprintf(psk, sizeof psk, "%s", known->psk);
		}
		if (!valid_psk(psk)) {
			reply_error(id_raw, "invalid", "Enter the TV's pre-shared key, the one you set on the TV under Network > IP control authentication.");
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
		snprintf(pair_st.name, sizeof pair_st.name, "%s", name[0] ? name : "Sony Bravia");
		sanitize_text(pair_st.name, sizeof pair_st.name);
		snprintf(job.host, sizeof job.host, "%s", host);
		snprintf(job.psk, sizeof job.psk, "%s", psk);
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
		struct sony *existing = sony_by_id(job.dev);
		int rev = 0;
		if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			reply_error(id_raw, "conflict", "The Sony settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { reply_error(id_raw, "invalid", bad); job_clear(); return; }
		struct sony *r = existing;
		if (!r) {
			r = tv_new(job.dev[0] ? job.dev : NULL);
			if (!r) { reply_error(id_raw, "conflict", "This hub already has 8 Sony TVs."); job_clear(); return; }
			if (!r->id[0]) make_sony_id("", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.has_psk_field && job.psk[0]) snprintf(r->psk, sizeof r->psk, "%s", job.psk);
		else if (!r->psk[0] && job.psk[0]) snprintf(r->psk, sizeof r->psk, "%s", job.psk);
		if (job.has_mac_field) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		else if (!r->mac[0] && job.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		if (job.name[0]) { snprintf(r->name, sizeof r->name, "%s", job.name); sanitize_text(r->name, sizeof r->name); }
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sony Bravia");
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step();
	} else if (!strcmp(method, "unpair")) {
		job.kind = J_UNPAIR;
		struct sony *r = sony_by_id(job.dev);
		if (!r) { reply_result(id_raw, "{\"note\":\"no such Sony\"}"); job_clear(); return; }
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
		reply_error(id_raw, "unsupported", "There's no code to enter for a Sony TV. Enter the pre-shared key you set on the TV, then check its address.");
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
		struct sony *r = sony_by_id(dev);
		if (!r) { reply_error(id_raw, "invalid", "No such Sony TV device."); return; }
		struct sbuf s;
		sb_init(&s, 1024);
		sb(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
		   r->id, cfg_revision, r->host, r->mac);
		sb_str(&s, r->name);
		sb(&s, ",\"psk\":{\"configured\":%s}}}", r->psk[0] ? "true" : "false");
		reply_result_buf(id_raw, &s);
		sb_free(&s);
		return;
	}
	if (!strcmp(method, "settings.validate")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		struct job tmp;
		memset(&tmp, 0, sizeof tmp);
		const char *bad = read_job_values(&tmp, params, pend, sony_by_id(dev));
		if (bad) reply_error(id_raw, "invalid", bad);
		else reply_result(id_raw, "{\"valid\":true}");
		return;
	}
	/* everything else runs as a queued job */
	if (!enqueue_frame(frame, len))
		reply_error(id_raw, "busy", "The Sony plugin is busy; try again in a moment.");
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
	memset(tvs, 0, sizeof tvs);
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
