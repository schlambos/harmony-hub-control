/* Denon and Marantz receiver + HEOS player worker (com.melodious.denon).
 *
 * Written for Melodious from protocol facts only: the public Denon/Marantz
 * AVR control protocol (TCP 23 line protocol and the /goform/ HTTP pages)
 * and the public HEOS CLI (TCP 1255, newline JSON). The reference library
 * denonavr (MIT) was read for facts (ports, paths, command and key names)
 * only; no code is copied. See docs/DENON.md.
 *
 * Connection choice: the reference keeps one telnet session open for its
 * live event stream. This worker instead opens a short-lived connection
 * per operation, sends, reads the confirmation lines, and disconnects.
 * Many receivers allow only one telnet client at a time, and the hub polls
 * state on demand, so holding the session forever would only block the
 * receiver's own app. HEOS commands work the same way, one short
 * connection per operation. */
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
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define VERSION "1.0.0"
#define IPC_FD 3
#define FRAME_MAX 32768
#define MAX_DEVS 16
#define MAX_INPUTS_STORED 24
#define MAX_FAVS 24
#define MAX_CANDIDATES 16
#define LINE_MAX 16384
#define HTTP_BODY_MAX 65536
#define BROKER_TIMEOUT_MS 4000
#define CONNECT_TIMEOUT_MS 1500
#define TELNET_QUIET_MS 300
#define HEOS_TIMEOUT_MS 2500
#define SSSD_WINDOW_MS 1800
#define DEVICES_KEY "devices.v1"

/* Ports default to the wire values; the host test suite overrides them
 * with argv (no supervisor ever passes arguments), like the Fire TV
 * worker's --adb-port. */
static int opt_telnet_port = 23;
static int opt_http_port = 80;
static int opt_heos_port = 1255;
static int connect_timeout_ms = CONNECT_TIMEOUT_MS;

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	fprintf(stderr, "denon-worker: %s\n", buf);
	fflush(stderr);
}

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void msleep(int ms) {
	struct timespec req, rem;
	if (ms <= 0) return;
	req.tv_sec = ms / 1000;
	req.tv_nsec = (long)(ms % 1000) * 1000000L;
	while (nanosleep(&req, &rem) < 0 && errno == EINTR) req = rem;
}

/* ---------------- growable string buffer ---------------- */
struct sbuf { char *b; size_t n, cap; int over; };
static void sb_init(struct sbuf *s, size_t cap) {
	memset(s, 0, sizeof *s);
	s->b = (char *)malloc(cap ? cap : 1);
	if (s->b) { s->cap = cap; s->b[0] = 0; } else s->over = 1;
}
static void sb_free(struct sbuf *s) { free(s->b); memset(s, 0, sizeof *s); }
static void sb_grow(struct sbuf *s, size_t need) {
	size_t nc;
	char *nb;
	if (s->over || s->n + need + 1 <= s->cap) return;
	nc = s->cap ? s->cap * 2 : 256;
	while (nc < s->n + need + 1) nc *= 2;
	nb = (char *)realloc(s->b, nc);
	if (!nb) { s->over = 1; return; }
	s->b = nb; s->cap = nc;
}
static void sb(struct sbuf *s, const char *fmt, ...) {
	va_list ap, ap2;
	int n;
	char *tmp;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0) { va_end(ap2); return; }
	tmp = (char *)malloc((size_t)n + 1);
	if (!tmp) { va_end(ap2); s->over = 1; return; }
	vsnprintf(tmp, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	sb_grow(s, (size_t)n);
	if (s->over) { free(tmp); return; }
	memcpy(s->b + s->n, tmp, (size_t)n + 1);
	s->n += (size_t)n;
	free(tmp);
}
static void sb_str(struct sbuf *s, const char *v) {
	const unsigned char *p = (const unsigned char *)(v ? v : "");
	sb_grow(s, strlen(v ? v : "") * 6 + 2);
	if (s->over) return;
	s->b[s->n++] = '"';
	for (; *p; p++) {
		unsigned char c = *p;
		if (c == '"' || c == '\\') { s->b[s->n++] = '\\'; s->b[s->n++] = (char)c; }
		else if (c < 0x20) { int n = snprintf(s->b + s->n, s->cap - s->n, "\\u%04x", c); if (n > 0) s->n += (size_t)n; }
		else s->b[s->n++] = (char)c;
	}
	s->b[s->n++] = '"';
	s->b[s->n] = 0;
}

/* ---------------- minimal JSON reading ---------------- */
static const char *j_skip_ws(const char *p, const char *end) {
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
	return p;
}
static const char *j_skip_str(const char *p, const char *end) {
	p++;	/* opening quote */
	while (p < end) {
		if (*p == '\\') { p += 2; continue; }
		if (*p == '"') return p + 1;
		p++;
	}
	return p;
}
static const char *j_skip_val(const char *p, const char *end) {
	int depth = 0;
	p = j_skip_ws(p, end);
	if (p >= end) return p;
	if (*p == '"') return j_skip_str(p, end);
	while (p < end) {
		char c = *p;
		if (c == '"') { p = j_skip_str(p, end); continue; }
		if (c == '{' || c == '[') depth++;
		else if (c == '}' || c == ']') { if (depth == 0) return p; depth--; if (depth == 0) return p + 1; }
		else if (c == ',' && depth == 0) return p;
		p++;
		if (depth == 0 && c != '{' && c != '[') {
			/* a bare literal ends at , } ] or whitespace */
			if (p < end && (*p == ',' || *p == '}' || *p == ']' || *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) return p;
		}
	}
	return p;
}
static int hexval(int c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}
static int j_decode_str(const char *p, const char *end, char *out, size_t cap) {
	size_t n = 0;
	if (cap == 0) return -1;
	out[0] = 0;
	p = j_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	while (p < end && *p != '"') {
		unsigned char c = (unsigned char)*p;
		if (c == '\\' && p + 1 < end) {
			p++;
			switch (*p) {
			case 'n': c = '\n'; break;
			case 't': c = '\t'; break;
			case 'r': c = '\r'; break;
			case 'b': c = '\b'; break;
			case 'f': c = '\f'; break;
			case 'u': {
				unsigned cp = 0;
				int i, ok = 1;
				if (p + 4 >= end) return -1;
				for (i = 1; i <= 4; i++) { int h = hexval((unsigned char)p[i]); if (h < 0) { ok = 0; break; } cp = cp * 16 + (unsigned)h; }
				if (!ok) return -1;
				p += 4;
				if (cp < 0x80) c = (unsigned char)cp;
				else if (cp < 0x800) {
					if (n + 2 >= cap) return -1;
					out[n++] = (char)(0xC0 | (cp >> 6));
					c = (unsigned char)(0x80 | (cp & 0x3F));
				} else {
					if (n + 3 >= cap) return -1;
					out[n++] = (char)(0xE0 | (cp >> 12));
					out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
					c = (unsigned char)(0x80 | (cp & 0x3F));
				}
				break;
			}
			default: c = (unsigned char)*p; break;
			}
			p++;
		} else p++;
		if (n + 1 >= cap) return -1;
		out[n++] = (char)c;
	}
	out[n] = 0;
	return 0;
}
/* Find key in the object at [obj,end). Returns value start; *ve_out is value
 * end (exclusive). Works for a bare object or one inside parameters. */
static const char *j_obj_find(const char *obj, const char *end, const char *key, const char **ve_out) {
	const char *p = j_skip_ws(obj, end);
	size_t klen = strlen(key);
	if (p >= end || *p != '{') return NULL;
	p++;
	for (;;) {
		char kb[96];
		const char *ke = NULL;
		p = j_skip_ws(p, end);
		if (p >= end || *p == '}') return NULL;
		if (*p != '"') return NULL;
		if (j_decode_str(p, end, kb, sizeof kb) < 0) return NULL;
		/* locate end of this key string */
		ke = j_skip_str(p, end);
		p = j_skip_ws(ke, end);
		if (p >= end || *p != ':') return NULL;
		p++;
		p = j_skip_ws(p, end);
		if (!strcmp(kb, key)) {
			if (ve_out) *ve_out = j_skip_val(p, end);
			return p;
		}
		p = j_skip_val(p, end);
		p = j_skip_ws(p, end);
		if (p < end && *p == ',') { p++; continue; }
		(void)klen;
		return NULL;
	}
}
static int j_obj_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}
static int j_obj_bool(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
	if (!v || !ve) return -1;
	if ((size_t)(ve - v) == 4 && !strncmp(v, "true", 4)) { *out = 1; return 0; }
	if ((size_t)(ve - v) == 5 && !strncmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}
static int j_obj_int(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL, *v = j_obj_find(obj, end, key, &ve);
	char buf[32];
	size_t len;
	char *e = NULL;
	long val;
	if (!v) return -1;
	len = (size_t)(ve - v);
	if (len == 0 || len >= sizeof buf) return -1;
	memcpy(buf, v, len); buf[len] = 0;
	val = strtol(buf, &e, 10);
	if (e == buf || *e) return -1;
	*out = (int)val;
	return 0;
}
static const char *p_find(const char *params, const char *pend, const char *key, const char **ve_out) {
	const char *v = j_obj_find(params, pend, key, ve_out);
	const char *ve2 = NULL, *vals;
	if (v) return v;
	vals = j_obj_find(params, pend, "values", &ve2);
	return vals ? j_obj_find(vals, ve2, key, ve_out) : NULL;
}
static int p_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	return v ? j_decode_str(v, ve, out, cap) : -1;
}
static int p_int(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = p_find(params, pend, key, &ve);
	char buf[32]; size_t len; char *e = NULL; long val;
	if (!v) return -1;
	len = (size_t)(ve - v);
	if (len == 0 || len >= sizeof buf) return -1;
	memcpy(buf, v, len); buf[len] = 0;
	val = strtol(buf, &e, 10);
	if (e == buf || *e) return -1;
	*out = (int)val;
	return 0;
}

/* ---------------- small helpers ---------------- */
static uint32_t fnv1a(const char *s) {
	uint32_t h = 2166136261u;
	while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
	return h;
}
static int valid_ipv4(const char *s) {
	struct in_addr a;
	return s && inet_pton(AF_INET, s, &a) == 1;
}
static int normalize_mac(const char *s, char out[18]) {
	int hex[12], i, n = 0;
	if (!s) return -1;
	for (const char *p = s; *p; p++) {
		if (*p == ':' || *p == '-' || *p == ' ' || *p == '\t') continue;
		if (hexval((unsigned char)*p) < 0 || n >= 12) return -1;
		hex[n++] = hexval((unsigned char)*p);
	}
	if (n != 12) return -1;
	{
		int o = 0;
		for (i = 0; i < 6; i++) {
			if (i) out[o++] = ':';
			out[o++] = "0123456789abcdef"[hex[2 * i]];
			out[o++] = "0123456789abcdef"[hex[2 * i + 1]];
		}
		out[o] = 0;
	}
	return 0;
}
static int mac_ok(const char *s) {
	char tmp[18];
	return !s[0] || normalize_mac(s, tmp) == 0;
}
static void sanitize_text(char *s, size_t cap) {
	size_t n, i, w = 0;
	if (!s || !cap) return;
	n = strlen(s);
	for (i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c < 0x20 || c == 0x7f) c = ' ';
		if (c == ' ' && (w == 0 || s[w - 1] == ' ')) continue;
		if (w + 1 < cap) s[w++] = (char)c;
	}
	while (w && s[w - 1] == ' ') w--;
	s[w] = 0;
}
static void normalize_cmd(const char *in, char *out, size_t cap) {
	size_t n = 0;
	for (const char *p = in; *p && n + 1 < cap; p++)
		if (*p != ' ' && *p != '\t') out[n++] = (char)tolower((unsigned char)*p);
	out[n] = 0;
}
static void trim_copy(char *dst, size_t cap, const char *src, size_t len) {
	size_t n = 0;
	while (len && (src[0] == ' ' || src[0] == '\t' || src[0] == '\r' || src[0] == '\n')) { src++; len--; }
	while (len && (src[len - 1] == ' ' || src[len - 1] == '\t' || src[len - 1] == '\r' || src[len - 1] == '\n')) len--;
	while (len && n + 1 < cap) { dst[n] = src[n]; n++; len--; }
	dst[n] = 0;
}

/* ---------------- device store ---------------- */
struct input_entry { char code[16]; char name[48]; };
struct fav_entry { char name[64]; char mid[96]; };
struct dev {
	int used;
	char id[24];		/* denonavr… or heos… */
	char typeid[8];		/* "avr" or "heos" */
	char host[16], mac[18], name[64], model[64], vendor[64];
	char pid[24];		/* HEOS player id */
	char fav_sid[24];	/* HEOS Favourites source id */
	/* AVR state */
	char power[12];		/* on|standby|unknown */
	char input_code[16], input_name[48];
	double volume; int volume_known;	/* MV steps: dB = value - 80 */
	int muted, mute_known;
	char soundmode[48], zone2power[12], zone3power[12];
	int z2muted, z2mute_known, z3muted, z3mute_known;
	/* HEOS state */
	char playstate[16];	/* play|pause|stop|unknown */
	char title[80], artist[80];
	int heos_volume, heos_volume_known;
	long long last_ok;
	unsigned long keys, connects;
	char error[128];
	int reachable;
	struct input_entry inputs[MAX_INPUTS_STORED]; int ninputs;
	struct fav_entry favs[MAX_FAVS]; int nfavs;
};
static struct dev devs[MAX_DEVS];
static unsigned cfg_revision = 1;
static int minor_ver = -1;
static int vault_loaded;
static int load_pending;
static int stopping;

struct avr_input_def { const char *code, *cmdid, *label; };
static const struct avr_input_def AVR_INPUTS[] = {
	{ "HDMI1", "inputhdmi1", "HDMI 1" }, { "HDMI2", "inputhdmi2", "HDMI 2" },
	{ "HDMI3", "inputhdmi3", "HDMI 3" }, { "HDMI4", "inputhdmi4", "HDMI 4" },
	{ "HDMI5", "inputhdmi5", "HDMI 5" }, { "HDMI6", "inputhdmi6", "HDMI 6" },
	{ "HDMI7", "inputhdmi7", "HDMI 7" },
	{ "SAT/CBL", "inputsatcbl", "SAT/CBL" }, { "DVD", "inputdvd", "DVD" },
	{ "BD", "inputbd", "Blu-ray" }, { "GAME", "inputgame", "Game" },
	{ "MPLAY", "inputmplay", "Media Player" }, { "TV", "inputtv", "TV" },
	{ "TUNER", "inputtuner", "Tuner" }, { "NET", "inputnet", "Network" },
	{ "USB/IPOD", "inputusb", "USB/iPod" }, { "BT", "inputbt", "Bluetooth" },
	{ "CD", "inputcd", "CD" }, { "AUX1", "inputaux1", "AUX 1" },
	{ "PHONO", "inputphono", "Phono" },
};
#define N_AVR_INPUTS (sizeof(AVR_INPUTS) / sizeof(AVR_INPUTS[0]))

static const struct avr_input_def *avr_input_by_code(const char *code) {
	/* Aliases the receiver may report instead of the SI code. */
	static const struct { const char *alias, *code; } ALIASES[] = {
		{ "HDMI 1", "HDMI1" }, { "HDMI 2", "HDMI2" }, { "HDMI 3", "HDMI3" },
		{ "HDMI 4", "HDMI4" }, { "HDMI 5", "HDMI5" }, { "HDMI 6", "HDMI6" },
		{ "HDMI 7", "HDMI7" },
		{ "TV AUDIO", "TV" }, { "CBL/SAT", "SAT/CBL" }, { "BLU-RAY", "BD" },
		{ "FM", "TUNER" }, { "NETWORK", "NET" }, { "IPOD/USB", "USB/IPOD" },
		{ "AUX", "AUX1" }, { "MEDIA PLAYER", "MPLAY" },
		{ "BLUETOOTH", "BT" }, { "SPOTIFY", "NET" },
	};
	size_t i;
	for (i = 0; i < N_AVR_INPUTS; i++)
		if (!strcasecmp(code, AVR_INPUTS[i].code)) return &AVR_INPUTS[i];
	for (i = 0; i < sizeof(ALIASES) / sizeof(ALIASES[0]); i++)
		if (!strcasecmp(code, ALIASES[i].alias)) {
			size_t k;
			for (k = 0; k < N_AVR_INPUTS; k++)
				if (!strcmp(ALIASES[i].code, AVR_INPUTS[k].code)) return &AVR_INPUTS[k];
		}
	return NULL;
}
static void dev_clear_state(struct dev *d) {
	snprintf(d->power, sizeof d->power, "unknown");
	snprintf(d->playstate, sizeof d->playstate, "unknown");
	snprintf(d->zone2power, sizeof d->zone2power, "unknown");
	snprintf(d->zone3power, sizeof d->zone3power, "unknown");
}
static struct dev *dev_new(void) {
	int i;
	for (i = 0; i < MAX_DEVS; i++) if (!devs[i].used) { memset(&devs[i], 0, sizeof devs[i]); devs[i].used = 1; dev_clear_state(&devs[i]); return &devs[i]; }
	return NULL;
}
static struct dev *dev_by_id(const char *id) {
	int i;
	if (!id || !id[0]) return NULL;
	for (i = 0; i < MAX_DEVS; i++) if (devs[i].used && !strcmp(devs[i].id, id)) return &devs[i];
	return NULL;
}
static struct dev *dev_by_type_host(const char *typeid, const char *host) {
	int i;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && !strcmp(devs[i].typeid, typeid) && !strcmp(devs[i].host, host)) return &devs[i];
	return NULL;
}
static int dev_count(void) {
	int i, n = 0;
	for (i = 0; i < MAX_DEVS; i++) if (devs[i].used) n++;
	return n;
}
static void make_dev_id(const char *typeid, const char *host, char out[24]) {
	char seed[40];
	snprintf(seed, sizeof seed, "%s:%s", typeid, host);
	snprintf(out, 24, "%s%08x", !strcmp(typeid, "heos") ? "heos" : "denonavr", fnv1a(seed));
}
static void set_err(struct dev *d, const char *msg) {
	if (d) snprintf(d->error, sizeof d->error, "%s", msg ? msg : "");
}
static int dev_is_connected(const struct dev *d) {
	return d->used && d->reachable && d->last_ok && now_ms() - d->last_ok < 300000;
}
static const char *dev_power_of(const struct dev *d) {
	if (!strcmp(d->typeid, "heos")) {
		if (!strcmp(d->playstate, "play") || !strcmp(d->playstate, "pause")) return "on";
		if (!strcmp(d->playstate, "stop")) return "standby";
		return "unknown";
	}
	return d->power;
}
static void dev_set_default_inputs(struct dev *d) {
	size_t i;
	d->ninputs = 0;
	for (i = 0; i < N_AVR_INPUTS && d->ninputs < MAX_INPUTS_STORED; i++) {
		snprintf(d->inputs[d->ninputs].code, sizeof d->inputs[0].code, "%s", AVR_INPUTS[i].code);
		snprintf(d->inputs[d->ninputs].name, sizeof d->inputs[0].name, "%s", AVR_INPUTS[i].label);
		d->ninputs++;
	}
}
static const char *dev_input_label_for(struct dev *d, const char *code) {
	const struct avr_input_def *def = avr_input_by_code(code);
	int i;
	if (def) code = def->code;
	for (i = 0; i < d->ninputs; i++)
		if (!strcasecmp(code, d->inputs[i].code)) return d->inputs[i].name;
	return def ? def->label : code;
}

/* ---------------- IPC on fd 3 ---------------- */
static unsigned char in_buf[FRAME_MAX + 4];
static size_t in_len;
static int ipc_eof;
static char *pending_frames[16];
static int pending_n;

static int ipc_write_all(const char *data, size_t len) {
	size_t sent = 0;
	while (sent < len) {
		ssize_t n = send(IPC_FD, data + sent, len - sent, MSG_NOSIGNAL);
		if (n > 0) { sent += (size_t)n; continue; }
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			struct pollfd p = { IPC_FD, POLLOUT, 0 };
			if (poll(&p, 1, 2000) <= 0) return 0;
			continue;
		}
		return 0;
	}
	return 1;
}
static int ipc_queue_frame(const char *json, size_t len) {
	char *copy;
	if (pending_n >= 16) return 0;
	copy = (char *)malloc(len + 1);
	if (!copy) return 0;
	memcpy(copy, json, len); copy[len] = 0;
	pending_frames[pending_n++] = copy;
	return 1;
}
static int ipc_send_json(const char *json) {
	size_t len = strlen(json);
	unsigned char hdr[4] = { (unsigned char)(len >> 24), (unsigned char)(len >> 16), (unsigned char)(len >> 8), (unsigned char)len };
	char *both = (char *)malloc(len + 4);
	int ok;
	if (!both) return 0;
	memcpy(both, hdr, 4); memcpy(both + 4, json, len);
	ok = ipc_write_all(both, len + 4);
	free(both);
	return ok;
}
static void reply_result(const char *id_raw, const char *result_obj) {
	struct sbuf s;
	sb_init(&s, strlen(result_obj) + 64);
	sb(&s, "{\"id\":%s,\"result\":%s}", id_raw, result_obj);
	if (!s.over && s.b) ipc_send_json(s.b);
	sb_free(&s);
}
static void reply_error(const char *id_raw, const char *code, const char *message) {
	struct sbuf s;
	sb_init(&s, 512);
	sb(&s, "{\"id\":%s,\"error\":{\"code\":", id_raw);
	sb_str(&s, code);
	sb(&s, ",\"message\":");
	sb_str(&s, message ? message : "");
	sb(&s, "}}");
	if (!s.over && s.b) ipc_send_json(s.b);
	sb_free(&s);
}
/* Read one complete frame within timeout_ms. Returns malloc'd JSON or NULL
 * on timeout; sets ipc_eof on hangup. */
static char *ipc_read_frame(int timeout_ms) {
	long long deadline = now_ms() + timeout_ms;
	for (;;) {
		if (in_len >= 4) {
			uint32_t flen = ((uint32_t)in_buf[0] << 24) | ((uint32_t)in_buf[1] << 16) | ((uint32_t)in_buf[2] << 8) | in_buf[3];
			if (flen == 0 || flen > FRAME_MAX) { ipc_eof = 1; return NULL; }
			if (in_len >= 4 + (size_t)flen) {
				char *msg = (char *)malloc((size_t)flen + 1);
				if (!msg) { ipc_eof = 1; return NULL; }
				memcpy(msg, in_buf + 4, flen); msg[flen] = 0;
				memmove(in_buf, in_buf + 4 + flen, in_len - 4 - flen);
				in_len -= 4 + flen;
				return msg;
			}
		}
		if (ipc_eof) return NULL;
		{
			long long remain = deadline - now_ms();
			struct pollfd p = { IPC_FD, POLLIN, 0 };
			int slice, r;
			ssize_t n;
			if (remain <= 0) return NULL;
			slice = remain > 200 ? 200 : (int)remain;
			r = poll(&p, 1, slice);
			if (r < 0) { if (errno == EINTR) continue; ipc_eof = 1; return NULL; }
			if (r == 0) continue;
			if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
				if (in_len >= sizeof in_buf) { ipc_eof = 1; return NULL; }
				n = recv(IPC_FD, in_buf + in_len, sizeof in_buf - in_len, 0);
				if (n > 0) in_len += (size_t)n;
				else if (n == 0) ipc_eof = 1;
				else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) ipc_eof = 1;
			}
		}
	}
}
static char *ipc_next_frame(int timeout_ms) {
	char *f;
	if (pending_n > 0) {
		f = pending_frames[0];
		memmove(pending_frames, pending_frames + 1, sizeof(char *) * (size_t)(pending_n - 1));
		pending_n--;
		return f;
	}
	return ipc_read_frame(timeout_ms);
}

/* ---------------- brokered vault / arp / wol ---------------- */

/* ==ASYNC== */
static int b64_val(int c) {
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return c - 'a' + 26;
	if (c >= '0' && c <= '9') return c - '0' + 52;
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}
static int b64_decode(const char *in, char *out, size_t cap) {
	size_t n = 0;
	int acc = 0, accbits = 0;
	for (const char *p = in; *p; p++) {
		int v;
		if (*p == '=') break;
		v = b64_val((unsigned char)*p);
		if (v < 0) continue;
		acc = (acc << 6) | v;
		accbits += 6;
		if (accbits >= 8) {
			accbits -= 8;
			if (n + 1 >= cap) return -1;
			out[n++] = (char)((acc >> accbits) & 0xff);
		}
	}
	out[n] = 0;
	return 0;
}
static char *devices_serialize(size_t *len_out) {
	struct sbuf s;
	int i, j, first = 1;
	sb_init(&s, 8192);
	sb(&s, "[");
	for (i = 0; i < MAX_DEVS; i++) {
		struct dev *d = &devs[i];
		if (!d->used) continue;
		sb(&s, "%s{\"id\":", first ? "" : ",");
		sb_str(&s, d->id);
		sb(&s, ",\"typeId\":"); sb_str(&s, d->typeid);
		sb(&s, ",\"host\":"); sb_str(&s, d->host);
		sb(&s, ",\"mac\":"); sb_str(&s, d->mac);
		sb(&s, ",\"name\":"); sb_str(&s, d->name);
		sb(&s, ",\"model\":"); sb_str(&s, d->model);
		sb(&s, ",\"vendor\":"); sb_str(&s, d->vendor);
		sb(&s, ",\"pid\":"); sb_str(&s, d->pid);
		sb(&s, ",\"favSid\":"); sb_str(&s, d->fav_sid);
		sb(&s, ",\"inputs\":[");
		for (j = 0; j < d->ninputs; j++) {
			sb(&s, "%s{\"code\":", j ? "," : "");
			sb_str(&s, d->inputs[j].code);
			sb(&s, ",\"name\":");
			sb_str(&s, d->inputs[j].name);
			sb(&s, "}");
		}
		sb(&s, "],\"favourites\":[");
		for (j = 0; j < d->nfavs; j++) {
			sb(&s, "%s{\"name\":", j ? "," : "");
			sb_str(&s, d->favs[j].name);
			sb(&s, ",\"mid\":");
			sb_str(&s, d->favs[j].mid);
			sb(&s, "}");
		}
		sb(&s, "]}");
		first = 0;
		if (s.over) break;
	}
	sb(&s, "]");
	if (s.over) { sb_free(&s); *len_out = 0; return NULL; }
	*len_out = s.n;
	return s.b;
}
static void devices_parse(const char *text) {
	const char *end = text + strlen(text);
	const char *p = text;
	p = j_skip_ws(p, end);
	if (p >= end || *p != '[') return;
	p++;
	for (;;) {
		const char *obj, *oe = NULL, *arr;
		struct dev *d;
		p = j_skip_ws(p, end);
		if (p >= end || *p == ']') return;
		obj = p;
		oe = j_skip_val(p, end);
		d = dev_new();
		if (!d) return;
		j_obj_str(obj, oe, "id", d->id, sizeof d->id);
		j_obj_str(obj, oe, "typeId", d->typeid, sizeof d->typeid);
		if (!d->typeid[0]) snprintf(d->typeid, sizeof d->typeid, "avr");
		j_obj_str(obj, oe, "host", d->host, sizeof d->host);
		j_obj_str(obj, oe, "mac", d->mac, sizeof d->mac);
		j_obj_str(obj, oe, "name", d->name, sizeof d->name);
		j_obj_str(obj, oe, "model", d->model, sizeof d->model);
		j_obj_str(obj, oe, "vendor", d->vendor, sizeof d->vendor);
		j_obj_str(obj, oe, "pid", d->pid, sizeof d->pid);
		j_obj_str(obj, oe, "favSid", d->fav_sid, sizeof d->fav_sid);
		if (!d->id[0] && d->host[0]) make_dev_id(d->typeid, d->host, d->id);
		arr = j_obj_find(obj, oe, "inputs", NULL);
		if (arr && *arr == '[') {
			const char *q = arr + 1, *qend = oe;
			while (q < qend) {
				const char *qe = NULL, *io;
				q = j_skip_ws(q, qend);
				if (q >= qend || *q == ']') break;
				io = q; qe = j_skip_val(q, qend);
				if (d->ninputs < MAX_INPUTS_STORED) {
					j_obj_str(io, qe, "code", d->inputs[d->ninputs].code, sizeof d->inputs[0].code);
					j_obj_str(io, qe, "name", d->inputs[d->ninputs].name, sizeof d->inputs[0].name);
					if (d->inputs[d->ninputs].code[0]) d->ninputs++;
				}
				q = qe;
				if (q < qend && *q == ',') q++;
			}
		}
		arr = j_obj_find(obj, oe, "favourites", NULL);
		if (arr && *arr == '[') {
			const char *q = arr + 1, *qend = oe;
			while (q < qend) {
				const char *qe = NULL, *fo;
				q = j_skip_ws(q, qend);
				if (q >= qend || *q == ']') break;
				fo = q; qe = j_skip_val(q, qend);
				if (d->nfavs < MAX_FAVS) {
					j_obj_str(fo, qe, "name", d->favs[d->nfavs].name, sizeof d->favs[0].name);
					j_obj_str(fo, qe, "mid", d->favs[d->nfavs].mid, sizeof d->favs[0].mid);
					if (d->favs[d->nfavs].mid[0]) d->nfavs++;
				}
				q = qe;
				if (q < qend && *q == ',') q++;
			}
		}
		p = oe;
		if (p < end && *p == ',') p++;
	}
}
struct avr_probe { int saw_power; int saw_any; };
static void avr_line(struct dev *d, const char *line_in) {
	char line[256];
	snprintf(line, sizeof line, "%s", line_in);
	if (!line[0]) return;
	if (!strcmp(line, "PWON")) { snprintf(d->power, sizeof d->power, "on"); return; }
	if (!strcmp(line, "PWSTANDBY")) { snprintf(d->power, sizeof d->power, "standby"); return; }
	if (!strcmp(line, "ZMON")) { snprintf(d->power, sizeof d->power, "on"); return; }
	if (!strcmp(line, "ZMOFF")) { snprintf(d->power, sizeof d->power, "standby"); return; }
	if (!strcmp(line, "Z2ON")) { snprintf(d->zone2power, sizeof d->zone2power, "on"); return; }
	if (!strcmp(line, "Z2OFF")) { snprintf(d->zone2power, sizeof d->zone2power, "standby"); return; }
	if (!strcmp(line, "Z3ON")) { snprintf(d->zone3power, sizeof d->zone3power, "on"); return; }
	if (!strcmp(line, "Z3OFF")) { snprintf(d->zone3power, sizeof d->zone3power, "standby"); return; }
	if (!strcmp(line, "MUON")) { d->muted = 1; d->mute_known = 1; return; }
	if (!strcmp(line, "MUOFF")) { d->muted = 0; d->mute_known = 1; return; }
	if (!strcmp(line, "Z2MUON")) { d->z2muted = 1; d->z2mute_known = 1; return; }
	if (!strcmp(line, "Z2MUOFF")) { d->z2muted = 0; d->z2mute_known = 1; return; }
	if (!strcmp(line, "Z3MUON")) { d->z3muted = 1; d->z3mute_known = 1; return; }
	if (!strcmp(line, "Z3MUOFF")) { d->z3muted = 0; d->z3mute_known = 1; return; }
	if (!strncmp(line, "MV", 2) && line[2] && isdigit((unsigned char)line[2])) {
		char *e = NULL;
		long v = strtol(line + 2, &e, 10);
		if (e && !*e && (v >= 0 && v <= 980)) {
			/* MV46 means -34 dB; MV465 means -33.5 dB. Store steps. */
			if (v <= 98) d->volume = (double)v;
			else d->volume = v / 10.0;
			d->volume_known = 1;
		}
		return;
	}
	if (!strncmp(line, "SI", 2) && line[2]) {
		const struct avr_input_def *def;
		snprintf(d->input_code, sizeof d->input_code, "%s", line + 2);
		def = avr_input_by_code(line + 2);
		if (def) snprintf(d->input_code, sizeof d->input_code, "%s", def->code);
		snprintf(d->input_name, sizeof d->input_name, "%s", dev_input_label_for(d, line + 2));
		return;
	}
	if (!strncmp(line, "MS", 2) && line[2] && strncmp(line + 2, "QUICK", 5) && strncmp(line + 2, "SMART", 5)) {
		char mode[48];
		trim_copy(mode, sizeof mode, line + 2, strlen(line + 2));
		/* receivers answer MS with words like "DIRECT" or "PL2 GAME" */
		if (mode[0] && isalpha((unsigned char)mode[0]))
			snprintf(d->soundmode, sizeof d->soundmode, "%s", mode);
		return;
	}
}
/* The probe context carries the device through a small wrapper. */
static int xml_text_between(const char *xml, const char *open_tag, const char *close_tag, char *out, size_t cap) {
	const char *a = strstr(xml, open_tag);
	const char *b;
	if (!a) return -1;
	a += strlen(open_tag);
	b = strstr(a, close_tag);
	if (!b) return -1;
	trim_copy(out, cap, a, (size_t)(b - a));
	return 0;
}
static int xml_field(const char *xml, const char *tag, char *out, size_t cap) {
	char open[48], close[48];
	snprintf(open, sizeof open, "<%s>", tag);
	snprintf(close, sizeof close, "</%s>", tag);
	return xml_text_between(xml, open, close, out, cap) == 0;
}
/* Leaf text nodes inside a section that are directly followed by </value>. */
static int xml_leaf_values(const char *section, char values[][48], int max_values) {
	int n = 0;
	const char *p = section;
	while (n < max_values) {
		const char *close = strstr(p, "</value>");
		const char *gt;
		char tmp[64];
		if (!close) break;
		gt = close;
		while (gt > section && gt[-1] != '>') gt--;
		if (gt >= close) { p = close + 8; continue; }
		trim_copy(tmp, sizeof tmp, gt, (size_t)(close - gt));
		if (tmp[0]) snprintf(values[n++], 48, "%s", tmp);
		p = close + 8;
	}
	return n;
}
static int xml_section_values(const char *xml, const char *section_tag, char values[][48], int max_values) {
	char open[64], close[64];
	const char *a, *b;
	char *copy, *endcopy;
	int n;
	snprintf(open, sizeof open, "<%s>", section_tag);
	snprintf(close, sizeof close, "</%s>", section_tag);
	a = strstr(xml, open);
	if (!a) return 0;
	a += strlen(open);
	b = strstr(a, close);
	if (!b) return 0;
	copy = (char *)malloc((size_t)(b - a) + 1);
	if (!copy) return 0;
	memcpy(copy, a, (size_t)(b - a)); copy[b - a] = 0;
	endcopy = copy + (b - a);
	(void)endcopy;
	n = xml_leaf_values(copy, values, max_values);
	free(copy);
	return n;
}
/* Refresh an AVR's input list (codes present + renamed labels), model and
 * MAC from the receiver's HTTP pages. Best effort: on any failure the
 * built-in defaults stay. Fills found_model/found_vendor/found_mac. */
static const char *heos_payload(const char *resp, size_t *len_out) {
	const char *ve = NULL, *v = j_obj_find(resp, resp + strlen(resp), "payload", &ve);
	if (len_out) *len_out = v && ve ? (size_t)(ve - v) : 0;
	return v;
}
/* An id that may be a JSON number or string (HEOS pids/sids vary). */
static int heos_id_field(const char *obj, const char *obj_end, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = j_obj_find(obj, obj_end, key, &ve);
	if (!v || !ve) return -1;
	if (*v == '"') return j_decode_str(v, ve, out, cap);
	{
		size_t len = (size_t)(ve - v);
		if (len == 0 || len >= cap) return -1;
		memcpy(out, v, len); out[len] = 0;
		return 0;
	}
}
struct heos_player { char pid[24], name[64], model[64]; };
static int heos_parse_players(const char *resp, struct heos_player *out, int max_out) {
	size_t plen = 0;
	const char *pl = heos_payload(resp, &plen);
	const char *pend, *p;
	int n = 0;
	if (!pl || *pl != '[') return 0;
	pend = pl + plen;
	p = pl + 1;
	while (n < max_out) {
		const char *oe = NULL, *o;
		p = j_skip_ws(p, pend);
		if (p >= pend || *p == ']') break;
		o = p;
		oe = j_skip_val(p, pend);
		memset(&out[n], 0, sizeof out[n]);
		heos_id_field(o, oe, "pid", out[n].pid, sizeof out[n].pid);
		j_obj_str(o, oe, "name", out[n].name, sizeof out[n].name);
		j_obj_str(o, oe, "model", out[n].model, sizeof out[n].model);
		if (out[n].pid[0]) n++;
		p = oe;
		if (p < pend && *p == ',') p++;
	}
	return n;
}
static void sb_dev(struct sbuf *s, const struct dev *d) {
	const char *power = dev_power_of(d);
	int on = !strcmp(power, "on");
	sb(s, "{\"id\":\"%s\",\"deviceId\":\"%s\",\"typeId\":\"%s\",\"name\":", d->id, d->id, d->typeid);
	sb_str(s, d->name);
	sb(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"connected\":%s,\"on\":%s,\"power\":\"%s\",\"paired\":true,",
	   d->host, d->mac, dev_is_connected(d) ? "true" : "false", on ? "true" : "false", power);
	if (!strcmp(d->typeid, "heos")) {
		sb(s, "\"playstate\":");
		sb_str(s, d->playstate);
		if (d->heos_volume_known) sb(s, ",\"volume\":%d", d->heos_volume);
		sb(s, ",\"muted\":%s", d->mute_known && d->muted ? "true" : "false");
		sb(s, ",\"title\":"); sb_str(s, d->title);
		sb(s, ",\"artist\":"); sb_str(s, d->artist);
	} else {
		sb(s, "\"input\":");
		sb_str(s, d->input_name[0] ? d->input_name : d->input_code);
		if (d->volume_known) {
			if (d->volume == (double)(long long)d->volume) sb(s, ",\"volume\":%lld", (long long)d->volume);
			else sb(s, ",\"volume\":%.1f", d->volume);
		}
		sb(s, ",\"muted\":%s", d->mute_known && d->muted ? "true" : "false");
		sb(s, ",\"input_code\":"); sb_str(s, d->input_code);
		sb(s, ",\"soundmode\":"); sb_str(s, d->soundmode);
		sb(s, ",\"zone2power\":\"%s\",\"zone3power\":\"%s\"", d->zone2power, d->zone3power);
	}
	sb(s, ",\"keys_sent\":%lu,\"keyssent\":%lu,\"connects\":%lu,\"vendor\":", d->keys, d->keys, d->connects);
	sb_str(s, d->vendor);
	sb(s, ",\"model\":"); sb_str(s, d->model);
	sb(s, ",\"error\":"); sb_str(s, d->error);
	if (!strcmp(d->typeid, "heos")) {
		int j;
		sb(s, ",\"favourites\":[");
		for (j = 0; j < d->nfavs; j++) {
			sb(s, "%s{\"name\":", j ? "," : "");
			sb_str(s, d->favs[j].name);
			sb(s, ",\"mid\":"); sb_str(s, d->favs[j].mid);
			sb(s, "}");
		}
		sb(s, "]");
	} else {
		int j;
		sb(s, ",\"inputs\":[");
		for (j = 0; j < d->ninputs; j++) {
			sb(s, "%s{\"code\":", j ? "," : "");
			sb_str(s, d->inputs[j].code);
			sb(s, ",\"name\":"); sb_str(s, d->inputs[j].name);
			sb(s, "}");
		}
		sb(s, "]");
	}
	sb(s, "}");
}
static void emit_state_changed(const struct dev *d) {
	struct sbuf s;
	sb_init(&s, 4096);
	sb(&s, "{\"event\":\"state.changed\",\"params\":");
	if (s.b) {
		struct sbuf inner;
		sb_init(&inner, 4096);
		sb_dev(&inner, d);
		if (inner.b && !inner.over) sb(&s, "%s", inner.b);
		else sb(&s, "{\"deviceId\":\"%s\"}", d->id);
		sb_free(&inner);
	}
	sb(&s, "}");
	if (!s.over && s.b) ipc_send_json(s.b);
	sb_free(&s);
}

static int avr_telnet_string(const char *norm, char *out, size_t cap) {
	struct { const char *id, *cmd; } tab[] = {
		{ "poweron", "PWON" }, { "poweroff", "PWSTANDBY" },
		{ "volumeup", "MVUP" }, { "volumedown", "MVDOWN" },
		{ "muteon", "MUON" }, { "muteoff", "MUOFF" },
		{ "soundmodedirect", "MSDIRECT" }, { "soundmodepure", "MSPURE DIRECT" },
		{ "soundmodestereo", "MSSTEREO" }, { "soundmodemovie", "MSMOVIE" },
		{ "soundmodemusic", "MSMUSIC" }, { "soundmodegame", "MSGAME" },
		{ "zone2poweron", "Z2ON" }, { "zone2poweroff", "Z2OFF" },
		{ "zone2volumeup", "Z2UP" }, { "zone2volumedown", "Z2DOWN" },
		{ "zone3poweron", "Z3ON" }, { "zone3poweroff", "Z3OFF" },
		{ "zone3volumeup", "Z3UP" }, { "zone3volumedown", "Z3DOWN" },
	};
	size_t i;
	for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++)
		if (!strcmp(norm, tab[i].id)) { snprintf(out, cap, "%s", tab[i].cmd); return 1; }
	for (i = 0; i < N_AVR_INPUTS; i++)
		if (!strcmp(norm, AVR_INPUTS[i].cmdid)) { snprintf(out, cap, "SI%s", AVR_INPUTS[i].code); return 1; }
	return 0;
}
static const char *MSG_AVR_UNREACHABLE =
	"Couldn't reach the receiver. It may be off, or its network control isn't set to Always On "
	"(receiver menu: Setup > Network > Network Control / IP Control). Check it is on the same "
	"network as the hub and the address is right.";
static const char *MSG_HEOS_UNREACHABLE =
	"Couldn't reach the HEOS player. Check it is plugged in, on the same network as the hub, "
	"and the address is right.";

/* ==================================================================
 * Async core.
 *
 * The supervisor fails a worker that leaves any request unanswered for
 * 450 ms (health included), so no hub request may block on a device.
 * One job runs at a time (like the other first-party workers); device
 * sockets, the HTTP fetches and brokered calls are all poll-driven
 * stages, and the hub's health/stop/read-only requests are answered
 * between stages. Hub requests that arrive mid-job wait in a bounded
 * queue and run when the job clears.
 * ================================================================== */
enum { CONN_IDLE, CONN_CONNECTING, CONN_WRITING, CONN_READING, CONN_DONE, CONN_FAILED };
typedef void (*line_cb_t)(void *ctx, const char *line);
struct conn {
	int fd, state, is_http;
	char host[16];
	int port;
	char *wbuf;
	size_t wlen, wsent;
	char line[LINE_MAX];
	size_t llen;
	int loverflow;
	long long phase_deadline, read_deadline, last_data;
	int quiet_ms, max_ms;
	line_cb_t cb;
	void *cbctx;
	char *body;
	size_t blen, bcap;
	int status;
};
static struct conn conn;
static void conn_close(void) {
	if (conn.fd >= 0) close(conn.fd);
	conn.fd = -1;
	conn.state = CONN_IDLE;
	free(conn.wbuf); conn.wbuf = NULL; conn.wlen = conn.wsent = 0;
	free(conn.body); conn.body = NULL; conn.blen = conn.bcap = 0;
	conn.llen = 0;
	conn.loverflow = 0;
}
static int conn_start(const char *host, int port, const char *wbuf, int is_http,
		      int quiet_ms, int max_ms, line_cb_t cb, void *cbctx) {
	struct sockaddr_in sa;
	int flags;
	conn_close();
	memset(&sa, 0, sizeof sa);
	sa.sin_family = AF_INET;
	sa.sin_port = htons((unsigned short)port);
	if (inet_pton(AF_INET, host, &sa.sin_addr) != 1) { conn.state = CONN_FAILED; return -1; }
	conn.fd = socket(AF_INET, SOCK_STREAM, 0);
	if (conn.fd < 0) { conn.state = CONN_FAILED; return -1; }
	flags = fcntl(conn.fd, F_GETFL, 0);
	fcntl(conn.fd, F_SETFL, flags | O_NONBLOCK);
	snprintf(conn.host, sizeof conn.host, "%s", host);
	conn.port = port;
	conn.is_http = is_http;
	conn.quiet_ms = quiet_ms;
	conn.max_ms = max_ms;
	conn.cb = cb;
	conn.cbctx = cbctx;
	conn.wlen = strlen(wbuf ? wbuf : "");
	conn.wbuf = (char *)malloc(conn.wlen + 1);
	if (!conn.wbuf) { conn.state = CONN_FAILED; return -1; }
	memcpy(conn.wbuf, wbuf ? wbuf : "", conn.wlen + 1);
	conn.wsent = 0;
	conn.status = 0;
	conn.phase_deadline = now_ms() + connect_timeout_ms;
	conn.state = CONN_CONNECTING;
	if (connect(conn.fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		conn.state = CONN_FAILED;
		return -1;
	}
	return 0;
}
static void conn_begin_read(void) {
	struct timeval tv;
	tv.tv_sec = 2; tv.tv_usec = 0;
	setsockopt(conn.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	conn.state = CONN_READING;
	conn.read_deadline = now_ms() + conn.max_ms;
	conn.last_data = now_ms();
	conn.llen = 0;
	conn.loverflow = 0;
}
static void conn_feed_line(void) {
	char tmp[LINE_MAX];
	size_t len = conn.llen;
	while (len && (conn.line[len - 1] == '\r' || conn.line[len - 1] == '\n')) len--;
	if (len >= sizeof tmp) len = sizeof tmp - 1;
	memcpy(tmp, conn.line, len);
	tmp[len] = 0;
	conn.llen = 0;
	conn.loverflow = 0;
	if (conn.cb) conn.cb(conn.cbctx, tmp);
}
static void conn_on_writable(void) {
	if (conn.state == CONN_CONNECTING) {
		int err = 0;
		socklen_t sl = sizeof err;
		if (getsockopt(conn.fd, SOL_SOCKET, SO_ERROR, &err, &sl) < 0 || err) {
			conn.state = CONN_FAILED;
			return;
		}
		conn.state = CONN_WRITING;
	}
	while (conn.state == CONN_WRITING && conn.wsent < conn.wlen) {
		ssize_t n = send(conn.fd, conn.wbuf + conn.wsent, conn.wlen - conn.wsent, MSG_NOSIGNAL);
		if (n > 0) { conn.wsent += (size_t)n; continue; }
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
		conn.state = CONN_FAILED;
		return;
	}
	if (conn.state == CONN_WRITING && conn.wsent >= conn.wlen) conn_begin_read();
}
static void conn_on_readable(void) {
	char chunk[4096];
	ssize_t n = recv(conn.fd, chunk, sizeof chunk, 0);
	if (n == 0) {
		conn.state = CONN_DONE;	/* peer closed: whatever we have is the answer */
		return;
	}
	if (n < 0) {
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return;
		conn.state = CONN_FAILED;
		return;
	}
	conn.last_data = now_ms();
	if (conn.is_http) {
		if (conn.blen + (size_t)n + 1 > conn.bcap) {
			size_t nc = conn.bcap ? conn.bcap * 2 : 8192;
			char *nb;
			while (nc < conn.blen + (size_t)n + 1) nc *= 2;
			if (nc > HTTP_BODY_MAX + 4096) nc = HTTP_BODY_MAX + 4096;
			nb = (char *)realloc(conn.body, nc);
			if (!nb) { conn.state = CONN_DONE; return; }
			conn.body = nb;
			conn.bcap = nc;
			if (conn.blen + (size_t)n + 1 > conn.bcap) {
				size_t take = conn.bcap - 1 - conn.blen;
				memcpy(conn.body + conn.blen, chunk, take);
				conn.blen += take;
				conn.body[conn.blen] = 0;
				conn.state = CONN_DONE;
				return;
			}
		}
		memcpy(conn.body + conn.blen, chunk, (size_t)n);
		conn.blen += (size_t)n;
		conn.body[conn.blen] = 0;
		return;
	}
	{
		ssize_t i;
		for (i = 0; i < n; i++) {
			char c = chunk[i];
			if (c == '\n') {
				if (!conn.loverflow) conn_feed_line();
				else { conn.llen = 0; conn.loverflow = 0; }
			} else if (c != '\r') {
				if (conn.llen + 1 < sizeof conn.line) conn.line[conn.llen++] = c;
				else conn.loverflow = 1;
			}
		}
	}
}
static void conn_tick(void) {
	long long now = now_ms();
	if (conn.state == CONN_CONNECTING && now >= conn.phase_deadline) {
		conn.state = CONN_FAILED;
		return;
	}
	if (conn.state == CONN_WRITING && now >= conn.phase_deadline + conn.max_ms) {
		conn.state = CONN_FAILED;
		return;
	}
	if (conn.state == CONN_READING) {
		if (conn.is_http) {
			if (now >= conn.read_deadline) conn.state = CONN_DONE;
			return;
		}
		if (now >= conn.read_deadline) { conn.state = CONN_DONE; return; }
		if (now - conn.last_data >= conn.quiet_ms) conn.state = CONN_DONE;
	}
}
static short conn_events(void) {
	if (conn.state == CONN_CONNECTING || conn.state == CONN_WRITING) return POLLOUT;
	if (conn.state == CONN_READING) return POLLIN;
	return 0;
}

/* ---------------- broker (async) ---------------- */
static unsigned broker_seq = 700000;
static int broker_outstanding;
static char broker_reply[FRAME_MAX];
static long long broker_deadline;
static void broker_send_async(const char *method, const char *params_obj) {
	struct sbuf s;
	sb_init(&s, strlen(params_obj) + 128);
	sb(&s, "{\"id\":%u,\"method\":", ++broker_seq);
	sb_str(&s, method);
	sb(&s, ",\"params\":%s}", params_obj);
	broker_outstanding = 1;
	broker_deadline = now_ms() + BROKER_TIMEOUT_MS;
	if (!s.b || s.over || !ipc_send_json(s.b)) broker_outstanding = 0;
	sb_free(&s);
}
static const char *broker_result(size_t *len_out) {
	const char *ve = NULL, *v = j_obj_find(broker_reply, broker_reply + strlen(broker_reply), "result", &ve);
	if (len_out) *len_out = v && ve ? (size_t)(ve - v) : 0;
	return v;
}
static int broker_result_ok(void) { return broker_outstanding == 0 && broker_result(NULL) != NULL; }

/* ---------------- job state ---------------- */
enum job_kind { J_NONE, J_LOAD, J_SEND, J_STATE, J_PAIR, J_REFRESH, J_SAVEONLY, J_DISCOVER };
enum job_stage {
	ST_START, ST_AVR, ST_HEOS, ST_HTTP, ST_HTTP2,
	ST_BROKER_SAVE, ST_BROKER_ARP, ST_BROKER_WOL, ST_LOAD,
	ST_DISC_COLLECT, ST_DISC_AVR, ST_DISC_HEOS
};
enum heos_purpose {
	HP_CMD, HP_PLAYSTATE, HP_VOLUME, HP_MUTE, HP_NOW,
	HP_SOURCES, HP_BROWSE, HP_PLAYERS
};
struct job {
	int kind, stage;
	char id_raw[24];
	struct dev *dev;	/* store slot, &tmpdev, or NULL */
	struct dev tmpdev;
	char devid[24];
	char norm[220];
	char raw[220];
	char error[256];
	int wol_tried;
	int probe_saw_any, probe_saw_power;
	int avr_phase;		/* 0 normal/query, 1 = mute-set second leg */
	char telnet_cmd[96];
	/* HEOS round-trips */
	int heos_purpose;
	int heos_any_ok, heos_refresh_idx;
	char heos_expect[48];
	int heos_result;	/* 0 ok, 1 refused, -1 no answer */
	char http_path[80];
	char resp[LINE_MAX];
	struct heos_player players[4];
	int nplayers;
	/* pair inputs */
	char pair_host[16], pair_mac[32], pair_name_in[80], pair_typeid_in[8], pair_pid_in[24];
	/* HTTP fetches */
	int http_try;
	char *http_body;
	/* discovery */
	int disc_fd;
	long long disc_until;
	char disc_hosts[6][16];
	int disc_nhosts, disc_idx;
};
static struct job job;
static int disc_searching;
static void job_clear(void) {
	conn_close();
	if (job.disc_fd >= 0) close(job.disc_fd);
	memset(&job, 0, sizeof job);
	job.disc_fd = -1;
}
static void job_step(void);

/* ---------------- line callbacks ---------------- */
static void job_avr_line(void *ctx, const char *line) {
	(void)ctx;
	job.probe_saw_any = 1;
	if (!strncmp(line, "PW", 2) || !strncmp(line, "ZM", 2)) job.probe_saw_power = 1;
	if (job.dev) avr_line(job.dev, line);
}
struct heos_match { int done, ok; };
static void job_heos_line(void *ctx, const char *line) {
	struct heos_match *m = (struct heos_match *)ctx;
	const char *end = line + strlen(line);
	const char *ve = NULL, *heos;
	char cmd[64] = "", result[16] = "";
	if (m->done) return;
	heos = j_obj_find(line, end, "heos", &ve);
	if (!heos) {
		if (strstr(line, "\"result\"")) {
			snprintf(job.resp, sizeof job.resp, "%s", line);
			m->done = 1;
			m->ok = strstr(line, "\"success\"") != NULL;
		}
		return;
	}
	j_obj_str(heos, ve, "command", cmd, sizeof cmd);
	j_obj_str(heos, ve, "result", result, sizeof result);
	if (cmd[0] && strcmp(cmd, job.heos_expect)) return;	/* an event line */
	snprintf(job.resp, sizeof job.resp, "%s", line);
	m->done = 1;
	m->ok = !strcmp(result, "success");
}
static struct heos_match heos_match;

/* ---------------- HTTP body parsers (AVR info pages) ---------------- */
static void parse_deviceinfo_body(struct dev *d, const char *body) {
	char v[96];
	if (xml_field(body, "ModelName", v, sizeof v) != 0 && v[0])
		snprintf(d->model, sizeof d->model, "%s", v);
	if (xml_field(body, "ManualModelName", v, sizeof v) != 0 && v[0] && !d->model[0])
		snprintf(d->model, sizeof d->model, "%s", v);
	if (xml_field(body, "MacAddress", v, sizeof v) != 0 && v[0]) {
		char norm[18];
		if (!d->mac[0] && normalize_mac(v, norm) == 0)
			snprintf(d->mac, sizeof d->mac, "%s", norm);
	}
	{
		const char *list = strstr(body, "<InputSource>");
		const char *list_end = list ? strstr(list, "</InputSource>") : NULL;
		if (list && list_end) {
			struct input_entry found[MAX_INPUTS_STORED];
			int nfound = 0;
			const char *p = list;
			while (nfound < MAX_INPUTS_STORED) {
				const char *sb = strstr(p, "<Source>");
				const char *se;
				char code[32], dflt[48];
				const struct avr_input_def *def;
				int dup = 0, k;
				if (!sb || sb >= list_end) break;
				se = strstr(sb, "</Source>");
				if (!se || se > list_end) break;
				if (xml_text_between(sb, "<FuncName>", "</FuncName>", code, sizeof code) < 0 ||
				    xml_text_between(sb, "<DefaultName>", "</DefaultName>", dflt, sizeof dflt) < 0) { p = se + 9; continue; }
				def = avr_input_by_code(code);
				if (!def) { p = se + 9; continue; }
				for (k = 0; k < nfound; k++) if (!strcmp(found[k].code, def->code)) dup = 1;
				if (!dup) {
					snprintf(found[nfound].code, sizeof found[0].code, "%s", def->code);
					snprintf(found[nfound].name, sizeof found[0].name, "%s", dflt[0] ? dflt : def->label);
					sanitize_text(found[nfound].name, sizeof found[0].name);
					nfound++;
				}
				p = se + 9;
			}
			if (nfound > 0) {
				memcpy(d->inputs, found, sizeof(struct input_entry) * (size_t)nfound);
				d->ninputs = nfound;
			}
		}
	}
}
static void parse_status_body(struct dev *d, const char *body) {
	static char funcs[24][48], renames[24][48], deletes[24][48];
	int nf, nr, nd, k;
	nf = xml_section_values(body, "InputFuncList", funcs, 24);
	nr = xml_section_values(body, "RenameSource", renames, 24);
	nd = xml_section_values(body, "SourceDelete", deletes, 24);
	for (k = 0; k < nf; k++) {
		const struct avr_input_def *def = avr_input_by_code(funcs[k]);
		int j;
		if (!def) continue;
		if (nd > k && !strcmp(deletes[k], "DEL")) {
			for (j = 0; j < d->ninputs; j++)
				if (!strcmp(d->inputs[j].code, def->code)) {
					memmove(&d->inputs[j], &d->inputs[j + 1], sizeof(struct input_entry) * (size_t)(d->ninputs - j - 1));
					d->ninputs--;
					break;
				}
			continue;
		}
		if (nr > k && renames[k][0]) {
			for (j = 0; j < d->ninputs; j++)
				if (!strcmp(d->inputs[j].code, def->code)) {
					snprintf(d->inputs[j].name, sizeof d->inputs[0].name, "%s", renames[k]);
					sanitize_text(d->inputs[j].name, sizeof d->inputs[0].name);
				}
		}
	}
	if (!d->model[0]) {
		char mv[64];
		if (xml_text_between(body, "<Model><value>", "</value>", mv, sizeof mv) == 0 && mv[0] && strcmp(mv, "Unknown"))
			snprintf(d->model, sizeof d->model, "%s", mv);
	}
}

/* ---------------- connection starters ---------------- */
static void avr_start_conn(const char *cmds, int phase) {
	char wire[512];
	size_t n = 0;
	const char *p;
	job.avr_phase = phase;
	job.probe_saw_any = 0;
	job.probe_saw_power = 0;
	for (p = cmds; *p && n + 2 < sizeof wire; p++) {
		if (*p == '\n') { wire[n++] = '\r'; continue; }
		wire[n++] = *p;
	}
	if (n == 0 || wire[n - 1] != '\r') wire[n++] = '\r';
	wire[n] = 0;
	job.stage = ST_AVR;
	if (conn_start(job.dev->host, opt_telnet_port, wire, 0, 300, 1500, job_avr_line, NULL) < 0)
		job_step();
}
static const char AVR_QUERIES[] = "PW?\nSI?\nMV?\nMU?\nMS?\nZ2?\nZ3?\n";
static void heos_start_step(const char *cmdline, const char *expect, int purpose) {
	char wire[512];
	job.heos_purpose = purpose;
	snprintf(job.heos_expect, sizeof job.heos_expect, "%s", expect ? expect : "");
	memset(&heos_match, 0, sizeof heos_match);
	job.heos_result = -1;
	job.resp[0] = 0;
	snprintf(wire, sizeof wire, "%s\r\n", cmdline);
	job.stage = ST_HEOS;
	if (conn_start(job.dev->host, opt_heos_port, wire, 0, 400, HEOS_TIMEOUT_MS, job_heos_line, &heos_match) < 0)
		job_step();
}
static void http_start_fetch(const char *path) {
	char wire[512];
	int port = job.http_try == 0 ? opt_http_port : 8080;
	snprintf(job.http_path, sizeof job.http_path, "%s", path);
	snprintf(wire, sizeof wire, "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", path, job.dev->host);
	if (conn_start(job.dev->host, port, wire, 1, 0, 2500, NULL, NULL) < 0)
		job_step();
}
/* Steal the HTTP body (owned by caller). Returns text after the header
 * lines, or NULL when the fetch produced nothing usable. */
static const char *http_take_body(char **raw_out) {
	char *raw = conn.body;
	const char *hdr;
	int status = 0;
	*raw_out = raw;
	conn.body = NULL;
	conn.blen = 0;
	conn.bcap = 0;
	if (!raw) return NULL;
	if (sscanf(raw, "HTTP/%*d.%*d %d", &status) != 1 || status < 200 || status >= 300) return NULL;
	hdr = strstr(raw, "\r\n\r\n");
	if (!hdr) return NULL;
	return hdr + 4;
}

/* ---------------- HEOS reply application ---------------- */
static void heos_apply_purpose(void) {
	struct dev *d = job.dev;
	size_t plen = 0;
	const char *pl;
	if (job.heos_result == 0) job.heos_any_ok = 1;
	if (!d) return;
	pl = heos_payload(job.resp, &plen);
	switch (job.heos_purpose) {
	case HP_PLAYSTATE:
		if (job.heos_result == 0 && pl) {
			char st[16] = "";
			if (j_obj_str(pl, pl + plen, "state", st, sizeof st) == 0 && st[0])
				snprintf(d->playstate, sizeof d->playstate, "%s", st);
		}
		break;
	case HP_VOLUME:
		if (job.heos_result == 0 && pl) {
			int lv = 0;
			if (j_obj_int(pl, pl + plen, "level", &lv) == 0) { d->heos_volume = lv; d->heos_volume_known = 1; }
		}
		break;
	case HP_MUTE:
		if (job.heos_result == 0 && pl) {
			char st[8] = "";
			if (j_obj_str(pl, pl + plen, "state", st, sizeof st) == 0 && st[0]) { d->muted = !strcmp(st, "on"); d->mute_known = 1; }
		}
		break;
	case HP_NOW:
		if (job.heos_result == 0 && pl) {
			char v[96];
			if (j_obj_str(pl, pl + plen, "song", v, sizeof v) == 0) snprintf(d->title, sizeof d->title, "%s", v);
			if (j_obj_str(pl, pl + plen, "artist", v, sizeof v) == 0) snprintf(d->artist, sizeof d->artist, "%s", v);
			sanitize_text(d->title, sizeof d->title);
			sanitize_text(d->artist, sizeof d->artist);
		}
		break;
	case HP_SOURCES:
		if (job.heos_result == 0 && pl && *pl == '[') {
			const char *pend = pl + plen, *p = pl + 1;
			while (p < pend) {
				const char *oe, *o;
				char name[64] = "", sid[24] = "";
				p = j_skip_ws(p, pend);
				if (p >= pend || *p == ']') break;
				o = p;
				oe = j_skip_val(p, pend);
				j_obj_str(o, oe, "name", name, sizeof name);
				heos_id_field(o, oe, "sid", sid, sizeof sid);
				if (sid[0] && (strstr(name, "Favor") || strstr(name, "Favour"))) {
					snprintf(d->fav_sid, sizeof d->fav_sid, "%s", sid);
					break;
				}
				p = oe;
				if (p < pend && *p == ',') p++;
			}
		}
		break;
	case HP_BROWSE:
		d->nfavs = 0;
		if (job.heos_result == 0 && pl && *pl == '[') {
			const char *pend = pl + plen, *p = pl + 1;
			while (p < pend && d->nfavs < MAX_FAVS) {
				const char *oe, *o;
				char name[64] = "", mid[96] = "";
				int dup = 0, k;
				p = j_skip_ws(p, pend);
				if (p >= pend || *p == ']') break;
				o = p;
				oe = j_skip_val(p, pend);
				j_obj_str(o, oe, "name", name, sizeof name);
				heos_id_field(o, oe, "mid", mid, sizeof mid);
				sanitize_text(name, sizeof name);
				if (name[0] && mid[0]) {
					for (k = 0; k < d->nfavs; k++) if (!strcmp(d->favs[k].mid, mid)) dup = 1;
					if (!dup) {
						snprintf(d->favs[d->nfavs].name, sizeof d->favs[0].name, "%s", name);
						snprintf(d->favs[d->nfavs].mid, sizeof d->favs[0].mid, "%s", mid);
						d->nfavs++;
					}
				}
				p = oe;
				if (p < pend && *p == ',') p++;
			}
		}
		break;
	case HP_PLAYERS:
		job.nplayers = 0;
		if (job.heos_result == 0)
			job.nplayers = heos_parse_players(job.resp, job.players, 4);
		break;
	default:
		break;
	}
}
static void heos_cmd_for(struct dev *d, int purpose, char *out, size_t cap) {
	switch (purpose) {
	case HP_PLAYSTATE: snprintf(out, cap, "heos://player/get_play_state?pid=%s", d->pid); break;
	case HP_VOLUME: snprintf(out, cap, "heos://player/get_volume?pid=%s", d->pid); break;
	case HP_MUTE: snprintf(out, cap, "heos://player/get_mute?pid=%s", d->pid); break;
	case HP_NOW: snprintf(out, cap, "heos://player/get_now_playing_media?pid=%s", d->pid); break;
	default: out[0] = 0; break;
	}
}
static const char *heos_expect_for(int purpose) {
	switch (purpose) {
	case HP_PLAYSTATE: return "player/get_play_state";
	case HP_VOLUME: return "player/get_volume";
	case HP_MUTE: return "player/get_mute";
	case HP_NOW: return "player/get_now_playing_media";
	case HP_SOURCES: return "browse/get_music_sources";
	case HP_BROWSE: return "browse/browse";
	case HP_PLAYERS: return "player/get_players";
	default: return "";
	}
}
static void heos_start_purpose(int purpose) {
	char cmd[384];
	heos_cmd_for(job.dev, purpose, cmd, sizeof cmd);
	heos_start_step(cmd, heos_expect_for(purpose), purpose);
}
static void heos_refresh_start(void) {
	job.heos_refresh_idx = 0;
	heos_start_purpose(HP_PLAYSTATE);
}
/* Advance the refresh chain; returns 1 when a step was started. */
static int heos_refresh_advance(void) {
	job.heos_refresh_idx++;
	if (job.heos_refresh_idx == 1) { heos_start_purpose(HP_VOLUME); return 1; }
	if (job.heos_refresh_idx == 2) { heos_start_purpose(HP_MUTE); return 1; }
	if (job.heos_refresh_idx == 3) {
		if (!strcmp(job.dev->playstate, "play") || !strcmp(job.dev->playstate, "pause")) {
			heos_start_purpose(HP_NOW);
			return 1;
		}
	}
	return 0;
}

/* ---------------- finishes ---------------- */
static struct {
	char devid[24];
	char norm[64];
	long long until, next_at;
} held;
static void held_clear(void) { memset(&held, 0, sizeof held); }

static void send_finish(int ok, const char *err) {
	struct dev *d = job.dev;
	char idcopy[24] = "";
	if (d) {
		snprintf(idcopy, sizeof idcopy, "%s", d->id);
		d->keys++;
		if (ok) {
			d->reachable = 1;
			d->last_ok = now_ms();
			d->error[0] = 0;
		} else {
			d->reachable = 0;
			set_err(d, err ? err : "Couldn't reach the device.");
		}
	}
	if (!ok && held.devid[0] && !strcmp(held.devid, idcopy)) held_clear();
	if (d && ok) emit_state_changed(d);
	if (d && !ok && d->used && dev_by_id(d->id) == d) emit_state_changed(d);
	job_clear();
}
static void state_finish(int ok) {
	struct dev *d = job.dev;
	char id_raw[24];
	struct sbuf s;
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	if (d) {
		if (ok) {
			d->reachable = 1;
			d->last_ok = now_ms();
			d->error[0] = 0;
		} else {
			d->reachable = 0;
			set_err(d, !strcmp(d->typeid, "heos") ? MSG_HEOS_UNREACHABLE : MSG_AVR_UNREACHABLE);
		}
	}
	sb_init(&s, 8192);
	if (d) sb_dev(&s, d);
	if (!d || s.over) reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device.");
	else reply_result(id_raw, s.b);
	sb_free(&s);
	if (d) emit_state_changed(d);
	job_clear();
}
enum { P_IDLE, P_PAIRED, P_FAILED, P_PREPARING };
static const char *PSTATE[] = { "idle", "paired", "failed", "preparing" };
static int pair_state_en = P_IDLE;
static char pair_host_s[16], pair_name_s[80], pair_error_s[160], pair_devid_s[24], pair_typeid_s[8], pair_model_s[64];
static void pair_fail_job(const char *msg) {
	pair_state_en = P_FAILED;
	snprintf(pair_error_s, sizeof pair_error_s, "%s", msg ? msg : "Pairing failed.");
	logmsg("pairing failed: %s", pair_error_s);
	job_clear();
}
static void pair_finish(void) {
	struct dev *d = job.dev;
	if (d) {
		snprintf(pair_devid_s, sizeof pair_devid_s, "%s", d->id);
		snprintf(pair_model_s, sizeof pair_model_s, "%s", d->model);
		snprintf(pair_typeid_s, sizeof pair_typeid_s, "%s", d->typeid);
		if (!job.pair_name_in[0]) snprintf(pair_name_s, sizeof pair_name_s, "%s", d->name);
		d->reachable = 1;
		d->last_ok = now_ms();
		d->error[0] = 0;
		logmsg("paired %s %s (%s) at %s", d->typeid, d->id, d->name, d->host);
	}
	pair_state_en = P_PAIRED;
	pair_error_s[0] = 0;
	job_clear();
}
static void pair_json(struct sbuf *s) {
	struct dev *d = dev_by_id(pair_devid_s);
	sb(s, "{\"state\":\"%s\",\"host\":\"%s\",\"typeId\":\"%s\",\"name\":", PSTATE[pair_state_en], pair_host_s, pair_typeid_s);
	sb_str(s, pair_name_s);
	sb(s, ",\"error\":");
	sb_str(s, pair_error_s);
	sb(s, ",\"deviceId\":\"%s\",\"model\":", pair_devid_s);
	sb_str(s, pair_model_s);
	if (d) {
		int j;
		if (!strcmp(d->typeid, "heos")) {
			sb(s, ",\"pid\":\"%s\",\"favourites\":[", d->pid);
			for (j = 0; j < d->nfavs; j++) {
				sb(s, "%s{\"name\":", j ? "," : "");
				sb_str(s, d->favs[j].name);
				sb(s, ",\"mid\":"); sb_str(s, d->favs[j].mid);
				sb(s, "}");
			}
			sb(s, "]");
		} else {
			sb(s, ",\"inputs\":[");
			for (j = 0; j < d->ninputs; j++) {
				sb(s, "%s{\"code\":", j ? "," : "");
				sb_str(s, d->inputs[j].code);
				sb(s, ",\"name\":"); sb_str(s, d->inputs[j].name);
				sb(s, "}");
			}
			sb(s, "]");
		}
	}
	sb(s, "}");
}
static void reply_pair(const char *id_raw) {
	struct sbuf s;
	sb_init(&s, 8192);
	pair_json(&s);
	if (!s.over && s.b) reply_result(id_raw, s.b);
	sb_free(&s);
}
static void refresh_finish(void) {
	struct dev *d = job.dev;
	char id_raw[24];
	struct sbuf s;
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	cfg_revision++;
	if (d) emit_state_changed(d);
	sb_init(&s, 8192);
	sb(&s, "{\"device\":");
	if (d) sb_dev(&s, d);
	sb(&s, "}");
	if (!s.over && s.b) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The device's details are too large to send.");
	sb_free(&s);
	job_clear();
}
static void saveonly_finish(int ok) {
	char id_raw[24];
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	if (ok) reply_result(id_raw, "{}");
	else reply_error(id_raw, "failed", "Couldn't save the device settings on the hub.");
	job_clear();
}
static void discover_finish(void) {
	disc_searching = 0;
	job_clear();
}

/* ---------------- broker stages ---------------- */
static void job_broker_done(int ok);
static void broker_save_start(void) {
	job.stage = ST_BROKER_SAVE;
	if (minor_ver < 1) { job_broker_done(1); return; }
	{
		size_t len = 0;
		char *text = devices_serialize(&len);
		struct sbuf s;
		if (!text) { job_broker_done(0); return; }
		sb_init(&s, len * 2 + 256);
		sb(&s, "{\"key\":");
		sb_str(&s, DEVICES_KEY);
		sb(&s, ",\"data\":");
		sb_str(&s, text);
		sb(&s, "}");
		free(text);
		if (s.over) { sb_free(&s); job_broker_done(0); return; }
		broker_send_async("vault.set", s.b);
		sb_free(&s);
		if (!broker_outstanding) job_broker_done(0);
	}
}
static void broker_arp_start(const char *ip) {
	struct sbuf s;
	job.stage = ST_BROKER_ARP;
	sb_init(&s, 128);
	sb(&s, "{\"ip\":");
	sb_str(&s, ip);
	sb(&s, "}");
	broker_send_async("system.arp", s.b ? s.b : "{}");
	sb_free(&s);
	if (!broker_outstanding) job_broker_done(0);
}
static void broker_wol_start(const char *mac) {
	struct sbuf s;
	job.stage = ST_BROKER_WOL;
	sb_init(&s, 128);
	sb(&s, "{\"mac\":");
	sb_str(&s, mac);
	sb(&s, "}");
	broker_send_async("system.wol", s.b ? s.b : "{}");
	sb_free(&s);
	if (!broker_outstanding) job_broker_done(0);
}
static void thunk_avr_send_retry(void);
static void job_broker_done(int ok) {
	int stage = job.stage;
	if (stage == ST_LOAD) {
		if (ok) {
			size_t rl = 0;
			const char *res = broker_result(&rl);
			int found = 0;
			if (res && j_obj_bool(res, res + rl, "found", &found) == 0 && found) {
				char *data = (char *)malloc(32768);
				char enc[16] = "";
				if (data) {
					if (j_obj_str(res, res + rl, "data", data, 32768) == 0) {
						if (j_obj_str(res, res + rl, "encoding", enc, sizeof enc) == 0 && !strcmp(enc, "base64")) {
							char *dec = (char *)malloc(32768);
							if (dec && b64_decode(data, dec, 32768) == 0) devices_parse(dec);
							free(dec);
						} else devices_parse(data);
					}
					free(data);
				}
			}
		}
		vault_loaded = 1;
		job_clear();
		return;
	}
	if (stage == ST_BROKER_SAVE) {
		switch (job.kind) {
		case J_PAIR: pair_finish(); return;
		case J_REFRESH: refresh_finish(); return;
		case J_SAVEONLY: saveonly_finish(ok); return;
		default: job_clear(); return;
		}
	}
	if (stage == ST_BROKER_ARP) {
		if (ok && job.dev) {
			size_t rl = 0;
			const char *res = broker_result(&rl);
			int found = 0;
			char mac[32] = "", norm[18];
			if (res && j_obj_bool(res, res + rl, "found", &found) == 0 && found &&
			    j_obj_str(res, res + rl, "mac", mac, sizeof mac) == 0 &&
			    normalize_mac(mac, norm) == 0 && !job.dev->mac[0])
				snprintf(job.dev->mac, sizeof job.dev->mac, "%s", norm);
		}
		broker_save_start();
		return;
	}
	if (stage == ST_BROKER_WOL) {
		thunk_avr_send_retry();
		return;
	}
	job_clear();
}

/* ---------------- pair merge (AVR probe -> store) ---------------- */
static void pair_merge_avr_tmp(void) {
	struct dev *d = dev_by_type_host("avr", job.pair_host);
	char macnorm[18] = "";
	if (d) {
		char keepid[24], keepname[64], keepmac[18];
		snprintf(keepid, sizeof keepid, "%s", d->id);
		snprintf(keepname, sizeof keepname, "%s", d->name);
		snprintf(keepmac, sizeof keepmac, "%s", d->mac);
		d->ninputs = job.tmpdev.ninputs;
		memcpy(d->inputs, job.tmpdev.inputs, sizeof d->inputs);
		snprintf(d->model, sizeof d->model, "%s", job.tmpdev.model);
		snprintf(d->power, sizeof d->power, "%s", job.tmpdev.power);
		snprintf(d->input_code, sizeof d->input_code, "%s", job.tmpdev.input_code);
		snprintf(d->input_name, sizeof d->input_name, "%s", job.tmpdev.input_name);
		d->volume = job.tmpdev.volume; d->volume_known = job.tmpdev.volume_known;
		d->muted = job.tmpdev.muted; d->mute_known = job.tmpdev.mute_known;
		snprintf(d->soundmode, sizeof d->soundmode, "%s", job.tmpdev.soundmode);
		snprintf(d->zone2power, sizeof d->zone2power, "%s", job.tmpdev.zone2power);
		snprintf(d->zone3power, sizeof d->zone3power, "%s", job.tmpdev.zone3power);
		snprintf(d->id, sizeof d->id, "%s", keepid);
		if (keepname[0]) snprintf(d->name, sizeof d->name, "%s", keepname);
		if (keepmac[0]) snprintf(d->mac, sizeof d->mac, "%s", keepmac);
	} else {
		d = dev_new();
		if (!d) return;
		memcpy(d, &job.tmpdev, sizeof *d);
		make_dev_id("avr", job.pair_host, d->id);
	}
	job.dev = d;
	if (!d->vendor[0])
		snprintf(d->vendor, sizeof d->vendor, "%s", strcasestr(d->model, "marantz") ? "Marantz" : "Denon");
	if (job.pair_mac[0] && normalize_mac(job.pair_mac, macnorm) == 0)
		snprintf(d->mac, sizeof d->mac, "%s", macnorm);
	if (job.pair_name_in[0]) snprintf(d->name, sizeof d->name, "%s", job.pair_name_in);
	if (!d->name[0]) snprintf(d->name, sizeof d->name, "%s", d->model[0] ? d->model : "Denon receiver");
	sanitize_text(d->name, sizeof d->name);
}

/* ---------------- advancement ---------------- */
static void heos_send_start_cmd(void);
static void disc_avr_done(void);
static void disc_heos_done(void);
static void thunk_avr_send_retry(void) {
	job.stage = ST_AVR;
	avr_start_conn(job.telnet_cmd, job.avr_phase);
}
static void avr_advance(void) {
	int failed = conn.state == CONN_FAILED;
	switch (job.kind) {
	case J_SEND:
		if (job.avr_phase == 1) {
			const char *set;
			if (failed) { send_finish(0, MSG_AVR_UNREACHABLE); return; }
			if (!strcmp(job.norm, "mute")) set = (job.dev->mute_known && job.dev->muted) ? "MUOFF" : "MUON";
			else if (!strcmp(job.norm, "zone2mute")) set = (job.dev->z2mute_known && job.dev->z2muted) ? "Z2MUOFF" : "Z2MUON";
			else set = (job.dev->z3mute_known && job.dev->z3muted) ? "Z3MUOFF" : "Z3MUON";
			snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "%s", set);
			avr_start_conn(set, 2);
			return;
		}
		if (failed) {
			if (!job.wol_tried && !strcmp(job.norm, "poweron") && job.dev->mac[0] && minor_ver >= 1) {
				job.wol_tried = 1;
				broker_wol_start(job.dev->mac);
				return;
			}
			send_finish(0, MSG_AVR_UNREACHABLE);
			return;
		}
		send_finish(1, NULL);
		return;
	case J_STATE:
		state_finish(!failed && job.probe_saw_any);
		return;
	case J_PAIR:
		if (failed || !job.probe_saw_any) {
			pair_fail_job("Couldn't reach a receiver at that address. Check it is plugged in, on the same network as the hub, and its network control is set to Always On (Setup > Network > Network Control / IP Control).");
			return;
		}
		if (!job.probe_saw_power) {
			pair_fail_job("That address answered, but not like a Denon/Marantz receiver. Check the IPv4 address.");
			return;
		}
		job.http_try = 0;
		job.stage = ST_HTTP;
		http_start_fetch("/goform/Deviceinfo.xml");
		return;
	case J_REFRESH:
		if (failed || !job.probe_saw_any) {
			job.dev->reachable = 0;
			set_err(job.dev, MSG_AVR_UNREACHABLE);
			broker_save_start();
			return;
		}
		job.dev->reachable = 1;
		job.dev->last_ok = now_ms();
		job.dev->error[0] = 0;
		job.http_try = 0;
		job.stage = ST_HTTP;
		http_start_fetch("/goform/Deviceinfo.xml");
		return;
	case J_DISCOVER:
		disc_avr_done();
		return;
	default:
		job_clear();
		return;
	}
}
static void http_all_done(void) {
	if (job.kind == J_PAIR) {
		pair_merge_avr_tmp();
		if (!job.dev) {
			pair_fail_job("This hub already has 16 Denon/Marantz and HEOS devices.");
			return;
		}
		if (!job.dev->mac[0] && minor_ver >= 1) broker_arp_start(job.dev->host);
		else broker_save_start();
		return;
	}
	if (job.kind == J_REFRESH) {
		broker_save_start();
		return;
	}
	job_clear();
}
static void http_advance(void) {
	int is_info = job.stage == ST_HTTP;
	char *raw = NULL;
	const char *text = http_take_body(&raw);
	if (!text) {
		if (job.http_try == 0) {
			job.http_try = 1;
			http_start_fetch(job.http_path);
			free(raw);
			return;
		}
		free(raw);
		if (is_info) {
			job.http_try = 0;
			job.stage = ST_HTTP2;
			http_start_fetch("/goform/formMainZone_MainZoneXmlStatus.xml");
		} else http_all_done();
		return;
	}
	if (is_info) parse_deviceinfo_body(job.dev, text);
	else parse_status_body(job.dev, text);
	free(raw);
	if (is_info) {
		job.http_try = 0;
		job.stage = ST_HTTP2;
		http_start_fetch("/goform/formMainZone_MainZoneXmlStatus.xml");
	} else http_all_done();
}
static void send_heos_advance(void) {
	char cmd[512];
	if (job.heos_purpose == HP_SOURCES) {
		if (job.heos_result == 0 && job.dev->fav_sid[0]) {
			snprintf(cmd, sizeof cmd, "heos://browse/play_stream?pid=%s&sid=%s&mid=%s",
				 job.dev->pid, job.dev->fav_sid, job.raw + 4);
			heos_start_step(cmd, "browse/play_stream", HP_CMD);
			return;
		}
		send_finish(0, "This HEOS player has no favourites source. Sign the player in to HEOS in the HEOS app, then refresh its favourites.");
		return;
	}
	if (job.heos_purpose == HP_CMD) {
		if (job.heos_result < 0) { send_finish(0, MSG_HEOS_UNREACHABLE); return; }
		if (job.heos_result > 0) {
			send_finish(0, "The HEOS player refused that command. It may need signing in to HEOS in the HEOS app.");
			return;
		}
		heos_refresh_start();
		return;
	}
	if (heos_refresh_advance()) return;
	send_finish(1, NULL);
}
static void state_heos_advance(void) {
	if (heos_refresh_advance()) return;
	state_finish(job.heos_any_ok);
}
static void pair_heos_advance(void) {
	struct dev *d;
	char cmd[256];
	if (job.heos_purpose == HP_PLAYERS) {
		int chosen = -1, i;
		if (conn.state == CONN_FAILED) {
			pair_fail_job("Couldn't reach a HEOS player at that address. Check it is plugged in, on the same network as the hub, and the address is right.");
			return;
		}
		if (job.nplayers <= 0) {
			pair_fail_job("That address doesn't answer like a HEOS player. Check the IPv4 address (a receiver's HEOS player may have its own address too).");
			return;
		}
		if (job.pair_pid_in[0])
			for (i = 0; i < job.nplayers; i++) if (!strcmp(job.players[i].pid, job.pair_pid_in)) chosen = i;
		if (chosen < 0 && job.pair_name_in[0])
			for (i = 0; i < job.nplayers; i++) if (!strcasecmp(job.players[i].name, job.pair_name_in)) chosen = i;
		if (chosen < 0) chosen = 0;
		d = dev_by_type_host("heos", job.pair_host);
		if (!d) {
			if (dev_count() >= MAX_DEVS) {
				pair_fail_job("This hub already has 16 Denon/Marantz and HEOS devices.");
				return;
			}
			d = dev_new();
			if (!d) {
				pair_fail_job("This hub already has 16 Denon/Marantz and HEOS devices.");
				return;
			}
		}
		memset(d, 0, sizeof *d);
		d->used = 1;
		dev_clear_state(d);
		make_dev_id("heos", job.pair_host, d->id);
		snprintf(d->typeid, sizeof d->typeid, "heos");
		snprintf(d->host, sizeof d->host, "%s", job.pair_host);
		snprintf(d->pid, sizeof d->pid, "%s", job.players[chosen].pid);
		snprintf(d->model, sizeof d->model, "%s", job.players[chosen].model);
		snprintf(d->vendor, sizeof d->vendor, "HEOS");
		if (job.pair_mac[0]) {
			char norm[18];
			if (normalize_mac(job.pair_mac, norm) == 0) snprintf(d->mac, sizeof d->mac, "%s", norm);
		}
		if (job.pair_name_in[0]) snprintf(d->name, sizeof d->name, "%s", job.pair_name_in);
		else if (job.players[chosen].name[0]) snprintf(d->name, sizeof d->name, "%s", job.players[chosen].name);
		if (!d->name[0]) snprintf(d->name, sizeof d->name, "HEOS player");
		sanitize_text(d->name, sizeof d->name);
		job.dev = d;
		heos_start_step("heos://browse/get_music_sources", "browse/get_music_sources", HP_SOURCES);
		return;
	}
	if (job.heos_purpose == HP_SOURCES) {
		if (job.heos_result == 0 && job.dev->fav_sid[0]) {
			snprintf(cmd, sizeof cmd, "heos://browse/browse?sid=%s", job.dev->fav_sid);
			heos_start_step(cmd, "browse/browse", HP_BROWSE);
		} else heos_refresh_start();
		return;
	}
	if (job.heos_purpose == HP_BROWSE) {
		heos_refresh_start();
		return;
	}
	if (heos_refresh_advance()) return;
	if (!job.dev->mac[0] && minor_ver >= 1) broker_arp_start(job.dev->host);
	else broker_save_start();
}
static void refresh_heos_advance(void) {
	char cmd[256];
	if (job.heos_purpose == HP_SOURCES) {
		if (job.heos_result == 0 && job.dev->fav_sid[0]) {
			snprintf(cmd, sizeof cmd, "heos://browse/browse?sid=%s", job.dev->fav_sid);
			heos_start_step(cmd, "browse/browse", HP_BROWSE);
		} else heos_refresh_start();
		return;
	}
	if (job.heos_purpose == HP_BROWSE) {
		heos_refresh_start();
		return;
	}
	if (heos_refresh_advance()) return;
	broker_save_start();
}
static void heos_advance(void) {
	job.heos_result = conn.state == CONN_FAILED ? -1 : (heos_match.done ? (heos_match.ok ? 0 : 1) : -1);
	heos_apply_purpose();
	switch (job.kind) {
	case J_SEND: send_heos_advance(); return;
	case J_STATE: state_heos_advance(); return;
	case J_PAIR: pair_heos_advance(); return;
	case J_REFRESH: refresh_heos_advance(); return;
	case J_DISCOVER: disc_heos_done(); return;
	default: job_clear(); return;
	}
}
static void job_step(void) {
	if (job.kind == J_NONE) return;
	switch (job.stage) {
	case ST_AVR: avr_advance(); return;
	case ST_HEOS: heos_advance(); return;
	case ST_HTTP: case ST_HTTP2: http_advance(); return;
	default: return;
	}
}
static void heos_send_start_cmd(void) {
	const char *norm = job.norm;
	struct dev *d = job.dev;
	char cmd[512];
	const char *expect = "";
	if (!d->pid[0]) { send_finish(0, "This HEOS player hasn't been set up yet. Add it again."); return; }
	if (!strcmp(norm, "play")) { snprintf(cmd, sizeof cmd, "heos://player/set_play_state?pid=%s&state=play", d->pid); expect = "player/set_play_state"; }
	else if (!strcmp(norm, "pause")) { snprintf(cmd, sizeof cmd, "heos://player/set_play_state?pid=%s&state=pause", d->pid); expect = "player/set_play_state"; }
	else if (!strcmp(norm, "stop")) { snprintf(cmd, sizeof cmd, "heos://player/set_play_state?pid=%s&state=stop", d->pid); expect = "player/set_play_state"; }
	else if (!strcmp(norm, "playpause")) { snprintf(cmd, sizeof cmd, "heos://player/play_pause?pid=%s", d->pid); expect = "player/play_pause"; }
	else if (!strcmp(norm, "next")) { snprintf(cmd, sizeof cmd, "heos://player/play_next?pid=%s", d->pid); expect = "player/play_next"; }
	else if (!strcmp(norm, "previous")) { snprintf(cmd, sizeof cmd, "heos://player/play_previous?pid=%s", d->pid); expect = "player/play_previous"; }
	else if (!strcmp(norm, "volumeup")) { snprintf(cmd, sizeof cmd, "heos://player/volume_up?pid=%s&step=5", d->pid); expect = "player/set_volume"; }
	else if (!strcmp(norm, "volumedown")) { snprintf(cmd, sizeof cmd, "heos://player/volume_down?pid=%s&step=5", d->pid); expect = "player/set_volume"; }
	else if (!strcmp(norm, "muteon")) { snprintf(cmd, sizeof cmd, "heos://player/set_mute?pid=%s&state=on", d->pid); expect = "player/set_mute"; }
	else if (!strcmp(norm, "muteoff")) { snprintf(cmd, sizeof cmd, "heos://player/set_mute?pid=%s&state=off", d->pid); expect = "player/set_mute"; }
	else if (!strcmp(norm, "mute")) { snprintf(cmd, sizeof cmd, "heos://player/set_mute?pid=%s&state=toggle", d->pid); expect = "player/set_mute"; }
	else if (!strncmp(norm, "preset", 6) && norm[6] >= '1' && norm[6] <= '6' && !norm[7]) {
		snprintf(cmd, sizeof cmd, "heos://player/play_preset?pid=%s&preset=%c", d->pid, norm[6]);
		expect = "player/play_preset";
	} else if (!strncmp(job.raw, "fav:", 4) && job.raw[4]) {
		if (!d->fav_sid[0]) {
			heos_start_step("heos://browse/get_music_sources", "browse/get_music_sources", HP_SOURCES);
			return;
		}
		snprintf(cmd, sizeof cmd, "heos://browse/play_stream?pid=%s&sid=%s&mid=%s", d->pid, d->fav_sid, job.raw + 4);
		expect = "browse/play_stream";
	} else {
		send_finish(0, "That command isn't part of this device's command set.");
		return;
	}
	heos_start_step(cmd, expect, HP_CMD);
}

/* ---------------- discovery ---------------- */
struct candidate {
	char id[24], typeid[8], name[64], host[16], model[64], pid[24];
};
static struct candidate candidates[MAX_CANDIDATES];
static int ncandidates;
static void candidate_add(const char *typeid, const char *name, const char *host, const char *model, const char *pid) {
	int i;
	char seed[64];
	for (i = 0; i < ncandidates; i++)
		if (!strcmp(candidates[i].typeid, typeid) && !strcmp(candidates[i].host, host)) return;
	if (ncandidates >= MAX_CANDIDATES) return;
	memset(&candidates[ncandidates], 0, sizeof candidates[ncandidates]);
	snprintf(candidates[ncandidates].typeid, sizeof candidates[ncandidates].typeid, "%s", typeid);
	snprintf(candidates[ncandidates].name, sizeof candidates[ncandidates].name, "%s", name && name[0] ? name : host);
	snprintf(candidates[ncandidates].host, sizeof candidates[ncandidates].host, "%s", host);
	snprintf(candidates[ncandidates].model, sizeof candidates[ncandidates].model, "%s", model ? model : "");
	snprintf(candidates[ncandidates].pid, sizeof candidates[ncandidates].pid, "%s", pid ? pid : "");
	snprintf(seed, sizeof seed, "%s:%s:%s", typeid, host, pid ? pid : "");
	snprintf(candidates[ncandidates].id, sizeof candidates[ncandidates].id, "cand%08x", fnv1a(seed));
	ncandidates++;
}
static void reply_discover_snapshot(const char *id_raw) {
	struct sbuf s;
	int i, first = 1;
	sb_init(&s, 8192);
	sb(&s, "{\"searching\":%s,\"found\":[", disc_searching ? "true" : "false");
	for (i = 0; i < ncandidates; i++) {
		struct dev *paired = dev_by_type_host(candidates[i].typeid, candidates[i].host);
		sb(&s, "%s{\"id\":\"%s\",\"typeId\":\"%s\",\"name\":", first ? "" : ",", candidates[i].id, candidates[i].typeid);
		sb_str(&s, candidates[i].name);
		sb(&s, ",\"host\":\"%s\",\"model\":", candidates[i].host);
		sb_str(&s, candidates[i].model);
		sb(&s, ",\"pid\":\"%s\",\"paired\":\"%s\"}", candidates[i].pid, paired ? paired->id : "");
		first = 0;
	}
	sb(&s, "]}");
	if (!s.over && s.b) reply_result(id_raw, s.b);
	else reply_error(id_raw, "failed", "The device list is too large to send.");
	sb_free(&s);
}
static void disc_start_avr_probe(void) {
	memset(&job.tmpdev, 0, sizeof job.tmpdev);
	job.tmpdev.used = 1;
	dev_clear_state(&job.tmpdev);
	snprintf(job.tmpdev.typeid, sizeof job.tmpdev.typeid, "avr");
	snprintf(job.tmpdev.host, sizeof job.tmpdev.host, "%s", job.disc_hosts[job.disc_idx]);
	job.dev = &job.tmpdev;
	avr_start_conn(AVR_QUERIES, 0);
}
static void disc_avr_done(void) {
	if (conn.state != CONN_FAILED && job.probe_saw_power)
		candidate_add("avr", "Denon / Marantz receiver", job.disc_hosts[job.disc_idx], "", "");
	snprintf(job.tmpdev.host, sizeof job.tmpdev.host, "%s", job.disc_hosts[job.disc_idx]);
	job.dev = &job.tmpdev;
	heos_start_step("heos://player/get_players", "player/get_players", HP_PLAYERS);
}
static void disc_heos_done(void) {
	int i;
	if (job.heos_result == 0)
		for (i = 0; i < job.nplayers; i++)
			candidate_add("heos", job.players[i].name, job.disc_hosts[job.disc_idx], job.players[i].model, job.players[i].pid);
	job.disc_idx++;
	if (job.disc_idx < job.disc_nhosts) disc_start_avr_probe();
	else discover_finish();
}
static int ssdp_header(const char *msg, const char *name, char *out, size_t cap) {
	size_t nl = strlen(name);
	const char *p = msg;
	while (p && *p) {
		const char *eol = strstr(p, "\r\n");
		size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
		if (linelen > nl && !strncasecmp(p, name, nl) && p[nl] == ':') {
			const char *v = p + nl + 1;
			size_t vl = linelen - nl - 1;
			while (vl && (*v == ' ' || *v == '\t')) { v++; vl--; }
			while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t' || v[vl - 1] == '\r')) vl--;
			if (vl >= cap) vl = cap - 1;
			memcpy(out, v, vl); out[vl] = 0;
			return 1;
		}
		if (!eol) break;
		p = eol + 2;
	}
	return 0;
}
static void disc_on_readable(void) {
	for (;;) {
		char msg[2048];
		struct sockaddr_in from;
		socklen_t flen = sizeof from;
		ssize_t n = recvfrom(job.disc_fd, msg, sizeof msg - 1, 0, (struct sockaddr *)&from, &flen);
		char loc[256] = "", ip[16] = "";
		int i, exists = 0;
		if (n <= 0) return;
		msg[n] = 0;
		ssdp_header(msg, "LOCATION", loc, sizeof loc);
		if (!loc[0]) continue;
		snprintf(ip, sizeof ip, "%s", inet_ntoa(from.sin_addr));
		for (i = 0; i < job.disc_nhosts; i++) if (!strcmp(job.disc_hosts[i], ip)) exists = 1;
		if (!exists && job.disc_nhosts < 6)
			snprintf(job.disc_hosts[job.disc_nhosts++], 16, "%s", ip);
	}
}

/* ---------------- job starters ---------------- */
static int is_volume_norm(const char *norm) {
	return !strcmp(norm, "volumeup") || !strcmp(norm, "volumedown") ||
	       !strcmp(norm, "zone2volumeup") || !strcmp(norm, "zone2volumedown") ||
	       !strcmp(norm, "zone3volumeup") || !strcmp(norm, "zone3volumedown");
}
static int heos_command_known(const char *norm, const char *raw) {
	static const char *const known[] = {
		"play", "pause", "playpause", "stop", "next", "previous",
		"volumeup", "volumedown", "muteon", "muteoff", "mute",
		"preset1", "preset2", "preset3", "preset4", "preset5", "preset6",
	};
	size_t i;
	for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (!strcmp(norm, known[i])) return 1;
	return !strncmp(raw, "fav:", 4) && raw[4] != 0;
}
static struct dev *job_resolve_dev(const char *params, const char *pend, const char *devid) {
	struct dev *d = dev_by_id(devid);
	char typeid[8] = "", host[16] = "";
	if (d) return d;
	p_str(params, pend, "typeId", typeid, sizeof typeid);
	p_str(params, pend, "host", host, sizeof host);
	if (!host[0] || !valid_ipv4(host)) return NULL;
	memset(&job.tmpdev, 0, sizeof job.tmpdev);
	job.tmpdev.used = 1;
	dev_clear_state(&job.tmpdev);
	snprintf(job.tmpdev.id, sizeof job.tmpdev.id, "%s", devid[0] ? devid : "ephemeral");
	snprintf(job.tmpdev.typeid, sizeof job.tmpdev.typeid, "%s", !strcmp(typeid, "heos") ? "heos" : "avr");
	snprintf(job.tmpdev.host, sizeof job.tmpdev.host, "%s", host);
	p_str(params, pend, "mac", job.tmpdev.mac, sizeof job.tmpdev.mac);
	p_str(params, pend, "pid", job.tmpdev.pid, sizeof job.tmpdev.pid);
	p_str(params, pend, "name", job.tmpdev.name, sizeof job.tmpdev.name);
	if (!strcmp(job.tmpdev.typeid, "avr")) dev_set_default_inputs(&job.tmpdev);
	return &job.tmpdev;
}
static void on_send_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "", name[220] = "", phase[16] = "fire";
	int lease_ms = 1200;
	struct dev *d;
	char norm[220];
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	j_obj_str(params, pend, "commandId", name, sizeof name);
	if (!name[0]) p_str(params, pend, "command", name, sizeof name);
	j_obj_str(params, pend, "phase", phase, sizeof phase);
	p_int(params, pend, "leaseMs", &lease_ms);
	if (lease_ms < 250) lease_ms = 250;
	if (lease_ms > 3000) lease_ms = 3000;
	d = job_resolve_dev(params, pend, devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	normalize_cmd(name, norm, sizeof norm);
	job.kind = J_SEND;
	job.dev = d;
	job.id_raw[0] = 0;
	snprintf(job.devid, sizeof job.devid, "%s", d->id);
	snprintf(job.norm, sizeof job.norm, "%s", norm);
	snprintf(job.raw, sizeof job.raw, "%s", name);
	job.wol_tried = 0;
	if (!strcmp(d->typeid, "heos")) {
		if (!heos_command_known(norm, name)) {
			job.kind = J_NONE;
			logmsg("unknown command: %s %s", d->id, name);
			reply_error(id_raw, "invalid", "That command isn't part of this device's command set.");
			return;
		}
	} else {
		if (!strcmp(norm, "mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "MU?");
		else if (!strcmp(norm, "zone2mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "Z2MU?");
		else if (!strcmp(norm, "zone3mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "Z3MU?");
		else if (!avr_telnet_string(norm, job.telnet_cmd, sizeof job.telnet_cmd)) {
			job.kind = J_NONE;
			logmsg("unknown command: %s %s", d->id, name);
			reply_error(id_raw, "invalid", "That command isn't part of this device's command set.");
			return;
		}
	}
	/* The supervisor's send slot is satisfied by an immediate queued
	 * reply; the device work runs as a job and reports by state. */
	reply_result(id_raw, "{\"outcome\":\"queued\"}");
	if ((!strcmp(phase, "press") || !strcmp(phase, "hold")) && is_volume_norm(norm)) {
		snprintf(held.devid, sizeof held.devid, "%s", d->id);
		snprintf(held.norm, sizeof held.norm, "%s", norm);
		held.until = now_ms() + lease_ms;
		held.next_at = now_ms() + 220;
	}
	if (!strcmp(d->typeid, "heos")) heos_send_start_cmd();
	else avr_start_conn(job.telnet_cmd, !strcmp(norm, "mute") || !strcmp(norm, "zone2mute") || !strcmp(norm, "zone3mute") ? 1 : 0);
}
static void on_state_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "";
	struct dev *d;
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	d = job_resolve_dev(params, pend, devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	job.kind = J_STATE;
	job.dev = d;
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	snprintf(job.devid, sizeof job.devid, "%s", d->id);
	if (!strcmp(d->typeid, "heos")) {
		job.heos_any_ok = 0;
		heos_refresh_start();
	} else avr_start_conn(AVR_QUERIES, 0);
}
static void on_pair_start(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "";
	if (p_str(params, pend, "host", host, sizeof host) < 0) host[0] = 0;
	if (!valid_ipv4(host)) {
		pair_state_en = P_FAILED;
		snprintf(pair_host_s, sizeof pair_host_s, "%s", host);
		snprintf(pair_error_s, sizeof pair_error_s, "Enter the device's IPv4 address, such as 192.168.1.40.");
		reply_pair(id_raw);
		return;
	}
	memset(&job, 0, sizeof job);
	job.disc_fd = -1;
	job.kind = J_PAIR;
	snprintf(job.pair_host, sizeof job.pair_host, "%s", host);
	p_str(params, pend, "mac", job.pair_mac, sizeof job.pair_mac);
	p_str(params, pend, "name", job.pair_name_in, sizeof job.pair_name_in);
	p_str(params, pend, "typeId", job.pair_typeid_in, sizeof job.pair_typeid_in);
	if (!job.pair_typeid_in[0]) p_str(params, pend, "type", job.pair_typeid_in, sizeof job.pair_typeid_in);
	p_str(params, pend, "pid", job.pair_pid_in, sizeof job.pair_pid_in);
	sanitize_text(job.pair_name_in, sizeof job.pair_name_in);
	snprintf(pair_host_s, sizeof pair_host_s, "%s", host);
	snprintf(pair_name_s, sizeof pair_name_s, "%s", job.pair_name_in);
	snprintf(pair_typeid_s, sizeof pair_typeid_s, "%s", !strcmp(job.pair_typeid_in, "heos") ? "heos" : "avr");
	pair_devid_s[0] = 0;
	pair_model_s[0] = 0;
	pair_error_s[0] = 0;
	pair_state_en = P_PREPARING;
	memset(&job.tmpdev, 0, sizeof job.tmpdev);
	job.tmpdev.used = 1;
	dev_clear_state(&job.tmpdev);
	snprintf(job.tmpdev.typeid, sizeof job.tmpdev.typeid, "%s", !strcmp(job.pair_typeid_in, "heos") ? "heos" : "avr");
	snprintf(job.tmpdev.host, sizeof job.tmpdev.host, "%s", host);
	job.dev = &job.tmpdev;
	reply_pair(id_raw);
	if (!strcmp(job.pair_typeid_in, "heos"))
		heos_start_step("heos://player/get_players", "player/get_players", HP_PLAYERS);
	else {
		dev_set_default_inputs(&job.tmpdev);
		avr_start_conn(AVR_QUERIES, 0);
	}
}
static void on_action_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "", action[40] = "";
	struct dev *t;
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	j_obj_str(params, pend, "action", action, sizeof action);
	t = dev_by_id(devid);
	if (!t) { reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	job.kind = J_REFRESH;
	job.dev = t;
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	snprintf(job.devid, sizeof job.devid, "%s", t->id);
	if (strcmp(action, "refresh_choices")) {
		struct sbuf s;
		sb_init(&s, 8192);
		sb(&s, "{\"device\":");
		sb_dev(&s, t);
		sb(&s, "}");
		job.kind = J_NONE;
		if (!s.over && s.b) reply_result(id_raw, s.b);
		sb_free(&s);
		return;
	}
	if (!strcmp(t->typeid, "heos")) {
		job.heos_any_ok = 0;
		heos_start_step("heos://browse/get_music_sources", "browse/get_music_sources", HP_SOURCES);
	} else avr_start_conn(AVR_QUERIES, 0);
}
static void on_settings_apply_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "", host[40] = "", mac[32] = "", name[80] = "";
	struct dev *t;
	int rev = 0, has_host, has_mac, has_name;
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	t = dev_by_id(devid);
	if (!t) { reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	if (p_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		reply_error(id_raw, "conflict", "The device settings changed; reload and try again.");
		return;
	}
	has_host = p_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	has_mac = p_str(params, pend, "mac", mac, sizeof mac) == 0;
	has_name = p_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	if (has_host && !valid_ipv4(host)) { reply_error(id_raw, "invalid", "Enter the device's IPv4 address, such as 192.168.1.40."); return; }
	if (has_mac && mac[0] && !mac_ok(mac)) { reply_error(id_raw, "invalid", "The MAC address is six pairs of hex digits, like 00:11:22:33:44:55."); return; }
	if (has_host && strcmp(host, t->host)) {
		snprintf(t->host, sizeof t->host, "%s", host);
		t->last_ok = 0; t->reachable = 0;
		dev_clear_state(t);
		if (held.devid[0] && !strcmp(held.devid, t->id)) held_clear();
	}
	if (has_mac) {
		char norm[18] = "";
		if (mac[0] && normalize_mac(mac, norm) == 0) snprintf(t->mac, sizeof t->mac, "%s", norm);
		else if (!mac[0]) t->mac[0] = 0;
	}
	if (has_name) { snprintf(t->name, sizeof t->name, "%s", name); sanitize_text(t->name, sizeof t->name); }
	cfg_revision++;
	job.kind = J_SAVEONLY;
	job.dev = t;
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	broker_save_start();
}
static void on_unpair_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "";
	struct dev *t;
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	t = dev_by_id(devid);
	if (!t) { reply_result(id_raw, "{\"note\":\"no such device\"}"); return; }
	logmsg("forgot %s %s (%s)", t->typeid, t->id, t->name);
	if (held.devid[0] && !strcmp(held.devid, t->id)) held_clear();
	memset(t, 0, sizeof *t);
	cfg_revision++;
	job.kind = J_SAVEONLY;
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	broker_save_start();
}
static void on_settings_get(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "";
	struct dev *d;
	struct sbuf s;
	if (p_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		p_str(params, pend, "device", devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { reply_error(id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	sb_init(&s, 1024);
	sb(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
	   d->id, cfg_revision, d->host, d->mac);
	sb_str(&s, d->name);
	sb(&s, "}}");
	if (!s.over && s.b) reply_result(id_raw, s.b);
	sb_free(&s);
}
static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "", mac[32] = "";
	if (p_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !valid_ipv4(host)) {
		reply_error(id_raw, "invalid", "Enter the device's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (p_str(params, pend, "mac", mac, sizeof mac) == 0 && !mac_ok(mac)) {
		reply_error(id_raw, "invalid", "The MAC address is six pairs of hex digits, like 00:11:22:33:44:55.");
		return;
	}
	reply_result(id_raw, "{\"valid\":true}");
}
static void on_discover_start(const char *id_raw) {
	static const char *const targets[] = {
		"urn:schemas-denon-com:device:ACT-Denon:1",
		"urn:schemas-upnp-org:device:MediaRenderer:1",
		"upnp:rootdevice",
	};
	int ti;
	ncandidates = 0;
	disc_searching = 1;
	job.kind = J_DISCOVER;
	job.stage = ST_DISC_COLLECT;
	job.disc_nhosts = 0;
	job.disc_idx = 0;
	job.disc_fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (job.disc_fd >= 0) {
		struct in_addr maddr;
		int on = 1;
		long long flags;
		setsockopt(job.disc_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
		flags = fcntl(job.disc_fd, F_GETFL, 0);
		fcntl(job.disc_fd, F_SETFL, flags | O_NONBLOCK);
		memset(&maddr, 0, sizeof maddr);
		inet_pton(AF_INET, "239.255.255.250", &maddr);
		for (ti = 0; ti < 3; ti++) {
			char req[512];
			struct sockaddr_in dst;
			int n = snprintf(req, sizeof req,
				"M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n",
				targets[ti]);
			memset(&dst, 0, sizeof dst);
			dst.sin_family = AF_INET;
			dst.sin_port = htons(1900);
			dst.sin_addr = maddr;
			sendto(job.disc_fd, req, (size_t)n, 0, (struct sockaddr *)&dst, sizeof dst);
		}
		job.disc_until = now_ms() + SSSD_WINDOW_MS;
	} else {
		job.disc_until = now_ms();
	}
	connect_timeout_ms = 650;
	reply_discover_snapshot(id_raw);
}

/* ---------------- frames / timers / main ---------------- */
static char health_wait_id[24];
static long long health_wait_until;
static void on_health(const char *id_raw) {
	if (vault_loaded) { reply_result(id_raw, "{\"ready\":true}"); return; }
	if (!health_wait_id[0]) {
		snprintf(health_wait_id, sizeof health_wait_id, "%s", id_raw);
		health_wait_until = now_ms() + 300;
		return;
	}
	reply_result(id_raw, "{\"ready\":false}");
}
static void health_tick(void) {
	if (!health_wait_id[0]) return;
	if (vault_loaded || now_ms() >= health_wait_until) {
		char id_raw[24];
		snprintf(id_raw, sizeof id_raw, "%s", health_wait_id);
		health_wait_id[0] = 0;
		reply_result(id_raw, vault_loaded ? "{\"ready\":true}" : "{\"ready\":false}");
	}
}
static int hex_decode32(const char *hex, unsigned char out[32]) {
	int i;
	if (strlen(hex) != 64) return -1;
	for (i = 0; i < 32; i++) {
		int a = hexval((unsigned char)hex[2 * i]), b = hexval((unsigned char)hex[2 * i + 1]);
		if (a < 0 || b < 0) return -1;
		out[i] = (unsigned char)((a << 4) | b);
	}
	return 0;
}
static uint32_t rng_state = 0x9e3779b9u;
static void rng_seed(const unsigned char *seed, size_t len) {
	size_t i;
	for (i = 0; i < len; i++) rng_state = rng_state * 1664525u + seed[i] + 0x9e3779b9u;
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
		memset(seed, 0, sizeof seed);
		memset(entropy, 0, sizeof entropy);
	}
	{
		char res[48];
		snprintf(res, sizeof res, "{\"major\":1,\"minor\":%d}", minor_ver);
		reply_result(id_raw, res);
	}
	if (minor_ver >= 1) load_pending = 1;
	else vault_loaded = 1;
	(void)rng_state;
}
static void start_load_job(void) {
	struct sbuf s;
	job.kind = J_LOAD;
	job.stage = ST_LOAD;
	sb_init(&s, 128);
	sb(&s, "{\"key\":");
	sb_str(&s, DEVICES_KEY);
	sb(&s, "}");
	broker_send_async("vault.get", s.b ? s.b : "{}");
	sb_free(&s);
	if (!broker_outstanding) job_broker_done(0);
}
static void handle_request(const char *id_raw, const char *method, const char *msg, const char *end) {
	const char *pend = NULL;
	const char *params = j_obj_find(msg, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }
	if (!strcmp(method, "hello")) { on_hello(id_raw, params, pend); return; }
	if (minor_ver < 0) { reply_error(id_raw, "unsupported", "hello must come first."); return; }
	if (!strcmp(method, "health")) on_health(id_raw);
	else if (!strcmp(method, "stop")) { reply_result(id_raw, "{}"); stopping = 1; }
	else if (!strcmp(method, "send")) on_send_start(id_raw, params, pend);
	else if (!strcmp(method, "state.get")) {
		char devid[24] = "";
		int has_dev = 0;
		const char *ve = NULL;
		if (j_obj_find(params, pend, "deviceId", &ve) || j_obj_find(params, pend, "device", &ve)) has_dev = 1;
		(void)devid;
		if (!has_dev) {
			struct sbuf s;
			int i, first = 1;
			sb_init(&s, 8192);
			sb(&s, "{\"version\":\"%s\",\"devices\":[", VERSION);
			for (i = 0; i < MAX_DEVS; i++) {
				if (!devs[i].used) continue;
				sb(&s, "%s", first ? "" : ",");
				sb_dev(&s, &devs[i]);
				first = 0;
			}
			sb(&s, "]}");
			if (!s.over && s.b) reply_result(id_raw, s.b);
			else reply_error(id_raw, "failed", "The device list is too large to send.");
			sb_free(&s);
		} else on_state_start(id_raw, params, pend);
	}
	else if (!strcmp(method, "discover.start")) on_discover_start(id_raw);
	else if (!strcmp(method, "discover.status")) reply_discover_snapshot(id_raw);
	else if (!strcmp(method, "discover.cancel")) {
		if (job.kind == J_DISCOVER) { disc_searching = 0; job_clear(); }
		reply_discover_snapshot(id_raw);
	}
	else if (!strcmp(method, "pair.start")) on_pair_start(id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(id_raw);
	else if (!strcmp(method, "pair.cancel")) {
		if (job.kind == J_PAIR) job_clear();
		pair_state_en = P_IDLE;
		pair_error_s[0] = 0;
		reply_pair(id_raw);
	}
	else if (!strcmp(method, "pair.submit")) reply_pair(id_raw);
	else if (!strcmp(method, "settings.get")) on_settings_get(id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply_start(id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair_start(id_raw, params, pend);
	else if (!strcmp(method, "action")) on_action_start(id_raw, params, pend);
	else reply_error(id_raw, "unsupported", "Unknown method.");
}
static void handle_frame(char *frame) {
	size_t len = strlen(frame);
	const char *end = frame + len;
	char method[40] = "", id_raw[24] = "";
	const char *ve = NULL, *iv = j_obj_find(frame, end, "id", &ve);
	int has_method = j_obj_str(frame, end, "method", method, sizeof method) == 0;
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		size_t i;
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
		for (i = 0; id_raw[i]; i++) if (!isdigit((unsigned char)id_raw[i])) { id_raw[0] = 0; break; }
	}
	if (!has_method) {
		if (broker_outstanding && id_raw[0]) {
			unsigned long fid = strtoul(id_raw, NULL, 10);
			if (fid == broker_seq) {
				snprintf(broker_reply, sizeof broker_reply, "%s", frame);
				broker_outstanding = 0;
				job_broker_done(broker_result(NULL) != NULL);
				return;
			}
		}
		return;
	}
	if (!id_raw[0]) return;
	/* Answered between job stages, even while a job runs: health must
	 * stay prompt, and read-only snapshots are safe to take. */
	if (!strcmp(method, "health")) { on_health(id_raw); return; }
	if (!strcmp(method, "stop")) { reply_result(id_raw, "{}"); stopping = 1; return; }
	if (!strcmp(method, "pair.status")) { reply_pair(id_raw); return; }
	if (!strcmp(method, "discover.status")) { reply_discover_snapshot(id_raw); return; }
	if (!strcmp(method, "discover.cancel")) {
		if (job.kind == J_DISCOVER) { disc_searching = 0; job_clear(); }
		reply_discover_snapshot(id_raw);
		return;
	}
	if (!strcmp(method, "settings.get") || !strcmp(method, "settings.validate")) {
		handle_request(id_raw, method, frame, end);
		return;
	}
	if (!strcmp(method, "send")) {
		const char *pend2 = NULL, *params = j_obj_find(frame, end, "params", &pend2);
		char phase[16] = "";
		if (params) j_obj_str(params, pend2, "phase", phase, sizeof phase);
		if (!strcmp(phase, "release")) {
			char devid[24] = "";
			if (params && p_str(params, pend2, "deviceId", devid, sizeof devid) < 0)
				p_str(params, pend2, "device", devid, sizeof devid);
			if (held.devid[0] && !strcmp(held.devid, devid)) held_clear();
			reply_result(id_raw, "{\"outcome\":\"sent\"}");
			return;
		}
	}
	if (job.kind != J_NONE) {
		if (!ipc_queue_frame(frame, len)) {
			/* queue full: the caller retries; never drop silently */
			reply_error(id_raw, "busy", "The worker is still working on the last request.");
		}
		return;
	}
	handle_request(id_raw, method, frame, end);
}
static void broker_tick(void) {
	if (broker_outstanding && now_ms() >= broker_deadline) {
		broker_outstanding = 0;
		broker_reply[0] = 0;
		job_broker_done(0);
	}
}
static void disc_tick(void) {
	if (job.kind != J_DISCOVER || job.stage != ST_DISC_COLLECT) return;
	if (now_ms() < job.disc_until) return;
	if (job.disc_fd >= 0) { close(job.disc_fd); job.disc_fd = -1; }
	job.disc_idx = 0;
	if (job.disc_nhosts > 0) disc_start_avr_probe();
	else discover_finish();
}
static void held_tick(void) {
	struct dev *d;
	if (now_ms() > held.until) { held_clear(); return; }
	if (now_ms() < held.next_at) return;
	d = dev_by_id(held.devid);
	if (!d) { held_clear(); return; }
	job.kind = J_SEND;
	job.dev = d;
	job.id_raw[0] = 0;
	snprintf(job.devid, sizeof job.devid, "%s", d->id);
	snprintf(job.norm, sizeof job.norm, "%s", held.norm);
	snprintf(job.raw, sizeof job.raw, "%s", held.norm);
	job.wol_tried = 0;
	if (!strcmp(d->typeid, "heos")) heos_send_start_cmd();
	else {
		char cmd[32] = "";
		if (avr_telnet_string(held.norm, cmd, sizeof cmd)) {
			snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "%s", cmd);
			avr_start_conn(cmd, 0);
		} else held_clear();
	}
	held.next_at = now_ms() + 220;
}
int main(int argc, char **argv) {
	int ai;
	for (ai = 1; ai < argc; ai++) {
		int v = (ai + 1 < argc) ? atoi(argv[ai + 1]) : 0;
		if (!strcmp(argv[ai], "--telnet-port") && v > 0 && v < 65536) { opt_telnet_port = v; ai++; }
		else if (!strcmp(argv[ai], "--http-port") && v > 0 && v < 65536) { opt_http_port = v; ai++; }
		else if (!strcmp(argv[ai], "--heos-port") && v > 0 && v < 65536) { opt_heos_port = v; ai++; }
	}
	conn.fd = -1;
	job.disc_fd = -1;
	for (;;) {
		struct pollfd pf[3];
		int np = 0, idx_ipc = -1, idx_conn = -1, idx_udp = -1, r, timeout;
		if (load_pending && job.kind == J_NONE) {
			load_pending = 0;
			start_load_job();
		}
		pf[np].fd = IPC_FD; pf[np].events = POLLIN; pf[np].revents = 0; idx_ipc = np++;
		if (conn.fd >= 0 && conn_events()) {
			pf[np].fd = conn.fd; pf[np].events = conn_events(); pf[np].revents = 0; idx_conn = np++;
		}
		if (job.kind == J_DISCOVER && job.stage == ST_DISC_COLLECT && job.disc_fd >= 0) {
			pf[np].fd = job.disc_fd; pf[np].events = POLLIN; pf[np].revents = 0; idx_udp = np++;
		}
		timeout = (job.kind != J_NONE || held.devid[0]) ? 25 : 500;
		r = poll(pf, np, timeout);
		if (r > 0) {
			if (idx_ipc >= 0 && (pf[idx_ipc].revents & (POLLIN | POLLHUP | POLLERR))) {
				char *frame = ipc_read_frame(100);
				while (frame) {
					handle_frame(frame);
					free(frame);
					if (stopping) break;
					frame = ipc_read_frame(0);
				}
			}
			if (idx_conn >= 0 && pf[idx_conn].revents) {
				if (pf[idx_conn].revents & POLLOUT) conn_on_writable();
				if ((pf[idx_conn].revents & (POLLIN | POLLHUP | POLLERR)) && conn.state == CONN_READING)
					conn_on_readable();
				else if ((pf[idx_conn].revents & (POLLHUP | POLLERR)) && conn.state == CONN_CONNECTING)
					conn_on_writable();
			}
			if (idx_udp >= 0 && (pf[idx_udp].revents & POLLIN)) disc_on_readable();
		}
		conn_tick();
		broker_tick();
		health_tick();
		disc_tick();
		if ((conn.state == CONN_DONE || conn.state == CONN_FAILED) &&
		    (job.stage == ST_AVR || job.stage == ST_HEOS || job.stage == ST_HTTP || job.stage == ST_HTTP2))
			job_step();
		if (job.kind == J_NONE && held.devid[0]) held_tick();
		if (job.kind == J_NONE && pending_n > 0) {
			char *frame = ipc_next_frame(0);
			if (frame) { handle_frame(frame); free(frame); }
		}
		if (stopping || ipc_eof) break;
	}
	return 0;
}
