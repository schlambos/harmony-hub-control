/* Sonos device plugin worker for com.melodious.sonos.
 *
 * One worker serves every Sonos speaker in the hub's set. Speakers speak
 * UPnP over HTTP on port 1400: AVTransport (transport), RenderingControl
 * (volume/mute) and ContentDirectory Browse of the FV:2 container (the
 * Sonos Favourites). Discovery is SSDP
 * (urn:schemas-upnp-org:device:ZonePlayer:1). There is no pairing secret
 * and nothing talks to Sonos cloud services: every call below is to the
 * speaker on the LAN.
 *
 * Grouped speakers: transport commands go to the group coordinator, found
 * by reading ZoneGroupTopology's GetZoneGroupState (read-only; groups are
 * never changed here). Volume and mute act on the configured speaker
 * itself (its own RenderingControl).
 *
 * Written new for Melodious. Protocol facts (service paths and URNs, SOAP
 * action and argument names, UPnP error codes, the FV:2 favourites shape
 * including the nested reference metadata, the line-in and TV stream URIs,
 * and the soundbar model suffixes) were read from SoCo (MIT) and from the
 * stock engine's own Sonos plugin in this repo's firmware extracts - no
 * code was taken from either. Sonos's local UPnP API is undocumented and
 * has changed before, so the XML handling here is deliberately small,
 * tolerant scraping, and unknown speaker errors surface as plain text.
 *
 * The hub speaks framed JSON on fd 3 (docs/PLUGINS.md). Everything here
 * is a single poll loop: one hub job at a time, each job a small state
 * machine over one non-blocking HTTP transaction or one brokered vault
 * call, so health and discovery always answer.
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
#define MAX_SONOS 8
#define MAX_FAVS 32
#define SONOS_PORT 1400
#define FRAME_MAX 32768
#define HTTP_REQ_MAX 16384
#define HTTP_RESP_MAX (48 * 1024)
#define DEVICES_KEY "devices.v1"
#define HEALTH_HOLD_MS 300
#define BROKER_TIMEOUT_MS 4000
#define HTTP_TIMEOUT_MS 2500
#define DISCOVER_MS 2500
#define QUEUE_MAX 16
#define VOLUME_STEP 3

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "sonos: %s\n", buf);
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
/* Append text XML-escaped (no surrounding quotes). */
static void sb_xml(struct sbuf *s, const char *v) {
	for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++) {
		unsigned char c = *p;
		if (c == '&') sb(s, "&amp;");
		else if (c == '<') sb(s, "&lt;");
		else if (c == '>') sb(s, "&gt;");
		else if (c == '"') sb(s, "&quot;");
		else if (c == '\'') sb(s, "&apos;");
		else sb(s, "%c", c);
	}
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
struct fav {
	char id[16];		/* FV:2 item id suffix, e.g. "12" */
	char title[80];
	char uri[320];
	char item_id[96];	/* reference item id (from resMD) */
	char parent_id[32];
	char cls[96];		/* reference item upnp:class */
	char ns[96];		/* reference desc namespace */
	char cmd[80];		/* "Favourite <title>" */
};
struct sonos {
	int used;
	char id[24];
	char host[16];
	char mac[18];
	char name[80];
	char uid[40];		/* RINCON_... (no uuid: prefix) */
	char serial[64];
	char vendor[48];
	char model[64];
	char coord_uid[40];
	char coord_host[16];
	int has_linein;		/* -1 unknown, 0 no, 1 yes */
	int has_tv;
	int reachable;
	char transport[20];	/* PLAYING, PAUSED_PLAYBACK, STOPPED, ... */
	char input[16];		/* none, linein, tv, queue, stream, unknown */
	char track[96];
	int volume;		/* -1 unknown */
	int muted;		/* -1 unknown, 0, 1 */
	unsigned long keys_sent;
	char last_err[192];
	struct fav favs[MAX_FAVS];
	int nfavs;
};
static struct sonos sons[MAX_SONOS];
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
	if (!p) return -1;
	while (*p == ' ' || *p == '\t') p++;
	if (strlen(p) == 12) {
		int ok = 1;
		for (int i = 0; i < 12; i++) if (hex_nibble((unsigned char)p[i]) < 0) ok = 0;
		if (!ok) return -1;
		for (int i = 0; i < 6; i++) {
			char tmp[3] = {p[2 * i], p[2 * i + 1], 0};
			vals[i] = (int)strtol(tmp, NULL, 16);
		}
	} else {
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
static struct sonos *sonos_by_id(const char *id) {
	if (!id || !id[0]) return NULL;
	for (int i = 0; i < MAX_SONOS; i++) if (sons[i].used && !strcmp(sons[i].id, id)) return &sons[i];
	return NULL;
}
static struct sonos *sonos_by_host(const char *host) {
	if (!host || !host[0]) return NULL;
	for (int i = 0; i < MAX_SONOS; i++) if (sons[i].used && !strcmp(sons[i].host, host)) return &sons[i];
	return NULL;
}
static struct sonos *sonos_by_uid(const char *uid) {
	if (!uid || !uid[0]) return NULL;
	for (int i = 0; i < MAX_SONOS; i++) if (sons[i].used && !strcmp(sons[i].uid, uid)) return &sons[i];
	return NULL;
}
static int sonos_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_SONOS; i++) n += sons[i].used ? 1 : 0;
	return n;
}
static void make_sonos_id(const char *uid, char out[24]) {
	uint32_t h = uid && uid[0] ? fnv1a(uid) : rng_next();
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "sonos%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct sonos *t = sonos_by_id(out);
		if (!t) return;
		if (uid && uid[0] && !strcmp(t->uid, uid)) return;
		if (tries > 60) { snprintf(out, 24, "sonos%08x", (unsigned)rng_next()); return; }
	}
}
static void format_fav_cmd(const char *title, char out[80], const struct fav *existing, int nexisting) {
	char clean[56];
	size_t o = 0; int last_space = 1;
	for (const char *p = title; *p && o < 48; p++) {
		unsigned char ch = (unsigned char)*p;
		int ok = isalnum(ch) || ch == '_' || ch == '.' || ch == '+' || ch == '-';
		if (ok) { clean[o++] = (char)ch; last_space = 0; }
		else if (ch == ' ' && !last_space) { clean[o++] = ' '; last_space = 1; }
	}
	while (o && clean[o - 1] == ' ') o--;
	clean[o] = 0;
	if (!clean[0]) snprintf(clean, sizeof clean, "Favourite");
	char base[64];
	snprintf(base, sizeof base, "Favourite %s", clean);
	snprintf(out, 80, "%s", base);
	int suffix = 2;
	for (;;) {
		int dup = 0;
		for (int i = 0; i < nexisting; i++) if (!strcasecmp(existing[i].cmd, out)) { dup = 1; break; }
		if (!dup) break;
		snprintf(out, 80, "%.56s %d", base, suffix++);
	}
}
static void favs_key(const struct sonos *r, char *out, size_t cap) {
	snprintf(out, cap, "favs-%s", r->id);
}
static void set_err(struct sonos *r, const char *msg) {
	snprintf(r->last_err, sizeof r->last_err, "%s", msg ? msg : "");
}
static const char *power_of(const struct sonos *r) {
	if (!strcmp(r->transport, "PLAYING") || !strcmp(r->transport, "TRANSITIONING")) return "on";
	if (!strcmp(r->transport, "PAUSED_PLAYBACK") || !strcmp(r->transport, "STOPPED")) return "standby";
	return "unknown";
}
static void sb_sonos(struct sbuf *s, const struct sonos *r, int favs_limit) {
	sb(s, "{\"id\":\"%s\",\"name\":", r->id);
	sb_str(s, r->name);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"uid\":", r->host, r->mac);
	sb_str(s, r->uid);
	sb(s, ",\"serial\":");
	sb_str(s, r->serial);
	sb(s, ",\"paired\":true,\"connected\":%s,\"reachable\":%s,\"power\":",
	   r->reachable ? "true" : "false", r->reachable ? "true" : "false");
	sb_str(s, power_of(r));
	sb(s, ",\"transport\":");
	sb_str(s, r->transport);
	sb(s, ",\"input\":");
	sb_str(s, r->input);
	sb(s, ",\"track\":");
	sb_str(s, r->track);
	if (r->volume >= 0) sb(s, ",\"volume\":%d", r->volume);
	if (r->muted >= 0) sb(s, ",\"muted\":%s", r->muted ? "true" : "false");
	sb(s, ",\"favCount\":%d,\"keysSent\":%lu,\"hasLineIn\":%s,\"hasTv\":%s,\"grouped\":%s,\"vendor\":",
	   r->nfavs, r->keys_sent,
	   r->has_linein > 0 ? "true" : "false", r->has_tv > 0 ? "true" : "false",
	   (r->coord_uid[0] && r->uid[0] && strcmp(r->coord_uid, r->uid)) ? "true" : "false");
	sb_str(s, r->vendor);
	sb(s, ",\"model\":");
	sb_str(s, r->model);
	sb(s, ",\"error\":");
	sb_str(s, r->last_err);
	sb(s, ",\"favourites\":[");
	for (int i = 0; i < r->nfavs && i < favs_limit; i++) {
		sb(s, "%s{\"id\":\"%s\",\"title\":", i ? "," : "", r->favs[i].id);
		sb_str(s, r->favs[i].title);
		sb(s, ",\"command\":");
		sb_str(s, r->favs[i].cmd);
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
static void emit_state_changed(const struct sonos *r) {
	struct sbuf s;
	sb_init(&s, 1024);
	sb(&s, "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":%s,\"power\":",
	   r->id, r->reachable ? "true" : "false");
	sb_str(&s, power_of(r));
	sb(&s, ",\"transport\":");
	sb_str(&s, r->transport);
	sb(&s, ",\"input\":");
	sb_str(&s, r->input);
	if (r->volume >= 0) sb(&s, ",\"volume\":%d", r->volume);
	if (r->muted >= 0) sb(&s, ",\"muted\":%s", r->muted ? "true" : "false");
	sb(&s, ",\"favCount\":%d,\"keysSent\":%lu,\"error\":", r->nfavs, r->keys_sent);
	sb_str(&s, r->last_err);
	sb(&s, "}}");
	if (!s.over) ipc_queue(s.b);
	sb_free(&s);
}

/* ---- brokered calls (minor 1): one outstanding at a time ---- */
static unsigned broker_seq = 700000;
static unsigned broker_outstanding;
static int broker_purpose;	/* 0 none (job), 1 vault load */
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
/* Serialize the device table as TSV lines. caps field: two chars
 * (line-in, TV) each '0', '1' or '-' (unknown). */
static char *devices_serialize(size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 8192);
	for (int i = 0; i < MAX_SONOS; i++) {
		if (!sons[i].used) continue;
		char caps[3];
		caps[0] = sons[i].has_linein > 0 ? '1' : sons[i].has_linein == 0 ? '0' : '-';
		caps[1] = sons[i].has_tv > 0 ? '1' : sons[i].has_tv == 0 ? '0' : '-';
		caps[2] = 0;
		sb(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", sons[i].id, sons[i].host, sons[i].mac,
		   sons[i].name, sons[i].uid, sons[i].serial, sons[i].vendor, sons[i].model, caps);
	}
	if (s.over) { sb_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}
/* Serialize one device's favourites as TSV lines:
 * id \t item_id \t parent_id \t class \t namespace \t uri \t title */
static char *favs_serialize(const struct sonos *r, size_t *len_out) {
	struct sbuf s;
	sb_init(&s, 16384);
	for (int i = 0; i < r->nfavs; i++)
		sb(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", r->favs[i].id, r->favs[i].item_id,
		   r->favs[i].parent_id, r->favs[i].cls, r->favs[i].ns, r->favs[i].uri,
		   r->favs[i].title);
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
static void http_start(const char *host, int port, const char *request, size_t req_len, int timeout_ms) {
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
	sin.sin_port = htons((uint16_t)port);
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
	int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: Melodious/%s\r\n"
	                                  "Accept: */*\r\nConnection: close\r\n\r\n",
	                 path, host, SONOS_PORT, VERSION);
	if (n <= 0) { H.done = 1; return; }
	http_start(host, SONOS_PORT, req, (size_t)n, timeout_ms);
}

/* SOAP POST. args_xml is the already-escaped argument elements. */
static const char SOAP_HEAD[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
	"<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	"s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">\n<s:Body>\n";
static const char SOAP_TAIL[] = "</s:Body>\n</s:Envelope>\n";
static int http_soap(const char *host, const char *path, const char *urn, const char *action,
                     const char *args_xml, int timeout_ms) {
	char body[HTTP_REQ_MAX];
	int bn = snprintf(body, sizeof body, "%s<u:%s xmlns:u=\"%s\">%s</u:%s>\n%s",
	                  SOAP_HEAD, action, urn, args_xml ? args_xml : "", action, SOAP_TAIL);
	if (bn <= 0 || (size_t)bn >= sizeof body) { H.done = 1; return -1; }
	char req[HTTP_REQ_MAX];
	int n = snprintf(req, sizeof req,
	                 "POST %s HTTP/1.1\r\nHost: %s:%d\r\nUser-Agent: Linux UPnP/1.0 Melodious/%s\r\n"
	                 "Content-Type: text/xml; charset=\"utf-8\"\r\n"
	                 "SOAPACTION: \"%s#%s\"\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
	                 path, host, SONOS_PORT, VERSION, urn, action, bn, body);
	if (n <= 0 || (size_t)n >= sizeof req) { H.done = 1; return -1; }
	http_start(host, SONOS_PORT, req, (size_t)n, timeout_ms);
	return 0;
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
	char close[64];
	snprintf(close, sizeof close, "</%s>", tag);
	const char *e = strstr(p, close);
	if (!e) return -1;
	size_t n = (size_t)(e - p);
	if (n >= cap) n = cap - 1;
	memcpy(out, p, n); out[n] = 0;
	xml_unescape(out);
	return 0;
}
static int xml_field_any(const char *xml, const char *const *tags, size_t ntags, char *out, size_t cap) {
	for (size_t i = 0; i < ntags; i++)
		if (xml_field(xml, tags[i], out, cap) == 0) return 0;
	return -1;
}
/* Attribute value within [seg, seg_end): 0 when found. */
static int xml_attr(const char *seg, const char *seg_end, const char *name, char *out, size_t cap) {
	char pat[48];
	snprintf(pat, sizeof pat, "%s=\"", name);
	const char *p = seg;
	while (p && p < seg_end) {
		p = strstr(p, pat);
		if (!p || p >= seg_end) return -1;
		/* attribute names must start at a word boundary (space) so that
		 * e.g. "ID" does not match inside "GroupID" */
		if (p > seg && (p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '<')) {
			p += strlen(pat);
			size_t n = 0;
			while (p < seg_end && *p != '"' && *p != '\'' && n + 1 < cap) out[n++] = *p++;
			out[n] = 0;
			xml_unescape(out);
			return 0;
		}
		p += strlen(pat);
	}
	return -1;
}
/* Find "<tag" (with space or '>' after) at or after p; bounds by end. */
static const char *xml_find_open(const char *p, const char *end, const char *tag) {
	char pat[48];
	snprintf(pat, sizeof pat, "<%s", tag);
	size_t tl = strlen(tag);
	while (p && p < end) {
		p = strstr(p, pat);
		if (!p || p >= end) return NULL;
		const char *q = p + 1 + tl;
		if (q >= end || *q == ' ' || *q == '\t' || *q == '\n' || *q == '>' || *q == '/') return p;
		p = q;
	}
	return NULL;
}
static int ends_with_ci(const char *s, const char *suffix) {
	size_t a = strlen(s), b = strlen(suffix);
	if (b > a) return 0;
	return !strcasecmp(s + a - b, suffix);
}
static int contains_ci(const char *s, const char *needle) {
	size_t nl = strlen(needle);
	if (!nl) return 1;
	for (; *s; s++) if (!strncasecmp(s, needle, nl)) return 1;
	return 0;
}
static void lower_copy(char *out, size_t cap, const char *in) {
	size_t o = 0;
	for (const char *p = in; *p && o + 1 < cap; p++) out[o++] = (char)tolower((unsigned char)*p);
	out[o] = 0;
}

/* ---- capabilities from the model name ---- */
static const char *const TV_MODEL_SUFFIXES[] = {
	"arc", "arc sl", "arc ultra", "beam", "beam ultra", "playbase", "playbar", "ray", "sonos amp"
};
static void caps_from_model(struct sonos *r) {
	char lm[80];
	lower_copy(lm, sizeof lm, r->model);
	r->has_tv = 0;
	for (size_t i = 0; i < sizeof TV_MODEL_SUFFIXES / sizeof TV_MODEL_SUFFIXES[0]; i++)
		if (ends_with_ci(lm, TV_MODEL_SUFFIXES[i])) { r->has_tv = 1; break; }
	r->has_linein = 0;
	if (contains_ci(lm, "five") || contains_ci(lm, "play:5") || contains_ci(lm, "connect")
	    || ends_with_ci(lm, "sonos amp") || ends_with_ci(lm, "sonos port")
	    || contains_ci(lm, "zoneplayer"))
		r->has_linein = 1;
}

/* ---- speakers: description, groups, favourites ---- */
static void parse_description(struct sonos *r, const char *xml) {
	char v[160];
	static const char *const name_tags[] = { "roomName", "friendlyName" };
	static const char *const model_tags[] = { "modelName", "modelDescription" };
	static const char *const serial_tags[] = { "serialNum", "serialNumber" };
	char nm[96] = "";
	if (xml_field_any(xml, name_tags, 2, nm, sizeof nm) == 0 && nm[0]) {
		sanitize_text(nm, sizeof nm);
		if (!r->name[0] || !strcmp(r->name, "Sonos")) snprintf(r->name, sizeof r->name, "%s", nm);
	}
	if (xml_field_any(xml, model_tags, 2, v, sizeof v) == 0 && v[0]) {
		snprintf(r->model, sizeof r->model, "%s", v);
		sanitize_text(r->model, sizeof r->model);
	}
	if (xml_field(xml, "manufacturer", v, sizeof v) == 0 && v[0]) {
		snprintf(r->vendor, sizeof r->vendor, "%s", v);
		sanitize_text(r->vendor, sizeof r->vendor);
	}
	if (xml_field_any(xml, serial_tags, 2, v, sizeof v) == 0 && v[0]) {
		snprintf(r->serial, sizeof r->serial, "%s", v);
		if (!r->mac[0]) {
			char head[24];
			snprintf(head, sizeof head, "%s", v);
			char *colon = strchr(head, ':');
			if (colon) *colon = 0;
			char norm[18];
			if (normalize_mac(head, norm) == 0) snprintf(r->mac, sizeof r->mac, "%s", norm);
		}
	}
	if (xml_field(xml, "UDN", v, sizeof v) == 0 && v[0]) {
		const char *u = v;
		if (!strncmp(u, "uuid:", 5)) u += 5;
		snprintf(r->uid, sizeof r->uid, "%s", u);
	}
	if (r->model[0]) caps_from_model(r);
	if (!r->vendor[0]) snprintf(r->vendor, sizeof r->vendor, "Sonos");
}
/* Is this XML a Sonos device description? (UDN RINCON_... present.) */
static int looks_like_sonos_desc(const char *xml) {
	return xml && strstr(xml, "RINCON_") != NULL && strstr(xml, "ZonePlayer") != NULL;
}
/* Parse an (already unescaped) ZoneGroupState document: find the group
 * holding our uid, record the coordinator uid/host. Returns 1 when our
 * speaker was found in some group. */
static int parse_zone_groups(struct sonos *r, const char *xml) {
	const char *end = xml + strlen(xml);
	const char *p = xml;
	while ((p = xml_find_open(p, end, "ZoneGroup")) != NULL) {
		const char *gt = strchr(p, '>');
		if (!gt || gt > end) break;
		char coord[48] = "";
		xml_attr(p, gt, "Coordinator", coord, sizeof coord);
		const char *gend = strstr(gt, "</ZoneGroup>");
		if (!gend) gend = end;
		const char *m = gt;
		char our_host[16] = "", coord_host[16] = "";
		int ours = 0;
		while ((m = xml_find_open(m, gend, "ZoneGroupMember")) != NULL) {
			const char *mgt = strchr(m, '>');
			if (!mgt || mgt > gend) break;
			char uuid[48] = "", loc[192] = "";
			xml_attr(m, mgt, "UUID", uuid, sizeof uuid);
			xml_attr(m, mgt, "Location", loc, sizeof loc);
			char host[16] = "";
			const char *lp = strstr(loc, "://");
			if (lp) {
				lp += 3;
				size_t o = 0;
				while (*lp && *lp != ':' && *lp != '/' && o < sizeof host - 1) host[o++] = *lp++;
				host[o] = 0;
			}
			if (r->uid[0] && !strcmp(uuid, r->uid)) { ours = 1; snprintf(our_host, sizeof our_host, "%s", host); }
			if (coord[0] && !strcmp(uuid, coord)) snprintf(coord_host, sizeof coord_host, "%s", host);
			m = mgt + 1;
		}
		if (ours) {
			if (coord[0]) snprintf(r->coord_uid, sizeof r->coord_uid, "%s", coord);
			if (coord_host[0] && valid_ipv4(coord_host))
				snprintf(r->coord_host, sizeof r->coord_host, "%s", coord_host);
			else if (our_host[0] && valid_ipv4(our_host))
				snprintf(r->coord_host, sizeof r->coord_host, "%s", our_host);
			return 1;
		}
		p = gend + 1;
	}
	return 0;
}
static void classify_input(struct sonos *r, const char *track_uri) {
	const char *u = track_uri ? track_uri : "";
	if (!u[0]) snprintf(r->input, sizeof r->input, "none");
	else if (!strncmp(u, "x-rincon-stream:", 16) || !strncmp(u, "x-rincon-linein:", 16)) snprintf(r->input, sizeof r->input, "linein");
	else if (!strncmp(u, "x-sonos-htastream:", 18)) snprintf(r->input, sizeof r->input, "tv");
	else if (!strncmp(u, "x-rincon-queue:", 15)) snprintf(r->input, sizeof r->input, "queue");
	else if (!strncmp(u, "x-rincon:", 9)) snprintf(r->input, sizeof r->input, "queue");
	else if (!strncmp(u, "http:", 5) || !strncmp(u, "https:", 6) || strstr(u, "sonosapi") || strstr(u, "mp3radio")) snprintf(r->input, sizeof r->input, "stream");
	else snprintf(r->input, sizeof r->input, "unknown");
}
/* Extract title from a DIDL fragment (dc:title preferred). */
static void didl_title(const char *xml, char *out, size_t cap) {
	out[0] = 0;
	if (xml_field(xml, "dc:title", out, cap) == 0 && out[0]) return;
	xml_field(xml, "title", out, cap);
	sanitize_text(out, cap);
}
/* Parse the (unescaped) Browse FV:2 DIDL into the device's favourite list.
 * Returns the number stored. A favourite is stored only with the fields
 * playback needs: outer id suffix, title, res URI, and the reference
 * item's id/parent/class/namespace from the nested resMD metadata. */
static int parse_favourites(struct sonos *r, const char *xml) {
	struct fav fresh[MAX_FAVS];
	memset(fresh, 0, sizeof fresh);
	int n = 0;
	const char *end = xml + strlen(xml);
	const char *p = xml;
	while (n < MAX_FAVS && (p = xml_find_open(p, end, "item")) != NULL) {
		const char *gt = strchr(p, '>');
		if (!gt || gt > end) break;
		const char *seg_end = strstr(gt, "</item>");
		if (!seg_end) break;
		seg_end += 7;
		char outer_id[64] = "", parent_id[32] = "";
		xml_attr(p, gt, "id", outer_id, sizeof outer_id);
		xml_attr(p, gt, "parentID", parent_id, sizeof parent_id);
		/* title */
		char title[96] = "";
		{
			const char *tp = strstr(gt, "<dc:title>");
			if (tp && tp < seg_end) {
				tp += 10;
				const char *te = strstr(tp, "</dc:title>");
				if (te && te < seg_end) {
					size_t tl = (size_t)(te - tp);
					if (tl >= sizeof title) tl = sizeof title - 1;
					memcpy(title, tp, tl); title[tl] = 0;
					xml_unescape(title);
				}
			}
		}
		/* res URI: content of the first <res ...>...</res> in this item */
		char uri[384] = "";
		{
			const char *rp = xml_find_open(gt, seg_end, "res");
			if (rp) {
				const char *rgt = strchr(rp, '>');
				const char *re = rgt ? strstr(rgt, "</res>") : NULL;
				if (rgt && re && re < seg_end) {
					size_t ul = (size_t)(re - (rgt + 1));
					if (ul >= sizeof uri) ul = sizeof uri - 1;
					memcpy(uri, rgt + 1, ul); uri[ul] = 0;
					xml_unescape(uri);
				}
			}
		}
		/* resMD: nested reference DIDL (still escaped once) */
		char inner_id[96] = "", inner_parent[32] = "", inner_class[96] = "", inner_ns[96] = "";
		{
			const char *mp = strstr(gt, "resMD>");
			if (mp && mp < seg_end) {
				const char *mstart = mp + 6;
				const char *mend = strstr(mstart, "</r:resMD>");
				if (!mend) mend = strstr(mstart, "</resMD>");
				if (mend && mend < seg_end) {
					size_t ml = (size_t)(mend - mstart);
					if (ml >= HTTP_RESP_MAX) ml = HTTP_RESP_MAX - 1;
					static char inner[HTTP_RESP_MAX];
					memcpy(inner, mstart, ml); inner[ml] = 0;
					xml_unescape(inner);
					const char *iend = inner + strlen(inner);
					const char *ip = xml_find_open(inner, iend, "item");
					if (ip) {
						const char *igt = strchr(ip, '>');
						if (igt && igt < iend) {
							xml_attr(ip, igt, "id", inner_id, sizeof inner_id);
							xml_attr(ip, igt, "parentID", inner_parent, sizeof inner_parent);
						}
					}
					if (xml_field(inner, "upnp:class", inner_class, sizeof inner_class) < 0)
						xml_field(inner, "class", inner_class, sizeof inner_class);
					const char *dp = xml_find_open(inner, iend, "desc");
					if (dp) {
						const char *dgt = strchr(dp, '>');
						const char *de = dgt ? strstr(dgt, "</desc>") : NULL;
						if (dgt && de) {
							size_t nl = (size_t)(de - (dgt + 1));
							if (nl >= sizeof inner_ns) nl = sizeof inner_ns - 1;
							memcpy(inner_ns, dgt + 1, nl); inner_ns[nl] = 0;
							xml_unescape(inner_ns);
						}
					}
				}
			}
		}
		p = seg_end;
		sanitize_text(title, sizeof title);
		/* outer id suffix after the last '/' (FV:2/12 -> 12) */
		char suffix[16] = "";
		{
			const char *slash = strrchr(outer_id, '/');
			snprintf(suffix, sizeof suffix, "%s", slash ? slash + 1 : outer_id);
		}
		if (!suffix[0] || !title[0] || !uri[0] || !inner_id[0]) continue;
		int dup = 0;
		for (int i = 0; i < n; i++) if (!strcmp(fresh[i].id, suffix)) { dup = 1; break; }
		if (dup) continue;
		struct fav *f = &fresh[n];
		snprintf(f->id, sizeof f->id, "%s", suffix);
		snprintf(f->title, sizeof f->title, "%s", title);
		snprintf(f->uri, sizeof f->uri, "%s", uri);
		snprintf(f->item_id, sizeof f->item_id, "%s", inner_id);
		snprintf(f->parent_id, sizeof f->parent_id, "%s", inner_parent[0] ? inner_parent : parent_id);
		snprintf(f->cls, sizeof f->cls, "%s", inner_class);
		snprintf(f->ns, sizeof f->ns, "%s", inner_ns);
		format_fav_cmd(title, f->cmd, fresh, n);
		n++;
	}
	if (n) {
		memcpy(r->favs, fresh, sizeof fresh);
		r->nfavs = n;
	} else if (xml && strstr(xml, "<DIDL-Lite")) {
		r->nfavs = 0;
	}
	return n;
}
static struct fav *fav_by_id(struct sonos *r, const char *id) {
	for (int i = 0; i < r->nfavs; i++) if (!strcmp(r->favs[i].id, id)) return &r->favs[i];
	return NULL;
}
/* "stream" favourites play by setting the transport URI directly; others
 * (playlists, albums) go through the queue. Mirrors the classes the stock
 * engine treated as directly playable, with the audioBroadcast subclass
 * (incl. the .sonos-favorite spelling) included. */
static int fav_is_stream(const char *cls) {
	if (!cls || !cls[0]) return 0;
	if (!strcmp(cls, "object.item.audioItem")) return 1;
	if (strstr(cls, "audioBroadcast")) return 1;
	if (!strcmp(cls, "stream") || !strcmp(cls, "program")) return 1;
	if (strstr(cls, ".stream")) return 1;
	return 0;
}
/* Build the DIDL-Lite reference metadata for a favourite (unescaped). */
static void fav_didl(const struct fav *f, char *out, size_t cap) {
	struct sbuf s;
	sb_init(&s, cap);
	sb(&s, "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
	       "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
	       "xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" "
	       "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">"
	       "<item id=\"");
	sb_xml(&s, f->item_id);
	sb(&s, "\" parentID=\"");
	sb_xml(&s, f->parent_id);
	sb(&s, "\" restricted=\"true\"><dc:title>");
	sb_xml(&s, f->title);
	sb(&s, "</dc:title><upnp:class>");
	sb_xml(&s, f->cls);
	sb(&s, "</upnp:class><desc id=\"cdudn\" nameSpace=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">");
	sb_xml(&s, f->ns);
	sb(&s, "</desc></item></DIDL-Lite>");
	snprintf(out, cap, "%s", (s.over || !s.b) ? "" : s.b);
	sb_free(&s);
}

/* ---- UPnP service constants ---- */
static const char AVT_PATH[] = "/MediaRenderer/AVTransport/Control";
static const char AVT_URN[] = "urn:schemas-upnp-org:service:AVTransport:1";
static const char RC_PATH[] = "/MediaRenderer/RenderingControl/Control";
static const char RC_URN[] = "urn:schemas-upnp-org:service:RenderingControl:1";
static const char CD_PATH[] = "/MediaServer/ContentDirectory/Control";
static const char CD_URN[] = "urn:schemas-upnp-org:service:ContentDirectory:1";
static const char ZGT_PATH[] = "/ZoneGroupTopology/Control";
static const char ZGT_URN[] = "urn:schemas-upnp-org:service:ZoneGroupTopology:1";
static const char DESC_PATH[] = "/xml/device_description.xml";

static const char *MSG_UNREACHABLE =
	"The Sonos speaker isn't answering. Check it is on and on the same network as the hub.";
static const char *MSG_NOT_SONOS =
	"That address doesn't answer like a Sonos speaker. Check the IPv4 address.";
static const char *MSG_FAV_GONE =
	"That Favourite is no longer on this speaker. Refresh the favourites list from Edit details.";
static const char *MSG_NO_LINEIN = "This Sonos speaker has no line-in input.";
static const char *MSG_NO_TV = "This Sonos speaker has no TV input.";
/* Plain wording for a speaker SOAP fault. Unknown codes name the code so a
 * firmware change is recognisable in the app instead of a silent failure. */
static void fault_message(int code, char *out, size_t cap) {
	switch (code) {
		case 701:
			snprintf(out, cap, "The speaker can't do that right now - its queue may be empty, or this source (radio, line-in or TV) doesn't support it.");
			return;
		case 702:
			snprintf(out, cap, "The speaker has nothing to play.");
			return;
		case 704:
			snprintf(out, cap, "The speaker doesn't support that source.");
			return;
		case 711:
			snprintf(out, cap, "The speaker refused that (the item is restricted).");
			return;
		case 712:
			snprintf(out, cap, "The speaker rejected that Favourite's details. It may have changed - refresh the favourites list.");
			return;
		case 714:
		case 716:
			snprintf(out, cap, "The speaker couldn't find that source. It may have been removed - refresh the favourites list.");
			return;
		case 718:
			snprintf(out, cap, "The speaker rejected the transport request. Its local control may have changed in a Sonos update.");
			return;
		case 737:
		case 738:
		case 739:
			snprintf(out, cap, "The speaker couldn't reach that music source. Check the speaker's network connection.");
			return;
		default:
			if (code > 0)
				snprintf(out, cap, "The Sonos speaker returned an unexpected error (UPnP %d). A Sonos update may have changed local control.", code);
			else
				snprintf(out, cap, "The Sonos speaker didn't answer properly. Its local control may have changed in a Sonos update.");
			return;
	}
}
static int soap_fault_code(const char *body, int status) {
	char v[32] = "";
	if (body && xml_field(body, "errorCode", v, sizeof v) == 0 && v[0]) return atoi(v);
	return status == 500 ? -1 : 0;
}

/* ---- pair state ---- */
enum { P_IDLE, P_CONNECTING, P_PAIRED, P_FAILED };
static struct {
	int state;
	char dev_id[24];
	char host[32];
	char name[80];
	char error[220];
	int cancelled;
} pair_st;

/* ---- SSDP discovery ---- */
#define MAX_FOUND 16
static struct {
	int fd;
	long long until;
	long long next_probe;
	int searching;
	struct { char name[80]; char host[16]; char uid[40]; } found[MAX_FOUND];
	int nfound;
} disc;
static void found_add(const char *host, const char *uid) {
	for (int i = 0; i < disc.nfound; i++)
		if (!strcmp(disc.found[i].host, host)) return;
	if (disc.nfound >= MAX_FOUND) return;
	__typeof__(disc.found[0]) *f = &disc.found[disc.nfound];
	snprintf(f->host, sizeof f->host, "%s", host);
	snprintf(f->uid, sizeof f->uid, "%s", uid);
	snprintf(f->name, sizeof f->name, "Sonos speaker at %s", host);
	disc.nfound++;
}
static void ssdp_send_probe(void) {
	if (disc.fd < 0) return;
	static const char req[] =
		"M-SEARCH * HTTP/1.1\r\n"
		"Host: 239.255.255.250:1900\r\n"
		"Man: \"ssdp:discover\"\r\n"
		"MX: 2\r\n"
		"ST: urn:schemas-upnp-org:device:ZonePlayer:1\r\n\r\n";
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
		char st[96] = "", usn[160] = "", loc[192] = "";
		if (header_value_ci(buf, (size_t)n, "ST", st, sizeof st) < 0 &&
		    header_value_ci(buf, (size_t)n, "NT", st, sizeof st) < 0) continue;
		if (strcasecmp(st, "urn:schemas-upnp-org:device:ZonePlayer:1")) continue;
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
		char uid[40] = "";
		if (header_value_ci(buf, (size_t)n, "USN", usn, sizeof usn) == 0) {
			const char *p = strstr(usn, "uuid:");
			if (p) {
				p += 5;
				const char *cc = strstr(p, "::");
				size_t ul = cc ? (size_t)(cc - p) : strlen(p);
				while (ul && (p[ul - 1] == ' ' || p[ul - 1] == '\r' || p[ul - 1] == '\n')) ul--;
				if (ul >= sizeof uid) ul = sizeof uid - 1;
				memcpy(uid, p, ul); uid[ul] = 0;
			}
		}
		found_add(host, uid);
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
		/* a uid match outranks a host match; the first device wins (an
		 * adopted hub-configured twin may share the uid) */
		for (int k = 0; k < MAX_SONOS; k++)
			if (sons[k].used && disc.found[i].uid[0] && !strcmp(sons[k].uid, disc.found[i].uid)) {
				paired = sons[k].id;
				break;
			}
		if (!paired[0])
			for (int k = 0; k < MAX_SONOS; k++)
				if (sons[k].used && !strcmp(sons[k].host, disc.found[i].host)) {
					paired = sons[k].id;
					break;
				}
		sb(&s, "%s{\"name\":", first ? "" : ",");
		sb_str(&s, disc.found[i].name);
		sb(&s, ",\"host\":\"%s\",\"uid\":", disc.found[i].host);
		sb_str(&s, disc.found[i].uid);
		sb(&s, ",\"paired\":\"%s\"}", paired);
		first = 0;
	}
	sb(&s, "]}");
	reply_result_buf(id_raw, &s);
	sb_free(&s);
}

/* ---- jobs: one hub request at a time ---- */
enum { J_NONE, J_SEND, J_STATE_ONE, J_PAIR, J_REFRESH, J_SETTINGS_APPLY, J_UNPAIR };
enum { ST_START, ST_HTTP1, ST_HTTP2, ST_BROKER1, ST_BROKER2, ST_ACT };
enum { HK_NONE, HK_DESC, HK_ZGS, HK_CMD, HK_BROWSE, HK_TINFO, HK_POS, HK_VOL, HK_MUTEGET };
enum { OP_NONE, OP_PLAY, OP_PAUSE, OP_STOP, OP_NEXT, OP_PREV, OP_VOLREL, OP_MUTE,
       OP_INPUT_LINEIN, OP_INPUT_TV, OP_FAV };
struct job {
	int kind;
	int stage;
	int http_kind;
	int op;
	int step;		/* chain step within a multi-call command/state read */
	int retried;		/* coordinator re-resolve already used */
	char id_raw[24];
	char dev[24];
	char cmd[160];
	char phase[16];
	char host[32];		/* pair/settings target */
	char name[80];
	char cfg_host[16];
	char cfg_name[80];
	int revision;		/* -1 = absent */
	char scratch_host[16];	/* in-flight: "started" marker target host */
	char target_host[16];
	char arg1[384];		/* URI or adjustment text for the current call */
	int arg_int;		/* volume adjustment / desired mute */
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

static void save_chain_start(int also_favs_for_dev);
static void job_step(void);

/* vault.set for "devices" then (optionally) one device's favourites; the
 * job's stage machine continues in ST_BROKER1/ST_BROKER2 via broker replies. */
static int also_favs_pending;
static void save_chain_start(int also_favs_for_dev) {
	also_favs_pending = also_favs_for_dev;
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
 * sends the favourites save when one is pending (returns 0, stage becomes
 * ST_BROKER2) or reports the chain done (returns 1). */
static int save_advance(void) {
	if (also_favs_pending) {
		also_favs_pending = 0;
		struct sonos *r = sonos_by_id(job.dev);
		if (r && minor_ver >= 1) {
			char key[40];
			favs_key(r, key, sizeof key);
			size_t len = 0;
			char *data = favs_serialize(r, &len);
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
static void send_http_done(void);
static void state_http_done(void);
static void pair_http_done(void);
static void refresh_http_done(void);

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

/* Start one HTTP call for the active job and record its kind. */
static void start_http(int kind, const char *host) {
	job.http_kind = kind;
	snprintf(job.target_host, sizeof job.target_host, "%s", host);
	snprintf(job.scratch_host, sizeof job.scratch_host, "%s", host);
	job.stage = ST_HTTP1;
}

/* Resolve the group coordinator for r: description first when the uid is
 * unknown, then ZoneGroupTopology. job.step selects the next stage via
 * job.http_kind handling in the done callbacks. */
static void start_resolve(struct sonos *r) {
	if (!r->uid[0]) {
		http_get(r->host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http(HK_DESC, r->host);
		return;
	}
	http_soap(r->host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
	start_http(HK_ZGS, r->host);
}

/* service call on the coordinator (transport) or the speaker (volume). */
static void start_cmd_on(struct sonos *r, const char *host) {
	char args[1024];
	switch (job.op) {
		case OP_PLAY:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID><Speed>1</Speed>");
			http_soap(host, AVT_PATH, AVT_URN, "Play", args, HTTP_TIMEOUT_MS);
			break;
		case OP_PAUSE:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			http_soap(host, AVT_PATH, AVT_URN, "Pause", args, HTTP_TIMEOUT_MS);
			break;
		case OP_STOP:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			http_soap(host, AVT_PATH, AVT_URN, "Stop", args, HTTP_TIMEOUT_MS);
			break;
		case OP_NEXT:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			http_soap(host, AVT_PATH, AVT_URN, "Next", args, HTTP_TIMEOUT_MS);
			break;
		case OP_PREV:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			http_soap(host, AVT_PATH, AVT_URN, "Previous", args, HTTP_TIMEOUT_MS);
			break;
		case OP_VOLREL: {
			struct sbuf s;
			sb_init(&s, sizeof args);
			sb(&s, "<InstanceID>0</InstanceID><Channel>Master</Channel><Adjustment>%d</Adjustment>", job.arg_int);
			snprintf(args, sizeof args, "%s", s.over || !s.b ? "" : s.b);
			sb_free(&s);
			http_soap(host, RC_PATH, RC_URN, "SetRelativeVolume", args, HTTP_TIMEOUT_MS);
			break;
		}
		case OP_MUTE: {
			struct sbuf s;
			sb_init(&s, sizeof args);
			sb(&s, "<InstanceID>0</InstanceID><Channel>Master</Channel><DesiredMute>%d</DesiredMute>", job.arg_int);
			snprintf(args, sizeof args, "%s", s.over || !s.b ? "" : s.b);
			sb_free(&s);
			http_soap(host, RC_PATH, RC_URN, "SetMute", args, HTTP_TIMEOUT_MS);
			break;
		}
		default:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			http_soap(host, AVT_PATH, AVT_URN, "Play", args, HTTP_TIMEOUT_MS);
			break;
	}
	(void)r;
	start_http(HK_CMD, host);
}

/* SetAVTransportURI with job.arg1 as the URI; metadata in job scratch via
 * the fav didl buffer held in a static (single job at a time). */
static char cur_metadata[2048];
static void start_set_uri(const char *host, int next_step_is_cmd) {
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "<InstanceID>0</InstanceID><CurrentURI>");
	sb_xml(&s, job.arg1);
	sb(&s, "</CurrentURI><CurrentURIMetaData>");
	sb_xml(&s, cur_metadata);
	sb(&s, "</CurrentURIMetaData>");
	char args[4096];
	snprintf(args, sizeof args, "%s", s.over || !s.b ? "" : s.b);
	sb_free(&s);
	http_soap(host, AVT_PATH, AVT_URN, "SetAVTransportURI", args, HTTP_TIMEOUT_MS);
	start_http(HK_CMD, host);
	(void)next_step_is_cmd;
}

static void send_step_cmd(struct sonos *r);
static void state_next(struct sonos *r);
static void refresh_next(struct sonos *r);

static int op_is_transport(int op) {
	return op == OP_PLAY || op == OP_PAUSE || op == OP_STOP || op == OP_NEXT || op == OP_PREV
	    || op == OP_INPUT_LINEIN || op == OP_INPUT_TV || op == OP_FAV;
}

/* Send: resolve device+command, (resolve coordinator when transport),
 * then run the command's SOAP call(s). */
static void send_step(void) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && valid_ipv4(job.cfg_host)) {
			/* Generic-path device this worker has never paired: adopt
			 * the configuration the hub sent with the command. */
			if (sonos_count() >= MAX_SONOS) { job_reply_error("failed", "This hub already has 8 Sonos speakers."); job_clear(); return; }
			for (int i = 0; i < MAX_SONOS; i++) if (!sons[i].used) { r = &sons[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->has_linein = -1;
			r->has_tv = -1;
			r->volume = -1;
			r->muted = -1;
			snprintf(r->transport, sizeof r->transport, "unknown");
			snprintf(r->input, sizeof r->input, "unknown");
			snprintf(r->id, sizeof r->id, "%s", job.dev);
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_name[0]) { snprintf(r->name, sizeof r->name, "%s", job.cfg_name); sanitize_text(r->name, sizeof r->name); }
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sonos speaker");
			job.stage = ST_BROKER1;
			save_chain_start(0);
			return;
		}
		if (!r) { job_reply_error("invalid", "No such Sonos device."); job_clear(); return; }
		/* classify the command */
		char norm[160];
		snprintf(norm, sizeof norm, "%s", job.cmd);
		for (char *p = norm; *p; p++) *p = (char)tolower((unsigned char)*p);
		/* strip engine long-press suffixes ("VolumeUp:start" etc.) */
		char *colon = strchr(norm, ':');
		int is_fav = !strncmp(norm, "fav:", 4);
		char base[160];
		snprintf(base, sizeof base, "%s", norm);
		if (!is_fav && colon) {
			char *bc = strchr(base, ':');
			if (bc) *bc = 0;
		}
		if (is_fav) {
			job.op = OP_FAV;
			snprintf(job.arg1, sizeof job.arg1, "%s", norm + 4);
			struct fav *f = fav_by_id(r, job.arg1);
			if (!f) { job_reply_error("invalid", MSG_FAV_GONE); job_clear(); return; }
			snprintf(job.arg1, sizeof job.arg1, "%s", f->uri);
			fav_didl(f, cur_metadata, sizeof cur_metadata);
			job.step = fav_is_stream(f->cls) ? 10 : 20;
		} else if (!strcmp(base, "play")) job.op = OP_PLAY;
		else if (!strcmp(base, "pause")) job.op = OP_PAUSE;
		else if (!strcmp(base, "stop")) job.op = OP_STOP;
		else if (!strcmp(base, "next")) job.op = OP_NEXT;
		else if (!strcmp(base, "previous")) job.op = OP_PREV;
		else if (!strcmp(base, "volumeup")) { job.op = OP_VOLREL; job.arg_int = VOLUME_STEP; }
		else if (!strcmp(base, "volumedown")) { job.op = OP_VOLREL; job.arg_int = -VOLUME_STEP; }
		else if (!strcmp(base, "mute")) job.op = OP_MUTE;
		else if (!strcmp(base, "inputlinein")) {
			job.op = OP_INPUT_LINEIN;
			if (r->has_linein == 0) { job_reply_error("invalid", MSG_NO_LINEIN); job_clear(); return; }
			snprintf(job.arg1, sizeof job.arg1, "x-rincon-stream:%s", r->uid);
			cur_metadata[0] = 0;
			job.step = 30;
		} else if (!strcmp(base, "inputtv")) {
			job.op = OP_INPUT_TV;
			if (r->has_tv == 0) { job_reply_error("invalid", MSG_NO_TV); job_clear(); return; }
			cur_metadata[0] = 0;
			job.step = 40;
		} else if (!strcmp(base, "poweron")) job.op = OP_PLAY;
		else if (!strcmp(base, "poweroff")) job.op = OP_STOP;
		else if (!strcmp(base, "playpause")) job.op = OP_PLAY;
		else { job_reply_error("invalid", "Unknown Sonos command."); job_clear(); return; }
		/* mute is a toggle: read the current mute first */
		if (job.op == OP_MUTE) {
			http_soap(r->host, RC_PATH, RC_URN, "GetMute",
			          "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http(HK_MUTEGET, r->host);
			return;
		}
		if (job.op == OP_VOLREL) {
			start_cmd_on(r, r->host);
			return;
		}
		/* transport-family: go to the coordinator */
		if (!r->coord_host[0]) {
			start_resolve(r);
			return;
		}
		send_step_cmd(r);
		return;
	}
	if (job.stage == ST_BROKER1) {
		/* adoption save finished (best effort); restart classification */
		job.stage = ST_START;
		job_step();
		return;
	}
	job_clear();
}

/* Fire the current transport step on the coordinator. job.step encodes
 * the chain: 0 simple transport, 10/11 favourite-stream, 20..23
 * favourite-queue, 30 line-in, 40 TV. */
static void send_step_cmd(struct sonos *r) {
	const char *coord = r->coord_host[0] ? r->coord_host : r->host;
	char args[4096];
	struct sbuf s;
	switch (job.op) {
		case OP_PLAY: case OP_PAUSE: case OP_STOP: case OP_NEXT: case OP_PREV:
			start_cmd_on(r, coord);
			return;
		case OP_INPUT_LINEIN:
			/* uid may have been learned by the resolve just done */
			snprintf(job.arg1, sizeof job.arg1, "x-rincon-stream:%s", r->uid);
			cur_metadata[0] = 0;
			start_set_uri(coord, 0);
			return;
		case OP_INPUT_TV:
			snprintf(job.arg1, sizeof job.arg1, "x-sonos-htastream:%s:spdif",
			         r->coord_uid[0] ? r->coord_uid : r->uid);
			cur_metadata[0] = 0;
			start_set_uri(coord, 0);
			return;
		case OP_FAV:
			break;
		default:
			start_cmd_on(r, coord);
			return;
	}
	/* OP_FAV chains */
	job.op = OP_FAV;
	if (job.step == 10) {
		start_set_uri(coord, 0);
		return;
	}
	if (job.step == 20) {
		snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
		http_soap(coord, AVT_PATH, AVT_URN, "RemoveAllTracksFromQueue", args, HTTP_TIMEOUT_MS);
		start_http(HK_CMD, coord);
		return;
	}
	if (job.step == 21) {
		snprintf(job.arg1, sizeof job.arg1, "x-rincon-queue:%s#0",
		         r->coord_uid[0] ? r->coord_uid : r->uid);
		cur_metadata[0] = 0;
		start_set_uri(coord, 0);
		return;
	}
	if (job.step == 22) {
		/* arg1/metadata were replaced at step 21; rebuild from the fav */
		const char *fid = job.cmd + 4;
		struct fav *ff = fav_by_id(r, fid);
		char uri[384] = "", md[2048] = "";
		if (ff) {
			snprintf(uri, sizeof uri, "%s", ff->uri);
			fav_didl(ff, md, sizeof md);
		}
		sb_init(&s, sizeof args);
		sb(&s, "<InstanceID>0</InstanceID><EnqueuedURI>");
		sb_xml(&s, uri);
		sb(&s, "</EnqueuedURI><EnqueuedURIMetaData>");
		sb_xml(&s, md);
		sb(&s, "</EnqueuedURIMetaData><DesiredFirstTrackNumberEnqueued>0</DesiredFirstTrackNumberEnqueued><EnqueueAsNext>1</EnqueueAsNext>");
		snprintf(args, sizeof args, "%s", s.over || !s.b ? "" : s.b);
		sb_free(&s);
		http_soap(coord, AVT_PATH, AVT_URN, "AddURIToQueue", args, HTTP_TIMEOUT_MS);
		start_http(HK_CMD, coord);
		return;
	}
	/* step 11 (stream fav, URI set) and step 23 (queue fav): Play */
	start_cmd_on(r, coord);
	/* start_cmd_on used job.op; OP_FAV falls to its default Play branch */
}

/* Optimistic local state after a successful send. */
static void send_success_update(struct sonos *r) {
	r->reachable = 1;
	r->keys_sent++;
	r->last_err[0] = 0;
	switch (job.op) {
		case OP_PLAY: snprintf(r->transport, sizeof r->transport, "PLAYING"); break;
		case OP_PAUSE: snprintf(r->transport, sizeof r->transport, "PAUSED_PLAYBACK"); break;
		case OP_STOP: snprintf(r->transport, sizeof r->transport, "STOPPED"); break;
		case OP_VOLREL: {
			char v[16] = "";
			if (xml_field(http_body, "NewVolume", v, sizeof v) == 0 && v[0]) {
				int nv = atoi(v);
				if (nv >= 0 && nv <= 100) r->volume = nv;
			} else if (r->volume >= 0) {
				int nv = r->volume + job.arg_int;
				if (nv < 0) nv = 0;
				if (nv > 100) nv = 100;
				r->volume = nv;
			}
			break;
		}
		case OP_MUTE:
			r->muted = job.arg_int ? 1 : 0;
			break;
		case OP_INPUT_LINEIN:
			snprintf(r->input, sizeof r->input, "linein");
			r->track[0] = 0;
			break;
		case OP_INPUT_TV:
			snprintf(r->input, sizeof r->input, "tv");
			r->track[0] = 0;
			break;
		case OP_FAV: {
			snprintf(r->input, sizeof r->input, "queue");
			const char *fid = job.cmd + 4;
			struct fav *f = fav_by_id(r, fid);
			if (f) snprintf(r->track, sizeof r->track, "%s", f->title);
			snprintf(r->transport, sizeof r->transport, "PLAYING");
			break;
		}
		default: break;
	}
}

static void send_fail(struct sonos *r, const char *code, const char *msg) {
	if (r) set_err(r, msg);
	job_reply_error(code, msg);
	job_clear();
}

/* Coordinator command failed at transport level: forget the cached
 * coordinator, re-resolve once, and retry the current step. */
static int send_retry_resolve(struct sonos *r) {
	if (job.retried) return 0;
	job.retried = 1;
	r->coord_host[0] = 0;
	r->coord_uid[0] = 0;
	job.scratch_host[0] = 0;
	/* keep op/step/arg1: re-resolve, then retry the current step */
	start_resolve(r);
	return 1;
}

static void send_http_done(void) {
	struct sonos *r = sonos_by_id(job.dev);
	int status = H.status;
	if (job.http_kind == HK_DESC) {
		if (!(status >= 200 && status < 300) || !looks_like_sonos_desc(http_body)) {
			if (r) set_err(r, MSG_NOT_SONOS);
			job_reply_error("unavailable", MSG_NOT_SONOS);
			job_clear();
			return;
		}
		if (r) {
			char keep_name[80];
			snprintf(keep_name, sizeof keep_name, "%s", r->name);
			parse_description(r, http_body);
			if (keep_name[0] && strcmp(keep_name, "Sonos speaker") && strcmp(keep_name, "Sonos"))
				snprintf(r->name, sizeof r->name, "%s", keep_name);
		}
		/* continue resolving the coordinator, then the command */
		if (job.kind == J_SEND) {
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			if (r) start_resolve(r);
			else job_clear();
			return;
		}
		job_step();
		return;
	}
	if (job.http_kind == HK_ZGS) {
		if (r && status >= 200 && status < 300) {
			char zgs[HTTP_RESP_MAX];
			if (xml_field(http_body, "ZoneGroupState", zgs, sizeof zgs) == 0)
				parse_zone_groups(r, zgs);
		}
		if (r && !r->coord_host[0]) {
			snprintf(r->coord_host, sizeof r->coord_host, "%s", r->host);
			snprintf(r->coord_uid, sizeof r->coord_uid, "%s", r->uid);
		}
		job.http_kind = HK_NONE;
		job.scratch_host[0] = 0;
		if (job.kind == J_SEND) {
			if (r) send_step_cmd(r);
			else job_clear();
			return;
		}
		job_step();
		return;
	}
	if (job.http_kind == HK_MUTEGET) {
		if (!r) { job_clear(); return; }
		if (!(status >= 200 && status < 300)) {
			if (status == 0) { set_err(r, MSG_UNREACHABLE); job_reply_error("unavailable", MSG_UNREACHABLE); }
			else {
				char msg[256];
				fault_message(soap_fault_code(http_body, status), msg, sizeof msg);
				set_err(r, msg);
				job_reply_error("failed", msg);
			}
			job_clear();
			return;
		}
		char v[16] = "";
		int cur = 0;
		if (xml_field(http_body, "CurrentMute", v, sizeof v) == 0) cur = atoi(v) ? 1 : 0;
		else if (r->muted >= 0) cur = r->muted;
		job.arg_int = cur ? 0 : 1;
		start_cmd_on(r, r->host);
		return;
	}
	/* HK_CMD */
	if (!r) { job_clear(); return; }
	if (status >= 200 && status < 300) {
		/* advance favourite chains; finish everything else */
		if (job.op == OP_FAV) {
			if (job.step == 10) { job.step = 11; job.op = OP_PLAY; send_step_cmd(r); return; }
			if (job.step == 20) { job.step = 21; send_step_cmd(r); return; }
			if (job.step == 21) { job.step = 22; send_step_cmd(r); return; }
			if (job.step == 22) { job.step = 23; job.op = OP_PLAY; send_step_cmd(r); return; }
		}
		/* Favourite completion reports as the favourite, not bare Play. */
		int was_fav = (job.op == OP_PLAY && job.step >= 11);
		send_success_update(r);
		if (was_fav) {
			job.op = OP_FAV;
			send_success_update(r);
		}
		job_reply_result("{\"outcome\":\"sent\"}");
		emit_state_changed(r);
		job_clear();
		return;
	}
	if (status == 0) {
		/* transport failure: if we aimed at a cached coordinator that is
		 * not this speaker, re-resolve and retry once */
		if (op_is_transport(job.op) && strcmp(job.target_host, r->host) && !job.retried) {
			if (send_retry_resolve(r)) return;
		}
		r->reachable = 0;
		set_err(r, MSG_UNREACHABLE);
		job_reply_error("unavailable", MSG_UNREACHABLE);
		job_clear();
		return;
	}
	{
		char msg[256];
		fault_message(soap_fault_code(http_body, status), msg, sizeof msg);
		set_err(r, msg);
		job_reply_error("failed", msg);
		job_clear();
	}
}

/* state.get for one device: description (when uid unknown), groups,
 * transport + position on the coordinator, volume + mute on the speaker. */
static void state_one_step(void) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Sonos device."); job_clear(); return; }
		job.step = 0;
		state_next(r);
		return;
	}
	job_clear();
}
static void state_next(struct sonos *r) {
	switch (job.step) {
		case 0:
			if (!r->uid[0]) {
				http_get(r->host, DESC_PATH, HTTP_TIMEOUT_MS);
				start_http(HK_DESC, r->host);
				return;
			}
			job.step = 1;
			state_next(r);
			return;
		case 1:
			http_soap(r->host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
			start_http(HK_ZGS, r->host);
			return;
		case 2: {
			const char *coord = r->coord_host[0] ? r->coord_host : r->host;
			http_soap(coord, AVT_PATH, AVT_URN, "GetTransportInfo", "<InstanceID>0</InstanceID>", HTTP_TIMEOUT_MS);
			start_http(HK_TINFO, coord);
			return;
		}
		case 3: {
			const char *coord = r->coord_host[0] ? r->coord_host : r->host;
			http_soap(coord, AVT_PATH, AVT_URN, "GetPositionInfo", "<InstanceID>0</InstanceID>", HTTP_TIMEOUT_MS);
			start_http(HK_POS, coord);
			return;
		}
		case 4:
			http_soap(r->host, RC_PATH, RC_URN, "GetVolume",
			          "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http(HK_VOL, r->host);
			return;
		case 5:
			http_soap(r->host, RC_PATH, RC_URN, "GetMute",
			          "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http(HK_MUTEGET, r->host);
			return;
		default: {
			struct sbuf s;
			sb_init(&s, FRAME_MAX - 128);
			sb_sonos(&s, r, MAX_FAVS);
			if (s.over) { s.n = 0; s.over = 0; if (s.b) s.b[0] = 0; sb_sonos(&s, r, 0); }
			reply_result_buf(job.id_raw, &s);
			sb_free(&s);
			job_clear();
			return;
		}
	}
}
static void state_http_done(void) {
	struct sonos *r = sonos_by_id(job.dev);
	int status = H.status;
	int ok = status >= 200 && status < 300;
	if (!r) { job_clear(); return; }
	switch (job.http_kind) {
		case HK_DESC:
			if (ok && looks_like_sonos_desc(http_body)) {
				parse_description(r, http_body);
				r->reachable = 1;
			}
			job.step = 1;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		case HK_ZGS:
			if (ok) {
				char zgs[HTTP_RESP_MAX];
				if (xml_field(http_body, "ZoneGroupState", zgs, sizeof zgs) == 0)
					parse_zone_groups(r, zgs);
			}
			if (!r->coord_host[0]) {
				snprintf(r->coord_host, sizeof r->coord_host, "%s", r->host);
				snprintf(r->coord_uid, sizeof r->coord_uid, "%s", r->uid);
			}
			job.step = 2;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		case HK_TINFO:
			if (ok) {
				char v[32] = "";
				r->reachable = 1;
				r->last_err[0] = 0;
				if (xml_field(http_body, "CurrentTransportState", v, sizeof v) == 0 && v[0])
					snprintf(r->transport, sizeof r->transport, "%s", v);
			} else if (status == 0 && job.step == 2) {
				/* coordinator silent: answer with what we know */
				r->reachable = 0;
				set_err(r, MSG_UNREACHABLE);
				struct sbuf s;
				sb_init(&s, FRAME_MAX - 128);
				sb_sonos(&s, r, 0);
				reply_result_buf(job.id_raw, &s);
				sb_free(&s);
				job_clear();
				return;
			}
			job.step = 3;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		case HK_POS:
			if (ok) {
				char uri[512] = "", md[4096] = "";
				if (xml_field(http_body, "TrackURI", uri, sizeof uri) == 0)
					classify_input(r, uri);
				if (xml_field(http_body, "TrackMetaData", md, sizeof md) == 0 && md[0])
					didl_title(md, r->track, sizeof r->track);
				else if (!strcmp(r->input, "linein") || !strcmp(r->input, "tv") || !strcmp(r->input, "none"))
					r->track[0] = 0;
			}
			job.step = 4;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		case HK_VOL:
			if (ok) {
				char v[16] = "";
				if (xml_field(http_body, "CurrentVolume", v, sizeof v) == 0 && v[0]) {
					int nv = atoi(v);
					if (nv >= 0 && nv <= 100) r->volume = nv;
				}
			}
			job.step = 5;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		case HK_MUTEGET:
			if (ok) {
				char v[16] = "";
				if (xml_field(http_body, "CurrentMute", v, sizeof v) == 0)
					r->muted = atoi(v) ? 1 : 0;
			}
			job.step = 6;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(r);
			return;
		default:
			job_clear();
			return;
	}
}

/* pair.start: description, groups (best effort), favourites (best
 * effort), then save. */
static struct sonos pair_probe;
static void pair_step(void) {
	struct sonos *r = NULL;
	if (job.stage == ST_START) {
		http_get(job.scratch_host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http(HK_DESC, job.scratch_host);
		return;
	}
	if (job.stage == ST_HTTP1) {
		/* dispatched via pair_http_done */
		job_clear();
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance()) return;	/* favourites save in flight */
	}
	if (job.stage == ST_BROKER2 || job.stage == ST_BROKER1) {
		struct sonos *rr = sonos_by_id(job.dev);
		pair_st.cancelled = 0;
		if (rr) {
			pair_st.state = P_PAIRED;
			snprintf(pair_st.dev_id, sizeof pair_st.dev_id, "%s", rr->id);
			snprintf(pair_st.name, sizeof pair_st.name, "%s", rr->name);
			pair_st.error[0] = 0;
			logmsg("paired %s (%s) at %s, %d favourite(s)", rr->id, rr->name, rr->host, rr->nfavs);
		} else pair_st.state = P_IDLE;
		job_clear();
		return;
	}
	(void)r;
	job_clear();
}
static void pair_http_done(void) {
	int status = H.status;
	if (job.http_kind == HK_DESC) {
		if (!(status >= 200 && status < 300) || !looks_like_sonos_desc(http_body)) {
			pair_st.state = P_FAILED;
			if (status == 0)
				snprintf(pair_st.error, sizeof pair_st.error,
					"The Sonos speaker at %s isn't answering. Check it is on, on the same network as the hub, and the address is right.", job.host);
			else
				snprintf(pair_st.error, sizeof pair_st.error, "%s", MSG_NOT_SONOS);
			job_clear();
			return;
		}
		memset(&pair_probe, 0, sizeof pair_probe);
		pair_probe.has_linein = -1;
		pair_probe.has_tv = -1;
		pair_probe.volume = -1;
		pair_probe.muted = -1;
		snprintf(pair_probe.transport, sizeof pair_probe.transport, "unknown");
		snprintf(pair_probe.input, sizeof pair_probe.input, "unknown");
		snprintf(pair_probe.host, sizeof pair_probe.host, "%s", job.host);
		parse_description(&pair_probe, http_body);
		/* groups next (best effort), then favourites */
		http_soap(pair_probe.host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
		start_http(HK_ZGS, pair_probe.host);
		return;
	}
	if (job.http_kind == HK_ZGS) {
		if (status >= 200 && status < 300) {
			char zgs[HTTP_RESP_MAX];
			if (xml_field(http_body, "ZoneGroupState", zgs, sizeof zgs) == 0)
				parse_zone_groups(&pair_probe, zgs);
		}
		http_soap(pair_probe.host, CD_PATH, CD_URN, "Browse",
		          "<ObjectID>FV:2</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
		          "<Filter>*</Filter><StartingIndex>0</StartingIndex>"
		          "<RequestedCount>0</RequestedCount><SortCriteria></SortCriteria>",
		          HTTP_TIMEOUT_MS);
		start_http(HK_BROWSE, pair_probe.host);
		return;
	}
	if (job.http_kind == HK_BROWSE) {
		struct sonos *r = NULL;
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		r = pair_probe.uid[0] ? sonos_by_uid(pair_probe.uid) : NULL;
		if (!r) r = sonos_by_host(pair_probe.host);
		if (!r) {
			if (sonos_count() >= MAX_SONOS) {
				pair_st.state = P_FAILED;
				snprintf(pair_st.error, sizeof pair_st.error, "This hub already has 8 Sonos speakers.");
				job_clear();
				return;
			}
			for (int i = 0; i < MAX_SONOS; i++) if (!sons[i].used) { r = &sons[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->has_linein = -1;
			r->has_tv = -1;
			r->volume = -1;
			r->muted = -1;
			snprintf(r->transport, sizeof r->transport, "unknown");
			snprintf(r->input, sizeof r->input, "unknown");
			make_sonos_id(pair_probe.uid, r->id);
		}
		/* preserve live fields across a re-pair */
		int volume = r->volume, muted = r->muted;
		char transport[20], input[16], track[96];
		snprintf(transport, sizeof transport, "%s", r->transport);
		snprintf(input, sizeof input, "%s", r->input);
		snprintf(track, sizeof track, "%s", r->track);
		unsigned long sent = r->keys_sent;
		snprintf(r->host, sizeof r->host, "%s", pair_probe.host);
		snprintf(r->uid, sizeof r->uid, "%s", pair_probe.uid);
		snprintf(r->serial, sizeof r->serial, "%s", pair_probe.serial);
		snprintf(r->mac, sizeof r->mac, "%s", pair_probe.mac);
		snprintf(r->vendor, sizeof r->vendor, "%s", pair_probe.vendor);
		snprintf(r->model, sizeof r->model, "%s", pair_probe.model);
		r->has_linein = pair_probe.has_linein;
		r->has_tv = pair_probe.has_tv;
		snprintf(r->coord_uid, sizeof r->coord_uid, "%s", pair_probe.coord_uid);
		snprintf(r->coord_host, sizeof r->coord_host, "%s", pair_probe.coord_host);
		r->volume = volume;
		r->muted = muted;
		snprintf(r->transport, sizeof r->transport, "%s", transport[0] ? transport : "unknown");
		snprintf(r->input, sizeof r->input, "%s", input[0] ? input : "unknown");
		snprintf(r->track, sizeof r->track, "%s", track);
		r->keys_sent = sent;
		if (status >= 200 && status < 300) {
			char result[HTTP_RESP_MAX];
			if (xml_field(http_body, "Result", result, sizeof result) == 0)
				parse_favourites(r, result);
		}
		/* name: what the user typed, else the speaker's room name, else keep */
		if (job.name[0] && strcmp(job.name, "Sonos") && strcmp(job.name, "Sonos speaker"))
			snprintf(r->name, sizeof r->name, "%s", job.name);
		else if (pair_probe.name[0])
			snprintf(r->name, sizeof r->name, "%s", pair_probe.name);
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sonos speaker");
		sanitize_text(r->name, sizeof r->name);
		r->reachable = 1;
		r->last_err[0] = 0;
		snprintf(job.dev, sizeof job.dev, "%s", r->id);
		job.stage = ST_BROKER1;
		save_chain_start(1);
		return;
	}
	job_clear();
}

/* action refresh_choices: favourites from FV:2 (description first when
 * the uid is unknown), persist, reply the device. */
static void refresh_step(void) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error("invalid", "No such Sonos device."); job_clear(); return; }
		job.step = r->uid[0] ? 1 : 0;
		refresh_next(r);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance()) return;	/* favourites save in flight */
	}
	if (job.stage == ST_BROKER1 || job.stage == ST_BROKER2) {
		if (!r) { job_clear(); return; }
		struct sbuf s;
		sb_init(&s, FRAME_MAX - 128);
		sb(&s, "{\"sonos\":");
		sb_sonos(&s, r, MAX_FAVS);
		if (s.over) { s.n = 0; s.over = 0; if (s.b) s.b[0] = 0; sb(&s, "{\"sonos\":"); sb_sonos(&s, r, 0); }
		sb(&s, "}");
		reply_result_buf(job.id_raw, &s);
		sb_free(&s);
		job_clear();
		return;
	}
	job_clear();
}
static void refresh_next(struct sonos *r) {
	if (job.step == 0) {
		http_get(r->host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http(HK_DESC, r->host);
		return;
	}
	if (job.step == 1) {
		http_soap(r->host, CD_PATH, CD_URN, "Browse",
		          "<ObjectID>FV:2</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
		          "<Filter>*</Filter><StartingIndex>0</StartingIndex>"
		          "<RequestedCount>0</RequestedCount><SortCriteria></SortCriteria>",
		          HTTP_TIMEOUT_MS);
		start_http(HK_BROWSE, r->host);
		return;
	}
	job_clear();
}
static void refresh_http_done(void) {
	struct sonos *r = sonos_by_id(job.dev);
	int status = H.status;
	if (!r) { job_clear(); return; }
	if (job.http_kind == HK_DESC) {
		if (status >= 200 && status < 300 && looks_like_sonos_desc(http_body))
			parse_description(r, http_body);
		job.step = 1;
		job.http_kind = HK_NONE;
		job.scratch_host[0] = 0;
		refresh_next(r);
		return;
	}
	if (job.http_kind == HK_BROWSE) {
		if (!(status >= 200 && status < 300)) {
			if (status == 0) {
				r->reachable = 0;
				set_err(r, MSG_UNREACHABLE);
				job_reply_error("unavailable", MSG_UNREACHABLE);
			} else {
				char msg[256];
				fault_message(soap_fault_code(http_body, status), msg, sizeof msg);
				set_err(r, msg);
				job_reply_error("failed", msg);
			}
			job_clear();
			return;
		}
		char result[HTTP_RESP_MAX];
		int got = xml_field(http_body, "Result", result, sizeof result) == 0;
		if (got) {
			parse_favourites(r, result);
			r->reachable = 1;
			r->last_err[0] = 0;
		}
		job.stage = ST_BROKER1;
		save_chain_start(1);
		return;
	}
	job_step();
}

/* settings.apply: update host/name, save devices. */
static void settings_apply_step(void) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(0);
		return;
	}
	if (job.stage == ST_BROKER1) {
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
		snprintf(key, sizeof key, "favs-%s", job.dev);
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
	if (job.kind == J_SEND && job.stage == ST_HTTP1) { send_http_done(); return; }
	if (job.kind == J_STATE_ONE && job.stage == ST_HTTP1) { state_http_done(); return; }
	if (job.kind == J_PAIR && job.stage == ST_HTTP1) { pair_http_done(); return; }
	if (job.kind == J_REFRESH && job.stage == ST_HTTP1) { refresh_http_done(); return; }
	if (job.kind == J_NONE) return;
	job_step();
}

/* broker reply dispatch: the vault load or the active job. */
static int load_stage;	/* 0 = devices, 1.. = favs per index, -1 = done */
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
		char *fields[9];
		int nf = 0;
		fields[nf++] = line;
		for (char *q = line; *q && nf < 9; q++)
			if (*q == '\t') { *q = 0; fields[nf++] = q + 1; }
		if (nf >= 3 && sonos_count() < MAX_SONOS) {
			struct sonos *r = NULL;
			for (int i = 0; i < MAX_SONOS; i++) if (!sons[i].used) { r = &sons[i]; break; }
			if (r) {
				memset(r, 0, sizeof *r);
				r->used = 1;
				r->has_linein = -1;
				r->has_tv = -1;
				r->volume = -1;
				r->muted = -1;
				snprintf(r->transport, sizeof r->transport, "unknown");
				snprintf(r->input, sizeof r->input, "unknown");
				snprintf(r->id, sizeof r->id, "%s", fields[0]);
				snprintf(r->host, sizeof r->host, "%s", fields[1]);
				snprintf(r->mac, sizeof r->mac, "%s", nf > 2 ? fields[2] : "");
				snprintf(r->name, sizeof r->name, "%s", nf > 3 ? fields[3] : "Sonos speaker");
				snprintf(r->uid, sizeof r->uid, "%s", nf > 4 ? fields[4] : "");
				snprintf(r->serial, sizeof r->serial, "%s", nf > 5 ? fields[5] : "");
				snprintf(r->vendor, sizeof r->vendor, "%s", nf > 6 ? fields[6] : "");
				snprintf(r->model, sizeof r->model, "%s", nf > 7 ? fields[7] : "");
				if (nf > 8) {
					const char *caps = fields[8];
					if (caps[0] == '0') r->has_linein = 0;
					else if (caps[0] == '1') r->has_linein = 1;
					if (caps[1] == '0') r->has_tv = 0;
					else if (caps[1] == '1') r->has_tv = 1;
				}
				sanitize_text(r->name, sizeof r->name);
				if (!valid_ipv4(r->host)) r->used = 0;
			}
		}
		if (!nl) break;
		p = nl + 1;
	}
}
static void favs_parse(struct sonos *r, const char *text) {
	r->nfavs = 0;
	const char *p = text;
	while (*p && r->nfavs < MAX_FAVS) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[1024];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len); line[len] = 0;
		char *fields[7];
		int nf = 0;
		fields[nf++] = line;
		for (char *q = line; *q && nf < 7; q++)
			if (*q == '\t') { *q = 0; fields[nf++] = q + 1; }
		if (nf >= 7) {
			struct fav *f = &r->favs[r->nfavs];
			snprintf(f->id, sizeof f->id, "%s", fields[0]);
			snprintf(f->item_id, sizeof f->item_id, "%s", fields[1]);
			snprintf(f->parent_id, sizeof f->parent_id, "%s", fields[2]);
			snprintf(f->cls, sizeof f->cls, "%s", fields[3]);
			snprintf(f->ns, sizeof f->ns, "%s", fields[4]);
			snprintf(f->uri, sizeof f->uri, "%s", fields[5]);
			snprintf(f->title, sizeof f->title, "%s", fields[6]);
			sanitize_text(f->title, sizeof f->title);
			if (f->id[0] && f->title[0] && f->uri[0]) {
				format_fav_cmd(f->title, f->cmd, r->favs, r->nfavs);
				r->nfavs++;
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
static int load_favs_idx = -1;	/* slot whose favs fetch is in flight, -1 none */
static void vault_load_favs_next(void) {
	while (load_favs_idx + 1 < MAX_SONOS && !sons[load_favs_idx + 1].used) load_favs_idx++;
	load_favs_idx++;
	if (load_favs_idx >= MAX_SONOS) {
		load_favs_idx = -1;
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
	favs_key(&sons[load_favs_idx], key, sizeof key);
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
		load_favs_idx = -1;
		vault_load_favs_next();
		return;
	}
	/* favs reply for load_favs_idx */
	if (load_favs_idx >= 0 && sons[load_favs_idx].used && broker_was_ok()) {
		size_t rl = 0;
		const char *res = broker_result_obj(&rl);
		char data[FRAME_MAX];
		if (res && vault_result_text(res, rl, data, sizeof data) == 0)
			favs_parse(&sons[load_favs_idx], data);
	}
	vault_load_favs_next();
}

/* ---- hub request handling ---- */
static void handle_state_all(const char *id_raw) {
	static const int limits[] = { MAX_FAVS, 24, 8, 0 };
	struct sbuf s;
	sb_init(&s, FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		s.n = 0; s.over = 0; if (s.b) s.b[0] = 0;
		sb(&s, "{\"version\":\"%s\",\"sonos\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_SONOS; i++) {
			if (!sons[i].used) continue;
			if (!first) sb(&s, ",");
			sb_sonos(&s, &sons[i], limits[pass]);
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
	sb(&s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair_st.state], pair_st.dev_id, pair_st.host);
	sb_str(&s, pair_st.name);
	sb(&s, ",\"paired\":%s,\"error\":", pair_st.dev_id[0] && sonos_by_id(pair_st.dev_id) ? "true" : "false");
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
 * device named in dev when present (host/name fall back to stored). */
static const char *read_job_values(struct job *j, const char *params, const char *pend, struct sonos *existing) {
	j->host[0] = 0; j->name[0] = 0;
	p_str(params, pend, "host", j->host, sizeof j->host);
	p_str(params, pend, "name", j->name, sizeof j->name);
	if (existing) {
		if (!j->host[0]) snprintf(j->host, sizeof j->host, "%s", existing->host);
		if (!j->name[0]) snprintf(j->name, sizeof j->name, "%s", existing->name);
	}
	if (!valid_ipv4(j->host)) return "Enter the Sonos speaker's IPv4 address, such as 192.168.1.40.";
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
		cfg_str(params, pend, "name", job.cfg_name, sizeof job.cfg_name);
		job_step();
	} else if (!strcmp(method, "state.get")) {
		/* deviceId present here (no-id handled immediately) */
		job.kind = J_STATE_ONE;
		job_step();
	} else if (!strcmp(method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", name[80] = "";
		p_str(params, pend, "host", host, sizeof host);
		p_str(params, pend, "name", name, sizeof name);
		if (!valid_ipv4(host)) {
			reply_error(id_raw, "invalid", "Enter the Sonos speaker's IPv4 address, such as 192.168.1.40.");
			job_clear();
			return;
		}
		pair_st.state = P_CONNECTING;
		pair_st.cancelled = 0;
		pair_st.error[0] = 0;
		pair_st.dev_id[0] = 0;
		snprintf(pair_st.host, sizeof pair_st.host, "%s", host);
		snprintf(pair_st.name, sizeof pair_st.name, "%s", name[0] ? name : "Sonos speaker");
		sanitize_text(pair_st.name, sizeof pair_st.name);
		snprintf(job.scratch_host, sizeof job.scratch_host, "%s", host);
		snprintf(job.host, sizeof job.host, "%s", host);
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
		struct sonos *existing = sonos_by_id(job.dev);
		int rev = 0;
		if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			reply_error(id_raw, "conflict", "The Sonos settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { reply_error(id_raw, "invalid", bad); job_clear(); return; }
		struct sonos *r = existing;
		if (!r) {
			if (sonos_count() >= MAX_SONOS) { reply_error(id_raw, "conflict", "This hub already has 8 Sonos speakers."); job_clear(); return; }
			for (int i = 0; i < MAX_SONOS; i++) if (!sons[i].used) { r = &sons[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->has_linein = -1;
			r->has_tv = -1;
			r->volume = -1;
			r->muted = -1;
			snprintf(r->transport, sizeof r->transport, "unknown");
			snprintf(r->input, sizeof r->input, "unknown");
			if (job.dev[0]) snprintf(r->id, sizeof r->id, "%s", job.dev);
			else make_sonos_id("", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.name[0]) { snprintf(r->name, sizeof r->name, "%s", job.name); sanitize_text(r->name, sizeof r->name); }
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sonos speaker");
		/* a new address invalidates the cached coordinator */
		r->coord_host[0] = 0;
		r->coord_uid[0] = 0;
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step();
	} else if (!strcmp(method, "unpair")) {
		job.kind = J_UNPAIR;
		struct sonos *r = sonos_by_id(job.dev);
		if (!r) { reply_result(id_raw, "{\"note\":\"no such Sonos speaker\"}"); job_clear(); return; }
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
		reply_error(id_raw, "unsupported", "A Sonos speaker has no pairing code to enter. Add it by its address.");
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
		struct sonos *r = sonos_by_id(dev);
		if (!r) { reply_error(id_raw, "invalid", "No such Sonos device."); return; }
		struct sbuf s;
		sb_init(&s, 1024);
		sb(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"name\":",
		   r->id, cfg_revision, r->host);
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
		const char *bad = read_job_values(&tmp, params, pend, sonos_by_id(dev));
		if (bad) reply_error(id_raw, "invalid", bad);
		else reply_result(id_raw, "{\"valid\":true}");
		return;
	}
	/* everything else runs as a queued job */
	if (!enqueue_frame(frame, len))
		reply_error(id_raw, "busy", "The Sonos plugin is busy; try again in a moment.");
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
	memset(sons, 0, sizeof sons);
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
