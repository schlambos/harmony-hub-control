/*
 * webos_worker — LG webOS TV SSAP over WebSocket (wss:3001 / ws:3000),
 * pointer-input socket, and Wake-on-LAN plugin worker
 * (docs/PLUGINS.md, docs/WEBOS_TV.md, com.melodious.webos).
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_util.h"
#include "plugins/sdk/worker_ws.h"

#define VERSION "1.0.0"
#define MAX_TVS 8
#define MAX_INPUTS 16
#define MAX_APPS 64
#define MAX_PENDING 8
#define MAX_SOUND_OUTPUTS 12
#define SOUND_OUTPUT_MAX 33 /* webOS sound output id, e.g. "external_arc", plus NUL */
#define TV_ID_PREFIX "webos"
#define TV_ID_MAX 24
#define CLIENT_KEY_MAX 128
#define DEFAULT_WS_PORT 3000
#define DEFAULT_WSS_PORT 3001
#define WS_PING_MS 20000
#define WS_QUIET_MS 50000
#define PAIR_CONNECT_TIMEOUT_MS 10000
#define PAIR_PROMPT_TIMEOUT_MS 60000
#define WOL_WAKE_WINDOW_MS 25000
#define WOL_REPEAT_MS 4000
#define WAITERS 4
#define SAVE_WAIT_MS 3500

static int opt_ws_port = DEFAULT_WS_PORT;
static int opt_wss_port = DEFAULT_WSS_PORT;
static int opt_verbose = 0;
static struct worker_ctx *g_ctx;

static void logmsg(const char *fmt, ...) {
	if (!opt_verbose) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("webos_worker: ", stderr);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define DBG(...) logmsg(__VA_ARGS__)

/* A webOS sound output id ("tv_speaker", "external_arc", ...): 1-32 of [a-z0-9_]. */
static int valid_sound_output(const char *s) {
	size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_");
	return n && n < SOUND_OUTPUT_MAX && !s[n];
}

static int valid_client_key(const char *k) {
	if (!k || !*k) return 0;
	size_t n = strlen(k);
	if (n < 4 || n >= CLIENT_KEY_MAX) return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)k[i] <= 0x20 || (unsigned char)k[i] >= 0x7f || k[i] == '"' || k[i] == '\\')
			return 0;
	return 1;
}

/* ================================================================== Wake-on-LAN, ARP (brokered) */

struct tv;
static void broker_arp(struct tv *t);

static int send_wol(const char *mac) {
	char norm[18];
	if (w_normalize_mac(mac, norm) < 0 || !norm[0]) return 0;
	if (g_ctx && worker_wol(g_ctx, norm, NULL, NULL, NULL) < 0 && worker_minor(g_ctx) >= 1)
		logmsg("Wake-on-LAN request not queued");
	return 1;
}

/* ================================================================== SSAP register payload */

static const char REGISTER_MANIFEST[] =
	"{\"manifestVersion\":1,\"appVersion\":\"1.1\","
	"\"signed\":{\"created\":\"20140509\",\"appId\":\"com.lge.test\",\"vendorId\":\"com.lge\","
	"\"localizedAppNames\":{\"\":\"Melodious\"},\"localizedVendorNames\":{\"\":\"Melodious\"},"
	"\"permissions\":[\"TEST_SECURE\",\"CONTROL_INPUT_TEXT\",\"CONTROL_MOUSE_AND_KEYBOARD\","
	"\"READ_INSTALLED_APPS\",\"READ_LGE_SDX\",\"READ_NOTIFICATIONS\",\"SEARCH\",\"WRITE_SETTINGS\","
	"\"WRITE_NOTIFICATION_ALERT\",\"CONTROL_POWER\",\"READ_CURRENT_CHANNEL\",\"READ_RUNNING_APPS\","
	"\"READ_UPDATE_INFO\",\"UPDATE_FROM_REMOTE_APP\",\"READ_LGE_TV_INPUT_EVENTS\",\"READ_TV_CURRENT_TIME\"]},"
	"\"permissions\":[\"LAUNCH\",\"LAUNCH_WEBAPP\",\"APP_TO_APP\",\"CLOSE\",\"TEST_OPEN\",\"TEST_PROTECTED\","
	"\"CONTROL_AUDIO\",\"CONTROL_DISPLAY\",\"CONTROL_INPUT_JOYSTICK\",\"CONTROL_INPUT_MEDIA_RECORDING\","
	"\"CONTROL_INPUT_MEDIA_PLAYBACK\",\"CONTROL_INPUT_TV\",\"CONTROL_POWER\",\"READ_APP_STATUS\","
	"\"READ_CURRENT_CHANNEL\",\"READ_INPUT_DEVICE_LIST\",\"READ_NETWORK_STATE\",\"READ_RUNNING_APPS\","
	"\"READ_TV_CHANNEL_LIST\",\"WRITE_NOTIFICATION_TOAST\",\"READ_POWER_STATE\",\"READ_COUNTRY_INFO\","
	"\"READ_INSTALLED_APPS\",\"CONTROL_INPUT_TEXT\",\"CONTROL_MOUSE_AND_KEYBOARD\"]}";

static int ssap_send_register(struct worker_ws *c, const char *req_id, const char *client_key, int force_pairing) {
	char buf[2048];
	int n;
	if (client_key && client_key[0] && !force_pairing) {
		n = snprintf(buf, sizeof buf,
		             "{\"type\":\"register\",\"id\":\"%s\",\"payload\":{\"forcePairing\":false,"
		             "\"pairingType\":\"PROMPT\",\"client-key\":\"%s\",\"manifest\":%s}}",
		             req_id, client_key, REGISTER_MANIFEST);
	} else {
		n = snprintf(buf, sizeof buf,
		             "{\"type\":\"register\",\"id\":\"%s\",\"payload\":{\"forcePairing\":%s,"
		             "\"pairingType\":\"PROMPT\",\"manifest\":%s}}",
		             req_id, force_pairing ? "true" : "false", REGISTER_MANIFEST);
	}
	if (n <= 0 || (size_t)n >= sizeof buf) return -1;
	return worker_ws_send_text(c, buf, (size_t)n);
}

static int ssap_send(struct worker_ws *c, const char *type, const char *req_id, const char *uri,
                     const char *payload_json) {
	char buf[1024];
	int n;
	if (payload_json && payload_json[0]) {
		n = snprintf(buf, sizeof buf,
		             "{\"id\":\"%s\",\"type\":\"%s\",\"uri\":\"%s\",\"payload\":%s}",
		             req_id, type, uri, payload_json);
	} else {
		n = snprintf(buf, sizeof buf,
		             "{\"id\":\"%s\",\"type\":\"%s\",\"uri\":\"%s\"}",
		             req_id, type, uri);
	}
	if (n <= 0 || (size_t)n >= sizeof buf) return -1;
	return worker_ws_send_text(c, buf, (size_t)n);
}

static int ssap_send_request(struct worker_ws *c, const char *req_id, const char *uri, const char *payload_json) {
	return ssap_send(c, "request", req_id, uri, payload_json);
}

/* ================================================================== TV state & persistence */

enum { PROTO_AUTO = 0, PROTO_WSS = 1, PROTO_WS = 2 };
static const char *PROTO_NAMES[] = { "auto", "wss", "ws" };

static int proto_from_str(const char *s) {
	if (!s || !*s || !strcmp(s, "auto")) return PROTO_AUTO;
	if (!strcmp(s, "wss")) return PROTO_WSS;
	if (!strcmp(s, "ws")) return PROTO_WS;
	return -1;
}

struct webos_input {
	char id[32];
	char label[64];
};

struct webos_app {
	char id[96];
	char title[64];
	char cmd[64];
};

struct tv {
	int used;
	char id[TV_ID_MAX];
	char host[16];
	char mac[18];
	int proto;
	int prefer_ws;
	int ws_port, wss_port;
	char name[65];
	char client_key[CLIENT_KEY_MAX];

	struct worker_ws *c;
	struct worker_ws *ptr;
	int registered;
	int ptr_ready;
	int volume;
	int muted;
	int media_playing;
	char active_input[32];
	char last_err[128];

	struct webos_input inputs[MAX_INPUTS];
	int ninputs;
	struct webos_app apps[MAX_APPS];
	int napps;
	/* webOS can't list the sound outputs a TV has, so remember each one the
	 * TV reports using. In memory only: once Refresh turns them into
	 * commands, DeviceList.json keeps them. */
	char sound_output[SOUND_OUTPUT_MAX];
	char sound_outputs[MAX_SOUND_OUTPUTS][SOUND_OUTPUT_MAX];
	int nsound_outputs;

	int standby;
	char pending[MAX_PENDING][64];
	int npending;

	unsigned seq;
	char req_vol[24], req_inputs[24], req_apps[24], req_ptr[24], req_pwr[24], req_off[24], req_snd[24];

	int64_t next_attempt, last_wol, waking_until;
	int backoff;
	unsigned long cmds, connects;
	int arp_asked;
};

static struct tv tvs[MAX_TVS];

static struct tv *tv_by_id(const char *id) {
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].id, id)) return &tvs[i];
	return NULL;
}

static struct tv *tv_by_host(const char *host) {
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].host, host)) return &tvs[i];
	return NULL;
}

static int tv_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_TVS; i++) n += tvs[i].used;
	return n;
}

static void make_tv_id(char out[TV_ID_MAX]) {
	for (int tries = 0; tries < 32; tries++) {
		unsigned char r[4];
		w_prng_bytes(worker_prng(g_ctx), r, sizeof r);
		char hx[9];
		w_hex_encode(hx, r, 4);
		snprintf(out, TV_ID_MAX, "%s%s", TV_ID_PREFIX, hx);
		if (!tv_by_id(out)) return;
	}
}

static unsigned tvs_request_save(void);
static void pair_save_done(int ok);

static size_t tvs_serialize(char *buf, size_t cap) {
	size_t n = 0;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		int w = snprintf(buf + n, cap - n, "%s\t%s\t%s\t%s\t%s\t%s\n",
		                 t->id, t->host,
		                 t->mac[0] ? t->mac : "-",
		                 PROTO_NAMES[t->proto],
		                 t->name[0] ? t->name : "LG webOS TV",
		                 t->client_key[0] ? t->client_key : "-");
		if (w < 0 || (size_t)w >= cap - n) break;
		n += (size_t)w;
	}
	return n;
}

static void tvs_parse(char *text) {
	char *save = NULL;
	for (char *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *f[6] = {0};
		int nf = 0;
		for (char *p = line; nf < 6; ) {
			f[nf++] = p;
			char *tab = strchr(p, '\t');
			if (!tab) break;
			*tab = 0;
			p = tab + 1;
		}
		if (nf < 6) continue;
		if (!w_valid_id(f[0], TV_ID_PREFIX, TV_ID_MAX) || !w_valid_ipv4(f[1])) continue;
		struct tv *t = NULL;
		for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
		if (!t) break;
		memset(t, 0, sizeof *t);
		snprintf(t->id, sizeof t->id, "%s", f[0]);
		snprintf(t->host, sizeof t->host, "%s", f[1]);
		if (strcmp(f[2], "-") != 0) w_normalize_mac(f[2], t->mac);
		int p = proto_from_str(f[3]);
		t->proto = p >= 0 ? p : PROTO_AUTO;
		snprintf(t->name, sizeof t->name, "%s", f[4]);
		w_sanitize_name(t->name);
		if (strcmp(f[5], "-") != 0 && valid_client_key(f[5]))
			snprintf(t->client_key, sizeof t->client_key, "%s", f[5]);
		t->ws_port = opt_ws_port;
		t->wss_port = opt_wss_port;
		t->used = 1;
		t->backoff = 1000;
		t->volume = -1;
		if (g_ctx) worker_state_dirty(g_ctx, t->id);
		logmsg("loaded TV %s (%s) at %s (paired=%s)", t->id, t->name, t->host,
		       t->client_key[0] ? "yes" : "no");
	}
}

/* ================================================================== App/Input command formatting */

static void format_app_cmd(const char *title, char out[64], const struct tv *t, int existing_count) {
	char clean[48];
	size_t o = 0;
	int last_space = 1;
	for (const char *p = title; *p && o < 38; p++) {
		unsigned char ch = (unsigned char)*p;
		int ok = isalnum(ch) || ch == '_' || ch == '.' || ch == '+' || ch == '-';
		if (ok) { clean[o++] = (char)ch; last_space = 0; }
		else if (ch == ' ' && !last_space) { clean[o++] = ' '; last_space = 1; }
	}
	while (o > 0 && clean[o - 1] == ' ') o--;
	clean[o] = 0;
	if (!clean[0]) snprintf(clean, sizeof clean, "App");

	char base[48];
	snprintf(base, sizeof base, "App %s", clean);
	snprintf(out, 64, "%s", base);
	int suffix = 2;
	for (;;) {
		int dup = 0;
		for (int i = 0; i < existing_count; i++) {
			if (!strcasecmp(t->apps[i].cmd, out)) { dup = 1; break; }
		}
		if (!dup) break;
		snprintf(out, 64, "%.40s %d", base, suffix++);
	}
}

static int parse_pointer_url(const char *url, const char *expected_host,
                             int *use_tls, int *port, char *path, size_t path_cap) {
	const char *p = url;
	if (!strncmp(p, "wss://", 6)) { *use_tls = 1; p += 6; }
	else if (!strncmp(p, "ws://", 5)) { *use_tls = 0; p += 5; }
	else return -1;

	const char *slash = strchr(p, '/');
	if (!slash) return -1;
	const char *colon = memchr(p, ':', (size_t)(slash - p));
	char host[32];
	size_t hlen = colon ? (size_t)(colon - p) : (size_t)(slash - p);
	if (hlen == 0 || hlen >= sizeof host) return -1;
	memcpy(host, p, hlen);
	host[hlen] = 0;
	if (strcmp(host, expected_host) != 0) return -1;

	if (colon) {
		char *end = NULL;
		long prt = strtol(colon + 1, &end, 10);
		if (end != slash || prt < 1 || prt > 65535) return -1;
		*port = (int)prt;
	} else {
		*port = *use_tls ? DEFAULT_WSS_PORT : DEFAULT_WS_PORT;
	}
	if (strlen(slash) >= path_cap) return -1;
	snprintf(path, path_cap, "%s", slash);
	return 0;
}

/* ================================================================== TV connection & SSAP handlers */

static void tv_next_req(struct tv *t, const char *prefix, char out[24]) {
	snprintf(out, 24, "%s_%u", prefix, ++t->seq);
}

static void tv_request_metadata(struct tv *t) {
	if (!t->c || !t->registered) return;
	tv_next_req(t, "vol", t->req_vol);
	ssap_send_request(t->c, t->req_vol, "ssap://audio/getVolume", NULL);
	tv_next_req(t, "inp", t->req_inputs);
	ssap_send_request(t->c, t->req_inputs, "ssap://tv/getExternalInputList", NULL);
	tv_next_req(t, "app", t->req_apps);
	ssap_send_request(t->c, t->req_apps, "ssap://com.webos.applicationManager/listLaunchPoints", NULL);
	if (!t->ptr || t->ptr->fd < 0) {
		tv_next_req(t, "ptr", t->req_ptr);
		ssap_send_request(t->c, t->req_ptr, "ssap://com.webos.service.networkinput/getPointerInputSocket", NULL);
	}
}

static void tv_ptr_up(void *owner) {
	struct tv *t = owner;
	t->ptr_ready = 1;
	logmsg("TV %s: pointer input socket ready", t->id);
}

static void tv_ptr_text(void *owner, const char *text, size_t len) {
	(void)owner; (void)text; (void)len;
}

static void tv_ptr_close(void *owner, const char *why) {
	struct tv *t = owner;
	DBG("TV %s: pointer socket closed (%s)", t->id, why ? why : "");
	t->ptr_ready = 0;
}

static void tv_open_pointer(struct tv *t, const char *socket_path) {
	int use_tls = 0, port = 0;
	char path[256];
	if (parse_pointer_url(socket_path, t->host, &use_tls, &port, path, sizeof path) < 0) {
		logmsg("TV %s: rejected pointer socketPath (host mismatch or invalid URL)", t->id);
		return;
	}
	if (!t->ptr) {
		t->ptr = calloc(1, sizeof *t->ptr);
		if (!t->ptr) return;
		t->ptr->fd = -1;
	}
	t->ptr_ready = 0;
	if (worker_ws_open(t->ptr, g_ctx, t->host, port, path, use_tls,
	                   tv_ptr_up, tv_ptr_text, tv_ptr_close, t) < 0) {
		logmsg("TV %s: pointer socket open failed: %s", t->id, t->ptr->error);
	}
}

static int parse_input_el(const char *p, const char *el_end, void *user) {
	struct tv *t = user;
	if (t->ninputs >= MAX_INPUTS) return 1;
	if (p < el_end && *p == '{') {
		char id[32] = "", label[64] = "";
		if (wjson_str(p, el_end, "id", id, sizeof id) == 0 && !strncmp(id, "HDMI_", 5)) {
			wjson_str(p, el_end, "label", label, sizeof label);
			w_sanitize_name(label);
			if (!label[0]) snprintf(label, sizeof label, "HDMI %s", id + 5);
			int dup = 0;
			for (int i = 0; i < t->ninputs; i++)
				if (!strcmp(t->inputs[i].id, id)) { dup = 1; break; }
			if (!dup) {
				snprintf(t->inputs[t->ninputs].id, sizeof t->inputs[0].id, "%s", id);
				snprintf(t->inputs[t->ninputs].label, sizeof t->inputs[0].label, "%s", label);
				t->ninputs++;
			}
		}
	}
	return 0;
}

static void tv_parse_inputs(struct tv *t, const char *payload, const char *pend) {
	const char *de = NULL;
	const char *devs = wjson_find(payload, pend, "devices", &de);
	if (!devs) return;
	t->ninputs = 0;
	wjson_each_array(devs, de, parse_input_el, t);
	DBG("TV %s: discovered %d HDMI input(s)", t->id, t->ninputs);
}

static int parse_app_el(const char *p, const char *el_end, void *user) {
	struct tv *t = user;
	if (t->napps >= MAX_APPS) return 1;
	if (p < el_end && *p == '{') {
		char id[96] = "", title[64] = "";
		int visible = 1, sysapp = 0;
		wjson_bool(p, el_end, "visible", &visible);
		wjson_bool(p, el_end, "systemApp", &sysapp);
		if (visible && !sysapp &&
		    wjson_str(p, el_end, "id", id, sizeof id) == 0 && id[0] &&
		    strncmp(id, "com.webos.app.hdmi", 18) != 0 &&
		    wjson_str(p, el_end, "title", title, sizeof title) == 0 && title[0]) {
			w_sanitize_name(title);
			int dup = 0;
			for (int i = 0; i < t->napps; i++)
				if (!strcmp(t->apps[i].id, id)) { dup = 1; break; }
			if (!dup) {
				snprintf(t->apps[t->napps].id, sizeof t->apps[0].id, "%s", id);
				snprintf(t->apps[t->napps].title, sizeof t->apps[0].title, "%s", title);
				format_app_cmd(title, t->apps[t->napps].cmd, t, t->napps);
				t->napps++;
			}
		}
	}
	return 0;
}

static void tv_parse_apps(struct tv *t, const char *payload, const char *pend) {
	const char *ae = NULL;
	const char *apps = wjson_find(payload, pend, "apps", &ae);
	if (!apps) apps = wjson_find(payload, pend, "launchPoints", &ae);
	if (!apps) return;
	t->napps = 0;
	wjson_each_array(apps, ae, parse_app_el, t);
	DBG("TV %s: discovered %d app(s)", t->id, t->napps);
}

/* getSoundOutput subscription: {"soundOutput":"external_arc",...}. Records the
 * current output and adds it to the outputs this TV is known to have. */
static void tv_parse_sound_output(struct tv *t, const char *payload, const char *pend) {
	char out[SOUND_OUTPUT_MAX] = "";
	if (wjson_str(payload, pend, "soundOutput", out, sizeof out) < 0 || !valid_sound_output(out)) return;
	if (strcmp(t->sound_output, out) != 0) {
		logmsg("TV %s: sound output %s", t->id, out);
		snprintf(t->sound_output, sizeof t->sound_output, "%s", out);
		if (g_ctx) worker_state_dirty(g_ctx, t->id);
	}
	for (int i = 0; i < t->nsound_outputs; i++)
		if (!strcmp(t->sound_outputs[i], out)) return;
	if (t->nsound_outputs < MAX_SOUND_OUTPUTS) {
		snprintf(t->sound_outputs[t->nsound_outputs++], SOUND_OUTPUT_MAX, "%s", out);
		logmsg("TV %s: learned sound output %s", t->id, out);
	}
}

static int tv_execute_cmd(struct tv *t, const char *cmd, char *err, size_t errlen);

static void tv_flush_pending(struct tv *t) {
	int n = t->npending;
	t->npending = 0;
	for (int i = 0; i < n; i++) {
		char err[160] = "";
		if (tv_execute_cmd(t, t->pending[i], err, sizeof err) < 0)
			logmsg("TV %s: held %s failed after waking: %s", t->id, t->pending[i], err);
	}
	if (n) logmsg("TV %s: sent %d held command(s) after waking", t->id, n);
}

static void tv_parse_power(struct tv *t, const char *payload, const char *pend) {
	char state[48] = "", processing[64] = "";
	if (wjson_str(payload, pend, "state", state, sizeof state) < 0 || !state[0]) return;
	wjson_str(payload, pend, "processing", processing, sizeof processing);
	int off = !strcmp(state, "Active Standby") || !strcmp(state, "Suspend") ||
	          !strcmp(state, "Power Off") || strstr(processing, "Power Off") ||
	          strstr(processing, "Suspend") || strstr(processing, "Active Standby");
	if (off != t->standby) logmsg("TV %s: power state %s%s%s", t->id, state,
	                              processing[0] ? ", " : "", processing);
	t->standby = off;
	if (!off) {
		t->waking_until = 0;
		tv_flush_pending(t);
	}
}

static void tv_ws_up(void *owner) {
	struct tv *t = owner;
	DBG("TV %s: WebSocket up (%s), sending register", t->id, t->c->use_tls ? "wss" : "ws");
	ssap_send_register(t->c, "register_0", t->client_key, 0);
}

static void tv_ws_text(void *owner, const char *text, size_t len) {
	struct tv *t = owner;
	const char *end = text + len;
	char type[32] = "", id[32] = "";
	wjson_str(text, end, "type", type, sizeof type);
	wjson_str(text, end, "id", id, sizeof id);
	const char *pend = NULL;
	const char *payload = wjson_find(text, end, "payload", &pend);

	if (!strcmp(type, "registered")) {
		if (payload) {
			char key[CLIENT_KEY_MAX] = "";
			if (wjson_str(payload, pend, "client-key", key, sizeof key) == 0 && valid_client_key(key)) {
				if (strcmp(t->client_key, key) != 0) {
					snprintf(t->client_key, sizeof t->client_key, "%s", key);
					tvs_request_save();
				}
				w_secure_zero(key, sizeof key);
			}
		}
		if (!t->registered) {
			logmsg("TV %s (%s): connected and registered via %s", t->id, t->name,
			       t->c->use_tls ? "wss" : "ws");
		}
		t->registered = 1;
		t->standby = 0;
		t->backoff = 1000;
		t->last_err[0] = 0;
		if (t->proto == PROTO_AUTO) t->prefer_ws = t->c->use_tls ? 0 : 1;
		tv_next_req(t, "pwr", t->req_pwr);
		ssap_send(t->c, "subscribe", t->req_pwr, "ssap://com.webos.service.tvpower/power/getPowerState", NULL);
		tv_next_req(t, "snd", t->req_snd);
		ssap_send(t->c, "subscribe", t->req_snd, "ssap://com.webos.service.apiadapter/audio/getSoundOutput", NULL);
		tv_request_metadata(t);
		return;
	}

	if (!strcmp(type, "error")) {
		char err[96] = "";
		wjson_str(text, end, "error", err, sizeof err);
		if (!strcmp(id, "register_0")) {
			logmsg("TV %s: registration rejected (%s)", t->id, err[0] ? err : "error");
			snprintf(t->last_err, sizeof t->last_err, "TV rejected stored pairing; pair again");
			worker_ws_close(t->c, t->last_err);
			t->registered = 0;
			t->next_attempt = w_now_ms() + 30000;
		} else if (!strcmp(id, t->req_pwr)) {
			t->waking_until = 0;
			tv_flush_pending(t);
		} else if (t->req_off[0] && !strcmp(id, t->req_off)) {
			logmsg("TV %s: PowerOff refused (%s)", t->id, err[0] ? err : "error");
			t->standby = 0;
		} else {
			DBG("TV %s: SSAP error on %s: %s", t->id, id, err);
		}
		return;
	}

	if (!strcmp(type, "response") && payload) {
		if (!strcmp(id, t->req_pwr)) {
			tv_parse_power(t, payload, pend);
		} else if (t->req_snd[0] && !strcmp(id, t->req_snd)) {
			tv_parse_sound_output(t, payload, pend);
		} else if (!strcmp(id, t->req_vol)) {
			const char *vse = NULL;
			const char *vs = wjson_find(payload, pend, "volumeStatus", &vse);
			int v = -1, m = -1;
			if (vs) {
				wjson_int(vs, vse, "volume", &v);
				wjson_bool(vs, vse, "muteStatus", &m);
			}
			if (v < 0) wjson_int(payload, pend, "volume", &v);
			if (m < 0) wjson_bool(payload, pend, "muted", &m);
			if (v >= 0) t->volume = v;
			if (m >= 0) t->muted = m;
		} else if (!strcmp(id, t->req_inputs)) {
			tv_parse_inputs(t, payload, pend);
		} else if (!strcmp(id, t->req_apps)) {
			tv_parse_apps(t, payload, pend);
		} else if (!strcmp(id, t->req_ptr)) {
			char sp[256] = "";
			if (wjson_str(payload, pend, "socketPath", sp, sizeof sp) == 0 && sp[0]) {
				tv_open_pointer(t, sp);
			}
		}
	}
}

static void tv_lost(struct tv *t, const char *why) {
	int was_tls = t->c ? t->c->use_tls : 0;
	int was_reg = t->registered;
	if (t->c && t->c->fd >= 0) worker_ws_close(t->c, why);
	if (t->ptr && t->ptr->fd >= 0) worker_ws_close(t->ptr, "control lost");
	t->registered = 0;
	t->ptr_ready = 0;
	snprintf(t->last_err, sizeof t->last_err, "%s", why ? why : "disconnected");
	if (was_reg) logmsg("TV %s: disconnected (%s)", t->id, t->last_err);

	if (t->proto == PROTO_AUTO && !was_reg) {
		if (!was_tls) {
			t->prefer_ws = 0;
			t->next_attempt = w_now_ms() + t->backoff;
			t->backoff = t->backoff < 30000 ? t->backoff * 2 : 30000;
		} else {
			t->prefer_ws = 1;
			t->next_attempt = w_now_ms() + 100;
		}
	} else {
		t->next_attempt = w_now_ms() + t->backoff;
		t->backoff = t->backoff < 30000 ? t->backoff * 2 : 30000;
	}
}

static void tv_ws_close(void *owner, const char *why) {
	struct tv *t = owner;
	tv_lost(t, (why && why[0]) ? why : "connection closed");
}

static void tv_connect(struct tv *t) {
	if (!t->used || !t->client_key[0]) return;
	if (!t->c) {
		t->c = calloc(1, sizeof *t->c);
		if (!t->c) return;
		t->c->fd = -1;
	}
	t->registered = 0;
	int use_tls = (t->proto == PROTO_WSS) ? 1 : (t->proto == PROTO_WS) ? 0 : !t->prefer_ws;
	int port = use_tls ? (t->wss_port > 0 ? t->wss_port : opt_wss_port)
	                   : (t->ws_port > 0 ? t->ws_port : opt_ws_port);
	t->next_attempt = w_now_ms() + t->backoff;
	if (worker_ws_open(t->c, g_ctx, t->host, port, "/", use_tls,
	                   tv_ws_up, tv_ws_text, tv_ws_close, t) < 0) {
		tv_lost(t, t->c->error);
		return;
	}
	t->connects++;
	worker_state_dirty(g_ctx, t->id);
	if (!t->mac[0] && !t->arp_asked) broker_arp(t);
}

/* ================================================================== Pairing state machine */

enum { P_IDLE, P_CONNECTING, P_PROMPT, P_PAIRED, P_DENIED, P_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "prompt", "paired", "denied", "failed" };

static struct {
	int state;
	char tv_id[TV_ID_MAX];
	char host[16];
	char mac[18];
	char name[65];
	int proto;
	int tried_fallback;
	int ws_port, wss_port;
	char error[160];
	int64_t started;
	struct worker_ws *c;
	int saving;
	unsigned save_gen;
} pair;

static void pair_fail(int state, const char *why) {
	if (pair.c) worker_ws_close(pair.c, why);
	pair.state = state;
	snprintf(pair.error, sizeof pair.error, "%s", why ? why : "pairing failed");
	logmsg("pairing with %s (%s): %s", pair.host, PSTATE[state], pair.error);
}

static void pair_ws_up(void *owner) {
	(void)owner;
	DBG("pairing with %s: WebSocket up (%s), sending register", pair.host, pair.c->use_tls ? "wss" : "ws");
	ssap_send_register(pair.c, "pair_0", NULL, 1);
}

static void pair_ws_text(void *owner, const char *text, size_t len) {
	(void)owner;
	const char *end = text + len;
	char type[32] = "";
	wjson_str(text, end, "type", type, sizeof type);
	const char *pend = NULL;
	const char *payload = wjson_find(text, end, "payload", &pend);

	if (!strcmp(type, "response") && payload) {
		char ptype[32] = "";
		wjson_str(payload, pend, "pairingType", ptype, sizeof ptype);
		if (!strcmp(ptype, "PROMPT")) {
			pair.state = P_PROMPT;
			pair.started = w_now_ms();
			logmsg("pairing with %s: waiting for user to accept prompt on TV", pair.host);
		}
		return;
	}

	if (!strcmp(type, "error")) {
		char err[96] = "", etxt[96] = "";
		wjson_str(text, end, "error", err, sizeof err);
		if (payload) wjson_str(payload, pend, "errorText", etxt, sizeof etxt);
		if (strstr(err, "403") || strcasestr(err, "reject") || strcasestr(err, "cancel") ||
		    strcasestr(etxt, "reject") || strcasestr(etxt, "cancel")) {
			pair_fail(P_DENIED, "Pairing was declined on the TV. Try again and choose Accept on the TV.");
		} else {
			char msg[160];
			snprintf(msg, sizeof msg, "The TV refused pairing (%s).", etxt[0] ? etxt : err[0] ? err : "error");
			pair_fail(P_FAILED, msg);
		}
		return;
	}

	if (!strcmp(type, "registered") && payload) {
		char key[CLIENT_KEY_MAX] = "";
		if (wjson_str(payload, pend, "client-key", key, sizeof key) < 0 || !valid_client_key(key)) {
			pair_fail(P_FAILED, "The TV completed pairing without returning a valid client key.");
			return;
		}
		struct tv *t = pair.tv_id[0] ? tv_by_id(pair.tv_id) : tv_by_host(pair.host);
		if (!t) {
			for (int i = 0; i < MAX_TVS && !t; i++)
				if (!tvs[i].used) t = &tvs[i];
		}
		if (!t) {
			w_secure_zero(key, sizeof key);
			pair_fail(P_FAILED, "Already paired with the maximum number of webOS TVs (8).");
			return;
		}
		int existed = t->used;
		if (!existed) {
			memset(t, 0, sizeof *t);
			make_tv_id(t->id);
			t->backoff = 1000;
			t->volume = -1;
		}
		snprintf(t->host, sizeof t->host, "%s", pair.host);
		if (pair.mac[0]) snprintf(t->mac, sizeof t->mac, "%s", pair.mac);
		snprintf(t->name, sizeof t->name, "%s", pair.name[0] ? pair.name : (t->name[0] ? t->name : "LG webOS TV"));
		w_sanitize_name(t->name);
		t->proto = pair.proto;
		t->prefer_ws = pair.c->use_tls ? 0 : 1;
		t->ws_port = pair.ws_port > 0 ? pair.ws_port : opt_ws_port;
		t->wss_port = pair.wss_port > 0 ? pair.wss_port : opt_wss_port;
		snprintf(t->client_key, sizeof t->client_key, "%s", key);
		w_secure_zero(key, sizeof key);
		t->used = 1;
		worker_state_dirty(g_ctx, t->id);
		if (t->c && t->c->fd >= 0) worker_ws_close(t->c, "re-paired");
		if (t->ptr && t->ptr->fd >= 0) worker_ws_close(t->ptr, "re-paired");
		t->registered = 0;
		t->ptr_ready = 0;
		snprintf(pair.tv_id, sizeof pair.tv_id, "%s", t->id);
		pair.saving = 1;
		pair.save_gen = tvs_request_save();
		worker_ws_close(pair.c, "paired");
	}
}

static void pair_begin_connect(int use_tls);

static void pair_ws_close(void *owner, const char *why) {
	(void)owner;
	if (pair.state == P_CONNECTING || (pair.state == P_PROMPT && !pair.saving)) {
		if (pair.state == P_CONNECTING && pair.proto == PROTO_AUTO &&
		    pair.c->use_tls && !pair.tried_fallback) {
			pair.tried_fallback = 1;
			pair_begin_connect(0);
		} else {
			pair_fail(P_FAILED, (why && why[0]) ? why : "connection closed");
		}
	}
}

static void pair_save_done(int ok) {
	if (!pair.saving) return;
	pair.saving = 0;
	if (pair.state != P_PROMPT) return;
	struct tv *t = tv_by_id(pair.tv_id);
	if (!ok || !t) {
		pair_fail(P_FAILED, "Could not save paired TV configuration on the hub.");
		return;
	}
	t->backoff = 1000;
	t->next_attempt = 0;
	worker_state_dirty(g_ctx, t->id);
	pair.state = P_PAIRED;
	pair.error[0] = 0;
	logmsg("paired TV %s (%s) at %s via %s (key stored)", t->id, t->name, t->host,
	       t->prefer_ws ? "ws" : "wss");
}

static void pair_begin_connect(int use_tls) {
	if (!pair.c) {
		pair.c = calloc(1, sizeof *pair.c);
		if (!pair.c) { pair_fail(P_FAILED, "out of memory"); return; }
		pair.c->fd = -1;
	}
	int port = use_tls ? (pair.wss_port > 0 ? pair.wss_port : opt_wss_port)
	                   : (pair.ws_port > 0 ? pair.ws_port : opt_ws_port);
	pair.state = P_CONNECTING;
	pair.started = w_now_ms();
	if (worker_ws_open(pair.c, g_ctx, pair.host, port, "/", use_tls,
	                   pair_ws_up, pair_ws_text, pair_ws_close, NULL) < 0) {
		if (pair.proto == PROTO_AUTO && use_tls && !pair.tried_fallback) {
			pair.tried_fallback = 1;
			pair_begin_connect(0);
			return;
		}
		char why[160];
		snprintf(why, sizeof why, "Could not reach the TV at %s (%s). Is it powered on and on the LAN?",
		         pair.host, pair.c->error);
		pair_fail(P_FAILED, why);
	}
}

/* ================================================================== Command dispatch */

static const struct { const char *cmd; const char *btn; } POINTER_KEYS[] = {
	{"DirectionUp", "UP"},
	{"DirectionDown", "DOWN"},
	{"DirectionLeft", "LEFT"},
	{"DirectionRight", "RIGHT"},
	{"Select", "ENTER"},
	{"Back", "BACK"},
	{"Return", "BACK"},
	{"Home", "HOME"},
	{"Exit", "EXIT"},
	{"Menu", "MENU"},
	{"Info", "INFO"},
	{"Guide", "GUIDE"},
	{"ChannelUp", "CHANNELUP"},
	{"ChannelDown", "CHANNELDOWN"},
	{"Red", "RED"},
	{"Green", "GREEN"},
	{"Yellow", "YELLOW"},
	{"Blue", "BLUE"},
	{"Dash", "DASH"},
	{"Record", "RECORD"},
	{"0", "0"}, {"1", "1"}, {"2", "2"}, {"3", "3"}, {"4", "4"},
	{"5", "5"}, {"6", "6"}, {"7", "7"}, {"8", "8"}, {"9", "9"},
	{"Number0", "0"}, {"Number1", "1"}, {"Number2", "2"}, {"Number3", "3"}, {"Number4", "4"},
	{"Number5", "5"}, {"Number6", "6"}, {"Number7", "7"}, {"Number8", "8"}, {"Number9", "9"},
	{NULL, NULL}
};

static const char *pointer_key_for(const char *cmd) {
	for (size_t i = 0; POINTER_KEYS[i].cmd; i++)
		if (!strcasecmp(POINTER_KEYS[i].cmd, cmd)) return POINTER_KEYS[i].btn;
	return NULL;
}

static int send_pointer_button(struct tv *t, const char *btn, char *err, size_t errlen) {
	if (!t->ptr || !t->ptr_ready || t->ptr->fd < 0) {
		if (t->c && t->registered) {
			tv_next_req(t, "ptr", t->req_ptr);
			ssap_send_request(t->c, t->req_ptr,
			                  "ssap://com.webos.service.networkinput/getPointerInputSocket", NULL);
		}
		snprintf(err, errlen, "Pointer input socket is not connected on %s.", t->name);
		return -1;
	}
	char frame[128];
	int n = snprintf(frame, sizeof frame, "type:button\nname:%s\n\n", btn);
	if (n <= 0 || (size_t)n >= sizeof frame || worker_ws_send_text(t->ptr, frame, (size_t)n) < 0) {
		snprintf(err, errlen, "Failed to send remote key %s.", btn);
		return -1;
	}
	t->cmds++;
	DBG("TV %s: pointer button %s", t->id, btn);
	return 0;
}

static int parse_input_id(const char *cmd, char out[32]) {
	int n = 0;
	if (!strncasecmp(cmd, "input:", 6)) {
		const char *id = cmd + 6;
		if (!strncmp(id, "HDMI_", 5) && isdigit((unsigned char)id[5])) {
			n = atoi(id + 5);
			if (n >= 1 && n <= 16) { snprintf(out, 32, "HDMI_%d", n); return 1; }
		}
		return 0;
	}
	if (!strncasecmp(cmd, "Input HDMI ", 11) && isdigit((unsigned char)cmd[11])) {
		n = atoi(cmd + 11);
		if (n >= 1 && n <= 16) { snprintf(out, 32, "HDMI_%d", n); return 1; }
	}
	if (!strncasecmp(cmd, "InputHdmi", 9) && isdigit((unsigned char)cmd[9])) {
		n = atoi(cmd + 9);
		if (n >= 1 && n <= 16) { snprintf(out, 32, "HDMI_%d", n); return 1; }
	}
	return 0;
}

static int tv_execute_cmd(struct tv *t, const char *cmd, char *err, size_t errlen) {
	if (!t) { snprintf(err, errlen, "Unknown webOS TV."); return -1; }
	if (!cmd || !*cmd) { snprintf(err, errlen, "Command is required."); return -1; }

	if (!strcasecmp(cmd, "PowerOn")) {
		if (t->registered && t->c && t->c->fd >= 0 && !t->standby) {
			DBG("TV %s: PowerOn while already on", t->id);
			return 0;
		}
		if (!t->mac[0]) {
			snprintf(err, errlen, "No MAC address configured for Wake-on-LAN on %s.", t->name);
			return -1;
		}
		int64_t now = w_now_ms();
		send_wol(t->mac);
		t->last_wol = now;
		t->waking_until = now + WOL_WAKE_WINDOW_MS;
		t->backoff = 1000;
		t->next_attempt = now + 500;
		t->cmds++;
		return 0;
	}

	if (!strcasecmp(cmd, "PowerToggle") && (!t->registered || !t->c || t->c->fd < 0 || t->standby)) {
		if (!t->mac[0]) {
			snprintf(err, errlen, "TV %s is not connected and has no MAC address for Wake-on-LAN.", t->name);
			return -1;
		}
		int64_t now = w_now_ms();
		send_wol(t->mac);
		t->last_wol = now;
		t->waking_until = now + WOL_WAKE_WINDOW_MS;
		t->backoff = 1000;
		t->next_attempt = now + 500;
		t->cmds++;
		return 0;
	}

	if (!t->client_key[0]) {
		snprintf(err, errlen, "TV %s is not paired yet. Pair it first.", t->name);
		return -1;
	}
	if (t->waking_until > w_now_ms() && (!t->registered || !t->c || t->c->fd < 0 || t->standby)) {
		if (!strcasecmp(cmd, "PowerOff")) {
			t->npending = 0;
		} else if (t->npending < MAX_PENDING) {
			snprintf(t->pending[t->npending++], sizeof t->pending[0], "%s", cmd);
			DBG("TV %s: holding %s until it wakes", t->id, cmd);
			return 0;
		} else {
			snprintf(err, errlen, "TV %s is still waking up.", t->name);
			return -1;
		}
	}
	if (!t->registered || !t->c || t->c->fd < 0) {
		int64_t now = w_now_ms();
		if (t->next_attempt > now + 1000) { t->backoff = 1000; t->next_attempt = now; }
		snprintf(err, errlen, "TV %s is not connected (unreachable or turned off).", t->name);
		return -1;
	}
	if (t->standby) {
		if (!strcasecmp(cmd, "PowerOff")) return 0;
		snprintf(err, errlen, "TV %s is off (standby). Power On wakes it.", t->name);
		return -1;
	}

	char req_id[24];
	tv_next_req(t, "cmd", req_id);

	if (!strcasecmp(cmd, "PowerOff")) {
		if (ssap_send_request(t->c, req_id, "ssap://system/turnOff", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue PowerOff.");
			return -1;
		}
		snprintf(t->req_off, sizeof t->req_off, "%s", req_id);
		t->standby = 1;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "PowerToggle")) {
		if (t->ptr && t->ptr_ready && t->ptr->fd >= 0) {
			return send_pointer_button(t, "POWER", err, errlen);
		}
		if (ssap_send_request(t->c, req_id, "ssap://system/turnOff", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue PowerOff.");
			return -1;
		}
		snprintf(t->req_off, sizeof t->req_off, "%s", req_id);
		t->standby = 1;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "VolumeUp")) {
		if (ssap_send_request(t->c, req_id, "ssap://audio/volumeUp", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue VolumeUp.");
			return -1;
		}
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "VolumeDown")) {
		if (ssap_send_request(t->c, req_id, "ssap://audio/volumeDown", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue VolumeDown.");
			return -1;
		}
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "Mute")) {
		int next_mute = !t->muted;
		char body[32];
		snprintf(body, sizeof body, "{\"mute\":%s}", next_mute ? "true" : "false");
		if (ssap_send_request(t->c, req_id, "ssap://audio/setMute", body) < 0) {
			snprintf(err, errlen, "Failed to queue Mute.");
			return -1;
		}
		t->muted = next_mute;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "Play")) {
		if (ssap_send_request(t->c, req_id, "ssap://media.controls/play", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue Play.");
			return -1;
		}
		t->media_playing = 1;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "Pause")) {
		if (ssap_send_request(t->c, req_id, "ssap://media.controls/pause", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue Pause.");
			return -1;
		}
		t->media_playing = 0;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "PlayPause")) {
		const char *uri = t->media_playing ? "ssap://media.controls/pause" : "ssap://media.controls/play";
		if (ssap_send_request(t->c, req_id, uri, NULL) < 0) {
			snprintf(err, errlen, "Failed to queue PlayPause.");
			return -1;
		}
		t->media_playing = !t->media_playing;
		t->cmds++;
		return 0;
	}
	if (!strcasecmp(cmd, "Stop")) {
		if (ssap_send_request(t->c, req_id, "ssap://media.controls/stop", NULL) < 0) {
			snprintf(err, errlen, "Failed to queue Stop.");
			return -1;
		}
		t->media_playing = 0;
		t->cmds++;
		return 0;
	}

	char input_id[32];
	if (parse_input_id(cmd, input_id)) {
		char body[64];
		snprintf(body, sizeof body, "{\"inputId\":\"%s\"}", input_id);
		if (ssap_send_request(t->c, req_id, "ssap://tv/switchInput", body) < 0) {
			snprintf(err, errlen, "Failed to queue input switch.");
			return -1;
		}
		snprintf(t->active_input, sizeof t->active_input, "%s", input_id);
		t->cmds++;
		return 0;
	}

	/* Sound output: "sound:<output>", e.g. sound:external_arc */
	if (!strncasecmp(cmd, "sound:", 6)) {
		const char *out = cmd + 6;
		if (!valid_sound_output(out)) {
			snprintf(err, errlen, "Invalid sound output.");
			return -1;
		}
		char body[64];
		snprintf(body, sizeof body, "{\"output\":\"%s\"}", out);
		if (ssap_send_request(t->c, req_id, "ssap://com.webos.service.apiadapter/audio/changeSoundOutput", body) < 0) {
			snprintf(err, errlen, "Failed to queue sound output change.");
			return -1;
		}
		t->cmds++;
		return 0;
	}
	if (!strncasecmp(cmd, "app:", 4) && cmd[4]) {
		const char *aid = cmd + 4;
		for (const char *p = aid; *p; p++) {
			if ((unsigned char)*p <= 0x20 || (unsigned char)*p >= 0x7f || *p == '"' || *p == '\\') {
				snprintf(err, errlen, "Invalid app id.");
				return -1;
			}
		}
		char body[160];
		snprintf(body, sizeof body, "{\"id\":\"%s\"}", aid);
		if (ssap_send_request(t->c, req_id, "ssap://com.webos.applicationManager/launch", body) < 0) {
			snprintf(err, errlen, "Failed to queue app launch.");
			return -1;
		}
		t->cmds++;
		return 0;
	}
	if (!strncasecmp(cmd, "App ", 4)) {
		for (int i = 0; i < t->napps; i++) {
			if (!strcasecmp(t->apps[i].cmd, cmd) || !strcasecmp(t->apps[i].title, cmd + 4)) {
				char body[160];
				snprintf(body, sizeof body, "{\"id\":\"%s\"}", t->apps[i].id);
				if (ssap_send_request(t->c, req_id, "ssap://com.webos.applicationManager/launch", body) < 0) {
					snprintf(err, errlen, "Failed to queue app launch.");
					return -1;
				}
				t->cmds++;
				return 0;
			}
		}
		snprintf(err, errlen, "Unknown app command '%s' on %s (refresh apps while TV is on).", cmd, t->name);
		return -1;
	}

	const char *btn = pointer_key_for(cmd);
	if (btn) return send_pointer_button(t, btn, err, errlen);

	snprintf(err, errlen, "Unknown webOS command: %s", cmd);
	return -1;
}

/* ================================================================== JSON output helpers */

static void wb_tv(struct wbuf *s, const struct tv *t, int apps_limit) {
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", t->id);
	wbuf_str(s, t->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"proto\":\"%s\",\"paired\":%s,\"connected\":%s,"
	               "\"standby\":%s,\"pointerReady\":%s,\"volume\":%d,\"muted\":%s,\"activeInput\":",
	            t->host, t->mac, PROTO_NAMES[t->proto],
	            t->client_key[0] ? "true" : "false",
	            t->registered && !t->standby ? "true" : "false",
	            t->registered && t->standby ? "true" : "false",
	            t->ptr_ready ? "true" : "false",
	            t->volume, t->muted ? "true" : "false");
	wbuf_str(s, t->active_input);
	wbuf_printf(s, ",\"cmdsSent\":%lu,\"connects\":%lu,\"error\":", t->cmds, t->connects);
	wbuf_str(s, !t->registered ? t->last_err : t->standby ? "TV is in standby" : "");
	wbuf_printf(s, ",\"inputs\":[");
	for (int i = 0; i < t->ninputs; i++) {
		wbuf_printf(s, "%s{\"id\":", i ? "," : "");
		wbuf_str(s, t->inputs[i].id);
		wbuf_printf(s, ",\"label\":");
		wbuf_str(s, t->inputs[i].label);
		wbuf_printf(s, "}");
	}
	wbuf_printf(s, "],\"soundOutput\":");
	wbuf_str(s, t->sound_output);
	wbuf_printf(s, ",\"soundOutputs\":[");
	for (int i = 0; i < t->nsound_outputs; i++) {
		wbuf_printf(s, "%s", i ? "," : "");
		wbuf_str(s, t->sound_outputs[i]);
	}
	wbuf_printf(s, "],\"apps\":[");
	for (int i = 0; i < t->napps && i < apps_limit; i++) {
		wbuf_printf(s, "%s{\"id\":", i ? "," : "");
		wbuf_str(s, t->apps[i].id);
		wbuf_printf(s, ",\"title\":");
		wbuf_str(s, t->apps[i].title);
		wbuf_printf(s, ",\"command\":");
		wbuf_str(s, t->apps[i].cmd);
		wbuf_printf(s, "}");
	}
	wbuf_printf(s, "]}");
}

static void pair_json(struct wbuf *s);

/* ================================================================== brokered vault + ARP */

static int vault_loaded;
static int vault_get_inflight;
static int64_t vault_get_retry_at;

static unsigned save_req_gen;
static unsigned save_inflight_gen;
static int save_tries;
static int64_t save_retry_at;

struct waiter {
	int used;
	char id_raw[24];
	int kind;
	unsigned gen;
	int64_t deadline;
	char tv_id[TV_ID_MAX];
	int found;
};
enum { W_SETTINGS = 1, W_UNPAIR = 2 };
static struct waiter waiters[WAITERS];
static unsigned cfg_revision = 1;

static void on_arp_done(struct worker_ctx *ctx, int ok, const char *ip,
                        const void *data, size_t len, void *user) {
	(void)ctx; (void)ip; (void)len;
	const char *tv_id = user;
	if (!ok || !data) return;
	struct tv *t = tv_by_id(tv_id);
	if (t && !t->mac[0]) {
		snprintf(t->mac, sizeof t->mac, "%s", (const char *)data);
		tvs_request_save();
	}
}

static void broker_arp(struct tv *t) {
	if (!g_ctx || !t) return;
	if (worker_arp_lookup(g_ctx, t->host, on_arp_done, t->id) == 0) t->arp_asked = 1;
}

static void kick_save(void);

static void on_vault_loaded(struct worker_ctx *ctx, int ok, const char *key,
                            const void *data, size_t len, void *user) {
	(void)key; (void)user;
	vault_get_inflight = 0;
	if (!ok) {
		vault_get_retry_at = w_now_ms() + 2000;
		return;
	}
	if (data && len) {
		char *copy = malloc(len + 1);
		if (copy) {
			memcpy(copy, data, len);
			copy[len] = 0;
			tvs_parse(copy);
			w_secure_zero(copy, len + 1);
			free(copy);
		}
	}
	vault_loaded = 1;
	worker_set_ready(ctx, 1);
	if (save_req_gen) kick_save();
}

static void vault_load_start(struct worker_ctx *ctx) {
	if (vault_loaded || vault_get_inflight || worker_minor(ctx) < 0) return;
	if (worker_minor(ctx) < 1) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
		return;
	}
	if (w_now_ms() < vault_get_retry_at) return;
	if (worker_vault_get(ctx, "tvs.tsv", on_vault_loaded, NULL) == 0)
		vault_get_inflight = 1;
	else
		vault_get_retry_at = w_now_ms() + 500;
}

static void save_done(unsigned gen, int ok);

static void on_vault_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user) {
	(void)ctx; (void)key; (void)data; (void)len;
	unsigned gen = (unsigned)(uintptr_t)user;
	save_inflight_gen = 0;
	if (!ok) {
		if (++save_tries < 3) {
			save_retry_at = w_now_ms() + 2000;
			return;
		}
		save_done(gen, 0);
	} else {
		save_tries = 0;
		save_done(gen, 1);
	}
	if (save_req_gen > gen) kick_save();
}

static void kick_save(void) {
	if (!g_ctx || !vault_loaded || save_inflight_gen || save_req_gen == 0 || worker_minor(g_ctx) < 1) return;
	if (w_now_ms() < save_retry_at) return;
	char tsv[MAX_TVS * 400];
	size_t n = tvs_serialize(tsv, sizeof tsv);
	if (worker_vault_set_now(g_ctx, "tvs.tsv", tsv, n, on_vault_saved, (void *)(uintptr_t)save_req_gen) == 0)
		save_inflight_gen = save_req_gen;
	else
		save_retry_at = w_now_ms() + 500;
	w_secure_zero(tsv, sizeof tsv);
}

static unsigned tvs_request_save(void) {
	cfg_revision++;
	++save_req_gen;
	save_tries = 0;
	save_retry_at = 0;
	kick_save();
	return save_req_gen;
}

static const char SAVE_FAIL_MSG[] = "Could not save TV configuration on the hub.";

static void waiter_finish(struct waiter *w, int ok) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	if (!ok) {
		worker_reply_err(g_ctx, w->id_raw, "failed", SAVE_FAIL_MSG);
	} else if (w->kind == W_SETTINGS) {
		struct tv *t = tv_by_id(w->tv_id);
		wbuf_printf(&s, "{\"tv\":");
		if (t) wb_tv(&s, t, 0); else wbuf_printf(&s, "null");
		wbuf_printf(&s, "}");
		if (!s.over && s.b) worker_reply_ok(g_ctx, w->id_raw, s.b);
		else worker_reply_err(g_ctx, w->id_raw, "failed", "The TV list is too large to send.");
	} else {
		worker_reply_ok(g_ctx, w->id_raw, w->found ? "{}" : "{\"note\":\"no such TV\"}");
	}
	wbuf_free(&s);
	w->used = 0;
}

static void save_done(unsigned gen, int ok) {
	if (pair.saving && gen >= pair.save_gen) pair_save_done(ok);
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && gen >= waiters[i].gen) waiter_finish(&waiters[i], ok);
}

static struct waiter *waiter_add(const char *id_raw, int kind, unsigned gen, const char *tv_id, int found) {
	for (int i = 0; i < WAITERS; i++) {
		if (waiters[i].used) continue;
		struct waiter *w = &waiters[i];
		memset(w, 0, sizeof *w);
		w->used = 1;
		snprintf(w->id_raw, sizeof w->id_raw, "%s", id_raw);
		w->kind = kind;
		w->gen = gen;
		w->deadline = w_now_ms() + SAVE_WAIT_MS;
		snprintf(w->tv_id, sizeof w->tv_id, "%s", tv_id ? tv_id : "");
		w->found = found;
		return w;
	}
	return NULL;
}

/* ================================================================== hub requests */

static void p_tv_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (wjson_param_str(params, pend, "deviceId", id, cap) < 0 || !id[0])
		wjson_param_str(params, pend, "id", id, cap);
}

static const char *code_for(const char *err) {
	if (strstr(err, "Unknown")) return "invalid";
	if (strstr(err, "No MAC") || strstr(err, "Invalid") || strstr(err, "required")) return "invalid";
	if (strstr(err, "not paired") || strstr(err, "not connected") || strstr(err, "standby") ||
	    strstr(err, "still waking") || strstr(err, "not connected on")) return "unavailable";
	return "failed";
}

static int on_cmd(struct worker_ctx *ctx, const char *id_raw, const struct worker_cmd *cmd) {
	if (!strcmp(cmd->phase, "release")) {
		worker_reply_ok(ctx, id_raw, "{\"outcome\":\"sent\"}");
		return 0;
	}
	struct tv *t = tv_by_id(cmd->device_id);
	int held_before = t ? t->npending : 0;
	char err[160] = "";
	if (tv_execute_cmd(t, cmd->command_id, err, sizeof err) == 0) {
		worker_reply_ok(ctx, id_raw, t && t->npending > held_before ? "{\"outcome\":\"queued\"}"
		                                                             : "{\"outcome\":\"sent\"}");
		if (t) worker_state_dirty(ctx, t->id);
	} else {
		worker_reply_err(ctx, id_raw, code_for(err), err);
	}
	return 0;
}

static void on_state_get(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct wbuf s;
	if (dev[0]) {
		struct tv *t = tv_by_id(dev);
		if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such webOS TV."); return; }
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wb_tv(&s, t, MAX_APPS);
		if (s.over) { wbuf_reset(&s); wb_tv(&s, t, 0); }
	} else {
		static const int limits[] = { MAX_APPS, 24, 8, 0 };
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
			wbuf_reset(&s);
			wbuf_printf(&s, "{\"version\":\"%s\",\"tvs\":[", VERSION);
			int first = 1;
			for (int i = 0; i < MAX_TVS; i++) {
				if (!tvs[i].used) continue;
				if (!first) wbuf_printf(&s, ",");
				wb_tv(&s, &tvs[i], limits[pass]);
				first = 0;
			}
			wbuf_printf(&s, "]}");
			if (!s.over) break;
		}
	}
	if (s.over || !s.b) worker_reply_err(ctx, id_raw, "failed", "The TV list is too large to send.");
	else worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static void pair_json(struct wbuf *s) {
	struct tv *t = pair.tv_id[0] ? tv_by_id(pair.tv_id) : NULL;
	wbuf_printf(s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":",
	            PSTATE[pair.state], pair.tv_id, pair.host);
	wbuf_str(s, pair.name);
	wbuf_printf(s, ",\"paired\":%s,\"error\":", (t && t->client_key[0]) ? "true" : "false");
	wbuf_str(s, pair.error);
	wbuf_printf(s, "}");
}

static void reply_pair(struct worker_ctx *ctx, const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	pair_json(&s);
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static const char MSG_BAD_HOST[] = "Enter the TV's IPv4 address, such as 192.168.1.40.";
static const char MSG_BAD_MAC[] = "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
static const char MSG_BAD_PROTO[] = "proto must be auto, wss, or ws.";
static const char MSG_FULL[] = "This hub already has 8 webOS TVs.";

static void on_pair_start(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char id[TV_ID_MAX] = "", host[32] = "", mac[32] = "", name[65] = "", proto_s[16] = "";
	int ws_p = 0, wss_p = 0;
	p_tv_id(params, pend, id, sizeof id);
	wjson_param_str(params, pend, "host", host, sizeof host);
	wjson_param_str(params, pend, "mac", mac, sizeof mac);
	wjson_param_str(params, pend, "name", name, sizeof name);
	wjson_param_str(params, pend, "proto", proto_s, sizeof proto_s);
	if (wjson_param_int(params, pend, "wsPort", &ws_p) < 0) wjson_param_int(params, pend, "ws_port", &ws_p);
	if (wjson_param_int(params, pend, "wssPort", &wss_p) < 0) wjson_param_int(params, pend, "wss_port", &wss_p);

	struct tv *existing = id[0] ? tv_by_id(id) : NULL;
	if (existing && !host[0]) snprintf(host, sizeof host, "%s", existing->host);
	if (existing && !name[0]) snprintf(name, sizeof name, "%s", existing->name);
	if (existing && !mac[0]) snprintf(mac, sizeof mac, "%s", existing->mac);
	if (existing && ws_p <= 0) ws_p = existing->ws_port;
	if (existing && wss_p <= 0) wss_p = existing->wss_port;

	if (!w_valid_ipv4(host)) { worker_reply_err(ctx, id_raw, "invalid", MSG_BAD_HOST); return; }
	char norm_mac[18] = "";
	if (mac[0] && w_normalize_mac(mac, norm_mac) < 0) { worker_reply_err(ctx, id_raw, "invalid", MSG_BAD_MAC); return; }
	int proto = proto_from_str(proto_s);
	if (proto < 0) { worker_reply_err(ctx, id_raw, "invalid", MSG_BAD_PROTO); return; }
	if (!existing && !tv_by_host(host) && tv_count() >= MAX_TVS) { worker_reply_err(ctx, id_raw, "conflict", MSG_FULL); return; }

	if (pair.c && pair.c->fd >= 0) worker_ws_close(pair.c, "restarted");
	memset(pair.error, 0, sizeof pair.error);
	pair.saving = 0;
	snprintf(pair.tv_id, sizeof pair.tv_id, "%s", existing ? existing->id : "");
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.mac, sizeof pair.mac, "%s", norm_mac);
	snprintf(pair.name, sizeof pair.name, "%s", name[0] ? name : "LG webOS TV");
	w_sanitize_name(pair.name);
	pair.proto = proto;
	pair.tried_fallback = 0;
	pair.ws_port = (ws_p > 0 && ws_p <= 65535) ? ws_p : 0;
	pair.wss_port = (wss_p > 0 && wss_p <= 65535) ? wss_p : 0;
	pair_begin_connect(proto != PROTO_WS);
	reply_pair(ctx, id_raw);
}

static void on_pair_cancel(struct worker_ctx *ctx, const char *id_raw) {
	if (pair.c && pair.c->fd >= 0) worker_ws_close(pair.c, "cancelled");
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
	reply_pair(ctx, id_raw);
}

struct tv_values {
	char id[TV_ID_MAX], host[32], mac[32], name[65], proto_s[16], norm_mac[18];
	int has_mac, has_proto, ws_p, wss_p, proto;
};

static const char *read_values(const char *params, const char *pend, struct tv_values *v) {
	memset(v, 0, sizeof *v);
	p_tv_id(params, pend, v->id, sizeof v->id);
	wjson_param_str(params, pend, "host", v->host, sizeof v->host);
	if (wjson_param_find(params, pend, "mac", NULL)) {
		v->has_mac = 1;
		wjson_param_str(params, pend, "mac", v->mac, sizeof v->mac);
	}
	wjson_param_str(params, pend, "name", v->name, sizeof v->name);
	if (wjson_param_find(params, pend, "proto", NULL)) {
		v->has_proto = 1;
		wjson_param_str(params, pend, "proto", v->proto_s, sizeof v->proto_s);
	}
	if (wjson_param_int(params, pend, "wsPort", &v->ws_p) < 0) wjson_param_int(params, pend, "ws_port", &v->ws_p);
	if (wjson_param_int(params, pend, "wssPort", &v->wss_p) < 0) wjson_param_int(params, pend, "wss_port", &v->wss_p);
	if (v->id[0] && !w_valid_id(v->id, TV_ID_PREFIX, TV_ID_MAX)) return "Invalid webOS TV id.";
	if (!w_valid_ipv4(v->host)) return MSG_BAD_HOST;
	if (v->has_mac && v->mac[0] && w_normalize_mac(v->mac, v->norm_mac) < 0) return MSG_BAD_MAC;
	v->proto = v->has_proto ? proto_from_str(v->proto_s) : PROTO_AUTO;
	if (v->proto < 0) return MSG_BAD_PROTO;
	return NULL;
}

static void on_settings_apply(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	struct tv_values v;
	const char *bad = read_values(params, pend, &v);
	if (bad) { worker_reply_err(ctx, id_raw, "invalid", bad); return; }
	int rev = 0;
	if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		worker_reply_err(ctx, id_raw, "conflict", "The TV settings changed; reload and try again.");
		return;
	}
	struct tv *t = v.id[0] ? tv_by_id(v.id) : NULL;
	int existed = (t != NULL);
	if (!t) for (int i = 0; i < MAX_TVS && !t; i++) if (!tvs[i].used) t = &tvs[i];
	if (!t) { worker_reply_err(ctx, id_raw, "conflict", MSG_FULL); return; }
	int host_changed = existed && strcmp(t->host, v.host) != 0;
	if (!existed) {
		memset(t, 0, sizeof *t);
		if (v.id[0]) snprintf(t->id, sizeof t->id, "%s", v.id);
		else make_tv_id(t->id);
		t->backoff = 1000;
		t->volume = -1;
		t->ws_port = opt_ws_port;
		t->wss_port = opt_wss_port;
	}
	snprintf(t->host, sizeof t->host, "%s", v.host);
	if (v.has_mac) snprintf(t->mac, sizeof t->mac, "%s", v.norm_mac);
	if (v.name[0]) { snprintf(t->name, sizeof t->name, "%s", v.name); w_sanitize_name(t->name); }
	else if (!t->name[0]) snprintf(t->name, sizeof t->name, "LG webOS TV");
	if (v.has_proto || !existed) t->proto = v.proto;
	if (v.ws_p > 0 && v.ws_p <= 65535) t->ws_port = v.ws_p;
	if (v.wss_p > 0 && v.wss_p <= 65535) t->wss_port = v.wss_p;
	t->used = 1;
	worker_state_dirty(ctx, t->id);
	if (host_changed && t->c && t->c->fd >= 0) {
		worker_ws_close(t->c, "host changed");
		if (t->ptr && t->ptr->fd >= 0) worker_ws_close(t->ptr, "host changed");
		t->registered = t->ptr_ready = 0;
		t->backoff = 1000;
		t->next_attempt = 0;
	}
	if (host_changed) {
		/* Possibly a different TV: forget the outputs the old one used. */
		t->sound_output[0] = 0;
		t->nsound_outputs = 0;
	}
	unsigned gen = tvs_request_save();
	if (!waiter_add(id_raw, W_SETTINGS, gen, t->id, 1))
		worker_reply_err(ctx, id_raw, "busy", "The hub is still saving the last change.");
}

static void on_settings_validate(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	struct tv_values v;
	const char *bad = read_values(params, pend, &v);
	if (bad) worker_reply_err(ctx, id_raw, "invalid", bad);
	else worker_reply_ok(ctx, id_raw, "{\"valid\":true}");
}

static void on_settings_get(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such webOS TV."); return; }
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
	            t->id, cfg_revision, t->host, t->mac);
	wbuf_str(&s, t->name);
	wbuf_printf(&s, ",\"proto\":\"%s\",\"wsPort\":%d,\"wssPort\":%d},\"configured\":{\"pairing\":%s}}",
	            PROTO_NAMES[t->proto], t->ws_port > 0 ? t->ws_port : opt_ws_port,
	            t->wss_port > 0 ? t->wss_port : opt_wss_port, t->client_key[0] ? "true" : "false");
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static void on_unpair(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[TV_ID_MAX] = "";
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { worker_reply_ok(ctx, id_raw, "{\"note\":\"no such TV\"}"); return; }
	if (t->c) { worker_ws_close(t->c, "forgotten"); free(t->c); }
	if (t->ptr) { worker_ws_close(t->ptr, "forgotten"); free(t->ptr); }
	logmsg("forgot TV %s (%s)", t->id, t->name);
	worker_state_forget(ctx, dev);
	w_secure_zero(t, sizeof *t);
	unsigned gen = tvs_request_save();
	if (!waiter_add(id_raw, W_UNPAIR, gen, dev, 1))
		worker_reply_err(ctx, id_raw, "busy", "The hub is still saving the last change.");
}

static void on_action(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char action[24] = "", dev[TV_ID_MAX] = "";
	wjson_str(params, pend, "action", action, sizeof action);
	if (action[0] && strcmp(action, "refresh_choices") != 0) {
		worker_reply_err(ctx, id_raw, "unsupported", "Unknown action.");
		return;
	}
	p_tv_id(params, pend, dev, sizeof dev);
	struct tv *t = tv_by_id(dev);
	if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such webOS TV."); return; }
	if (!t->registered || !t->c || t->c->fd < 0) {
		worker_reply_err(ctx, id_raw, "unavailable", "The TV is not connected. Turn it on first.");
		return;
	}
	tv_request_metadata(t);
	struct wbuf s;
	wbuf_init(&s, WORKER_FRAME_MAX - 128);
	wbuf_printf(&s, "{\"tv\":");
	wb_tv(&s, t, MAX_APPS);
	wbuf_printf(&s, "}");
	if (s.over) {
		wbuf_reset(&s);
		wbuf_printf(&s, "{\"tv\":");
		wb_tv(&s, t, 0);
		wbuf_printf(&s, "}");
	}
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	g_ctx = ctx;
	vault_load_start(ctx);
	return 0;
}

static int on_rpc(struct worker_ctx *ctx, const char *id_raw, const char *method,
                  const char *params, size_t params_len) {
	const char *pend = params + params_len;
	if (!strcmp(method, "state.get")) on_state_get(ctx, id_raw, params, pend);
	else if (!strcmp(method, "pair.start")) on_pair_start(ctx, id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(ctx, id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(ctx, id_raw);
	else if (!strcmp(method, "pair.submit"))
		worker_reply_err(ctx, id_raw, "unsupported", "LG TVs are accepted on the TV; there is no code to enter.");
	else if (!strcmp(method, "settings.get")) on_settings_get(ctx, id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(ctx, id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(ctx, id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(ctx, id_raw, params, pend);
	else if (!strcmp(method, "action")) on_action(ctx, id_raw, params, pend);
	else if (!strncmp(method, "discover.", 9))
		worker_reply_err(ctx, id_raw, "unsupported", "LG webOS TVs are added by their IPv4 address.");
	else return -1;
	return 0;
}

/* ================================================================== state.changed events */

static const char *power_of(const struct tv *t) {
	if (!t->registered) return "unknown";
	return t->standby ? "standby" : "on";
}

static void emit_states(struct worker_ctx *ctx) {
	if (!worker_ready_sent(ctx) || worker_minor(ctx) < 1) return;
	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;
		char buf[640];
		struct wbuf s;
		wbuf_init_fixed(&s, buf, sizeof buf);
		int connected = t->registered && !t->standby;
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		                "\"on\":%s,\"mute\":%s,\"muted\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\"",
		            t->id, t->registered ? "true" : "false", t->registered ? "true" : "false",
		            connected ? "true" : "false", t->muted ? "true" : "false", t->muted ? "true" : "false",
		            t->client_key[0] ? "true" : "false", connected ? "true" : "false", power_of(t));
		if (t->volume >= 0) wbuf_printf(&s, ",\"volume\":%d", t->volume);
		wbuf_printf(&s, ",\"keysSent\":%lu,\"connects\":%lu,\"host\":\"%s\",\"proto\":\"%s\"",
		            t->cmds, t->connects, t->host, PROTO_NAMES[t->proto]);
		if (t->mac[0]) wbuf_printf(&s, ",\"mac\":\"%s\"", t->mac);
		if (t->active_input[0]) { wbuf_printf(&s, ",\"input\":"); wbuf_str(&s, t->active_input); }
		wbuf_printf(&s, ",\"name\":");
		wbuf_str(&s, t->name);
		wbuf_printf(&s, ",\"error\":");
		wbuf_str(&s, !t->registered ? t->last_err : "");
		wbuf_printf(&s, "}");
		if (!s.over) worker_emit_state_changed(ctx, t->id, buf);
	}
}

static void on_tick(struct worker_ctx *ctx, uint64_t now_u64) {
	int64_t now = (int64_t)now_u64;
	g_ctx = ctx;

	for (int i = 0; i < MAX_TVS; i++) {
		struct tv *t = &tvs[i];
		if (!t->used) continue;

		if (t->waking_until && (!t->registered || t->standby) && t->mac[0]) {
			if (now >= t->waking_until) {
				t->waking_until = 0;
				if (t->npending)
					logmsg("TV %s: dropped %d held command(s): it did not wake", t->id, t->npending);
				t->npending = 0;
			} else if (now - t->last_wol >= WOL_REPEAT_MS) {
				send_wol(t->mac);
				t->last_wol = now;
			}
		}

		if (t->client_key[0] && (!t->c || t->c->fd < 0) && now >= t->next_attempt &&
		    !(pair.saving && !strcmp(pair.tv_id, t->id))) {
			tv_connect(t);
		}
		if (t->c && t->c->fd >= 0) {
			if (t->c->ws_up && now - t->c->last_ping >= WS_PING_MS) {
				worker_ws_send_ping(t->c, "ping", 4);
				t->c->last_ping = now;
			}
			if (now - t->c->last_rx >= WS_QUIET_MS) {
				tv_lost(t, "TV stopped responding");
			} else if (!t->registered && now - t->c->started >= PAIR_CONNECT_TIMEOUT_MS) {
				tv_lost(t, "connect/register timed out");
			}
		}
	}

	if (pair.state == P_CONNECTING || (pair.state == P_PROMPT && !pair.saving)) {
		int64_t limit = (pair.state == P_PROMPT) ? PAIR_PROMPT_TIMEOUT_MS : PAIR_CONNECT_TIMEOUT_MS;
		if (now - pair.started >= limit) {
			if (pair.state == P_CONNECTING && pair.proto == PROTO_AUTO &&
			    pair.c && pair.c->use_tls && !pair.tried_fallback) {
				pair.tried_fallback = 1;
				pair_begin_connect(0);
			} else {
				pair_fail(P_FAILED, pair.state == P_PROMPT
				                    ? "Timed out waiting for Accept on the TV."
				                    : "Timed out connecting to the TV.");
			}
		}
	}

	vault_load_start(ctx);
	if (save_req_gen && !save_inflight_gen) kick_save();
	for (int i = 0; i < WAITERS; i++)
		if (waiters[i].used && now >= waiters[i].deadline) waiter_finish(&waiters[i], 0);
	emit_states(ctx);
}

static const struct worker_ops webos_ops = {
	.plugin_id = "com.melodious.webos",
	.on_hello = on_hello,
	.on_cmd = on_cmd,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.poll_ms = 100,
};

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--ws-port") && i + 1 < argc) opt_ws_port = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--wss-port") && i + 1 < argc) opt_wss_port = atoi(argv[++i]);
	}
	worker_set_verbose(opt_verbose);
	return worker_run(argc, argv, &webos_ops, NULL);
}
