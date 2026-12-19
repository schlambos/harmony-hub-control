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
#include "plugins/sdk/worker_http.h"
#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_ssdp.h"
#include "plugins/sdk/worker_util.h"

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
#include <sys/types.h>
#include <unistd.h>

#define VERSION "1.0.0"
#define MAX_DEVS 16
#define MAX_INPUTS_STORED 24
#define MAX_FAVS 24
#define MAX_CANDIDATES 16
#define MAX_PENDING 16
#define DENON_LINE_MAX 16384
#define HTTP_BODY_MAX 65536
#define CONNECT_TIMEOUT_MS 1500
#define TELNET_QUIET_MS 300
#define HEOS_TIMEOUT_MS 2500
#define SSDP_WINDOW_MS 1800
#define DEVICES_KEY "devices.v1"

/* Ports default to the wire values; the host test suite overrides them
 * with argv (no supervisor ever passes arguments), like the Fire TV
 * worker's --adb-port. */
static int opt_telnet_port = 23;
static int opt_http_port = 80;
static int opt_heos_port = 1255;
static int connect_timeout_ms = CONNECT_TIMEOUT_MS;

static struct worker_ctx *g_ctx;
static struct worker_http g_http;
static struct worker_ssdp g_ssdp;

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	fprintf(stderr, "denon-worker: %s\n", buf);
	fflush(stderr);
}

/* ---------------- small helpers ---------------- */
static int mac_ok(const char *s) {
	char tmp[18];
	return w_normalize_mac(s, tmp) == 0;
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
	int64_t last_ok;
	unsigned long keys, connects;
	char error[128];
	int reachable;
	struct input_entry inputs[MAX_INPUTS_STORED]; int ninputs;
	struct fav_entry favs[MAX_FAVS]; int nfavs;
};
static struct dev devs[MAX_DEVS];
static unsigned cfg_revision = 1;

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
	for (i = 0; i < MAX_DEVS; i++) {
		if (!devs[i].used) {
			memset(&devs[i], 0, sizeof devs[i]);
			devs[i].used = 1;
			dev_clear_state(&devs[i]);
			return &devs[i];
		}
	}
	return NULL;
}
static struct dev *dev_by_id(const char *id) {
	int i;
	if (!id || !id[0]) return NULL;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && !strcmp(devs[i].id, id)) return &devs[i];
	return NULL;
}
static struct dev *dev_by_type_host(const char *typeid, const char *host) {
	int i;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && !strcmp(devs[i].typeid, typeid) && !strcmp(devs[i].host, host))
			return &devs[i];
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
	snprintf(out, 24, "%s%08x", !strcmp(typeid, "heos") ? "heos" : "denonavr", w_fnv1a(seed));
}
static void set_err(struct dev *d, const char *msg) {
	if (d) snprintf(d->error, sizeof d->error, "%s", msg ? msg : "");
}
static int dev_is_connected(const struct dev *d) {
	return d->used && d->reachable && d->last_ok && w_now_ms() - d->last_ok < 300000;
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

/* ---------------- pending RPC queue ---------------- */
struct pending_req {
	int is_cmd;
	char req_id[24];
	char method[40];
	char dev_id[32];
	char cmd_id[220];
	char phase[16];
	char *params;
	size_t params_len;
};
static struct pending_req pending_reqs[MAX_PENDING];
static int pending_n;

static int pending_queue_push(int is_cmd, const char *req_id, const char *method,
                              const struct worker_cmd *cmd,
                              const char *params_json, size_t params_len) {
	struct pending_req *pr;
	if (pending_n >= MAX_PENDING) return 0;
	pr = &pending_reqs[pending_n];
	memset(pr, 0, sizeof *pr);
	pr->is_cmd = is_cmd;
	snprintf(pr->req_id, sizeof pr->req_id, "%s", req_id);
	snprintf(pr->method, sizeof pr->method, "%s", method ? method : "");
	if (cmd) {
		snprintf(pr->dev_id, sizeof pr->dev_id, "%s", cmd->device_id ? cmd->device_id : "");
		snprintf(pr->cmd_id, sizeof pr->cmd_id, "%s", cmd->command_id ? cmd->command_id : "");
		snprintf(pr->phase, sizeof pr->phase, "%s", cmd->phase ? cmd->phase : "fire");
	}
	pr->params = (char *)malloc(params_len + 1);
	if (!pr->params) return 0;
	if (params_len && params_json) memcpy(pr->params, params_json, params_len);
	pr->params[params_len] = 0;
	pr->params_len = params_len;
	pending_n++;
	return 1;
}
static void pending_clear_all(void) {
	int i;
	for (i = 0; i < pending_n; i++) free(pending_reqs[i].params);
	memset(pending_reqs, 0, sizeof pending_reqs);
	pending_n = 0;
}

/* ---------------- vault serialization ---------------- */
static char *devices_serialize(size_t *len_out) {
	size_t cap;
	for (cap = 8192; cap <= 65536; cap *= 2) {
		struct wbuf s;
		int i, j, first = 1;
		wbuf_init(&s, cap);
		if (!s.b) { *len_out = 0; return NULL; }
		wbuf_arr_begin(&s);
		for (i = 0; i < MAX_DEVS && !s.over; i++) {
			struct dev *d = &devs[i];
			int f = 1;
			if (!d->used) continue;
			if (!first) wbuf_printf(&s, ",");
			first = 0;
			wbuf_obj_begin(&s);
			wbuf_kv_str(&s, &f, "id", d->id);
			wbuf_kv_str(&s, &f, "typeId", d->typeid);
			wbuf_kv_str(&s, &f, "host", d->host);
			wbuf_kv_str(&s, &f, "mac", d->mac);
			wbuf_kv_str(&s, &f, "name", d->name);
			wbuf_kv_str(&s, &f, "model", d->model);
			wbuf_kv_str(&s, &f, "vendor", d->vendor);
			wbuf_kv_str(&s, &f, "pid", d->pid);
			wbuf_kv_str(&s, &f, "favSid", d->fav_sid);
			wbuf_printf(&s, ",\"inputs\":[");
			for (j = 0; j < d->ninputs && !s.over; j++) {
				int jf = 1;
				if (j) wbuf_printf(&s, ",");
				wbuf_obj_begin(&s);
				wbuf_kv_str(&s, &jf, "code", d->inputs[j].code);
				wbuf_kv_str(&s, &jf, "name", d->inputs[j].name);
				wbuf_obj_end(&s);
			}
			wbuf_printf(&s, "],\"favourites\":[");
			for (j = 0; j < d->nfavs && !s.over; j++) {
				int jf = 1;
				if (j) wbuf_printf(&s, ",");
				wbuf_obj_begin(&s);
				wbuf_kv_str(&s, &jf, "name", d->favs[j].name);
				wbuf_kv_str(&s, &jf, "mid", d->favs[j].mid);
				wbuf_obj_end(&s);
			}
			wbuf_printf(&s, "]");
			wbuf_obj_end(&s);
		}
		wbuf_arr_end(&s);
		if (!s.over) {
			*len_out = s.n;
			return s.b;
		}
		wbuf_free(&s);
	}
	*len_out = 0;
	return NULL;
}
static int parse_input_el(const char *el, const char *el_end, void *user) {
	struct dev *d = (struct dev *)user;
	if (d->ninputs >= MAX_INPUTS_STORED) return 1;
	wjson_str(el, el_end, "code", d->inputs[d->ninputs].code, sizeof d->inputs[0].code);
	wjson_str(el, el_end, "name", d->inputs[d->ninputs].name, sizeof d->inputs[0].name);
	if (d->inputs[d->ninputs].code[0]) d->ninputs++;
	return 0;
}
static int parse_fav_el(const char *el, const char *el_end, void *user) {
	struct dev *d = (struct dev *)user;
	if (d->nfavs >= MAX_FAVS) return 1;
	wjson_str(el, el_end, "name", d->favs[d->nfavs].name, sizeof d->favs[0].name);
	wjson_str(el, el_end, "mid", d->favs[d->nfavs].mid, sizeof d->favs[0].mid);
	if (d->favs[d->nfavs].mid[0]) d->nfavs++;
	return 0;
}
static int parse_dev_el(const char *obj, const char *oe, void *user) {
	struct dev *d = dev_new();
	const char *arr, *ae = NULL;
	(void)user;
	if (!d) return 1;
	wjson_str(obj, oe, "id", d->id, sizeof d->id);
	wjson_str(obj, oe, "typeId", d->typeid, sizeof d->typeid);
	if (!d->typeid[0]) snprintf(d->typeid, sizeof d->typeid, "avr");
	wjson_str(obj, oe, "host", d->host, sizeof d->host);
	wjson_str(obj, oe, "mac", d->mac, sizeof d->mac);
	wjson_str(obj, oe, "name", d->name, sizeof d->name);
	wjson_str(obj, oe, "model", d->model, sizeof d->model);
	wjson_str(obj, oe, "vendor", d->vendor, sizeof d->vendor);
	wjson_str(obj, oe, "pid", d->pid, sizeof d->pid);
	wjson_str(obj, oe, "favSid", d->fav_sid, sizeof d->fav_sid);
	if (!d->id[0] && d->host[0]) make_dev_id(d->typeid, d->host, d->id);
	arr = wjson_find(obj, oe, "inputs", &ae);
	if (arr && *arr == '[') wjson_each_array(arr, ae, parse_input_el, d);
	arr = wjson_find(obj, oe, "favourites", &ae);
	if (arr && *arr == '[') wjson_each_array(arr, ae, parse_fav_el, d);
	return 0;
}
static void devices_parse(const char *text) {
	wjson_each_array(text, text + strlen(text), parse_dev_el, NULL);
}

/* ---------------- AVR / XML / HEOS protocol parsing ---------------- */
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
	char *copy;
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
	memcpy(copy, a, (size_t)(b - a));
	copy[b - a] = 0;
	n = xml_leaf_values(copy, values, max_values);
	free(copy);
	return n;
}
static const char *heos_payload(const char *resp, size_t *len_out) {
	return wjson_raw(resp, resp + strlen(resp), "payload", len_out);
}
/* An id that may be a JSON number or string (HEOS pids/sids vary). */
static int heos_id_field(const char *obj, const char *obj_end, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_find(obj, obj_end, key, &ve);
	if (!v || !ve) return -1;
	if (*v == '"') return wjson_decode_str(v, ve, out, cap);
	{
		size_t len = (size_t)(ve - v);
		if (len == 0 || len >= cap) return -1;
		memcpy(out, v, len);
		out[len] = 0;
		return 0;
	}
}
struct heos_player { char pid[24], name[64], model[64]; };
struct heos_players_ctx { struct heos_player *out; int n, max_out; };
static int heos_player_el(const char *o, const char *oe, void *user) {
	struct heos_players_ctx *pc = (struct heos_players_ctx *)user;
	if (pc->n >= pc->max_out) return 1;
	memset(&pc->out[pc->n], 0, sizeof pc->out[pc->n]);
	heos_id_field(o, oe, "pid", pc->out[pc->n].pid, sizeof pc->out[0].pid);
	wjson_str(o, oe, "name", pc->out[pc->n].name, sizeof pc->out[0].name);
	wjson_str(o, oe, "model", pc->out[pc->n].model, sizeof pc->out[0].model);
	if (pc->out[pc->n].pid[0]) pc->n++;
	return 0;
}
static int heos_parse_players(const char *resp, struct heos_player *out, int max_out) {
	size_t plen = 0;
	const char *pl = heos_payload(resp, &plen);
	struct heos_players_ctx pc = { out, 0, max_out };
	if (!pl || *pl != '[') return 0;
	wjson_each_array(pl, pl + plen, heos_player_el, &pc);
	return pc.n;
}

/* ---------------- JSON serialization ---------------- */
static void sb_dev(struct wbuf *s, const struct dev *d) {
	const char *power = dev_power_of(d);
	int on = !strcmp(power, "on");
	int f = 1, j;
	wbuf_obj_begin(s);
	wbuf_kv_str(s, &f, "id", d->id);
	wbuf_kv_str(s, &f, "deviceId", d->id);
	wbuf_kv_str(s, &f, "typeId", d->typeid);
	wbuf_kv_str(s, &f, "name", d->name);
	wbuf_kv_str(s, &f, "host", d->host);
	wbuf_kv_str(s, &f, "mac", d->mac);
	wbuf_kv_bool(s, &f, "connected", dev_is_connected(d));
	wbuf_kv_bool(s, &f, "on", on);
	wbuf_kv_str(s, &f, "power", power);
	wbuf_kv_bool(s, &f, "paired", 1);
	if (!strcmp(d->typeid, "heos")) {
		wbuf_kv_str(s, &f, "playstate", d->playstate);
		if (d->heos_volume_known) wbuf_kv_int(s, &f, "volume", d->heos_volume);
		wbuf_kv_bool(s, &f, "muted", d->mute_known && d->muted);
		wbuf_kv_str(s, &f, "title", d->title);
		wbuf_kv_str(s, &f, "artist", d->artist);
	} else {
		wbuf_kv_str(s, &f, "input", d->input_name[0] ? d->input_name : d->input_code);
		if (d->volume_known) {
			if (d->volume == (double)(long long)d->volume)
				wbuf_kv_int(s, &f, "volume", (long long)d->volume);
			else
				wbuf_printf(s, ",\"volume\":%.1f", d->volume);
		}
		wbuf_kv_bool(s, &f, "muted", d->mute_known && d->muted);
		wbuf_kv_str(s, &f, "input_code", d->input_code);
		wbuf_kv_str(s, &f, "soundmode", d->soundmode);
		wbuf_kv_str(s, &f, "zone2power", d->zone2power);
		wbuf_kv_str(s, &f, "zone3power", d->zone3power);
	}
	wbuf_kv_ulong(s, &f, "keys_sent", d->keys);
	wbuf_kv_ulong(s, &f, "keyssent", d->keys);
	wbuf_kv_ulong(s, &f, "connects", d->connects);
	wbuf_kv_str(s, &f, "vendor", d->vendor);
	wbuf_kv_str(s, &f, "model", d->model);
	wbuf_kv_str(s, &f, "error", d->error);
	if (!strcmp(d->typeid, "heos")) {
		wbuf_printf(s, ",\"favourites\":[");
		for (j = 0; j < d->nfavs; j++) {
			int jf = 1;
			if (j) wbuf_printf(s, ",");
			wbuf_obj_begin(s);
			wbuf_kv_str(s, &jf, "name", d->favs[j].name);
			wbuf_kv_str(s, &jf, "mid", d->favs[j].mid);
			wbuf_obj_end(s);
		}
		wbuf_printf(s, "]");
	} else {
		wbuf_printf(s, ",\"inputs\":[");
		for (j = 0; j < d->ninputs; j++) {
			int jf = 1;
			if (j) wbuf_printf(s, ",");
			wbuf_obj_begin(s);
			wbuf_kv_str(s, &jf, "code", d->inputs[j].code);
			wbuf_kv_str(s, &jf, "name", d->inputs[j].name);
			wbuf_obj_end(s);
		}
		wbuf_printf(s, "]");
	}
	wbuf_obj_end(s);
}
static void emit_state_changed(const struct dev *d) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	sb_dev(&s, d);
	if (!s.over && s.b) {
		worker_emit_state_changed_now(g_ctx, s.b);
	} else {
		char fb[64];
		snprintf(fb, sizeof fb, "{\"deviceId\":\"%s\"}", d->id);
		worker_emit_state_changed_now(g_ctx, fb);
	}
	wbuf_free(&s);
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
 * One job runs at a time (like the other first-party workers); telnet/
 * HEOS sockets use worker_watch_fd(), HTTP uses worker_http, discovery
 * uses worker_ssdp, and vault/ARP/WoL go through worker_runtime. Hub
 * requests that arrive mid-job wait in a bounded queue and run when
 * the job clears.
 * ================================================================== */
enum { CONN_IDLE, CONN_CONNECTING, CONN_WRITING, CONN_READING, CONN_DONE, CONN_FAILED };
typedef void (*line_cb_t)(void *ctx, const char *line);
struct conn {
	int fd, state;
	char *wbuf;
	size_t wlen, wsent;
	char line[DENON_LINE_MAX];
	size_t llen;
	int loverflow;
	int64_t phase_deadline, read_deadline, last_data;
	int quiet_ms, max_ms;
	line_cb_t cb;
	void *cbctx;
};
static struct conn conn;
static void job_step(void);

static short conn_events(void) {
	if (conn.state == CONN_CONNECTING || conn.state == CONN_WRITING) return POLLOUT;
	if (conn.state == CONN_READING) return POLLIN;
	return 0;
}
static void conn_close(void) {
	if (conn.fd >= 0) {
		if (g_ctx) worker_unwatch_fd(g_ctx, conn.fd);
		close(conn.fd);
	}
	conn.fd = -1;
	conn.state = CONN_IDLE;
	free(conn.wbuf); conn.wbuf = NULL; conn.wlen = conn.wsent = 0;
	conn.llen = 0;
	conn.loverflow = 0;
}
static void conn_begin_read(void) {
	struct timeval tv;
	tv.tv_sec = 2; tv.tv_usec = 0;
	setsockopt(conn.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	conn.state = CONN_READING;
	conn.read_deadline = w_now_ms() + conn.max_ms;
	conn.last_data = w_now_ms();
	conn.llen = 0;
	conn.loverflow = 0;
}
static void conn_feed_line(void) {
	char tmp[DENON_LINE_MAX];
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
	ssize_t i;
	if (n == 0) {
		conn.state = CONN_DONE;	/* peer closed: whatever we have is the answer */
		return;
	}
	if (n < 0) {
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) return;
		conn.state = CONN_FAILED;
		return;
	}
	conn.last_data = w_now_ms();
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
static void conn_io_cb(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)user;
	if (conn.fd != fd || conn.state == CONN_IDLE) return;
	if (revents & POLLOUT) conn_on_writable();
	if ((revents & (POLLIN | POLLHUP | POLLERR)) && conn.state == CONN_READING)
		conn_on_readable();
	else if ((revents & (POLLHUP | POLLERR)) && conn.state == CONN_CONNECTING)
		conn_on_writable();
	if (conn.state == CONN_DONE || conn.state == CONN_FAILED) {
		worker_unwatch_fd(ctx, fd);
		job_step();
	} else if (conn.fd >= 0 && conn_events()) {
		worker_watch_fd(ctx, conn.fd, conn_events(), conn_io_cb, NULL);
	}
}
static int conn_start(const char *host, int port, const char *wbuf,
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
	conn.quiet_ms = quiet_ms;
	conn.max_ms = max_ms;
	conn.cb = cb;
	conn.cbctx = cbctx;
	conn.wlen = strlen(wbuf ? wbuf : "");
	conn.wbuf = (char *)malloc(conn.wlen + 1);
	if (!conn.wbuf) { close(conn.fd); conn.fd = -1; conn.state = CONN_FAILED; return -1; }
	memcpy(conn.wbuf, wbuf ? wbuf : "", conn.wlen + 1);
	conn.wsent = 0;
	conn.phase_deadline = w_now_ms() + connect_timeout_ms;
	conn.state = CONN_CONNECTING;
	if (connect(conn.fd, (struct sockaddr *)&sa, sizeof sa) < 0 && errno != EINPROGRESS) {
		close(conn.fd);
		conn.fd = -1;
		conn.state = CONN_FAILED;
		return -1;
	}
	if (worker_watch_fd(g_ctx, conn.fd, conn_events(), conn_io_cb, NULL) < 0) {
		close(conn.fd);
		conn.fd = -1;
		conn.state = CONN_FAILED;
		return -1;
	}
	return 0;
}
static void conn_tick(int64_t now) {
	if (conn.state == CONN_CONNECTING && now >= conn.phase_deadline) {
		conn.state = CONN_FAILED;
		return;
	}
	if (conn.state == CONN_WRITING && now >= conn.phase_deadline + conn.max_ms) {
		conn.state = CONN_FAILED;
		return;
	}
	if (conn.state == CONN_READING) {
		if (now >= conn.read_deadline) { conn.state = CONN_DONE; return; }
		if (now - conn.last_data >= conn.quiet_ms) conn.state = CONN_DONE;
	}
}

/* ---------------- job state ---------------- */
enum job_kind { J_NONE, J_SEND, J_STATE, J_PAIR, J_REFRESH, J_SAVEONLY, J_DISCOVER };
enum job_stage {
	ST_START, ST_AVR, ST_HEOS, ST_HTTP, ST_HTTP2,
	ST_BROKER_SAVE, ST_BROKER_ARP, ST_BROKER_WOL,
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
	char resp[DENON_LINE_MAX];
	struct heos_player players[4];
	int nplayers;
	/* pair inputs */
	char pair_host[16], pair_mac[32], pair_name_in[80], pair_typeid_in[8], pair_pid_in[24];
	/* HTTP fetches */
	int http_try;
	/* discovery */
	char disc_hosts[6][16];
	int disc_nhosts, disc_idx;
};
static struct job job;
static int disc_searching;
static void job_clear(void) {
	conn_close();
	worker_http_abort(&g_http);
	worker_ssdp_stop(&g_ssdp);
	memset(&job, 0, sizeof job);
}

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
	heos = wjson_find(line, end, "heos", &ve);
	if (!heos) {
		if (strstr(line, "\"result\"")) {
			snprintf(job.resp, sizeof job.resp, "%s", line);
			m->done = 1;
			m->ok = strstr(line, "\"success\"") != NULL;
		}
		return;
	}
	wjson_str(heos, ve, "command", cmd, sizeof cmd);
	wjson_str(heos, ve, "result", result, sizeof result);
	if (cmd[0] && strcmp(cmd, job.heos_expect)) return;	/* an event line */
	snprintf(job.resp, sizeof job.resp, "%s", line);
	m->done = 1;
	m->ok = !strcmp(result, "success");
}
static struct heos_match heos_match;

/* ---------------- HTTP body parsers (AVR info pages) ---------------- */
static void parse_deviceinfo_body(struct dev *d, const char *body) {
	char v[96];
	if (wxml_field_trimmed(body, "ModelName", v, sizeof v) == 0 && v[0])
		snprintf(d->model, sizeof d->model, "%s", v);
	if (wxml_field_trimmed(body, "ManualModelName", v, sizeof v) == 0 && v[0] && !d->model[0])
		snprintf(d->model, sizeof d->model, "%s", v);
	if (wxml_field_trimmed(body, "MacAddress", v, sizeof v) == 0 && v[0]) {
		char norm[18];
		if (!d->mac[0] && w_normalize_mac(v, norm) == 0 && norm[0])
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
				    xml_text_between(sb, "<DefaultName>", "</DefaultName>", dflt, sizeof dflt) < 0) {
					p = se + 9;
					continue;
				}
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
					memmove(&d->inputs[j], &d->inputs[j + 1],
						sizeof(struct input_entry) * (size_t)(d->ninputs - j - 1));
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
	if (conn_start(job.dev->host, opt_telnet_port, wire, TELNET_QUIET_MS, 1500, job_avr_line, NULL) < 0)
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
	if (conn_start(job.dev->host, opt_heos_port, wire, 400, HEOS_TIMEOUT_MS, job_heos_line, &heos_match) < 0)
		job_step();
}
static void http_on_done(void *owner, const struct worker_http_resp *resp);
static void http_start_fetch(const char *path) {
	struct worker_http_req req;
	int port = job.http_try == 0 ? opt_http_port : 8080;
	snprintf(job.http_path, sizeof job.http_path, "%s", path);
	memset(&req, 0, sizeof req);
	req.method = "GET";
	req.addr = job.dev->host;
	req.port = port;
	req.host_hdr = job.dev->host;
	req.path = path;
	req.http_version = "HTTP/1.0";
	req.eof_only = 1;
	req.timeout_ms = 2500;
	req.connect_timeout_ms = connect_timeout_ms;
	req.max_resp = HTTP_BODY_MAX + 4096;
	if (worker_http_start(&g_http, g_ctx, &req, http_on_done, NULL) < 0)
		http_on_done(NULL, NULL);
}

/* ---------------- HEOS reply application ---------------- */
static int heos_source_el(const char *o, const char *oe, void *user) {
	struct dev *d = (struct dev *)user;
	char name[64] = "", sid[24] = "";
	wjson_str(o, oe, "name", name, sizeof name);
	heos_id_field(o, oe, "sid", sid, sizeof sid);
	if (sid[0] && (strstr(name, "Favor") || strstr(name, "Favour"))) {
		snprintf(d->fav_sid, sizeof d->fav_sid, "%s", sid);
		return 1;
	}
	return 0;
}
static int heos_browse_el(const char *o, const char *oe, void *user) {
	struct dev *d = (struct dev *)user;
	char name[64] = "", mid[96] = "";
	int dup = 0, k;
	if (d->nfavs >= MAX_FAVS) return 1;
	wjson_str(o, oe, "name", name, sizeof name);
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
	return 0;
}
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
			if (wjson_str(pl, pl + plen, "state", st, sizeof st) == 0 && st[0])
				snprintf(d->playstate, sizeof d->playstate, "%s", st);
		}
		break;
	case HP_VOLUME:
		if (job.heos_result == 0 && pl) {
			int lv = 0;
			if (wjson_int(pl, pl + plen, "level", &lv) == 0) {
				d->heos_volume = lv;
				d->heos_volume_known = 1;
			}
		}
		break;
	case HP_MUTE:
		if (job.heos_result == 0 && pl) {
			char st[8] = "";
			if (wjson_str(pl, pl + plen, "state", st, sizeof st) == 0 && st[0]) {
				d->muted = !strcmp(st, "on");
				d->mute_known = 1;
			}
		}
		break;
	case HP_NOW:
		if (job.heos_result == 0 && pl) {
			char v[96];
			if (wjson_str(pl, pl + plen, "song", v, sizeof v) == 0) snprintf(d->title, sizeof d->title, "%s", v);
			if (wjson_str(pl, pl + plen, "artist", v, sizeof v) == 0) snprintf(d->artist, sizeof d->artist, "%s", v);
			sanitize_text(d->title, sizeof d->title);
			sanitize_text(d->artist, sizeof d->artist);
		}
		break;
	case HP_SOURCES:
		if (job.heos_result == 0 && pl && *pl == '[')
			wjson_each_array(pl, pl + plen, heos_source_el, d);
		break;
	case HP_BROWSE:
		d->nfavs = 0;
		if (job.heos_result == 0 && pl && *pl == '[')
			wjson_each_array(pl, pl + plen, heos_browse_el, d);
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
	int64_t until, next_at;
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
			d->last_ok = w_now_ms();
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
	struct wbuf s;
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	if (d) {
		if (ok) {
			d->reachable = 1;
			d->last_ok = w_now_ms();
			d->error[0] = 0;
		} else {
			d->reachable = 0;
			set_err(d, !strcmp(d->typeid, "heos") ? MSG_HEOS_UNREACHABLE : MSG_AVR_UNREACHABLE);
		}
	}
	wbuf_init(&s, 8192);
	if (d) sb_dev(&s, d);
	if (!d || !s.b || s.over) worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device.");
	else worker_reply_ok(g_ctx, id_raw, s.b);
	wbuf_free(&s);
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
		d->last_ok = w_now_ms();
		d->error[0] = 0;
		logmsg("paired %s %s (%s) at %s", d->typeid, d->id, d->name, d->host);
	}
	pair_state_en = P_PAIRED;
	pair_error_s[0] = 0;
	job_clear();
}
static void pair_json(struct wbuf *s) {
	struct dev *d = dev_by_id(pair_devid_s);
	int f = 1, j;
	wbuf_obj_begin(s);
	wbuf_kv_str(s, &f, "state", PSTATE[pair_state_en]);
	wbuf_kv_str(s, &f, "host", pair_host_s);
	wbuf_kv_str(s, &f, "typeId", pair_typeid_s);
	wbuf_kv_str(s, &f, "name", pair_name_s);
	wbuf_kv_str(s, &f, "error", pair_error_s);
	wbuf_kv_str(s, &f, "deviceId", pair_devid_s);
	wbuf_kv_str(s, &f, "model", pair_model_s);
	if (d) {
		if (!strcmp(d->typeid, "heos")) {
			wbuf_kv_str(s, &f, "pid", d->pid);
			wbuf_printf(s, ",\"favourites\":[");
			for (j = 0; j < d->nfavs; j++) {
				int jf = 1;
				if (j) wbuf_printf(s, ",");
				wbuf_obj_begin(s);
				wbuf_kv_str(s, &jf, "name", d->favs[j].name);
				wbuf_kv_str(s, &jf, "mid", d->favs[j].mid);
				wbuf_obj_end(s);
			}
			wbuf_printf(s, "]");
		} else {
			wbuf_printf(s, ",\"inputs\":[");
			for (j = 0; j < d->ninputs; j++) {
				int jf = 1;
				if (j) wbuf_printf(s, ",");
				wbuf_obj_begin(s);
				wbuf_kv_str(s, &jf, "code", d->inputs[j].code);
				wbuf_kv_str(s, &jf, "name", d->inputs[j].name);
				wbuf_obj_end(s);
			}
			wbuf_printf(s, "]");
		}
	}
	wbuf_obj_end(s);
}
static void reply_pair(const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	pair_json(&s);
	if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
	wbuf_free(&s);
}
static void refresh_finish(void) {
	struct dev *d = job.dev;
	char id_raw[24];
	struct wbuf s;
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	cfg_revision++;
	if (d) emit_state_changed(d);
	wbuf_init(&s, 8192);
	wbuf_printf(&s, "{\"device\":");
	if (d) sb_dev(&s, d);
	wbuf_printf(&s, "}");
	if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
	else worker_reply_err(g_ctx, id_raw, "failed", "The device's details are too large to send.");
	wbuf_free(&s);
	job_clear();
}
static void saveonly_finish(int ok) {
	char id_raw[24];
	snprintf(id_raw, sizeof id_raw, "%s", job.id_raw);
	if (ok) worker_reply_ok(g_ctx, id_raw, "{}");
	else worker_reply_err(g_ctx, id_raw, "failed", "Couldn't save the device settings on the hub.");
	job_clear();
}
static void discover_finish(void) {
	disc_searching = 0;
	job_clear();
}

/* ---------------- broker callbacks ---------------- */
static void on_vault_loaded(struct worker_ctx *ctx, int ok, const char *key,
                            const void *data, size_t len, void *user) {
	(void)key; (void)user;
	if (ok && data && len > 0) devices_parse((const char *)data);
	worker_set_ready(ctx, 1);
}
static void on_vault_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user) {
	(void)ctx; (void)key; (void)data; (void)len; (void)user;
	if (job.stage != ST_BROKER_SAVE) return;
	switch (job.kind) {
	case J_PAIR: pair_finish(); return;
	case J_REFRESH: refresh_finish(); return;
	case J_SAVEONLY: saveonly_finish(ok); return;
	default: job_clear(); return;
	}
}
static void broker_save_start(void) {
	size_t len = 0;
	char *text;
	job.stage = ST_BROKER_SAVE;
	if (worker_minor(g_ctx) < 1) {
		on_vault_saved(g_ctx, 1, DEVICES_KEY, NULL, 0, NULL);
		return;
	}
	text = devices_serialize(&len);
	if (!text) {
		on_vault_saved(g_ctx, 0, DEVICES_KEY, NULL, 0, NULL);
		return;
	}
	if (worker_vault_set(g_ctx, DEVICES_KEY, text, len, on_vault_saved, NULL) == 0) {
		free(text);
		on_vault_saved(g_ctx, 0, DEVICES_KEY, NULL, 0, NULL);
		return;
	}
	free(text);
}
static void on_arp_done(struct worker_ctx *ctx, int ok, const char *key,
                        const void *data, size_t len, void *user) {
	(void)ctx; (void)key; (void)user;
	if (job.stage != ST_BROKER_ARP) return;
	if (ok && data && len > 0 && job.dev && !job.dev->mac[0])
		snprintf(job.dev->mac, sizeof job.dev->mac, "%s", (const char *)data);
	broker_save_start();
}
static void broker_arp_start(const char *ip) {
	job.stage = ST_BROKER_ARP;
	if (worker_arp_lookup(g_ctx, ip, on_arp_done, NULL) < 0)
		broker_save_start();
}
static void thunk_avr_send_retry(void);
static void on_wol_done(struct worker_ctx *ctx, int ok, const char *key,
                        const void *data, size_t len, void *user) {
	(void)ctx; (void)ok; (void)key; (void)data; (void)len; (void)user;
	if (job.stage != ST_BROKER_WOL) return;
	thunk_avr_send_retry();
}
static void broker_wol_start(const char *mac) {
	job.stage = ST_BROKER_WOL;
	if (worker_wol(g_ctx, mac, NULL, on_wol_done, NULL) < 0)
		thunk_avr_send_retry();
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
	if (job.pair_mac[0] && w_normalize_mac(job.pair_mac, macnorm) == 0 && macnorm[0])
		snprintf(d->mac, sizeof d->mac, "%s", macnorm);
	if (job.pair_name_in[0]) snprintf(d->name, sizeof d->name, "%s", job.pair_name_in);
	if (!d->name[0]) snprintf(d->name, sizeof d->name, "%s", d->model[0] ? d->model : "Denon receiver");
	sanitize_text(d->name, sizeof d->name);
}

/* ---------------- advancement ---------------- */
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
			if (!job.wol_tried && !strcmp(job.norm, "poweron") && job.dev->mac[0] && worker_minor(g_ctx) >= 1) {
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
		job.dev->last_ok = w_now_ms();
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
		if (!job.dev->mac[0] && worker_minor(g_ctx) >= 1) broker_arp_start(job.dev->host);
		else broker_save_start();
		return;
	}
	if (job.kind == J_REFRESH) {
		broker_save_start();
		return;
	}
	job_clear();
}
static void http_on_done(void *owner, const struct worker_http_resp *resp) {
	int is_info = job.stage == ST_HTTP;
	int usable = 0;
	(void)owner;
	if (job.stage != ST_HTTP && job.stage != ST_HTTP2) return;
	if (resp && resp->status >= 200 && resp->status < 300 && resp->body && resp->body_len > 0 &&
	    (resp->err == WORKER_HTTP_OK || resp->err == WORKER_HTTP_ERR_TIMEOUT)) {
		usable = 1;
	}
	if (!usable) {
		if (job.http_try == 0) {
			job.http_try = 1;
			http_start_fetch(job.http_path);
			return;
		}
		if (is_info) {
			job.http_try = 0;
			job.stage = ST_HTTP2;
			http_start_fetch("/goform/formMainZone_MainZoneXmlStatus.xml");
		} else http_all_done();
		return;
	}
	if (is_info) parse_deviceinfo_body(job.dev, resp->body);
	else parse_status_body(job.dev, resp->body);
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
			if (w_normalize_mac(job.pair_mac, norm) == 0 && norm[0])
				snprintf(d->mac, sizeof d->mac, "%s", norm);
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
	if (!job.dev->mac[0] && worker_minor(g_ctx) >= 1) broker_arp_start(job.dev->host);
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
	snprintf(candidates[ncandidates].id, sizeof candidates[ncandidates].id, "cand%08x", w_fnv1a(seed));
	ncandidates++;
}
static void reply_discover_snapshot(const char *id_raw) {
	struct wbuf s;
	int i, first = 1;
	wbuf_init(&s, 8192);
	wbuf_printf(&s, "{\"searching\":%s,\"found\":[", disc_searching ? "true" : "false");
	for (i = 0; i < ncandidates; i++) {
		struct dev *paired = dev_by_type_host(candidates[i].typeid, candidates[i].host);
		int jf = 1;
		if (!first) wbuf_printf(&s, ",");
		first = 0;
		wbuf_obj_begin(&s);
		wbuf_kv_str(&s, &jf, "id", candidates[i].id);
		wbuf_kv_str(&s, &jf, "typeId", candidates[i].typeid);
		wbuf_kv_str(&s, &jf, "name", candidates[i].name);
		wbuf_kv_str(&s, &jf, "host", candidates[i].host);
		wbuf_kv_str(&s, &jf, "model", candidates[i].model);
		wbuf_kv_str(&s, &jf, "pid", candidates[i].pid);
		wbuf_kv_str(&s, &jf, "paired", paired ? paired->id : "");
		wbuf_obj_end(&s);
	}
	wbuf_printf(&s, "]}");
	if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
	else worker_reply_err(g_ctx, id_raw, "failed", "The device list is too large to send.");
	wbuf_free(&s);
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
			candidate_add("heos", job.players[i].name, job.disc_hosts[job.disc_idx],
				      job.players[i].model, job.players[i].pid);
	job.disc_idx++;
	if (job.disc_idx < job.disc_nhosts) disc_start_avr_probe();
	else discover_finish();
}
static void disc_on_ssdp_reply(void *owner, const struct worker_ssdp_reply *reply) {
	int i, exists = 0;
	(void)owner;
	if (job.kind != J_DISCOVER || job.stage != ST_DISC_COLLECT) return;
	if (!reply || !reply->from_ip[0]) return;
	for (i = 0; i < job.disc_nhosts; i++)
		if (!strcmp(job.disc_hosts[i], reply->from_ip)) exists = 1;
	if (!exists && job.disc_nhosts < 6)
		snprintf(job.disc_hosts[job.disc_nhosts++], 16, "%s", reply->from_ip);
}
static void disc_on_ssdp_done(void *owner) {
	(void)owner;
	if (job.kind != J_DISCOVER || job.stage != ST_DISC_COLLECT) return;
	job.disc_idx = 0;
	if (job.disc_nhosts > 0) disc_start_avr_probe();
	else discover_finish();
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
	wjson_param_str(params, pend, "typeId", typeid, sizeof typeid);
	wjson_param_str(params, pend, "host", host, sizeof host);
	if (!host[0] || !w_valid_ipv4(host)) return NULL;
	memset(&job.tmpdev, 0, sizeof job.tmpdev);
	job.tmpdev.used = 1;
	dev_clear_state(&job.tmpdev);
	snprintf(job.tmpdev.id, sizeof job.tmpdev.id, "%s", devid[0] ? devid : "ephemeral");
	snprintf(job.tmpdev.typeid, sizeof job.tmpdev.typeid, "%s", !strcmp(typeid, "heos") ? "heos" : "avr");
	snprintf(job.tmpdev.host, sizeof job.tmpdev.host, "%s", host);
	wjson_param_str(params, pend, "mac", job.tmpdev.mac, sizeof job.tmpdev.mac);
	wjson_param_str(params, pend, "pid", job.tmpdev.pid, sizeof job.tmpdev.pid);
	wjson_param_str(params, pend, "name", job.tmpdev.name, sizeof job.tmpdev.name);
	if (!strcmp(job.tmpdev.typeid, "avr")) dev_set_default_inputs(&job.tmpdev);
	return &job.tmpdev;
}
static void on_send_start(const char *id_raw, const char *devid, const char *name,
                          const char *phase, const char *params, const char *pend) {
	int lease_ms = 1200;
	struct dev *d;
	char norm[220];
	wjson_param_int(params, pend, "leaseMs", &lease_ms);
	if (lease_ms < 250) lease_ms = 250;
	if (lease_ms > 3000) lease_ms = 3000;
	d = job_resolve_dev(params, pend, devid);
	if (!d) { worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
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
			worker_reply_err(g_ctx, id_raw, "invalid", "That command isn't part of this device's command set.");
			return;
		}
	} else {
		if (!strcmp(norm, "mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "MU?");
		else if (!strcmp(norm, "zone2mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "Z2MU?");
		else if (!strcmp(norm, "zone3mute")) snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "Z3MU?");
		else if (!avr_telnet_string(norm, job.telnet_cmd, sizeof job.telnet_cmd)) {
			job.kind = J_NONE;
			logmsg("unknown command: %s %s", d->id, name);
			worker_reply_err(g_ctx, id_raw, "invalid", "That command isn't part of this device's command set.");
			return;
		}
	}
	/* The supervisor's send slot is satisfied by an immediate queued
	 * reply; the device work runs as a job and reports by state. */
	worker_reply_ok(g_ctx, id_raw, "{\"outcome\":\"queued\"}");
	if ((!strcmp(phase, "press") || !strcmp(phase, "hold")) && is_volume_norm(norm)) {
		int64_t now = w_now_ms();
		snprintf(held.devid, sizeof held.devid, "%s", d->id);
		snprintf(held.norm, sizeof held.norm, "%s", norm);
		held.until = now + lease_ms;
		held.next_at = now + 220;
	}
	if (!strcmp(d->typeid, "heos")) heos_send_start_cmd();
	else avr_start_conn(job.telnet_cmd,
			    !strcmp(norm, "mute") || !strcmp(norm, "zone2mute") || !strcmp(norm, "zone3mute") ? 1 : 0);
}
static void on_state_start(const char *id_raw, const char *params, const char *pend) {
	char devid[24] = "";
	struct dev *d;
	if (wjson_param_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		wjson_param_str(params, pend, "device", devid, sizeof devid);
	d = job_resolve_dev(params, pend, devid);
	if (!d) { worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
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
	if (wjson_param_str(params, pend, "host", host, sizeof host) < 0) host[0] = 0;
	if (!w_valid_ipv4(host)) {
		pair_state_en = P_FAILED;
		snprintf(pair_host_s, sizeof pair_host_s, "%s", host);
		snprintf(pair_error_s, sizeof pair_error_s, "Enter the device's IPv4 address, such as 192.168.1.40.");
		reply_pair(id_raw);
		return;
	}
	job_clear();
	job.kind = J_PAIR;
	snprintf(job.pair_host, sizeof job.pair_host, "%s", host);
	wjson_param_str(params, pend, "mac", job.pair_mac, sizeof job.pair_mac);
	wjson_param_str(params, pend, "name", job.pair_name_in, sizeof job.pair_name_in);
	wjson_param_str(params, pend, "typeId", job.pair_typeid_in, sizeof job.pair_typeid_in);
	if (!job.pair_typeid_in[0]) wjson_param_str(params, pend, "type", job.pair_typeid_in, sizeof job.pair_typeid_in);
	wjson_param_str(params, pend, "pid", job.pair_pid_in, sizeof job.pair_pid_in);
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
	if (wjson_param_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		wjson_param_str(params, pend, "device", devid, sizeof devid);
	wjson_str(params, pend, "action", action, sizeof action);
	t = dev_by_id(devid);
	if (!t) { worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	job.kind = J_REFRESH;
	job.dev = t;
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	snprintf(job.devid, sizeof job.devid, "%s", t->id);
	if (strcmp(action, "refresh_choices")) {
		struct wbuf s;
		wbuf_init(&s, 8192);
		wbuf_printf(&s, "{\"device\":");
		sb_dev(&s, t);
		wbuf_printf(&s, "}");
		job.kind = J_NONE;
		if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
		wbuf_free(&s);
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
	if (wjson_param_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		wjson_param_str(params, pend, "device", devid, sizeof devid);
	t = dev_by_id(devid);
	if (!t) { worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		worker_reply_err(g_ctx, id_raw, "conflict", "The device settings changed; reload and try again.");
		return;
	}
	has_host = wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	has_mac = wjson_param_str(params, pend, "mac", mac, sizeof mac) == 0;
	has_name = wjson_param_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	if (has_host && !w_valid_ipv4(host)) {
		worker_reply_err(g_ctx, id_raw, "invalid", "Enter the device's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (has_mac && mac[0] && !mac_ok(mac)) {
		worker_reply_err(g_ctx, id_raw, "invalid", "The MAC address is six pairs of hex digits, like 00:11:22:33:44:55.");
		return;
	}
	if (has_host && strcmp(host, t->host)) {
		snprintf(t->host, sizeof t->host, "%s", host);
		t->last_ok = 0; t->reachable = 0;
		dev_clear_state(t);
		if (held.devid[0] && !strcmp(held.devid, t->id)) held_clear();
	}
	if (has_mac) {
		char norm[18] = "";
		if (mac[0] && w_normalize_mac(mac, norm) == 0 && norm[0])
			snprintf(t->mac, sizeof t->mac, "%s", norm);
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
	if (wjson_param_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		wjson_param_str(params, pend, "device", devid, sizeof devid);
	t = dev_by_id(devid);
	if (!t) { worker_reply_ok(g_ctx, id_raw, "{\"note\":\"no such device\"}"); return; }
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
	struct wbuf s;
	if (wjson_param_str(params, pend, "deviceId", devid, sizeof devid) < 0 || !devid[0])
		wjson_param_str(params, pend, "device", devid, sizeof devid);
	d = dev_by_id(devid);
	if (!d) { worker_reply_err(g_ctx, id_raw, "invalid", "No such Denon, Marantz or HEOS device."); return; }
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
		    d->id, cfg_revision, d->host, d->mac);
	wbuf_str(&s, d->name);
	wbuf_printf(&s, "}}");
	if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
	wbuf_free(&s);
}
static void on_settings_validate(const char *id_raw, const char *params, const char *pend) {
	char host[40] = "", mac[32] = "";
	if (wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !w_valid_ipv4(host)) {
		worker_reply_err(g_ctx, id_raw, "invalid", "Enter the device's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (wjson_param_str(params, pend, "mac", mac, sizeof mac) == 0 && !mac_ok(mac)) {
		worker_reply_err(g_ctx, id_raw, "invalid", "The MAC address is six pairs of hex digits, like 00:11:22:33:44:55.");
		return;
	}
	worker_reply_ok(g_ctx, id_raw, "{\"valid\":true}");
}
static void on_discover_start(const char *id_raw) {
	static const char *const targets[] = {
		"urn:schemas-denon-com:device:ACT-Denon:1",
		"urn:schemas-upnp-org:device:MediaRenderer:1",
		"upnp:rootdevice",
	};
	struct worker_ssdp_cfg cfg;
	int started;
	job_clear();
	ncandidates = 0;
	disc_searching = 1;
	job.kind = J_DISCOVER;
	job.stage = ST_DISC_COLLECT;
	job.disc_nhosts = 0;
	job.disc_idx = 0;
	memset(&cfg, 0, sizeof cfg);
	cfg.targets = targets;
	cfg.ntargets = 3;
	cfg.mx = 2;
	cfg.window_ms = SSDP_WINDOW_MS;
	cfg.repeat_ms = 0;
	cfg.match_st = 0;
	cfg.require_location = 1;
	started = worker_ssdp_start(&g_ssdp, g_ctx, &cfg, disc_on_ssdp_reply, disc_on_ssdp_done, NULL) == 0;
	connect_timeout_ms = 650;
	reply_discover_snapshot(id_raw);
	if (!started) discover_finish();
}

/* ---------------- worker_ops dispatch ---------------- */
static int dispatch_rpc(const char *id_raw, const char *method, const char *params, size_t params_len) {
	const char *pend = params + params_len;
	if (!strcmp(method, "state.get")) {
		const char *ve = NULL;
		int has_dev = (wjson_find(params, pend, "deviceId", &ve) ||
			       wjson_find(params, pend, "device", &ve));
		if (!has_dev) {
			struct wbuf s;
			int i, first = 1;
			wbuf_init(&s, 32768);
			wbuf_printf(&s, "{\"version\":\"%s\",\"devices\":[", VERSION);
			for (i = 0; i < MAX_DEVS && !s.over; i++) {
				if (!devs[i].used) continue;
				if (!first) wbuf_printf(&s, ",");
				sb_dev(&s, &devs[i]);
				first = 0;
			}
			wbuf_printf(&s, "]}");
			if (!s.over && s.b) worker_reply_ok(g_ctx, id_raw, s.b);
			else worker_reply_err(g_ctx, id_raw, "failed", "The device list is too large to send.");
			wbuf_free(&s);
		} else {
			on_state_start(id_raw, params, pend);
		}
		return 0;
	}
	if (!strcmp(method, "discover.start")) { on_discover_start(id_raw); return 0; }
	if (!strcmp(method, "discover.status")) { reply_discover_snapshot(id_raw); return 0; }
	if (!strcmp(method, "discover.cancel")) {
		if (job.kind == J_DISCOVER) { disc_searching = 0; job_clear(); }
		reply_discover_snapshot(id_raw);
		return 0;
	}
	if (!strcmp(method, "pair.start")) { on_pair_start(id_raw, params, pend); return 0; }
	if (!strcmp(method, "pair.status")) { reply_pair(id_raw); return 0; }
	if (!strcmp(method, "pair.cancel")) {
		if (job.kind == J_PAIR) job_clear();
		pair_state_en = P_IDLE;
		pair_error_s[0] = 0;
		reply_pair(id_raw);
		return 0;
	}
	if (!strcmp(method, "pair.submit")) { reply_pair(id_raw); return 0; }
	if (!strcmp(method, "settings.get")) { on_settings_get(id_raw, params, pend); return 0; }
	if (!strcmp(method, "settings.validate")) { on_settings_validate(id_raw, params, pend); return 0; }
	if (!strcmp(method, "settings.apply")) { on_settings_apply_start(id_raw, params, pend); return 0; }
	if (!strcmp(method, "unpair")) { on_unpair_start(id_raw, params, pend); return 0; }
	if (!strcmp(method, "action")) { on_action_start(id_raw, params, pend); return 0; }
	return -1;
}
static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	g_ctx = ctx;
	if (worker_minor(ctx) >= 1) {
		if (worker_vault_get(ctx, DEVICES_KEY, on_vault_loaded, NULL) < 0)
			worker_set_ready(ctx, 1);
	} else {
		worker_set_ready(ctx, 1);
	}
	return 0;
}
static int on_cmd(struct worker_ctx *ctx, const char *req_id, const struct worker_cmd *cmd) {
	g_ctx = ctx;
	if (!strcmp(cmd->phase, "release")) {
		if (held.devid[0] && !strcmp(held.devid, cmd->device_id)) held_clear();
		worker_reply_ok(ctx, req_id, "{\"outcome\":\"sent\"}");
		return 0;
	}
	if (job.kind != J_NONE) {
		if (!pending_queue_push(1, req_id, "send", cmd, cmd->params_json, cmd->params_len))
			worker_reply_err(ctx, req_id, "busy", "The worker is still working on the last request.");
		return 0;
	}
	on_send_start(req_id, cmd->device_id, cmd->command_id, cmd->phase,
		      cmd->params_json, cmd->params_json + cmd->params_len);
	return 0;
}
static int on_rpc(struct worker_ctx *ctx, const char *req_id, const char *method,
                  const char *params_json, size_t params_len) {
	g_ctx = ctx;
	/* Answered immediately, even while a job runs. */
	if (!strcmp(method, "pair.status") || !strcmp(method, "discover.status") ||
	    !strcmp(method, "discover.cancel") || !strcmp(method, "settings.get") ||
	    !strcmp(method, "settings.validate")) {
		return dispatch_rpc(req_id, method, params_json, params_len);
	}
	if (job.kind != J_NONE) {
		if (!pending_queue_push(0, req_id, method, NULL, params_json, params_len))
			worker_reply_err(ctx, req_id, "busy", "The worker is still working on the last request.");
		return 0;
	}
	return dispatch_rpc(req_id, method, params_json, params_len);
}
static void held_tick(int64_t now) {
	struct dev *d;
	if (now > held.until) { held_clear(); return; }
	if (now < held.next_at) return;
	d = dev_by_id(held.devid);
	if (!d) { held_clear(); return; }
	job.kind = J_SEND;
	job.dev = d;
	job.id_raw[0] = 0;
	snprintf(job.devid, sizeof job.devid, "%s", d->id);
	snprintf(job.norm, sizeof job.norm, "%s", held.norm);
	snprintf(job.raw, sizeof job.raw, "%s", held.norm);
	job.wol_tried = 0;
	held.next_at = now + 220;
	if (!strcmp(d->typeid, "heos")) heos_send_start_cmd();
	else {
		char cmd[32] = "";
		if (avr_telnet_string(held.norm, cmd, sizeof cmd)) {
			snprintf(job.telnet_cmd, sizeof job.telnet_cmd, "%s", cmd);
			avr_start_conn(cmd, 0);
		} else {
			held_clear();
			job_clear();
		}
	}
}
static void dispatch_pending(void) {
	struct pending_req pr = pending_reqs[0];
	if (pending_n > 1)
		memmove(pending_reqs, pending_reqs + 1, sizeof(struct pending_req) * (size_t)(pending_n - 1));
	pending_n--;
	if (pr.is_cmd) {
		on_send_start(pr.req_id, pr.dev_id, pr.cmd_id, pr.phase,
			      pr.params, pr.params + pr.params_len);
	} else {
		if (dispatch_rpc(pr.req_id, pr.method, pr.params, pr.params_len) < 0)
			worker_reply_err(g_ctx, pr.req_id, "unsupported", "Unknown method.");
	}
	free(pr.params);
}
static void on_tick(struct worker_ctx *ctx, uint64_t now_ms) {
	int64_t now = (int64_t)now_ms;
	g_ctx = ctx;
	conn_tick(now);
	worker_http_tick(&g_http, now);
	worker_ssdp_tick(&g_ssdp, now);
	if ((conn.state == CONN_DONE || conn.state == CONN_FAILED) &&
	    (job.stage == ST_AVR || job.stage == ST_HEOS)) {
		if (conn.fd >= 0) worker_unwatch_fd(ctx, conn.fd);
		job_step();
	}
	if (job.kind == J_NONE && held.devid[0]) held_tick(now);
	if (job.kind == J_NONE && pending_n > 0) dispatch_pending();
}
static void on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	job_clear();
	pending_clear_all();
}

static const struct worker_ops DENON_OPS = {
	.plugin_id = "com.melodious.denon",
	.on_hello = on_hello,
	.on_cmd = on_cmd,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.on_shutdown = on_shutdown,
	.poll_ms = 25,
};

int main(int argc, char **argv) {
	int ai;
	for (ai = 1; ai < argc; ai++) {
		int v = (ai + 1 < argc) ? atoi(argv[ai + 1]) : 0;
		if (!strcmp(argv[ai], "--telnet-port") && v > 0 && v < 65536) { opt_telnet_port = v; ai++; }
		else if (!strcmp(argv[ai], "--http-port") && v > 0 && v < 65536) { opt_http_port = v; ai++; }
		else if (!strcmp(argv[ai], "--heos-port") && v > 0 && v < 65536) { opt_heos_port = v; ai++; }
	}
	conn.fd = -1;
	g_http.fd = -1;
	g_ssdp.fd = -1;
	return worker_run(argc, argv, &DENON_OPS, NULL);
}
