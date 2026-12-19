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
 * The hub speaks framed JSON on fd 3 (docs/PLUGINS.md), hosted by the
 * plugin-worker SDK (worker_runtime/http/ssdp/json/util). Everything
 * here is a single poll loop: one hub job at a time, each job a small
 * state machine over one non-blocking HTTP transaction or one brokered
 * call (vault / Wake-on-LAN / ARP), so health and discovery always answer.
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
#define MAX_TVS 8
#define SONY_PORT 80
#define HTTP_RESP_MAX WORKER_HTTP_DEFAULT_MAX_RESP
#define MAX_CODES 80
#define MAX_INPUTS 8
#define PSK_MAX 64
#define DEVICES_KEY "devices.v1"
#define HTTP_TIMEOUT_MS 2000
#define POWERON_TIMEOUT_MS 1200
#define DISCOVER_MS 2500
#define QUEUE_MAX 16
#define MAX_FOUND 16

static const char *const SSDP_TARGETS[] = {
	"urn:schemas-sony-com:service:ScalarWebAPI:1",
};

static void logmsg(const char *fmt, ...) {
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "sony: %s\n", buf);
	fflush(stderr);
}

static uint32_t next_u32(struct worker_ctx *ctx) {
	uint32_t v = 0;
	w_prng_bytes(worker_prng(ctx), (unsigned char *)&v, sizeof v);
	return v;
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

/* A secret field: a plain string, or the hub's {"secret":"…"} wrapper.
 * {"configured":true} leaves out empty (keep the stored secret). */
static int secret_from(const char *obj, const char *oend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_find(obj, oend, key, &ve);
	if (!v) return -1;
	if (*v == '"') return wjson_decode_str(v, ve, out, cap);
	if (*v == '{') return wjson_str(v, ve, "secret", out, cap);
	return -1;
}

static int cfg_secret(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *cve = NULL, *cfg = wjson_find(params, pend, "configuration", &cve);
	if (cfg) {
		const char *vve = NULL, *vals = wjson_find(cfg, cve, "values", &vve);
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
static int vault_loaded;

static void sanitize_text(char *s, size_t cap) {
	w_sanitize_name(s);
	size_t n = strlen(s);
	/* collapse runs of spaces, trim ends */
	size_t o = 0;
	int last_space = 1;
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
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].id, id)) return &tvs[i];
	return NULL;
}

static struct sony *sony_by_host(const char *host) {
	if (!host || !host[0]) return NULL;
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].host, host)) return &tvs[i];
	return NULL;
}

static struct sony *sony_by_serial(const char *serial) {
	if (!serial || !serial[0]) return NULL;
	for (int i = 0; i < MAX_TVS; i++)
		if (tvs[i].used && !strcmp(tvs[i].serial, serial)) return &tvs[i];
	return NULL;
}

static int sony_count(void) {
	int n = 0;
	for (int i = 0; i < MAX_TVS; i++) n += tvs[i].used ? 1 : 0;
	return n;
}

static void make_sony_id(struct worker_ctx *ctx, const char *serial, char out[24]) {
	uint32_t h = serial && serial[0] ? w_fnv1a(serial) : next_u32(ctx);
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "sony%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct sony *t = sony_by_id(out);
		if (!t) return;
		if (serial && serial[0] && !strcmp(t->serial, serial)) return;
		if (tries > 60) { snprintf(out, 24, "sony%08x", (unsigned)next_u32(ctx)); return; }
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

static void wbuf_sony(struct wbuf *s, const struct sony *r, int with_inputs) {
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", r->id);
	wbuf_str(s, r->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"serial\":", r->host, r->mac);
	wbuf_str(s, r->serial);
	wbuf_printf(s, ",\"paired\":%s,\"connected\":%s,\"reachable\":%s,\"power\":",
	            r->psk[0] ? "true" : "false",
	            r->reachable ? "true" : "false", r->reachable ? "true" : "false");
	wbuf_str(s, r->power);
	wbuf_printf(s, ",\"input\":");
	wbuf_str(s, r->input);
	wbuf_printf(s, ",\"volume\":%d,\"muted\":%s,\"keysSent\":%lu,\"vendor\":\"Sony\",\"model\":",
	            r->volume, r->muted > 0 ? "true" : "false", r->keys_sent);
	wbuf_str(s, r->model);
	wbuf_printf(s, ",\"error\":");
	wbuf_str(s, r->last_err);
	wbuf_printf(s, ",\"inputCount\":%d,\"inputs\":[", r->ninputs);
	if (with_inputs) {
		for (int i = 0; i < r->ninputs; i++) {
			wbuf_printf(s, "%s{\"slot\":\"%s\",\"uri\":", i ? "," : "", r->inputs[i].slot);
			wbuf_str(s, r->inputs[i].uri);
			wbuf_printf(s, ",\"title\":");
			wbuf_str(s, r->inputs[i].title);
			wbuf_printf(s, "}");
		}
	}
	wbuf_printf(s, "]}");
}

static void reply_result_buf(struct worker_ctx *ctx, const char *req_id, struct wbuf *s) {
	if (s->over || !s->b) {
		worker_reply_err(ctx, req_id, "failed", "The list is too large to send.");
		return;
	}
	worker_reply_ok(ctx, req_id, s->b);
}

static void emit_state_changed(struct worker_ctx *ctx, const struct sony *r) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"power\":",
	            r->id, r->reachable ? "true" : "false");
	wbuf_str(&s, r->power);
	wbuf_printf(&s, ",\"input\":");
	wbuf_str(&s, r->input);
	wbuf_printf(&s, ",\"volume\":%d,\"muted\":%s,\"keysSent\":%lu,\"error\":",
	            r->volume, r->muted > 0 ? "true" : "false", r->keys_sent);
	wbuf_str(&s, r->last_err);
	wbuf_printf(&s, "}");
	if (!s.over && s.b) worker_emit_state_changed_now(ctx, s.b);
	wbuf_free(&s);
}

/* Serialize the device table as TSV lines. Field order is the vault
 * format: id, host, mac, name, serial, model, psk ("-" when unset). The
 * vault record itself is the hub's 0600 store; the PSK is never logged
 * or returned over IPC except as {"configured":…}. */
static char *devices_serialize(size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	for (int i = 0; i < MAX_TVS; i++) {
		if (!tvs[i].used) continue;
		wbuf_printf(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", tvs[i].id, tvs[i].host, tvs[i].mac,
		            tvs[i].name, tvs[i].serial, tvs[i].model,
		            tvs[i].psk[0] ? tvs[i].psk : "-");
	}
	if (s.over || !s.b) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

static char *codes_serialize(const struct sony *r, size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	for (int i = 0; i < r->ncodes; i++)
		wbuf_printf(&s, "%s\t%s\n", r->codes[i].name, r->codes[i].code);
	if (s.over || !s.b) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

static char *inputs_serialize(const struct sony *r, size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	for (int i = 0; i < r->ninputs; i++)
		wbuf_printf(&s, "%s\t%s\t%s\n", r->inputs[i].slot, r->inputs[i].uri, r->inputs[i].title);
	if (s.over || !s.b) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

/* ---- HTTP client (one transaction at a time, via worker_http) ---- */
static struct worker_http H;
static int http_status;
static char http_body[HTTP_RESP_MAX + 1];
static int http_failed_pending;

static void http_done_dispatch(struct worker_ctx *ctx);

static void http_on_done(void *owner, const struct worker_http_resp *resp) {
	struct worker_ctx *ctx = owner;
	http_status = (resp->err == WORKER_HTTP_OK) ? resp->status : 0;
	http_body[0] = 0;
	if (resp->body && resp->body_len > 0 && http_status > 0) {
		size_t take = resp->body_len < HTTP_RESP_MAX ? resp->body_len : HTTP_RESP_MAX;
		memcpy(http_body, resp->body, take);
		http_body[take] = 0;
	}
	http_done_dispatch(ctx);
}

/* One Sony HTTP transaction: POST with the PSK header. For REST the
 * body is JSON-RPC; for IRCC it is the SOAP envelope and content_type /
 * soapaction describe it. The PSK goes only into this request buffer,
 * never into a log line. */
static void http_post_sony(struct worker_ctx *ctx, const char *host, const char *path,
                           const char *body, const char *content_type,
                           const char *soapaction, const char *psk, int timeout_ms) {
	struct worker_http_header hdrs[4];
	size_t nh = 0;
	hdrs[nh++] = (struct worker_http_header){ "User-Agent", "Melodious/" VERSION };
	hdrs[nh++] = (struct worker_http_header){ "Accept", "*/*" };
	if (soapaction && soapaction[0])
		hdrs[nh++] = (struct worker_http_header){ "SOAPACTION", soapaction };
	if (psk && psk[0])
		hdrs[nh++] = (struct worker_http_header){ "X-Auth-PSK", psk };
	struct worker_http_req req = {
		.method = "POST",
		.addr = host,
		.port = SONY_PORT,
		.host_hdr = "sony",
		.path = path,
		.headers = hdrs,
		.nheaders = nh,
		.content_type = content_type,
		.body = body,
		.body_len = strlen(body),
		.send_content_length = 1,
		.timeout_ms = timeout_ms,
		.max_resp = HTTP_RESP_MAX,
	};
	http_failed_pending = 0;
	http_status = 0;
	http_body[0] = 0;
	if (worker_http_start(&H, ctx, &req, http_on_done, ctx) < 0)
		http_failed_pending = 1;
}

/* JSON-RPC POST to /sony/<service>. params_json is the params array
 * contents already built by the caller (e.g. "[{\"status\":true}]"). */
static void sony_rest(struct worker_ctx *ctx, const char *host, const char *psk,
                      const char *service, const char *method,
                      const char *params_json, int timeout_ms) {
	char body[1024];
	char path[64];
	snprintf(path, sizeof path, "/sony/%s", service);
	snprintf(body, sizeof body, "{\"method\":\"%s\",\"params\":%s,\"id\":1,\"version\":\"1.0\"}",
	         method, params_json && params_json[0] ? params_json : "[]");
	http_post_sony(ctx, host, path, body, "application/json", NULL, psk, timeout_ms);
}

/* IRCC button press: POST /sony/ircc with the base64 code the TV itself
 * reported from getRemoteControllerInfo. Path case matters on some
 * models; the lowercase form is the documented one. */
static void sony_ircc(struct worker_ctx *ctx, const char *host, const char *psk,
                      const char *code, int timeout_ms) {
	char body[512];
	snprintf(body, sizeof body,
	         "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	         "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
	         "<s:Body><u:X_SendIRCC xmlns:u=\"urn:schemas-sony-com:service:IRCC:1\">"
	         "<IRCCCode>%s</IRCCCode></u:X_SendIRCC></s:Body></s:Envelope>", code);
	http_post_sony(ctx, host, "/sony/ircc", body, "text/xml; charset=UTF-8",
	               "\"urn:schemas-sony-com:service:IRCC:1#X_SendIRCC\"", psk, timeout_ms);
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
	if (wjson_str(o, end, "macAddr", v, sizeof v) == 0 && v[0]) {
		char norm[18];
		if (w_normalize_mac(v, norm) == 0 && norm[0]) snprintf(r->mac, sizeof r->mac, "%s", norm);
	}
	if (wjson_str(o, end, "serial", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		snprintf(r->serial, sizeof r->serial, "%s", v);
	}
	if (wjson_str(o, end, "model", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		snprintf(r->model, sizeof r->model, "%s", v);
	} else if (wjson_str(o, end, "product", v, sizeof v) == 0 && v[0]) {
		sanitize_text(v, sizeof v);
		if (!r->model[0]) snprintf(r->model, sizeof r->model, "%s", v);
	}
}

/* getRemoteControllerInfo: result[1] is [{"name":…,"value":…}, …].
 * Only wanted names are kept, first report wins (aliases share codes). */
static int parse_remote_info(struct sony *r, const char *body) {
	const char *body_end = body + strlen(body);
	const char *p = result_from(body);
	int n = 0;
	while (n < MAX_CODES) {
		const char *np = strstr(p, "\"name\"");
		if (!np) break;
		const char *colon = strchr(np + 6, ':');
		if (!colon) break;
		char name[32];
		if (wjson_decode_str(wjson_skip_ws(colon + 1, body_end), body_end, name, sizeof name) < 0) break;
		const char *vp = strstr(colon, "\"value\"");
		const char *next_name = strstr(colon, "\"name\"");
		if (!vp || (next_name && next_name < vp)) { p = colon + 1; continue; }
		const char *vcolon = strchr(vp + 7, ':');
		if (!vcolon) break;
		char code[40];
		if (wjson_decode_str(wjson_skip_ws(vcolon + 1, body_end), body_end, code, sizeof code) < 0) {
			p = vcolon + 1;
			continue;
		}
		p = vcolon + 1;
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
		wjson_str(o, end, "uri", uri, sizeof uri);
		wjson_str(o, end, "title", title, sizeof title);
		wjson_str(o, end, "label", label, sizeof label);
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
	if (wjson_str(o, end, "status", v, sizeof v) < 0 || !v[0]) return 0;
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
		wjson_str(o, end, "target", target, sizeof target);
		wjson_int(o, end, "volume", &vol);
		wjson_bool(o, end, "mute", &mute);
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
	wjson_str(o, end, "uri", uri, sizeof uri);
	wjson_str(o, end, "title", title, sizeof title);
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
static struct worker_ssdp ssdp;
static struct {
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

static void ssdp_on_reply(void *owner, const struct worker_ssdp_reply *reply) {
	(void)owner;
	if (reply->location_ip && reply->location_ip[0])
		found_add(reply->location_ip, "");
}

static void reply_discover(struct worker_ctx *ctx, const char *req_id) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"searching\":%s,\"found\":[", worker_ssdp_active(&ssdp) ? "true" : "false");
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
		wbuf_printf(&s, "%s{\"name\":", first ? "" : ",");
		wbuf_str(&s, disc.found[i].name);
		wbuf_printf(&s, ",\"host\":\"%s\",\"serial\":", disc.found[i].host);
		wbuf_str(&s, disc.found[i].serial);
		wbuf_printf(&s, ",\"paired\":\"%s\"}", paired);
		first = 0;
	}
	wbuf_printf(&s, "]}");
	reply_result_buf(ctx, req_id, &s);
	wbuf_free(&s);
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
struct queued_req {
	char id_raw[24];
	char method[40];
	char *params;
	size_t params_len;
};

static struct job job;
static struct queued_req queue_reqs[QUEUE_MAX];
static int queue_n;

static void job_clear(void) {
	memset(&job, 0, sizeof job);
	job.kind = J_NONE;
	job.stage = ST_START;
	job.revision = -1;
}

static void job_reply_error(struct worker_ctx *ctx, const char *code, const char *msg) {
	worker_reply_err(ctx, job.id_raw, code, msg);
}

static void job_reply_result(struct worker_ctx *ctx, const char *obj) {
	worker_reply_ok(ctx, job.id_raw, obj);
}

static void job_step(struct worker_ctx *ctx);
static void save_chain_start(struct worker_ctx *ctx, const char *dev, const int *ops, int nops);

/* Vault save chain: a short op list run one brokered call at a time in
 * ST_SAVE; when it drains, the owning job finishes (save_done below). */
enum { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS, DEL_CODES, DEL_INPUTS };
static int save_ops[4];
static int save_nops, save_idx;
static char save_dev[24];

static void save_chain_start(struct worker_ctx *ctx, const char *dev, const int *ops, int nops) {
	snprintf(save_dev, sizeof save_dev, "%s", dev);
	save_nops = nops > 4 ? 4 : nops;
	for (int i = 0; i < save_nops; i++) save_ops[i] = ops[i];
	save_idx = 0;
	job.stage = ST_SAVE;
	job_step(ctx);
}

static void save_step(struct worker_ctx *ctx);

static void save_cb(struct worker_ctx *ctx, int ok, const char *key,
                    const void *data, size_t len, void *user) {
	(void)ok; (void)key; (void)data; (void)len; (void)user;
	save_step(ctx);
}

static int save_send_op(struct worker_ctx *ctx, int op) {
	struct sony *r = sony_by_id(save_dev);
	size_t len = 0;
	char *data = NULL;
	char key[40] = "";
	unsigned seq = 0;
	switch (op) {
		case SAVE_DEVICES:
			data = devices_serialize(&len);
			if (!data) return -1;
			seq = worker_vault_set(ctx, DEVICES_KEY, data, len, save_cb, ctx);
			w_secure_zero(data, len);
			free(data);
			return seq ? 0 : -1;
		case SAVE_CODES:
			if (!r) return -1;
			codes_key(r, key, sizeof key);
			data = codes_serialize(r, &len);
			if (!data) return -1;
			seq = worker_vault_set(ctx, key, data, len, save_cb, ctx);
			free(data);
			return seq ? 0 : -1;
		case SAVE_INPUTS:
			if (!r) return -1;
			inputs_key(r, key, sizeof key);
			data = inputs_serialize(r, &len);
			if (!data) return -1;
			seq = worker_vault_set(ctx, key, data, len, save_cb, ctx);
			free(data);
			return seq ? 0 : -1;
		case DEL_CODES:
		case DEL_INPUTS: {
			struct sony tmp;
			memset(&tmp, 0, sizeof tmp);
			snprintf(tmp.id, sizeof tmp.id, "%s", save_dev);
			if (op == DEL_CODES) codes_key(&tmp, key, sizeof key);
			else inputs_key(&tmp, key, sizeof key);
			seq = worker_vault_delete(ctx, key, save_cb, ctx);
			return seq ? 0 : -1;
		}
	}
	return -1;
}

static void pair_finish(void);
static void refresh_reply(struct worker_ctx *ctx);

static void save_done_dispatch(struct worker_ctx *ctx) {
	switch (job.kind) {
		case J_PAIR: pair_finish(); return;
		case J_REFRESH: refresh_reply(ctx); return;
		case J_SEND:
			/* adoption save finished; restart the send */
			job.stage = ST_START;
			job_step(ctx);
			return;
		case J_SETTINGS_APPLY:
		case J_UNPAIR:
			job_reply_result(ctx, "{}");
			job_clear();
			return;
		default:
			job_clear();
			return;
	}
}

static void save_step(struct worker_ctx *ctx) {
	while (worker_minor(ctx) >= 1 && save_idx < save_nops) {
		if (save_send_op(ctx, save_ops[save_idx++]) == 0) return;
	}
	save_nops = 0;
	save_done_dispatch(ctx);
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
static void send_step(struct worker_ctx *ctx);
static void pair_step(struct worker_ctx *ctx);
static void refresh_step(struct worker_ctx *ctx);
static void state_one_step(struct worker_ctx *ctx);

static void job_step(struct worker_ctx *ctx) {
	if (job.kind == J_NONE) return;
	if (job.stage == ST_SAVE) { save_step(ctx); return; }
	switch (job.kind) {
		case J_SEND: send_step(ctx); break;
		case J_PAIR: pair_step(ctx); break;
		case J_REFRESH: refresh_step(ctx); break;
		case J_STATE_ONE: state_one_step(ctx); break;
		case J_SETTINGS_APPLY: {
			static const int ops[] = { SAVE_DEVICES };
			save_chain_start(ctx, job.dev, ops, 1);
			break;
		}
		case J_UNPAIR: {
			static const int ops[] = { SAVE_DEVICES, DEL_CODES, DEL_INPUTS };
			save_chain_start(ctx, job.dev, ops, 3);
			break;
		}
		default: job_clear(); break;
	}
}

static void send_sent(struct worker_ctx *ctx, struct sony *r) {
	r->reachable = 1;
	r->keys_sent++;
	r->last_err[0] = 0;
	job_reply_result(ctx, "{\"outcome\":\"sent\"}");
	emit_state_changed(ctx, r);
	job_clear();
}

static void send_fail(struct worker_ctx *ctx, struct sony *r, const char *code, const char *msg) {
	if (r) set_err(r, msg);
	job_reply_error(ctx, code, msg);
	job_clear();
}

static void send_start_ircc(struct worker_ctx *ctx, struct sony *r, const char *ircc_name) {
	const char *code = code_for(r, ircc_name);
	if (!code || !code[0]) {
		send_fail(ctx, r, "unavailable", MSG_NOCODE);
		return;
	}
	sony_ircc(ctx, r->host, r->psk, code, HTTP_TIMEOUT_MS);
	job.stage = ST_HTTP2;
}

static void wol_cb(struct worker_ctx *ctx, int ok, const char *key,
                   const void *data, size_t len, void *user) {
	(void)key; (void)data; (void)len; (void)user;
	if (job.kind != J_SEND || job.stage != ST_BROKER1) return;
	job.wol_sent = ok;
	job.sub = 1;
	job_step(ctx);
}

/* One send sequence. job.sub walks multi-call commands:
 *   poweron: 0 wol (broker) -> 1 getPowerStatus -> 2 setPowerStatus -> 3 IRCC WakeUp
 *   mute:    0 getVolumeInformation -> 1 setAudioMute -> 2 IRCC Mute
 *   volume:  0 setAudioVolume -> 1 IRCC VolumeUp/Down
 *   inputs:  0 setPlayContent -> 1 IRCC fallback
 *   ircc:    0 IRCC */
static void send_step(struct worker_ctx *ctx) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && w_valid_ipv4(job.cfg_host)) {
			r = tv_new(job.dev);
			if (!r) { job_reply_error(ctx, "failed", "This hub already has 8 Sony TVs."); job_clear(); return; }
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.cfg_mac);
			if (valid_psk(job.cfg_psk)) snprintf(r->psk, sizeof r->psk, "%s", job.cfg_psk);
			if (job.cfg_name[0]) {
				snprintf(r->name, sizeof r->name, "%s", job.cfg_name);
				sanitize_text(r->name, sizeof r->name);
			}
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sony Bravia");
			static const int ops[] = { SAVE_DEVICES };
			save_chain_start(ctx, job.dev, ops, 1);
			return;
		}
		if (!r) { job_reply_error(ctx, "invalid", "No such Sony TV device."); job_clear(); return; }
		if (!strcmp(job.phase, "release")) { send_sent(ctx, r); return; }
		/* fall through to ST_HTTP1 entry below */
	} else if (job.stage != ST_HTTP1 && job.stage != ST_BROKER1) {
		job_clear();
		return;
	}
	/* ST_HTTP1 entry: start this step's HTTP call once. */
	if (job.scratch_host[0]) { job_clear(); return; }
	snprintf(job.scratch_host, sizeof job.scratch_host, "1");
	const char *norm = job.cmd_norm;
	if (!strcmp(norm, "poweron")) {
		if (job.sub == 0 && r->mac[0] && worker_minor(ctx) >= 1) {
			if (worker_wol(ctx, r->mac, NULL, wol_cb, ctx) == 0) {
				job.stage = ST_BROKER1;
				job.scratch_host[0] = 0;
				return;
			}
		}
		job.sub = 1;
		sony_rest(ctx, r->host, r->psk, "system", "getPowerStatus", "[]", POWERON_TIMEOUT_MS);
	} else if (!strcmp(norm, "poweroff")) {
		sony_rest(ctx, r->host, r->psk, "system", "setPowerStatus", "[{\"status\":false}]", HTTP_TIMEOUT_MS);
	} else if (!strcmp(norm, "volumeup") || !strcmp(norm, "volumedown")) {
		char params[96];
		snprintf(params, sizeof params, "[{\"target\":\"speaker\",\"volume\":\"%s1\"}]",
		         norm[6] == 'u' ? "+" : "-");
		sony_rest(ctx, r->host, r->psk, "audio", "setAudioVolume", params, HTTP_TIMEOUT_MS);
	} else if (!strcmp(norm, "mute")) {
		sony_rest(ctx, r->host, r->psk, "audio", "getVolumeInformation", "[]", HTTP_TIMEOUT_MS);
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
			send_start_ircc(ctx, r, code_for(r, "TvAntennaCable") ? "TvAntennaCable" :
			                        code_for(r, "Tv") ? "Tv" : "Digital");
			return;
		}
		snprintf(job.scratch_host, sizeof job.scratch_host, "%s", uri);
		char params[160];
		struct wbuf s;
		wbuf_init_fixed(&s, params, sizeof params);
		wbuf_printf(&s, "[{\"uri\":");
		wbuf_str(&s, uri);
		wbuf_printf(&s, "}]");
		sony_rest(ctx, r->host, r->psk, "avContent", "setPlayContent", s.over ? "[{\"uri\":\"\"}]" : params, HTTP_TIMEOUT_MS);
	} else {
		const struct ircc_cmd *ic = ircc_lookup(norm);
		if (!ic) { job_reply_error(ctx, "invalid", "Unknown Sony command."); job_clear(); return; }
		send_start_ircc(ctx, r, ic->ircc);
		return;
	}
	job.stage = ST_HTTP2;
}

static void send_http_done(struct worker_ctx *ctx) {
	struct sony *r = sony_by_id(job.dev);
	const char *norm = job.cmd_norm;
	int status = http_status;
	if (!r) { job_clear(); return; }
	int http_ok = status >= 200 && status < 300;
	if (rest_auth_fail(status)) { send_fail(ctx, r, "unavailable", MSG_AUTH); return; }
	/* IRCC completion (no REST envelope to check) */
	if (job.sub == 9 || (ircc_lookup(norm) && job.sub == 0 && !is_rest_cmd(norm))) {
		if (http_ok) send_sent(ctx, r);
		else if (status == 0) { r->reachable = 0; send_fail(ctx, r, "unavailable", MSG_UNREACHABLE); }
		else send_fail(ctx, r, "failed", "The TV didn't accept that button. It may not be available right now.");
		return;
	}
	if (!strcmp(norm, "poweron")) {
		char pw[12] = "";
		if (job.sub == 1) {
			if (parse_power_status(http_body, pw, sizeof pw) && !strcmp(pw, "on")) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(ctx, r);
				return;
			}
			job.sub = 2;
			job.scratch_host[0] = 0;
			sony_rest(ctx, r->host, r->psk, "system", "setPowerStatus", "[{\"status\":true}]", POWERON_TIMEOUT_MS);
			job.stage = ST_HTTP2;
			return;
		}
		if (job.sub == 2) {
			if (http_ok && rest_ok(http_body)) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(ctx, r);
				return;
			}
			if (code_for(r, "WakeUp")) {
				job.sub = 3;
				job.scratch_host[0] = 0;
				send_start_ircc(ctx, r, "WakeUp");
				return;
			}
			if (job.wol_sent) {
				snprintf(r->power, sizeof r->power, "on");
				send_sent(ctx, r);
				return;
			}
			send_fail(ctx, r, "unavailable", MSG_WAKE);
			return;
		}
		/* sub 3: IRCC WakeUp answered */
		if (http_ok || job.wol_sent) {
			snprintf(r->power, sizeof r->power, "on");
			send_sent(ctx, r);
			return;
		}
		send_fail(ctx, r, "unavailable", MSG_WAKE);
		return;
	}
	if (!strcmp(norm, "poweroff")) {
		if ((http_ok && rest_ok(http_body)) || strstr(http_body, "not power-on")) {
			snprintf(r->power, sizeof r->power, "off");
			send_sent(ctx, r);
			return;
		}
		if (status == 0) r->reachable = 0;
		send_fail(ctx, r, "unavailable", MSG_UNREACHABLE);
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
				send_sent(ctx, r);
				return;
			}
			const char *fb = norm[6] == 'u' ? "VolumeUp" : "VolumeDown";
			if (code_for(r, fb)) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(ctx, r, fb);
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(ctx, r, "unavailable", MSG_UNREACHABLE);
			return;
		}
		send_sent(ctx, r);
		return;
	}
	if (!strcmp(norm, "mute")) {
		if (job.sub == 0) {
			if (http_ok && rest_ok(http_body)) parse_volume_info(r, http_body);
			if (r->muted >= 0) {
				job.sub = 1;
				job.scratch_host[0] = 0;
				sony_rest(ctx, r->host, r->psk, "audio", "setAudioMute",
				          r->muted ? "[{\"status\":false}]" : "[{\"status\":true}]",
				          HTTP_TIMEOUT_MS);
				job.stage = ST_HTTP2;
				return;
			}
			if (code_for(r, "Mute")) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(ctx, r, "Mute");
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(ctx, r, "unavailable", MSG_UNREACHABLE);
			return;
		}
		if (job.sub == 1 && http_ok && rest_ok(http_body)) {
			r->muted = r->muted ? 0 : 1;
			send_sent(ctx, r);
			return;
		}
		/* toggle code fallback after a refused REST mute, else sent */
		if (job.sub == 1 && code_for(r, "Mute")) {
			job.sub = 9;
			job.scratch_host[0] = 0;
			send_start_ircc(ctx, r, "Mute");
			return;
		}
		send_sent(ctx, r);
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
			send_sent(ctx, r);
			return;
		}
		if (job.sub == 0 && strstr(http_body, "not power-on")) {
			send_fail(ctx, r, "unavailable", MSG_OFF);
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
					send_start_ircc(ctx, r, fb);
					return;
				}
			}
			if (fb && code_for(r, fb)) {
				job.sub = 9;
				job.scratch_host[0] = 0;
				send_start_ircc(ctx, r, fb);
				return;
			}
			if (status == 0) r->reachable = 0;
			send_fail(ctx, r, "unavailable", status == 0 ? MSG_UNREACHABLE :
			          "The TV refused that input. It may be off; use Power On first.");
			return;
		}
		send_sent(ctx, r);
		return;
	}
}

/* state.get for one device: power, then (when on) volume and input. */
static void state_one_step(struct worker_ctx *ctx) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Sony TV device."); job_clear(); return; }
		sony_rest(ctx, r->host, r->psk, "system", "getPowerStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		char pw[12] = "";
		if (rest_auth_fail(http_status)) {
			r->reachable = 0;
			set_err(r, MSG_AUTH);
		} else if (http_status >= 200 && http_status < 300 && parse_power_status(http_body, pw, sizeof pw)) {
			r->reachable = 1;
			r->last_err[0] = 0;
			snprintf(r->power, sizeof r->power, "%s", pw);
			if (!strcmp(pw, "on")) {
				sony_rest(ctx, r->host, r->psk, "audio", "getVolumeInformation", "[]", POWERON_TIMEOUT_MS);
				job.stage = ST_HTTP2;
				return;
			}
		} else {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
		}
		struct wbuf s;
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_sony(&s, r, 1);
		reply_result_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
		job_clear();
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (http_status >= 200 && http_status < 300) parse_volume_info(r, http_body);
		sony_rest(ctx, r->host, r->psk, "avContent", "getPlayingContentInfo", "[]", POWERON_TIMEOUT_MS);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (http_status >= 200 && http_status < 300) parse_playing_info(r, http_body);
		struct wbuf s;
		wbuf_init(&s, WORKER_FRAME_MAX - 128);
		wbuf_sony(&s, r, 1);
		reply_result_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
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

static void arp_cb(struct worker_ctx *ctx, int ok, const char *key,
                   const void *data, size_t len, void *user) {
	(void)key; (void)user;
	if (job.kind != J_PAIR || job.stage != ST_BROKER3) return;
	struct sony *r = sony_by_id(job.dev);
	if (r && ok && data && len > 0 && len < sizeof r->mac) {
		char mac[18], norm[18];
		memcpy(mac, data, len);
		mac[len] = 0;
		if (w_normalize_mac(mac, norm) == 0 && norm[0])
			snprintf(r->mac, sizeof r->mac, "%s", norm);
	}
	static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
	save_chain_start(ctx, job.dev, ops, 3);
}

static void pair_commit_and_save(struct worker_ctx *ctx) {
	struct sony *r = sony_by_serial(pair_probe.serial);
	if (!r) r = sony_by_host(pair_probe.host);
	if (!r) {
		r = tv_new(NULL);
		if (!r) { pair_probe_fail("This hub already has 8 Sony TVs."); return; }
		make_sony_id(ctx, pair_probe.serial[0] ? pair_probe.serial : pair_probe.mac, r->id);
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
	if (!r->mac[0] && worker_minor(ctx) >= 1) {
		if (worker_arp_lookup(ctx, r->host, arp_cb, ctx) == 0) {
			job.stage = ST_BROKER3;
			return;
		}
	}
	static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
	save_chain_start(ctx, job.dev, ops, 3);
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

static void pair_step(struct worker_ctx *ctx) {
	if (job.stage == ST_START) {
		sony_rest(ctx, job.host, job.psk, "system", "getSystemInformation", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (rest_auth_fail(http_status)) { pair_probe_fail(MSG_AUTH); return; }
		if (!(http_status >= 200 && http_status < 300) || !rest_ok(http_body)) {
			char msg[220];
			if (http_status == 0)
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
		sony_rest(ctx, pair_probe.host, pair_probe.psk, "system", "getRemoteControllerInfo", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		if (http_status >= 200 && http_status < 300) parse_remote_info(&pair_probe, http_body);
		sony_rest(ctx, pair_probe.host, pair_probe.psk, "avContent", "getCurrentExternalInputsStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (pair_st.cancelled) { pair_st.state = P_IDLE; pair_st.cancelled = 0; job_clear(); return; }
		if (http_status >= 200 && http_status < 300) parse_external_inputs(&pair_probe, http_body);
		pair_commit_and_save(ctx);
		return;
	}
	job_clear();
}

/* action refresh_choices: re-learn button codes and inputs. */
static void refresh_reply(struct worker_ctx *ctx) {
	struct sony *r = sony_by_id(job.dev);
	if (!r) { job_clear(); return; }
	struct wbuf s;
	wbuf_init(&s, WORKER_FRAME_MAX - 128);
	wbuf_printf(&s, "{\"sony\":");
	wbuf_sony(&s, r, 1);
	if (s.over) {
		wbuf_reset(&s);
		wbuf_printf(&s, "{\"sony\":");
		wbuf_sony(&s, r, 0);
	}
	wbuf_printf(&s, "}");
	reply_result_buf(ctx, job.id_raw, &s);
	wbuf_free(&s);
	job_clear();
}

static void refresh_step(struct worker_ctx *ctx) {
	struct sony *r = sony_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Sony TV device."); job_clear(); return; }
		sony_rest(ctx, r->host, r->psk, "system", "getSystemInformation", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP1;
		return;
	}
	if (job.stage == ST_HTTP1) {
		if (rest_auth_fail(http_status)) { job_reply_error(ctx, "unavailable", MSG_AUTH); job_clear(); return; }
		if (!(http_status >= 200 && http_status < 300) || !rest_ok(http_body)) {
			r->reachable = 0;
			set_err(r, MSG_UNREACHABLE);
			job_reply_error(ctx, "unavailable", MSG_UNREACHABLE);
			job_clear();
			return;
		}
		r->reachable = 1;
		parse_system_info(r, http_body, 0);
		sony_rest(ctx, r->host, r->psk, "system", "getRemoteControllerInfo", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP2;
		return;
	}
	if (job.stage == ST_HTTP2) {
		if (http_status >= 200 && http_status < 300) parse_remote_info(r, http_body);
		sony_rest(ctx, r->host, r->psk, "avContent", "getCurrentExternalInputsStatus", "[]", HTTP_TIMEOUT_MS);
		job.stage = ST_HTTP3;
		return;
	}
	if (job.stage == ST_HTTP3) {
		if (http_status >= 200 && http_status < 300) parse_external_inputs(r, http_body);
		static const int ops[] = { SAVE_DEVICES, SAVE_CODES, SAVE_INPUTS };
		save_chain_start(ctx, job.dev, ops, 3);
		return;
	}
	job_clear();
}

/* HTTP completion dispatch to the active job. */
static void http_done_dispatch(struct worker_ctx *ctx) {
	if (job.kind == J_SEND && job.stage == ST_HTTP2) { send_http_done(ctx); return; }
	if (job.kind == J_NONE) return;
	job_step(ctx);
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
				if (!w_valid_ipv4(r->host)) r->used = 0;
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

static int load_idx = -1;	/* slot whose codes/inputs fetch is in flight */
static int load_which;		/* 0 codes, 1 inputs */

static void vault_load_next(struct worker_ctx *ctx);

static void vault_item_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user) {
	(void)key; (void)user;
	if (load_idx >= 0 && load_idx < MAX_TVS && tvs[load_idx].used && ok && data && len > 0) {
		if (load_which == 0) codes_parse(&tvs[load_idx], (const char *)data);
		else inputs_parse(&tvs[load_idx], (const char *)data);
	}
	if (load_which == 0) {
		load_which = 1;
	} else {
		load_which = 0;
		load_idx++;
	}
	vault_load_next(ctx);
}

static void vault_load_next(struct worker_ctx *ctx) {
	for (;;) {
		if (load_idx < 0) { load_idx = 0; load_which = 0; }
		while (load_idx < MAX_TVS && !tvs[load_idx].used) load_idx++;
		if (load_idx >= MAX_TVS) {
			load_idx = -1;
			vault_loaded = 1;
			worker_set_ready(ctx, 1);
			return;
		}
		char key[40];
		if (load_which == 0) codes_key(&tvs[load_idx], key, sizeof key);
		else inputs_key(&tvs[load_idx], key, sizeof key);
		if (worker_vault_get(ctx, key, vault_item_cb, ctx) == 0) return;
		if (load_which == 0) {
			load_which = 1;
		} else {
			load_which = 0;
			load_idx++;
		}
	}
}

static void vault_devices_cb(struct worker_ctx *ctx, int ok, const char *key,
                             const void *data, size_t len, void *user) {
	(void)key; (void)user;
	if (ok && data && len > 0)
		devices_parse((const char *)data);
	load_idx = -1;
	load_which = 0;
	vault_load_next(ctx);
}

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	if (worker_minor(ctx) < 1 || worker_vault_get(ctx, DEVICES_KEY, vault_devices_cb, ctx) < 0) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
	}
	return 0;
}

/* ---- hub request handling ---- */
static void handle_state_all(struct worker_ctx *ctx, const char *req_id) {
	static const int limits[] = { 1, 0 };
	struct wbuf s;
	wbuf_init(&s, WORKER_FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		wbuf_reset(&s);
		wbuf_printf(&s, "{\"version\":\"%s\",\"tvs\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_TVS; i++) {
			if (!tvs[i].used) continue;
			if (!first) wbuf_printf(&s, ",");
			wbuf_sony(&s, &tvs[i], limits[pass]);
			first = 0;
		}
		wbuf_printf(&s, "]}");
		if (!s.over) break;
	}
	reply_result_buf(ctx, req_id, &s);
	wbuf_free(&s);
}

static void pair_json_reply(struct worker_ctx *ctx, const char *req_id) {
	static const char *const PSTATE[] = { "idle", "connecting", "paired", "failed" };
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":",
	            PSTATE[pair_st.state], pair_st.tv_id, pair_st.host);
	wbuf_str(&s, pair_st.name);
	wbuf_printf(&s, ",\"paired\":%s,\"error\":",
	            pair_st.tv_id[0] && sony_by_id(pair_st.tv_id) ? "true" : "false");
	wbuf_str(&s, pair_st.error);
	wbuf_printf(&s, "}");
	reply_result_buf(ctx, req_id, &s);
	wbuf_free(&s);
}

/* settings validation shared by validate/apply: fills job fields from the
 * device named in dev when present (host/mac/name fall back to stored). */
static const char *read_job_values(struct job *j, const char *params, const char *pend, struct sony *existing) {
	j->host[0] = 0; j->mac[0] = 0; j->name[0] = 0; j->psk[0] = 0;
	wjson_param_str(params, pend, "host", j->host, sizeof j->host);
	j->has_host_field = j->host[0] != 0;
	j->has_mac_field = wjson_param_find(params, pend, "mac", NULL) != NULL;
	if (j->has_mac_field) wjson_param_str(params, pend, "mac", j->mac, sizeof j->mac);
	wjson_param_str(params, pend, "name", j->name, sizeof j->name);
	j->has_psk_field = wjson_param_find(params, pend, "psk", NULL) != NULL;
	if (j->has_psk_field) {
		const char *vve = NULL, *vals = wjson_find(params, pend, "values", &vve);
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
	if (!w_valid_ipv4(j->host)) return "Enter the TV's IPv4 address, such as 192.168.1.40.";
	char norm[18];
	if (j->mac[0] && (w_normalize_mac(j->mac, norm) < 0 || !norm[0]))
		return "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.";
	if (j->mac[0]) snprintf(j->mac, sizeof j->mac, "%s", norm);
	if (!valid_psk(j->psk))
		return "Enter the TV's pre-shared key, the one you set on the TV under "
		       "Network > IP control authentication.";
	return NULL;
}

static int enqueue_req(const char *req_id, const char *method, const char *params, size_t params_len) {
	if (queue_n >= QUEUE_MAX) return 0;
	char *copy = (char *)malloc(params_len + 1);
	if (!copy) return 0;
	if (params_len) memcpy(copy, params, params_len);
	copy[params_len] = 0;
	snprintf(queue_reqs[queue_n].id_raw, sizeof queue_reqs[queue_n].id_raw, "%s", req_id);
	snprintf(queue_reqs[queue_n].method, sizeof queue_reqs[queue_n].method, "%s", method);
	queue_reqs[queue_n].params = copy;
	queue_reqs[queue_n].params_len = params_len;
	queue_n++;
	return 1;
}

static void start_job(struct worker_ctx *ctx, const struct queued_req *qr) {
	const char *params = qr->params ? qr->params : "{}";
	const char *pend = params + (qr->params ? qr->params_len : 2);
	const char *id_raw = qr->id_raw;
	const char *method = qr->method;

	job_clear();
	snprintf(job.id_raw, sizeof job.id_raw, "%s", id_raw);
	p_dev_id(params, pend, job.dev, sizeof job.dev);

	if (!strcmp(method, "send")) {
		job.kind = J_SEND;
		wjson_str(params, pend, "commandId", job.cmd, sizeof job.cmd);
		if (!job.cmd[0]) wjson_str(params, pend, "command", job.cmd, sizeof job.cmd);
		wjson_str(params, pend, "phase", job.phase, sizeof job.phase);
		if (!job.phase[0]) snprintf(job.phase, sizeof job.phase, "fire");
		cfg_str(params, pend, "host", job.cfg_host, sizeof job.cfg_host);
		cfg_str(params, pend, "mac", job.cfg_mac, sizeof job.cfg_mac);
		cfg_str(params, pend, "name", job.cfg_name, sizeof job.cfg_name);
		cfg_secret(params, pend, "psk", job.cfg_psk, sizeof job.cfg_psk);
		normalize_cmd(job.cmd, job.cmd_norm, sizeof job.cmd_norm);
		job_step(ctx);
	} else if (!strcmp(method, "state.get")) {
		/* deviceId present here (no-id handled immediately) */
		job.kind = J_STATE_ONE;
		job_step(ctx);
	} else if (!strcmp(method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", mac[32] = "", name[80] = "", psk[PSK_MAX + 1] = "";
		wjson_param_str(params, pend, "host", host, sizeof host);
		wjson_param_str(params, pend, "mac", mac, sizeof mac);
		wjson_param_str(params, pend, "name", name, sizeof name);
		secret_from(params, pend, "psk", psk, sizeof psk);
		if (!w_valid_ipv4(host)) {
			worker_reply_err(ctx, id_raw, "invalid", "Enter the TV's IPv4 address, such as 192.168.1.40.");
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
			worker_reply_err(ctx, id_raw, "invalid", "Enter the TV's pre-shared key, the one you set on the TV under Network > IP control authentication.");
			job_clear();
			return;
		}
		char norm[18];
		if (mac[0] && (w_normalize_mac(mac, norm) < 0 || !norm[0])) {
			worker_reply_err(ctx, id_raw, "invalid", "MAC address must be 6 hex bytes, such as AA:BB:CC:11:22:33.");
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
		pair_json_reply(ctx, id_raw);	/* connecting; pair.status carries the outcome */
		job_step(ctx);
	} else if (!strcmp(method, "action")) {
		char action[24] = "";
		wjson_str(params, pend, "action", action, sizeof action);
		if (action[0] && strcmp(action, "refresh_choices")) {
			worker_reply_err(ctx, id_raw, "unsupported", "Unknown action.");
			job_clear();
			return;
		}
		job.kind = J_REFRESH;
		job_step(ctx);
	} else if (!strcmp(method, "settings.apply")) {
		struct sony *existing = sony_by_id(job.dev);
		int rev = 0;
		if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			worker_reply_err(ctx, id_raw, "conflict", "The Sony settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { worker_reply_err(ctx, id_raw, "invalid", bad); job_clear(); return; }
		struct sony *r = existing;
		if (!r) {
			r = tv_new(job.dev[0] ? job.dev : NULL);
			if (!r) { worker_reply_err(ctx, id_raw, "conflict", "This hub already has 8 Sony TVs."); job_clear(); return; }
			if (!r->id[0]) make_sony_id(ctx, "", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.has_psk_field && job.psk[0]) snprintf(r->psk, sizeof r->psk, "%s", job.psk);
		else if (!r->psk[0] && job.psk[0]) snprintf(r->psk, sizeof r->psk, "%s", job.psk);
		if (job.has_mac_field) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		else if (!r->mac[0] && job.mac[0]) snprintf(r->mac, sizeof r->mac, "%s", job.mac);
		if (job.name[0]) {
			snprintf(r->name, sizeof r->name, "%s", job.name);
			sanitize_text(r->name, sizeof r->name);
		}
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sony Bravia");
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step(ctx);
	} else if (!strcmp(method, "unpair")) {
		job.kind = J_UNPAIR;
		struct sony *r = sony_by_id(job.dev);
		if (!r) { worker_reply_ok(ctx, id_raw, "{\"note\":\"no such Sony\"}"); job_clear(); return; }
		memset(r, 0, sizeof *r);
		cfg_revision++;
		job_step(ctx);
	} else {
		worker_reply_err(ctx, id_raw, "unsupported", "Unknown method.");
		job_clear();
	}
}

static int on_rpc(struct worker_ctx *ctx, const char *req_id,
                  const char *method, const char *params, size_t params_len) {
	const char *pend = params + params_len;
	if (!strcmp(method, "discover.start")) {
		static const struct worker_ssdp_cfg cfg = {
			.targets = SSDP_TARGETS,
			.ntargets = 1,
			.mx = 2,
			.window_ms = DISCOVER_MS,
			.repeat_ms = 900,
			.match_st = 1,
			.require_location = 0,
		};
		worker_ssdp_start(&ssdp, ctx, &cfg, ssdp_on_reply, NULL, ctx);
		reply_discover(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "discover.status")) {
		reply_discover(ctx, req_id);
		return 0;
	}
	if (!strcmp(method, "discover.cancel")) {
		worker_ssdp_stop(&ssdp);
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
		worker_reply_err(ctx, req_id, "unsupported", "There's no code to enter for a Sony TV. Enter the pre-shared key you set on the TV, then check its address.");
		return 0;
	}
	if (!strcmp(method, "state.get")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		if (!dev[0]) {
			handle_state_all(ctx, req_id);
			return 0;
		}
		/* fall through to the queue as a one-device refresh */
	} else if (!strcmp(method, "settings.get")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		struct sony *r = sony_by_id(dev);
		if (!r) { worker_reply_err(ctx, req_id, "invalid", "No such Sony TV device."); return 0; }
		struct wbuf s;
		wbuf_init(&s, 1024);
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"mac\":\"%s\",\"name\":",
		            r->id, cfg_revision, r->host, r->mac);
		wbuf_str(&s, r->name);
		wbuf_printf(&s, ",\"psk\":{\"configured\":%s}}}", r->psk[0] ? "true" : "false");
		reply_result_buf(ctx, req_id, &s);
		wbuf_free(&s);
		return 0;
	} else if (!strcmp(method, "settings.validate")) {
		char dev[24] = "";
		p_dev_id(params, pend, dev, sizeof dev);
		struct job tmp;
		memset(&tmp, 0, sizeof tmp);
		const char *bad = read_job_values(&tmp, params, pend, sony_by_id(dev));
		if (bad) worker_reply_err(ctx, req_id, "invalid", bad);
		else worker_reply_ok(ctx, req_id, "{\"valid\":true}");
		return 0;
	} else if (strcmp(method, "send") && strcmp(method, "pair.start") &&
	           strcmp(method, "action") && strcmp(method, "settings.apply") &&
	           strcmp(method, "unpair")) {
		return -1;
	}

	if (!enqueue_req(req_id, method, params, params_len))
		worker_reply_err(ctx, req_id, "busy", "The Sony plugin is busy; try again in a moment.");
	return 0;
}

static void on_tick(struct worker_ctx *ctx, uint64_t now) {
	worker_http_tick(&H, (int64_t)now);
	if (http_failed_pending && !worker_http_active(&H)) {
		http_failed_pending = 0;
		http_done_dispatch(ctx);
	}
	worker_ssdp_tick(&ssdp, (int64_t)now);
	/* start the next queued job when idle */
	if (vault_loaded && job.kind == J_NONE && queue_n > 0 &&
	    !worker_http_active(&H) && !http_failed_pending) {
		struct queued_req qr = queue_reqs[0];
		memmove(&queue_reqs[0], &queue_reqs[1], sizeof queue_reqs[0] * (size_t)(queue_n - 1));
		queue_n--;
		start_job(ctx, &qr);
		free(qr.params);
	}
}

static void on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	http_failed_pending = 0;
	worker_http_abort(&H);
	worker_ssdp_stop(&ssdp);
	for (int i = 0; i < queue_n; i++) {
		free(queue_reqs[i].params);
		queue_reqs[i].params = NULL;
	}
	queue_n = 0;
}

static const struct worker_ops SONY_OPS = {
	.plugin_id = "com.melodious.sony",
	.on_hello = on_hello,
	.on_cmd = NULL,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.on_shutdown = on_shutdown,
	.poll_ms = 50,
};

int main(int argc, char **argv) {
	memset(tvs, 0, sizeof tvs);
	job_clear();
	return worker_run(argc, argv, &SONY_OPS, NULL);
}
