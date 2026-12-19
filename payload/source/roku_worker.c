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
 * Built on the shared plugin-worker SDK (docs/PLUGINS.md): one hub job at
 * a time, each job a small state machine over one non-blocking HTTP
 * transaction or one brokered call (vault / Wake-on-LAN / ARP), so health
 * and discovery always answer.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "plugins/sdk/worker_http.h"
#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_ssdp.h"
#include "plugins/sdk/worker_util.h"

#define VERSION "1.0.0"
#define MAX_ROKUS 8
#define APPS_MAX 128
#define ROKU_PORT 8060
#define HTTP_RESP_MAX (24 * 1024)
#define DEVICES_KEY "devices.v1"
#define HTTP_TIMEOUT_MS 2000
#define POWERON_TIMEOUT_MS 1200
#define DISCOVER_MS 2500
#define QUEUE_MAX 16
#define MAX_FOUND 16

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "roku: %s\n", buf);
	fflush(stderr);
}

static void p_dev_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (wjson_param_str(params, pend, "deviceId", id, cap) < 0 || !id[0])
		wjson_param_str(params, pend, "id", id, cap);
}

/* configuration.values.<key> (generic plugin path), then plain params. */
static int cfg_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *cve = NULL, *cfg = wjson_find(params, pend, "configuration", &cve);
	if (cfg) {
		const char *vve = NULL, *vals = wjson_find(cfg, cve, "values", &vve);
		if (vals && wjson_str(vals, vve, key, out, cap) == 0) return 0;
		if (wjson_str(cfg, cve, key, out, cap) == 0) return 0;
	}
	return wjson_param_str(params, pend, key, out, cap);
}

static void sanitize_text(char *s, size_t cap) {
	w_sanitize_name(s);
	size_t n = strlen(s), o = 0;
	int last_space = 1;
	for (size_t i = 0; i < n && o + 1 < cap; i++) {
		if (s[i] == ' ' && last_space) continue;
		s[o++] = s[i];
		last_space = (s[i] == ' ');
	}
	while (o && s[o - 1] == ' ') o--;
	s[o] = 0;
}

/* ---- device records ---- */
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
static int vault_loaded;
static int broker_busy;
static int also_apps_pending;
static int load_apps_idx = -1;
static struct worker_http http_cli;

static struct roku *roku_by_id(const char *id) {
	if (!id || !id[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++)
		if (roks[i].used && !strcmp(roks[i].id, id)) return &roks[i];
	return NULL;
}

static struct roku *roku_by_host(const char *host) {
	if (!host || !host[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++)
		if (roks[i].used && !strcmp(roks[i].host, host)) return &roks[i];
	return NULL;
}

static struct roku *roku_by_serial(const char *serial) {
	if (!serial || !serial[0]) return NULL;
	for (int i = 0; i < MAX_ROKUS; i++)
		if (roks[i].used && !strcmp(roks[i].serial, serial)) return &roks[i];
	return NULL;
}

static int roku_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_ROKUS; i++) n += roks[i].used ? 1 : 0;
	return n;
}

static void make_roku_id(struct worker_ctx *ctx, const char *serial, char out[24]) {
	uint32_t h;
	if (serial && serial[0]) h = w_fnv1a(serial);
	else w_prng_bytes(worker_prng(ctx), (unsigned char *)&h, sizeof h);
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "roku%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct roku *t = roku_by_id(out);
		if (!t) return;
		if (serial && serial[0] && !strcmp(t->serial, serial)) return;
		if (tries > 60) {
			w_prng_bytes(worker_prng(ctx), (unsigned char *)&h, sizeof h);
			snprintf(out, 24, "roku%08x", (unsigned)h);
			return;
		}
	}
}

static void format_app_cmd(const char *title, char out[64], const struct app *existing_apps, int existing) {
	char clean[48];
	size_t o = 0;
	int last_space = 1;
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
		for (int i = 0; i < existing; i++)
			if (!strcasecmp(existing_apps[i].cmd, out)) { dup = 1; break; }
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

static void wbuf_roku(struct wbuf *s, const struct roku *r, int apps_limit) {
	int f = 1;
	wbuf_obj_begin(s);
	wbuf_kv_str(s, &f, "id", r->id);
	wbuf_kv_str(s, &f, "name", r->name);
	wbuf_kv_str(s, &f, "host", r->host);
	wbuf_kv_str(s, &f, "mac", r->mac);
	wbuf_kv_str(s, &f, "serial", r->serial);
	wbuf_kv_bool(s, &f, "paired", 1);
	wbuf_kv_bool(s, &f, "connected", r->reachable);
	wbuf_kv_bool(s, &f, "reachable", r->reachable);
	wbuf_kv_bool(s, &f, "isTv", r->is_tv > 0);
	wbuf_kv_str(s, &f, "power", r->power);
	wbuf_kv_str(s, &f, "app", r->app_name);
	wbuf_kv_str(s, &f, "appId", r->app_id);
	wbuf_kv_int(s, &f, "appCount", r->napps);
	wbuf_kv_ulong(s, &f, "keysSent", r->keys_sent);
	wbuf_kv_str(s, &f, "vendor", r->vendor);
	wbuf_kv_str(s, &f, "model", r->model);
	wbuf_kv_str(s, &f, "error", r->last_err);
	wbuf_printf(s, ",\"apps\":");
	wbuf_arr_begin(s);
	for (int i = 0; i < r->napps && i < apps_limit; i++) {
		int af = 1;
		if (i) wbuf_printf(s, ",");
		wbuf_obj_begin(s);
		wbuf_kv_str(s, &af, "id", r->apps[i].id);
		wbuf_kv_str(s, &af, "title", r->apps[i].title);
		wbuf_kv_str(s, &af, "command", r->apps[i].cmd);
		wbuf_obj_end(s);
	}
	wbuf_arr_end(s);
	wbuf_obj_end(s);
}

static void reply_buf(struct worker_ctx *ctx, const char *req_id, struct wbuf *s) {
	if (s->over || !s->b) {
		worker_reply_err(ctx, req_id, "failed", "The list is too large to send.");
		return;
	}
	worker_reply_ok(ctx, req_id, s->b);
}

static void emit_state_changed(struct worker_ctx *ctx, const struct roku *r) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	int f = 1;
	wbuf_obj_begin(&s);
	wbuf_kv_str(&s, &f, "deviceId", r->id);
	wbuf_kv_bool(&s, &f, "reachable", r->reachable);
	wbuf_kv_str(&s, &f, "power", r->power);
	wbuf_kv_str(&s, &f, "app", r->app_name);
	wbuf_kv_int(&s, &f, "appCount", r->napps);
	wbuf_kv_ulong(&s, &f, "keysSent", r->keys_sent);
	wbuf_kv_str(&s, &f, "error", r->last_err);
	wbuf_obj_end(&s);
	if (!s.over) worker_emit_state_changed_now(ctx, s.b);
	wbuf_free(&s);
}

/* Serialize the device table (no apps) as TSV lines. */
static char *devices_serialize(size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	for (int i = 0; i < MAX_ROKUS; i++) {
		if (!roks[i].used) continue;
		wbuf_printf(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", roks[i].id, roks[i].host, roks[i].mac,
		            roks[i].name, roks[i].serial, roks[i].vendor, roks[i].model);
	}
	if (s.over) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

/* Serialize one device's apps as TSV lines. */
static char *apps_serialize(const struct roku *r, size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 16384);
	for (int i = 0; i < r->napps; i++)
		wbuf_printf(&s, "%s\t%s\n", r->apps[i].id, r->apps[i].title);
	if (s.over) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

/* ---- XML parsing ---- */
static void parse_device_info(struct roku *r, const char *xml) {
	char v[128];
	if (wxml_field(xml, "serial-number", v, sizeof v) == 0 && v[0])
		snprintf(r->serial, sizeof r->serial, "%s", v);
	if (wxml_field(xml, "vendor-name", v, sizeof v) == 0)
		snprintf(r->vendor, sizeof r->vendor, "%s", v);
	if (wxml_field(xml, "model-name", v, sizeof v) == 0)
		snprintf(r->model, sizeof r->model, "%s", v);
	char pm[32] = "";
	if (wxml_field(xml, "power-mode", v, sizeof v) == 0) snprintf(pm, sizeof pm, "%s", v);
	if (!strcasecmp(pm, "PowerOn")) snprintf(r->power, sizeof r->power, "on");
	else if (!strcasecmp(pm, "Standby")) snprintf(r->power, sizeof r->power, "standby");
	else if (pm[0]) snprintf(r->power, sizeof r->power, "off");
	r->reachable = 1;
	/* TV or player: Roku TVs report device-type tv on newer OS; other
	 * brands (TCL, Hisense...) make Roku TVs under their own vendor name. */
	char dt[32] = "";
	if (wxml_field(xml, "device-type", dt, sizeof dt) == 0 && dt[0])
		r->is_tv = !strcasecmp(dt, "tv") ? 1 : 0;
	else if (r->vendor[0] && strcasecmp(r->vendor, "Roku"))
		r->is_tv = 1;
	else if (strstr(r->model, " TV") || strstr(r->model, "TV "))
		r->is_tv = 1;
	if (!r->mac[0]) {
		if (wxml_field(xml, "wifi-mac", v, sizeof v) == 0 && v[0]) {
			char norm[18];
			if (w_normalize_mac(v, norm) == 0 && norm[0])
				snprintf(r->mac, sizeof r->mac, "%s", norm);
		}
	}
	char user_name[80] = "";
	if (wxml_field(xml, "user-device-name", user_name, sizeof user_name) == 0 && user_name[0]) {
		sanitize_text(user_name, sizeof user_name);
		if (!r->name[0] || !strcmp(r->name, "Roku")) snprintf(r->name, sizeof r->name, "%s", user_name);
	}
}

static int parse_apps(struct roku *r, const char *xml) {
	int n = 0;
	const char *p = xml, *xml_end = xml + strlen(xml);
	struct app fresh[APPS_MAX];
	memset(fresh, 0, sizeof fresh);
	while (n < APPS_MAX) {
		const char *a = wxml_find_open(p, xml_end, "app");
		if (!a) break;
		const char *gt = strchr(a, '>');
		if (!gt) break;
		char idbuf[32] = "";
		wxml_attr(a, gt, "id", idbuf, sizeof idbuf);
		const char *end = strstr(gt, "</app>");
		if (!end) break;
		char title[80];
		size_t tl = (size_t)(end - (gt + 1));
		if (tl >= sizeof title) tl = sizeof title - 1;
		memcpy(title, gt + 1, tl);
		title[tl] = 0;
		wxml_unescape(title);
		sanitize_text(title, sizeof title);
		p = end + 6;
		if (!idbuf[0] || !title[0]) continue;
		if (idbuf[0] == '0' && !idbuf[1]) continue;	/* placeholder rows */
		int dup = 0;
		for (int i = 0; i < n; i++)
			if (!strcmp(fresh[i].id, idbuf)) { dup = 1; break; }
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
	const char *a = wxml_find_open(xml, xml + strlen(xml), "app");
	if (!a) return;
	const char *gt = strchr(a, '>');
	if (!gt) return;
	char idbuf[32] = "";
	wxml_attr(a, gt, "id", idbuf, sizeof idbuf);
	const char *end = strstr(gt, "</app>");
	if (!end) return;
	char title[80];
	size_t tl = (size_t)(end - (gt + 1));
	if (tl >= sizeof title) tl = sizeof title - 1;
	memcpy(title, gt + 1, tl);
	title[tl] = 0;
	wxml_unescape(title);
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
	for (int i = 0; i < r->nheld; i++) {
		if (!strcmp(r->held[i], norm)) {
			memmove(&r->held[i], &r->held[i + 1], sizeof r->held[0] * (size_t)(r->nheld - i - 1));
			r->nheld--;
			i--;
		}
	}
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
static struct roku pair_probe;

/* ---- SSDP discovery ---- */
static const char *const SSDP_TARGETS[] = { "roku:ecp" };
static struct {
	struct worker_ssdp ssdp;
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
	} else {
		snprintf(f->name, sizeof f->name, "Roku at %s", host);
	}
	disc.nfound++;
}

static void ssdp_reply_cb(void *owner, const struct worker_ssdp_reply *rep) {
	(void)owner;
	char serial[40] = "";
	const char *p = strstr(rep->usn, "roku:ecp:");
	if (p) snprintf(serial, sizeof serial, "%s", p + strlen("roku:ecp:"));
	found_add(rep->location_ip, serial);
}

static void reply_discover(struct worker_ctx *ctx, const char *req_id) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	int f = 1;
	wbuf_obj_begin(&s);
	wbuf_kv_bool(&s, &f, "searching", worker_ssdp_active(&disc.ssdp));
	wbuf_printf(&s, ",\"found\":");
	wbuf_arr_begin(&s);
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
		int rf = 1;
		if (i) wbuf_printf(&s, ",");
		wbuf_obj_begin(&s);
		wbuf_kv_str(&s, &rf, "name", disc.found[i].name);
		wbuf_kv_str(&s, &rf, "host", disc.found[i].host);
		wbuf_kv_str(&s, &rf, "serial", disc.found[i].serial);
		wbuf_kv_str(&s, &rf, "paired", paired);
		wbuf_obj_end(&s);
	}
	wbuf_arr_end(&s);
	wbuf_obj_end(&s);
	reply_buf(ctx, req_id, &s);
	wbuf_free(&s);
}

/* ---- jobs: one hub request at a time ---- */
enum { J_NONE, J_SEND, J_STATE_ONE, J_PAIR, J_REFRESH, J_SETTINGS_APPLY, J_UNPAIR };
enum { ST_START, ST_HTTP1, ST_HTTP2, ST_BROKER1, ST_BROKER2, ST_BROKER3 };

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
	char scratch_host[16];
	char norm[32];
};

struct queued_req {
	char method[24];
	char id_raw[24];
	char dev[24];
	char cmd[160];
	char phase[16];
	char *params;
	size_t params_len;
};

static struct job job;
static struct queued_req queue[QUEUE_MAX];
static int queue_n;
static int starting_job;

static void job_clear(void) {
	memset(&job, 0, sizeof job);
	job.kind = J_NONE;
	job.stage = ST_START;
}

static void job_reply_error(struct worker_ctx *ctx, const char *code, const char *msg) {
	worker_reply_err(ctx, job.id_raw, code, msg);
}

static void job_reply_result(struct worker_ctx *ctx, const char *obj) {
	worker_reply_ok(ctx, job.id_raw, obj);
}

static void queue_clear(void) {
	for (int i = 0; i < queue_n; i++) free(queue[i].params);
	memset(queue, 0, sizeof queue);
	queue_n = 0;
}

static int enqueue_req(const char *method, const char *req_id,
                       const char *dev, const char *cmd, const char *phase,
                       const char *params, size_t params_len) {
	if (queue_n >= QUEUE_MAX) return 0;
	char *copy = malloc(params_len + 1);
	if (!copy) return 0;
	if (params_len) memcpy(copy, params, params_len);
	copy[params_len] = 0;
	struct queued_req *q = &queue[queue_n++];
	memset(q, 0, sizeof *q);
	snprintf(q->method, sizeof q->method, "%s", method);
	snprintf(q->id_raw, sizeof q->id_raw, "%s", req_id);
	if (dev) snprintf(q->dev, sizeof q->dev, "%s", dev);
	if (cmd) snprintf(q->cmd, sizeof q->cmd, "%s", cmd);
	if (phase) snprintf(q->phase, sizeof q->phase, "%s", phase);
	q->params = copy;
	q->params_len = params_len;
	return 1;
}

static void job_step(struct worker_ctx *ctx, const struct worker_http_resp *resp);
static void job_http_cb(void *owner, const struct worker_http_resp *resp);
static void job_broker_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user);
static void maybe_start_job(struct worker_ctx *ctx);

static void roku_http_req(struct worker_ctx *ctx, const char *method,
                          const char *host, const char *path, int timeout_ms) {
	static const struct worker_http_header hdrs[] = {
		{ "User-Agent", "Melodious/" VERSION },
		{ "Accept", "*/*" },
	};
	struct worker_http_req req;
	memset(&req, 0, sizeof req);
	req.method = method;
	req.addr = host;
	req.port = ROKU_PORT;
	req.host_hdr = "roku";
	req.path = path;
	req.headers = hdrs;
	req.nheaders = sizeof hdrs / sizeof hdrs[0];
	req.send_content_length = 1;
	req.timeout_ms = timeout_ms;
	req.max_resp = HTTP_RESP_MAX;
	if (worker_http_start(&http_cli, ctx, &req, job_http_cb, ctx) < 0) {
		struct worker_http_resp fail;
		memset(&fail, 0, sizeof fail);
		fail.err = WORKER_HTTP_ERR_CONNECT;
		fail.raw = "";
		fail.headers = "";
		fail.body = "";
		fail.content_length = -1;
		job_http_cb(ctx, &fail);
	}
}

/* Queue vault.set for devices.v1 then (optionally) one device's apps. */
static void save_chain_start(struct worker_ctx *ctx, int also_apps_for_dev) {
	also_apps_pending = also_apps_for_dev;
	if (worker_minor(ctx) < 1) {
		job_step(ctx, NULL);
		return;
	}
	size_t len = 0;
	char *data = devices_serialize(&len);
	if (!data) {
		job_step(ctx, NULL);
		return;
	}
	unsigned seq = worker_vault_set(ctx, DEVICES_KEY, data, len, job_broker_cb, NULL);
	free(data);
	if (!seq) {
		job_step(ctx, NULL);
		return;
	}
	broker_busy = 1;
}

/* Called from ST_BROKER1 when the devices save completes: queues the apps
 * save (returns 0, stage becomes ST_BROKER2) or reports done (returns 1). */
static int save_advance(struct worker_ctx *ctx) {
	if (also_apps_pending) {
		also_apps_pending = 0;
		struct roku *r = roku_by_id(job.dev);
		if (r && worker_minor(ctx) >= 1) {
			char key[40];
			apps_key(r, key, sizeof key);
			size_t len = 0;
			char *data = apps_serialize(r, &len);
			if (data) {
				unsigned seq = worker_vault_set(ctx, key, data, len, job_broker_cb, NULL);
				free(data);
				if (seq) {
					broker_busy = 1;
					job.stage = ST_BROKER2;
					return 0;
				}
			}
		}
	}
	return 1;
}

/* ---- per-kind job steps ---- */
static void send_step(struct worker_ctx *ctx) {
	struct roku *r = roku_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && w_valid_ipv4(job.cfg_host)) {
			/* Generic-path device this worker has never paired: adopt
			 * the configuration the hub sent with the command. */
			if (roku_count() >= MAX_ROKUS) {
				job_reply_error(ctx, "failed", "This hub already has 8 Rokus.");
				job_clear();
				return;
			}
			for (int i = 0; i < MAX_ROKUS; i++)
				if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			snprintf(r->id, sizeof r->id, "%s", job.dev);
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.cfg_mac);
			if (job.cfg_name[0]) {
				snprintf(r->name, sizeof r->name, "%s", job.cfg_name);
				sanitize_text(r->name, sizeof r->name);
			}
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Roku");
			job.stage = ST_BROKER1;
			save_chain_start(ctx, 0);
			return;
		}
		if (!r) { job_reply_error(ctx, "invalid", "No such Roku device."); job_clear(); return; }
		job.stage = ST_HTTP1;
	} else if (job.stage == ST_BROKER1) {
		/* adoption save finished (best effort); continue to the HTTP */
		job.stage = ST_HTTP1;
	} else if (job.stage != ST_HTTP1) {
		job_clear();
		return;
	}

	if (job.norm[0]) { job_clear(); return; }
	char base[160];
	snprintf(base, sizeof base, "%s", job.cmd);
	char *colon = strchr(base, ':');
	int dir = 0;	/* 0 fire (keypress), 1 press/hold (keydown), 2 release (keyup) */
	if (colon && strncmp(base, "app:", 4)) {
		*colon = 0;
		dir = !strcasecmp(colon + 1, "start") ? 1 : !strcasecmp(colon + 1, "end") ? 2 : 0;
	} else if (!strcmp(job.phase, "press") || !strcmp(job.phase, "hold")) {
		dir = 1;
	} else if (!strcmp(job.phase, "release")) {
		dir = 2;
	}
	char norm[32];
	normalize_cmd(base, norm, sizeof norm);
	snprintf(job.norm, sizeof job.norm, "%s", norm);
	if (!strncmp(job.cmd, "app:", 4)) {
		const char *aid = job.cmd + 4;
		int ok = aid[0] != 0;
		for (const char *q = aid; *q; q++)
			if (!isalnum((unsigned char)*q) && *q != '_' && *q != '-') ok = 0;
		if (!ok || strlen(aid) > 31) {
			job_reply_error(ctx, "invalid", "Unknown Roku command.");
			job_clear();
			return;
		}
		char path[128];
		snprintf(path, sizeof path, "/launch/%s", aid);
		job.stage = ST_HTTP2;
		roku_http_req(ctx, "POST", r->host, path, HTTP_TIMEOUT_MS);
	} else {
		const struct ecp_key *ek = key_lookup(norm);
		if (!ek) { job_reply_error(ctx, "invalid", "Unknown Roku command."); job_clear(); return; }
		if (dir == 1 && held_has(r, norm) && !strcmp(job.phase, "hold")) {
			job_reply_result(ctx, "{\"outcome\":\"sent\"}");
			job_clear();
			return;
		}
		if (dir == 2 && !held_has(r, norm)) {
			job_reply_result(ctx, "{\"outcome\":\"sent\"}");
			job_clear();
			return;
		}
		const char *verb = dir == 1 ? "keydown" : dir == 2 ? "keyup" : "keypress";
		char path[128];
		snprintf(path, sizeof path, "/%s/%s", verb, ek->key);
		int is_on = !strcmp(norm, "poweron");
		if (dir == 1) held_add(r, norm);
		if (dir == 2) held_del(r, norm);
		job.stage = ST_HTTP2;
		roku_http_req(ctx, "POST", r->host, path, is_on && dir == 0 ? POWERON_TIMEOUT_MS : HTTP_TIMEOUT_MS);
	}
}

static void send_http_done(struct worker_ctx *ctx, const struct worker_http_resp *resp) {
	struct roku *r = roku_by_id(job.dev);
	const struct ecp_key *ek = key_lookup(job.norm);
	int is_launch = !strncmp(job.cmd, "app:", 4);
	int status = resp ? resp->status : 0;
	if (!r) { job_clear(); return; }
	if (status >= 200 && status < 300) {
		r->reachable = 1;
		r->keys_sent++;
		r->last_err[0] = 0;
		if (ek && !strcmp(job.norm, "poweron")) snprintf(r->power, sizeof r->power, "on");
		if (ek && !strcmp(job.norm, "poweroff")) snprintf(r->power, sizeof r->power, "off");
		if (is_launch) {
			const char *aid = job.cmd + 4;
			snprintf(r->app_id, sizeof r->app_id, "%s", aid);
			r->app_name[0] = 0;
			for (int i = 0; i < r->napps; i++)
				if (!strcmp(r->apps[i].id, aid)) {
					snprintf(r->app_name, sizeof r->app_name, "%s", r->apps[i].title);
					break;
				}
		}
		job_reply_result(ctx, "{\"outcome\":\"sent\"}");
		emit_state_changed(ctx, r);
		job_clear();
		return;
	}
	if (status == 401 || status == 403) {
		set_err(r, MSG_BLOCKED);
		job_reply_error(ctx, "unavailable", MSG_BLOCKED);
		job_clear();
		return;
	}
	if (ek && !strcmp(job.norm, "poweron") && status == 0 && r->mac[0] && worker_minor(ctx) >= 1) {
		/* Wake-on-LAN detour: queue the magic packet via the broker. */
		job.stage = ST_BROKER2;
		if (worker_wol(ctx, r->mac, r->host, job_broker_cb, NULL) == 0) {
			broker_busy = 1;
			return;
		}
	}
	r->reachable = 0;
	if (ek && !strcmp(job.norm, "poweron")) set_err(r, MSG_WAKE);
	else set_err(r, MSG_UNREACHABLE);
	if (is_launch && status == 404) set_err(r, "That app is no longer installed on the Roku.");
	job_reply_error(ctx, "unavailable", r->last_err);
	job_clear();
}

static void wol_done(struct worker_ctx *ctx) {
	struct roku *r = roku_by_id(job.dev);
	if (r) {
		r->keys_sent++;
		snprintf(r->power, sizeof r->power, "on");
		r->last_err[0] = 0;
	}
	job_reply_result(ctx, "{\"outcome\":\"sent\"}");
	if (r) emit_state_changed(ctx, r);
	job_clear();
}

static void state_one_step(struct worker_ctx *ctx, const struct worker_http_resp *resp) {
	struct roku *r = roku_by_id(job.dev);
	const char *body = (resp && resp->body) ? resp->body : "";
	int status = resp ? resp->status : 0;
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Roku device."); job_clear(); return; }
		job.stage = ST_HTTP1;
		roku_http_req(ctx, "GET", r->host, "/query/device-info", HTTP_TIMEOUT_MS);
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (status >= 200 && status < 300 && strstr(body, "<device-info")) {
			parse_device_info(r, body);
			job.stage = ST_HTTP2;
			roku_http_req(ctx, "GET", r->host, "/query/active-app", 1200);
			return;
		}
		r->reachable = 0;
		set_err(r, MSG_UNREACHABLE);
		struct wbuf s;
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_roku(&s, r, 0);
		reply_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
		job_clear();
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (status >= 200 && status < 300) parse_active_app(r, body);
		struct wbuf s;
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_roku(&s, r, APPS_MAX);
		if (s.over) { wbuf_reset(&s); wbuf_roku(&s, r, 0); }
		reply_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
		job_clear();
		return;
	}
	job_clear();
}

static void pair_finish(void) {
	struct roku *rr = roku_by_id(job.dev);
	pair_st.cancelled = 0;
	if (rr) {
		pair_st.state = P_PAIRED;
		snprintf(pair_st.tv_id, sizeof pair_st.tv_id, "%s", rr->id);
		snprintf(pair_st.name, sizeof pair_st.name, "%s", rr->name);
		pair_st.error[0] = 0;
		logmsg("paired %s (%s) at %s, %d app(s)", rr->id, rr->name, rr->host, rr->napps);
	} else {
		pair_st.state = P_IDLE;
	}
	job_clear();
}

static void pair_step(struct worker_ctx *ctx, const struct worker_http_resp *resp) {
	const char *body = (resp && resp->body) ? resp->body : "";
	int status = resp ? resp->status : 0;
	if (job.stage == ST_START) {
		job.stage = ST_HTTP1;
		roku_http_req(ctx, "GET", job.scratch_host, "/query/device-info", HTTP_TIMEOUT_MS);
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (!(status >= 200 && status < 300) || !strstr(body, "<device-info")) {
			pair_st.state = P_FAILED;
			if (status == 0)
				snprintf(pair_st.error, sizeof pair_st.error,
				         "The Roku at %s isn't answering. Check it is on, on the same network as the hub, and the address is right.",
				         job.scratch_host);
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
		parse_device_info(&pair_probe, body);
		job.stage = ST_HTTP2;
		roku_http_req(ctx, "GET", pair_probe.host, "/query/apps", HTTP_TIMEOUT_MS);
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		struct roku *r = roku_by_serial(pair_probe.serial);
		if (!r) r = roku_by_host(pair_probe.host);
		if (!r) {
			if (roku_count() >= MAX_ROKUS) {
				pair_st.state = P_FAILED;
				snprintf(pair_st.error, sizeof pair_st.error, "This hub already has 8 Rokus.");
				job_clear();
				return;
			}
			for (int i = 0; i < MAX_ROKUS; i++)
				if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			make_roku_id(ctx, pair_probe.serial, r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", pair_probe.host);
		if (pair_probe.serial[0]) snprintf(r->serial, sizeof r->serial, "%s", pair_probe.serial);
		if (pair_probe.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", pair_probe.mac);
		if (pair_probe.vendor[0]) snprintf(r->vendor, sizeof r->vendor, "%s", pair_probe.vendor);
		if (pair_probe.model[0]) snprintf(r->model, sizeof r->model, "%s", pair_probe.model);
		if (pair_probe.is_tv >= 0) r->is_tv = pair_probe.is_tv;
		snprintf(r->power, sizeof r->power, "%s", pair_probe.power);
		if (status >= 200 && status < 300) parse_apps(r, body);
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
		if (!r->mac[0] && worker_minor(ctx) >= 1) {
			job.stage = ST_BROKER3;
			if (worker_arp_lookup(ctx, r->host, job_broker_cb, NULL) == 0) {
				broker_busy = 1;
				return;
			}
		}
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 1);
		return;
	}
	if (job.stage == ST_BROKER3) {
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 1);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance(ctx)) return;
		pair_finish();
		return;
	}
	if (job.stage == ST_BROKER2) {
		pair_finish();
		return;
	}
	job_clear();
}

static void refresh_step(struct worker_ctx *ctx, const struct worker_http_resp *resp) {
	struct roku *r = roku_by_id(job.dev);
	const char *body = (resp && resp->body) ? resp->body : "";
	int status = resp ? resp->status : 0;
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Roku device."); job_clear(); return; }
		job.stage = ST_HTTP1;
		roku_http_req(ctx, "GET", r->host, "/query/device-info", HTTP_TIMEOUT_MS);
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (!(status >= 200 && status < 300) || !strstr(body, "<device-info")) {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
			job_reply_error(ctx, "unavailable", MSG_UNREACHABLE);
			job_clear();
			return;
		}
		parse_device_info(r, body);
		job.stage = ST_HTTP2;
		roku_http_req(ctx, "GET", r->host, "/query/apps", HTTP_TIMEOUT_MS);
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (status >= 200 && status < 300) parse_apps(r, body);
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 1);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance(ctx)) return;
	}
	if (job.stage == ST_BROKER2) {
		struct wbuf s;
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_printf(&s, "{\"roku\":");
		wbuf_roku(&s, r, APPS_MAX);
		if (s.over) { wbuf_reset(&s); wbuf_printf(&s, "{\"roku\":"); wbuf_roku(&s, r, 0); }
		wbuf_printf(&s, "}");
		reply_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
		job_clear();
		return;
	}
	job_clear();
}

static void settings_apply_step(struct worker_ctx *ctx) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 0);
		return;
	}
	if (job.stage == ST_BROKER1) {
		/* answer whether or not the save confirmed: the write is queued
		 * with the hub either way, and the next read shows the truth */
		job_reply_result(ctx, "{}");
		job_clear();
		return;
	}
	job_clear();
}

static void unpair_step(struct worker_ctx *ctx) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 0);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (worker_minor(ctx) >= 1) {
			char key[40];
			snprintf(key, sizeof key, "apps-%s", job.dev);
			job.stage = ST_BROKER2;
			if (worker_vault_delete(ctx, key, job_broker_cb, NULL)) {
				broker_busy = 1;
				return;
			}
		}
		job_reply_result(ctx, "{}");
		job_clear();
		return;
	}
	if (job.stage == ST_BROKER2) {
		job_reply_result(ctx, "{}");
		job_clear();
		return;
	}
	job_clear();
}

static void job_step(struct worker_ctx *ctx, const struct worker_http_resp *resp) {
	if (job.kind == J_NONE) return;
	switch (job.kind) {
		case J_SEND: send_step(ctx); break;
		case J_PAIR: pair_step(ctx, resp); break;
		case J_REFRESH: refresh_step(ctx, resp); break;
		case J_STATE_ONE: state_one_step(ctx, resp); break;
		case J_SETTINGS_APPLY: settings_apply_step(ctx); break;
		case J_UNPAIR: unpair_step(ctx); break;
		default: job_clear(); break;
	}
}

static void job_http_cb(void *owner, const struct worker_http_resp *resp) {
	struct worker_ctx *ctx = owner;
	if (job.kind == J_SEND && job.stage == ST_HTTP2) send_http_done(ctx, resp);
	else if (job.kind != J_NONE) job_step(ctx, resp);
	maybe_start_job(ctx);
}

static void job_broker_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user) {
	(void)key;
	(void)user;
	broker_busy = 0;
	if (job.kind == J_PAIR && job.stage == ST_BROKER3 && ok && data && len) {
		struct roku *rr = roku_by_id(job.dev);
		if (rr) {
			size_t n = len < sizeof rr->mac - 1 ? len : sizeof rr->mac - 1;
			memcpy(rr->mac, data, n);
			rr->mac[n] = 0;
		}
	}
	if (job.kind == J_SEND && job.stage == ST_BROKER2) wol_done(ctx);
	else if (job.kind != J_NONE) job_step(ctx, NULL);
	maybe_start_job(ctx);
}

/* ---- vault load ---- */
static void devices_parse(const char *text) {
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t len = nl ? (size_t)(nl - p) : strlen(p);
		char line[512];
		if (len >= sizeof line) len = sizeof line - 1;
		memcpy(line, p, len);
		line[len] = 0;
		char *fields[7];
		int nf = 0;
		fields[nf++] = line;
		for (char *q = line; *q && nf < 7; q++)
			if (*q == '\t') { *q = 0; fields[nf++] = q + 1; }
		if (nf >= 3 && roku_count() < MAX_ROKUS) {
			struct roku *r = NULL;
			for (int i = 0; i < MAX_ROKUS; i++)
				if (!roks[i].used) { r = &roks[i]; break; }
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
				if (!w_valid_ipv4(r->host)) r->used = 0;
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
		memcpy(line, p, len);
		line[len] = 0;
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

static void vault_apps_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user);

static void vault_load_apps_next(struct worker_ctx *ctx) {
	while (load_apps_idx + 1 < MAX_ROKUS && !roks[load_apps_idx + 1].used) load_apps_idx++;
	load_apps_idx++;
	while (load_apps_idx < MAX_ROKUS) {
		char key[40];
		apps_key(&roks[load_apps_idx], key, sizeof key);
		if (worker_vault_get(ctx, key, vault_apps_cb, NULL) == 0) return;
		while (load_apps_idx + 1 < MAX_ROKUS && !roks[load_apps_idx + 1].used) load_apps_idx++;
		load_apps_idx++;
	}
	load_apps_idx = -1;
	vault_loaded = 1;
	worker_set_ready(ctx, 1);
	maybe_start_job(ctx);
}

static void vault_apps_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user) {
	(void)key;
	(void)user;
	if (load_apps_idx >= 0 && load_apps_idx < MAX_ROKUS && roks[load_apps_idx].used && ok && data && len)
		apps_parse(&roks[load_apps_idx], (const char *)data);
	vault_load_apps_next(ctx);
}

static void vault_devices_cb(struct worker_ctx *ctx, int ok, const char *key,
                             const void *data, size_t len, void *user) {
	(void)key;
	(void)user;
	if (ok && data && len) devices_parse((const char *)data);
	load_apps_idx = -1;
	vault_load_apps_next(ctx);
}

/* ---- hub request handling ---- */
static void handle_state_all(struct worker_ctx *ctx, const char *req_id) {
	static const int limits[] = { APPS_MAX, 24, 8, 0 };
	struct wbuf s;
	wbuf_init(&s, WORKER_FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		wbuf_reset(&s);
		wbuf_printf(&s, "{\"version\":\"%s\",\"roks\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_ROKUS; i++) {
			if (!roks[i].used) continue;
			if (!first) wbuf_printf(&s, ",");
			wbuf_roku(&s, &roks[i], limits[pass]);
			first = 0;
		}
		wbuf_printf(&s, "]}");
		if (!s.over) break;
	}
	reply_buf(ctx, req_id, &s);
	wbuf_free(&s);
}

static void pair_json_reply(struct worker_ctx *ctx, const char *req_id) {
	static const char *const PSTATE[] = { "idle", "connecting", "paired", "failed" };
	struct wbuf s;
	wbuf_init(&s, 1024);
	int f = 1;
	wbuf_obj_begin(&s);
	wbuf_kv_str(&s, &f, "state", PSTATE[pair_st.state]);
	wbuf_kv_str(&s, &f, "tvId", pair_st.tv_id);
	wbuf_kv_str(&s, &f, "host", pair_st.host);
	wbuf_kv_str(&s, &f, "name", pair_st.name);
	wbuf_kv_bool(&s, &f, "paired", pair_st.tv_id[0] && roku_by_id(pair_st.tv_id));
	wbuf_kv_str(&s, &f, "error", pair_st.error);
	wbuf_obj_end(&s);
	reply_buf(ctx, req_id, &s);
	wbuf_free(&s);
}

/* settings validation shared by validate/apply: fills job fields from the
 * device named in existing when present (host/mac/name fall back to stored). */
static const char *read_job_values(struct job *j, const char *params, const char *pend,
                                   struct roku *existing) {
	j->host[0] = 0; j->mac[0] = 0; j->name[0] = 0;
	wjson_param_str(params, pend, "host", j->host, sizeof j->host);
	j->has_host_field = j->host[0] != 0;
	j->has_mac_field = wjson_param_find(params, pend, "mac", NULL) != NULL;
	if (j->has_mac_field) wjson_param_str(params, pend, "mac", j->mac, sizeof j->mac);
	wjson_param_str(params, pend, "name", j->name, sizeof j->name);
	if (existing) {
		if (!j->host[0]) snprintf(j->host, sizeof j->host, "%s", existing->host);
		if (!j->has_mac_field) snprintf(j->mac, sizeof j->mac, "%s", existing->mac);
		if (!j->name[0]) snprintf(j->name, sizeof j->name, "%s", existing->name);
	}
	if (!w_valid_ipv4(j->host)) return "Enter the Roku's IPv4 address, such as 192.168.1.40.";
	char norm[18];
	if (j->mac[0] && (w_normalize_mac(j->mac, norm) < 0 || !norm[0]))
		return "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
	if (j->mac[0]) snprintf(j->mac, sizeof j->mac, "%s", norm);
	return NULL;
}

static void start_queued_req(struct worker_ctx *ctx, const struct queued_req *q) {
	const char *params = q->params ? q->params : "{}";
	const char *pend = params + (q->params ? q->params_len : 2);

	job_clear();
	snprintf(job.id_raw, sizeof job.id_raw, "%s", q->id_raw);
	if (q->dev[0]) snprintf(job.dev, sizeof job.dev, "%s", q->dev);
	else p_dev_id(params, pend, job.dev, sizeof job.dev);

	if (!strcmp(q->method, "send")) {
		job.kind = J_SEND;
		snprintf(job.cmd, sizeof job.cmd, "%s", q->cmd);
		snprintf(job.phase, sizeof job.phase, "%s", q->phase[0] ? q->phase : "fire");
		cfg_str(params, pend, "host", job.cfg_host, sizeof job.cfg_host);
		cfg_str(params, pend, "mac", job.cfg_mac, sizeof job.cfg_mac);
		cfg_str(params, pend, "name", job.cfg_name, sizeof job.cfg_name);
		job_step(ctx, NULL);
	} else if (!strcmp(q->method, "state.get")) {
		job.kind = J_STATE_ONE;
		job_step(ctx, NULL);
	} else if (!strcmp(q->method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", mac[32] = "", name[80] = "";
		wjson_param_str(params, pend, "host", host, sizeof host);
		wjson_param_str(params, pend, "mac", mac, sizeof mac);
		wjson_param_str(params, pend, "name", name, sizeof name);
		if (!w_valid_ipv4(host)) {
			worker_reply_err(ctx, q->id_raw, "invalid",
			                 "Enter the Roku's IPv4 address, such as 192.168.1.40.");
			job_clear();
			return;
		}
		char norm[18] = "";
		if (mac[0] && (w_normalize_mac(mac, norm) < 0 || !norm[0])) {
			worker_reply_err(ctx, q->id_raw, "invalid",
			                 "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.");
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
		pair_json_reply(ctx, q->id_raw);	/* connecting; pair.status carries the outcome */
		job_step(ctx, NULL);
	} else if (!strcmp(q->method, "action")) {
		char action[24] = "";
		wjson_str(params, pend, "action", action, sizeof action);
		if (action[0] && strcmp(action, "refresh_choices")) {
			worker_reply_err(ctx, q->id_raw, "unsupported", "Unknown action.");
			job_clear();
			return;
		}
		job.kind = J_REFRESH;
		job_step(ctx, NULL);
	} else if (!strcmp(q->method, "settings.apply")) {
		struct roku *existing = roku_by_id(job.dev);
		int rev = 0;
		if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			worker_reply_err(ctx, q->id_raw, "conflict",
			                 "The Roku settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { worker_reply_err(ctx, q->id_raw, "invalid", bad); job_clear(); return; }
		struct roku *r = existing;
		if (!r) {
			if (roku_count() >= MAX_ROKUS) {
				worker_reply_err(ctx, q->id_raw, "conflict", "This hub already has 8 Rokus.");
				job_clear();
				return;
			}
			for (int i = 0; i < MAX_ROKUS; i++)
				if (!roks[i].used) { r = &roks[i]; break; }
			memset(r, 0, sizeof *r);
			r->used = 1;
			r->is_tv = -1;
			snprintf(r->power, sizeof r->power, "unknown");
			if (job.dev[0]) snprintf(r->id, sizeof r->id, "%s", job.dev);
			else make_roku_id(ctx, "", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.has_mac_field) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		else if (!r->mac[0] && job.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		if (job.name[0]) {
			snprintf(r->name, sizeof r->name, "%s", job.name);
			sanitize_text(r->name, sizeof r->name);
		}
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Roku");
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step(ctx, NULL);
	} else if (!strcmp(q->method, "unpair")) {
		job.kind = J_UNPAIR;
		struct roku *r = roku_by_id(job.dev);
		if (!r) {
			worker_reply_ok(ctx, q->id_raw, "{\"note\":\"no such Roku\"}");
			job_clear();
			return;
		}
		memset(r, 0, sizeof *r);
		cfg_revision++;
		job_step(ctx, NULL);
	} else {
		worker_reply_err(ctx, q->id_raw, "unsupported", "Unknown method.");
		job_clear();
	}
}

static void maybe_start_job(struct worker_ctx *ctx) {
	if (starting_job) return;
	starting_job = 1;
	while (vault_loaded && job.kind == J_NONE && queue_n > 0 &&
	       !worker_http_active(&http_cli) && !broker_busy) {
		struct queued_req q = queue[0];
		memmove(&queue[0], &queue[1], sizeof queue[0] * (size_t)(queue_n - 1));
		queue_n--;
		start_queued_req(ctx, &q);
		free(q.params);
	}
	starting_job = 0;
}

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json;
	(void)len;
	if (worker_minor(ctx) < 1 || worker_vault_get(ctx, DEVICES_KEY, vault_devices_cb, NULL) < 0) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
	}
	return 0;
}

static int on_cmd(struct worker_ctx *ctx, const char *req_id, const struct worker_cmd *cmd) {
	if (!enqueue_req("send", req_id, cmd->device_id, cmd->command_id,
	                 cmd->phase, cmd->params_json, cmd->params_len)) {
		worker_reply_err(ctx, req_id, "busy", "The Roku plugin is busy; try again in a moment.");
		return 0;
	}
	maybe_start_job(ctx);
	return 0;
}

static int on_rpc(struct worker_ctx *ctx, const char *req_id,
                  const char *method, const char *params_json, size_t params_len) {
	const char *pend = params_json + params_len;
	if (!strcmp(method, "discover.start")) {
		struct worker_ssdp_cfg cfg = {
			.targets = SSDP_TARGETS,
			.ntargets = 1,
			.mx = 2,
			.window_ms = DISCOVER_MS,
			.repeat_ms = 900,
			.match_st = 1,
			.require_location = 0,
		};
		worker_ssdp_start(&disc.ssdp, ctx, &cfg, ssdp_reply_cb, NULL, ctx);
		reply_discover(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "discover.status")) {
		reply_discover(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "discover.cancel")) {
		worker_ssdp_stop(&disc.ssdp);
		reply_discover(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "pair.status")) {
		pair_json_reply(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "pair.cancel")) {
		pair_st.state = P_IDLE;
		pair_st.cancelled = 1;
		pair_st.error[0] = 0;
		pair_json_reply(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "pair.submit")) {
		worker_reply_err(ctx, req_id, "unsupported",
		                 "A Roku has no pairing code to enter. Add it by its address.");
		return 0;
	}
	if (!strcmp(method, "state.get")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		if (!dev[0]) { handle_state_all(ctx, req_id); return 0; }
	} else if (!strcmp(method, "settings.get")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		struct roku *r = roku_by_id(dev);
		if (!r) { worker_reply_err(ctx, req_id, "invalid", "No such Roku device."); return 0; }
		struct wbuf s;
		wbuf_init(&s, 1024);
		int f = 1, vf = 1;
		wbuf_obj_begin(&s);
		wbuf_kv_str(&s, &f, "deviceId", r->id);
		wbuf_kv_ulong(&s, &f, "revision", cfg_revision);
		wbuf_printf(&s, ",\"values\":");
		wbuf_obj_begin(&s);
		wbuf_kv_str(&s, &vf, "host", r->host);
		wbuf_kv_str(&s, &vf, "mac", r->mac);
		wbuf_kv_str(&s, &vf, "name", r->name);
		wbuf_obj_end(&s);
		wbuf_obj_end(&s);
		reply_buf(ctx, req_id, &s);
		wbuf_free(&s);
		return 0;
	} else if (!strcmp(method, "settings.validate")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		struct job tmp;
		memset(&tmp, 0, sizeof tmp);
		const char *bad = read_job_values(&tmp, params_json, pend, roku_by_id(dev));
		if (bad) worker_reply_err(ctx, req_id, "invalid", bad);
		else worker_reply_ok(ctx, req_id, "{\"valid\":true}");
		return 0;
	} else if (strcmp(method, "pair.start") && strcmp(method, "action") &&
	           strcmp(method, "settings.apply") && strcmp(method, "unpair")) {
		return -1;
	}

	if (!enqueue_req(method, req_id, NULL, NULL, NULL, params_json, params_len)) {
		worker_reply_err(ctx, req_id, "busy", "The Roku plugin is busy; try again in a moment.");
		return 0;
	}
	maybe_start_job(ctx);
	return 0;
}

static void on_tick(struct worker_ctx *ctx, uint64_t now_ms) {
	worker_http_tick(&http_cli, (int64_t)now_ms);
	worker_ssdp_tick(&disc.ssdp, (int64_t)now_ms);
	maybe_start_job(ctx);
}

static void on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	worker_http_abort(&http_cli);
	worker_ssdp_stop(&disc.ssdp);
	queue_clear();
}

static const struct worker_ops ROKU_OPS = {
	.plugin_id = "com.melodious.roku",
	.on_hello = on_hello,
	.on_cmd = on_cmd,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.on_shutdown = on_shutdown,
	.poll_ms = 50,
};

int main(int argc, char **argv) {
	disc.ssdp.fd = -1;
	http_cli.fd = -1;
	job_clear();
	return worker_run(argc, argv, &ROKU_OPS, NULL);
}
