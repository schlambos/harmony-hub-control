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
 * Runs on the shared plugin-worker SDK (plugins/sdk/worker_*.h): one hub
 * job at a time, each job a small state machine over one non-blocking
 * HTTP transaction or brokered vault call, so health and discovery always
 * answer.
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
#define MAX_SONOS 8
#define MAX_FAVS 32
#define SONOS_PORT 1400
#define FRAME_MAX WORKER_FRAME_MAX
#define HTTP_REQ_MAX 16384
#define HTTP_RESP_MAX (48 * 1024)
#define DEVICES_KEY "devices.v1"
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

/* ---- small JSON/XML helpers on top of worker_json / worker_util ---- */
static void sb_xml(struct wbuf *s, const char *v) {
	for (const unsigned char *p = (const unsigned char *)(v ? v : ""); *p; p++) {
		unsigned char c = *p;
		if (c == '&') wbuf_printf(s, "&amp;");
		else if (c == '<') wbuf_printf(s, "&lt;");
		else if (c == '>') wbuf_printf(s, "&gt;");
		else if (c == '"') wbuf_printf(s, "&quot;");
		else if (c == '\'') wbuf_printf(s, "&apos;");
		else wbuf_printf(s, "%c", c);
	}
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

static uint32_t next_rand32(struct worker_ctx *ctx) {
	uint32_t v = 0;
	w_prng_bytes(worker_prng(ctx), (unsigned char *)&v, sizeof v);
	return v;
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
static int vault_loaded;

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
static void make_sonos_id(struct worker_ctx *ctx, const char *uid, char out[24]) {
	uint32_t h = uid && uid[0] ? w_fnv1a(uid) : next_rand32(ctx);
	for (int tries = 0;; tries++) {
		snprintf(out, 24, "sonos%08x", (unsigned)(h ^ (uint32_t)(tries * 0x9e3779b9u)));
		struct sonos *t = sonos_by_id(out);
		if (!t) return;
		if (uid && uid[0] && !strcmp(t->uid, uid)) return;
		if (tries > 60) { snprintf(out, 24, "sonos%08x", (unsigned)next_rand32(ctx)); return; }
	}
}
static void format_fav_cmd(const char *title, char out[80], const struct fav *existing, int nexisting) {
	char clean[56];
	size_t o = 0;
	int last_space = 1;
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
static void sb_sonos(struct wbuf *s, const struct sonos *r, int favs_limit) {
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", r->id);
	wbuf_str(s, r->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"mac\":\"%s\",\"uid\":", r->host, r->mac);
	wbuf_str(s, r->uid);
	wbuf_printf(s, ",\"serial\":");
	wbuf_str(s, r->serial);
	wbuf_printf(s, ",\"paired\":true,\"connected\":%s,\"reachable\":%s,\"power\":",
	            r->reachable ? "true" : "false", r->reachable ? "true" : "false");
	wbuf_str(s, power_of(r));
	wbuf_printf(s, ",\"transport\":");
	wbuf_str(s, r->transport);
	wbuf_printf(s, ",\"input\":");
	wbuf_str(s, r->input);
	wbuf_printf(s, ",\"track\":");
	wbuf_str(s, r->track);
	if (r->volume >= 0) wbuf_printf(s, ",\"volume\":%d", r->volume);
	if (r->muted >= 0) wbuf_printf(s, ",\"muted\":%s", r->muted ? "true" : "false");
	wbuf_printf(s, ",\"favCount\":%d,\"keysSent\":%lu,\"hasLineIn\":%s,\"hasTv\":%s,\"grouped\":%s,\"vendor\":",
	            r->nfavs, r->keys_sent,
	            r->has_linein > 0 ? "true" : "false", r->has_tv > 0 ? "true" : "false",
	            (r->coord_uid[0] && r->uid[0] && strcmp(r->coord_uid, r->uid)) ? "true" : "false");
	wbuf_str(s, r->vendor);
	wbuf_printf(s, ",\"model\":");
	wbuf_str(s, r->model);
	wbuf_printf(s, ",\"error\":");
	wbuf_str(s, r->last_err);
	wbuf_printf(s, ",\"favourites\":[");
	for (int i = 0; i < r->nfavs && i < favs_limit; i++) {
		wbuf_printf(s, "%s{\"id\":\"%s\",\"title\":", i ? "," : "", r->favs[i].id);
		wbuf_str(s, r->favs[i].title);
		wbuf_printf(s, ",\"command\":");
		wbuf_str(s, r->favs[i].cmd);
		wbuf_printf(s, "}");
	}
	wbuf_printf(s, "]}");
}

static void reply_result_buf(struct worker_ctx *ctx, const char *id_raw, struct wbuf *s) {
	if (s->over || !s->b) {
		worker_reply_err(ctx, id_raw, "failed", "The list is too large to send.");
		return;
	}
	worker_reply_ok(ctx, id_raw, s->b);
}

static void emit_state_changed(struct worker_ctx *ctx, const struct sonos *r) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"power\":",
	            r->id, r->reachable ? "true" : "false");
	wbuf_str(&s, power_of(r));
	wbuf_printf(&s, ",\"transport\":");
	wbuf_str(&s, r->transport);
	wbuf_printf(&s, ",\"input\":");
	wbuf_str(&s, r->input);
	if (r->volume >= 0) wbuf_printf(&s, ",\"volume\":%d", r->volume);
	if (r->muted >= 0) wbuf_printf(&s, ",\"muted\":%s", r->muted ? "true" : "false");
	wbuf_printf(&s, ",\"favCount\":%d,\"keysSent\":%lu,\"error\":", r->nfavs, r->keys_sent);
	wbuf_str(&s, r->last_err);
	wbuf_printf(&s, "}");
	if (!s.over && s.b) worker_emit_state_changed_now(ctx, s.b);
	wbuf_free(&s);
}

/* Serialize the device table as TSV lines. caps field: two chars
 * (line-in, TV) each '0', '1' or '-' (unknown). */
static char *devices_serialize(size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	for (int i = 0; i < MAX_SONOS; i++) {
		if (!sons[i].used) continue;
		char caps[3];
		caps[0] = sons[i].has_linein > 0 ? '1' : sons[i].has_linein == 0 ? '0' : '-';
		caps[1] = sons[i].has_tv > 0 ? '1' : sons[i].has_tv == 0 ? '0' : '-';
		caps[2] = 0;
		wbuf_printf(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n", sons[i].id, sons[i].host, sons[i].mac,
		            sons[i].name, sons[i].uid, sons[i].serial, sons[i].vendor, sons[i].model, caps);
	}
	if (s.over || !s.b) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}
/* Serialize one device's favourites as TSV lines:
 * id \t item_id \t parent_id \t class \t namespace \t uri \t title */
static char *favs_serialize(const struct sonos *r, size_t *len_out) {
	struct wbuf s;
	wbuf_init(&s, 16384);
	for (int i = 0; i < r->nfavs; i++)
		wbuf_printf(&s, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", r->favs[i].id, r->favs[i].item_id,
		            r->favs[i].parent_id, r->favs[i].cls, r->favs[i].ns, r->favs[i].uri,
		            r->favs[i].title);
	if (s.over || !s.b) { wbuf_free(&s); return NULL; }
	*len_out = s.n;
	return s.b;
}

/* ---- HTTP / SOAP wrappers over worker_http ---- */
static struct worker_http H = { .fd = -1 };
static void on_http_done(void *owner, const struct worker_http_resp *resp);

static int http_get(struct worker_ctx *ctx, const char *host, const char *path, int timeout_ms) {
	char host_hdr[32];
	snprintf(host_hdr, sizeof host_hdr, "%s:%d", host, SONOS_PORT);
	struct worker_http_header hdrs[2] = {
		{ "User-Agent", "Melodious/" VERSION },
		{ "Accept", "*/*" },
	};
	struct worker_http_req req;
	memset(&req, 0, sizeof req);
	req.method = "GET";
	req.addr = host;
	req.port = SONOS_PORT;
	req.host_hdr = host_hdr;
	req.path = path;
	req.headers = hdrs;
	req.nheaders = 2;
	req.timeout_ms = timeout_ms;
	req.max_resp = HTTP_RESP_MAX;
	return worker_http_start(&H, ctx, &req, on_http_done, ctx);
}

/* SOAP POST. args_xml is the already-escaped argument elements. */
static const char SOAP_HEAD[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
	"<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	"s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">\n<s:Body>\n";
static const char SOAP_TAIL[] = "</s:Body>\n</s:Envelope>\n";

static int http_soap(struct worker_ctx *ctx, const char *host, const char *path,
                     const char *urn, const char *action, const char *args_xml, int timeout_ms) {
	const char *args = args_xml ? args_xml : "";
	size_t body_cap = strlen(SOAP_HEAD) + strlen(SOAP_TAIL) + strlen(urn) + strlen(action) * 2
	                  + strlen(args) + 64;
	if (body_cap > HTTP_REQ_MAX) return -1;
	char *body = malloc(body_cap);
	if (!body) return -1;
	int bn = snprintf(body, body_cap, "%s<u:%s xmlns:u=\"%s\">%s</u:%s>\n%s",
	                  SOAP_HEAD, action, urn, args, action, SOAP_TAIL);
	if (bn <= 0 || (size_t)bn >= body_cap) {
		free(body);
		return -1;
	}
	char host_hdr[32];
	char soap_action[160];
	snprintf(host_hdr, sizeof host_hdr, "%s:%d", host, SONOS_PORT);
	snprintf(soap_action, sizeof soap_action, "\"%s#%s\"", urn, action);
	struct worker_http_header hdrs[2] = {
		{ "User-Agent", "Linux UPnP/1.0 Melodious/" VERSION },
		{ "SOAPACTION", soap_action },
	};
	struct worker_http_req req;
	memset(&req, 0, sizeof req);
	req.method = "POST";
	req.addr = host;
	req.port = SONOS_PORT;
	req.host_hdr = host_hdr;
	req.path = path;
	req.headers = hdrs;
	req.nheaders = 2;
	req.content_type = "text/xml; charset=\"utf-8\"";
	req.body = body;
	req.body_len = (size_t)bn;
	req.send_content_length = 1;
	req.timeout_ms = timeout_ms;
	req.max_resp = HTTP_RESP_MAX;
	int rc = worker_http_start(&H, ctx, &req, on_http_done, ctx);
	free(body);
	return rc;
}

/* ---- XML / string helpers ---- */
static int xml_field_any(const char *xml, const char *const *tags, size_t ntags, char *out, size_t cap) {
	for (size_t i = 0; i < ntags; i++)
		if (wxml_field(xml, tags[i], out, cap) == 0) return 0;
	return -1;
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
	if (wxml_field(xml, "manufacturer", v, sizeof v) == 0 && v[0]) {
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
			if (w_normalize_mac(head, norm) == 0 && norm[0]) snprintf(r->mac, sizeof r->mac, "%s", norm);
		}
	}
	if (wxml_field(xml, "UDN", v, sizeof v) == 0 && v[0]) {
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
	while ((p = wxml_find_open(p, end, "ZoneGroup")) != NULL) {
		const char *gt = strchr(p, '>');
		if (!gt || gt > end) break;
		char coord[48] = "";
		wxml_attr(p, gt, "Coordinator", coord, sizeof coord);
		const char *gend = strstr(gt, "</ZoneGroup>");
		if (!gend) gend = end;
		const char *m = gt;
		char our_host[16] = "", coord_host[16] = "";
		int ours = 0;
		while ((m = wxml_find_open(m, gend, "ZoneGroupMember")) != NULL) {
			const char *mgt = strchr(m, '>');
			if (!mgt || mgt > gend) break;
			char uuid[48] = "", loc[192] = "";
			wxml_attr(m, mgt, "UUID", uuid, sizeof uuid);
			wxml_attr(m, mgt, "Location", loc, sizeof loc);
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
			if (coord_host[0] && w_valid_ipv4(coord_host))
				snprintf(r->coord_host, sizeof r->coord_host, "%s", coord_host);
			else if (our_host[0] && w_valid_ipv4(our_host))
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
	if (wxml_field(xml, "dc:title", out, cap) == 0 && out[0]) return;
	wxml_field(xml, "title", out, cap);
	sanitize_text(out, cap);
}
/* Parse the (unescaped) Browse FV:2 DIDL into the device's favourite list.
 * Returns the number stored. A favourite is stored only with the fields
 * playback needs: outer id suffix, title, res URI, and the reference
 * item's id/parent/class/namespace from the nested resMD metadata. */
static int parse_favourites(struct sonos *r, const char *xml) {
	struct fav *fresh = calloc(MAX_FAVS, sizeof *fresh);
	if (!fresh) return 0;
	int n = 0;
	const char *end = xml + strlen(xml);
	const char *p = xml;
	while (n < MAX_FAVS && (p = wxml_find_open(p, end, "item")) != NULL) {
		const char *gt = strchr(p, '>');
		if (!gt || gt > end) break;
		const char *seg_end = strstr(gt, "</item>");
		if (!seg_end) break;
		seg_end += 7;
		char outer_id[64] = "", parent_id[32] = "";
		wxml_attr(p, gt, "id", outer_id, sizeof outer_id);
		wxml_attr(p, gt, "parentID", parent_id, sizeof parent_id);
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
					memcpy(title, tp, tl);
					title[tl] = 0;
					wxml_unescape(title);
				}
			}
		}
		/* res URI: content of the first <res ...>...</res> in this item */
		char uri[384] = "";
		{
			const char *rp = wxml_find_open(gt, seg_end, "res");
			if (rp) {
				const char *rgt = strchr(rp, '>');
				const char *re = rgt ? strstr(rgt, "</res>") : NULL;
				if (rgt && re && re < seg_end) {
					size_t ul = (size_t)(re - (rgt + 1));
					if (ul >= sizeof uri) ul = sizeof uri - 1;
					memcpy(uri, rgt + 1, ul);
					uri[ul] = 0;
					wxml_unescape(uri);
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
					char *inner = malloc(ml + 1);
					if (inner) {
						memcpy(inner, mstart, ml);
						inner[ml] = 0;
						wxml_unescape(inner);
						const char *iend = inner + strlen(inner);
						const char *ip = wxml_find_open(inner, iend, "item");
						if (ip) {
							const char *igt = strchr(ip, '>');
							if (igt && igt < iend) {
								wxml_attr(ip, igt, "id", inner_id, sizeof inner_id);
								wxml_attr(ip, igt, "parentID", inner_parent, sizeof inner_parent);
							}
						}
						if (wxml_field(inner, "upnp:class", inner_class, sizeof inner_class) < 0)
							wxml_field(inner, "class", inner_class, sizeof inner_class);
						const char *dp = wxml_find_open(inner, iend, "desc");
						if (dp) {
							const char *dgt = strchr(dp, '>');
							const char *de = dgt ? strstr(dgt, "</desc>") : NULL;
							if (dgt && de) {
								size_t nl = (size_t)(de - (dgt + 1));
								if (nl >= sizeof inner_ns) nl = sizeof inner_ns - 1;
								memcpy(inner_ns, dgt + 1, nl);
								inner_ns[nl] = 0;
								wxml_unescape(inner_ns);
							}
						}
						free(inner);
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
		memcpy(r->favs, fresh, sizeof r->favs);
		r->nfavs = n;
	} else if (xml && strstr(xml, "<DIDL-Lite")) {
		r->nfavs = 0;
	}
	free(fresh);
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
	struct wbuf s;
	wbuf_init(&s, cap);
	wbuf_printf(&s, "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
	                "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\" "
	                "xmlns:r=\"urn:schemas-rinconnetworks-com:metadata-1-0/\" "
	                "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\">"
	                "<item id=\"");
	sb_xml(&s, f->item_id);
	wbuf_printf(&s, "\" parentID=\"");
	sb_xml(&s, f->parent_id);
	wbuf_printf(&s, "\" restricted=\"true\"><dc:title>");
	sb_xml(&s, f->title);
	wbuf_printf(&s, "</dc:title><upnp:class>");
	sb_xml(&s, f->cls);
	wbuf_printf(&s, "</upnp:class><desc id=\"cdudn\" nameSpace=\"urn:schemas-rinconnetworks-com:metadata-1-0/\">");
	sb_xml(&s, f->ns);
	wbuf_printf(&s, "</desc></item></DIDL-Lite>");
	snprintf(out, cap, "%s", (s.over || !s.b) ? "" : s.b);
	wbuf_free(&s);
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
	if (body && wxml_field(body, "errorCode", v, sizeof v) == 0 && v[0]) return atoi(v);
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

/* ---- SSDP discovery over worker_ssdp ---- */
#define MAX_FOUND 16
static const char *const SSDP_TARGETS[] = { "urn:schemas-upnp-org:device:ZonePlayer:1" };
static struct worker_ssdp ssdp = { .fd = -1 };
static struct { char name[80]; char host[16]; char uid[40]; } disc_found[MAX_FOUND];
static int disc_nfound;

static void found_add(const char *host, const char *uid) {
	for (int i = 0; i < disc_nfound; i++)
		if (!strcmp(disc_found[i].host, host)) return;
	if (disc_nfound >= MAX_FOUND) return;
	snprintf(disc_found[disc_nfound].host, sizeof disc_found[0].host, "%s", host);
	snprintf(disc_found[disc_nfound].uid, sizeof disc_found[0].uid, "%s", uid);
	snprintf(disc_found[disc_nfound].name, sizeof disc_found[0].name, "Sonos speaker at %s", host);
	disc_nfound++;
}

static void ssdp_on_reply(void *owner, const struct worker_ssdp_reply *reply) {
	(void)owner;
	if (!reply || !reply->location_ip || !reply->location_ip[0]) return;
	char uid[40] = "";
	if (reply->usn && reply->usn[0]) {
		const char *p = strstr(reply->usn, "uuid:");
		if (p) {
			p += 5;
			const char *cc = strstr(p, "::");
			size_t ul = cc ? (size_t)(cc - p) : strlen(p);
			while (ul && (p[ul - 1] == ' ' || p[ul - 1] == '\r' || p[ul - 1] == '\n')) ul--;
			if (ul >= sizeof uid) ul = sizeof uid - 1;
			memcpy(uid, p, ul);
			uid[ul] = 0;
		}
	}
	found_add(reply->location_ip, uid);
}

static void discover_start(struct worker_ctx *ctx) {
	struct worker_ssdp_cfg cfg;
	memset(&cfg, 0, sizeof cfg);
	cfg.targets = SSDP_TARGETS;
	cfg.ntargets = 1;
	cfg.mx = 2;
	cfg.window_ms = DISCOVER_MS;
	cfg.repeat_ms = 900;
	cfg.match_st = 1;
	worker_ssdp_start(&ssdp, ctx, &cfg, ssdp_on_reply, NULL, ctx);
}

static void reply_discover(struct worker_ctx *ctx, const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "{\"searching\":%s,\"found\":[", worker_ssdp_active(&ssdp) ? "true" : "false");
	int first = 1;
	for (int i = 0; i < disc_nfound; i++) {
		const char *paired = "";
		/* a uid match outranks a host match; the first device wins (an
		 * adopted hub-configured twin may share the uid) */
		for (int k = 0; k < MAX_SONOS; k++)
			if (sons[k].used && disc_found[i].uid[0] && !strcmp(sons[k].uid, disc_found[i].uid)) {
				paired = sons[k].id;
				break;
			}
		if (!paired[0])
			for (int k = 0; k < MAX_SONOS; k++)
				if (sons[k].used && !strcmp(sons[k].host, disc_found[i].host)) {
					paired = sons[k].id;
					break;
				}
		wbuf_printf(&s, "%s{\"name\":", first ? "" : ",");
		wbuf_str(&s, disc_found[i].name);
		wbuf_printf(&s, ",\"host\":\"%s\",\"uid\":", disc_found[i].host);
		wbuf_str(&s, disc_found[i].uid);
		wbuf_printf(&s, ",\"paired\":\"%s\"}", paired);
		first = 0;
	}
	wbuf_printf(&s, "]}");
	reply_result_buf(ctx, id_raw, &s);
	wbuf_free(&s);
}

/* ---- jobs: one hub request at a time ---- */
enum { J_NONE, J_SEND, J_STATE_ONE, J_PAIR, J_REFRESH, J_SETTINGS_APPLY, J_UNPAIR };
enum { ST_START, ST_HTTP1, ST_BROKER1, ST_BROKER2 };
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
static unsigned job_gen;
static char *queue_frames[QUEUE_MAX];
static int queue_n;
static int also_favs_pending;

static void job_clear(void) {
	job_gen++;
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

static void job_broker_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user) {
	(void)ok; (void)key; (void)data; (void)len;
	if ((unsigned)(uintptr_t)user != job_gen) return;
	if (job.kind != J_NONE) job_step(ctx);
}

/* vault.set for "devices" then (optionally) one device's favourites; the
 * job's stage machine continues in ST_BROKER1/ST_BROKER2 via broker callbacks. */
static void save_chain_start(struct worker_ctx *ctx, int also_favs_for_dev) {
	also_favs_pending = also_favs_for_dev;
	if (worker_minor(ctx) < 1) {
		job_step(ctx);
		return;
	}
	size_t len = 0;
	char *data = devices_serialize(&len);
	if (!data) {
		job_step(ctx);
		return;
	}
	unsigned seq = worker_vault_set(ctx, DEVICES_KEY, data, len,
	                                job_broker_cb, (void *)(uintptr_t)job_gen);
	free(data);
	if (!seq) job_step(ctx);
}
/* Called from a job's ST_BROKER1 stage when the devices save answers:
 * sends the favourites save when one is pending (returns 0, stage becomes
 * ST_BROKER2) or reports the chain done (returns 1). */
static int save_advance(struct worker_ctx *ctx) {
	if (also_favs_pending) {
		also_favs_pending = 0;
		struct sonos *r = sonos_by_id(job.dev);
		if (r && worker_minor(ctx) >= 1) {
			char key[40];
			favs_key(r, key, sizeof key);
			size_t len = 0;
			char *data = favs_serialize(r, &len);
			unsigned seq = worker_vault_set(ctx, key, data ? data : "", data ? len : 0,
			                                job_broker_cb, (void *)(uintptr_t)job_gen);
			free(data);
			if (seq) {
				job.stage = ST_BROKER2;
				return 0;
			}
		}
	}
	return 1;
}

/* ---- per-kind job steps ---- */
static void send_step(struct worker_ctx *ctx);
static void pair_step(struct worker_ctx *ctx);
static void refresh_step(struct worker_ctx *ctx);
static void state_one_step(struct worker_ctx *ctx);
static void settings_apply_step(struct worker_ctx *ctx);
static void unpair_step(struct worker_ctx *ctx);

static void job_step(struct worker_ctx *ctx) {
	if (job.kind == J_NONE) return;
	switch (job.kind) {
		case J_SEND: send_step(ctx); break;
		case J_PAIR: pair_step(ctx); break;
		case J_REFRESH: refresh_step(ctx); break;
		case J_STATE_ONE: state_one_step(ctx); break;
		case J_SETTINGS_APPLY: settings_apply_step(ctx); break;
		case J_UNPAIR: unpair_step(ctx); break;
		default: job_clear(); break;
	}
}

/* Record an in-flight HTTP call for the active job, dispatching a
 * synthetic failure if worker_http_start() fails synchronously. */
static void start_http_finish(struct worker_ctx *ctx, int kind, const char *host, int rc) {
	job.http_kind = kind;
	snprintf(job.target_host, sizeof job.target_host, "%s", host);
	snprintf(job.scratch_host, sizeof job.scratch_host, "%s", host);
	job.stage = ST_HTTP1;
	if (rc < 0) {
		struct worker_http_resp fail;
		memset(&fail, 0, sizeof fail);
		fail.err = WORKER_HTTP_ERR_CONNECT;
		fail.raw = "";
		fail.headers = "";
		fail.body = "";
		fail.content_length = -1;
		on_http_done(ctx, &fail);
	}
}

/* Resolve the group coordinator for r: description first when the uid is
 * unknown, then ZoneGroupTopology. */
static void start_resolve(struct worker_ctx *ctx, struct sonos *r) {
	if (!r->uid[0]) {
		int rc = http_get(ctx, r->host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_DESC, r->host, rc);
		return;
	}
	int rc = http_soap(ctx, r->host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
	start_http_finish(ctx, HK_ZGS, r->host, rc);
}

/* service call on the coordinator (transport) or the speaker (volume). */
static void start_cmd_on(struct worker_ctx *ctx, struct sonos *r, const char *host) {
	char args[256];
	int rc;
	switch (job.op) {
		case OP_PLAY:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID><Speed>1</Speed>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Play", args, HTTP_TIMEOUT_MS);
			break;
		case OP_PAUSE:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Pause", args, HTTP_TIMEOUT_MS);
			break;
		case OP_STOP:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Stop", args, HTTP_TIMEOUT_MS);
			break;
		case OP_NEXT:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Next", args, HTTP_TIMEOUT_MS);
			break;
		case OP_PREV:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Previous", args, HTTP_TIMEOUT_MS);
			break;
		case OP_VOLREL:
			snprintf(args, sizeof args,
			         "<InstanceID>0</InstanceID><Channel>Master</Channel><Adjustment>%d</Adjustment>",
			         job.arg_int);
			rc = http_soap(ctx, host, RC_PATH, RC_URN, "SetRelativeVolume", args, HTTP_TIMEOUT_MS);
			break;
		case OP_MUTE:
			snprintf(args, sizeof args,
			         "<InstanceID>0</InstanceID><Channel>Master</Channel><DesiredMute>%d</DesiredMute>",
			         job.arg_int);
			rc = http_soap(ctx, host, RC_PATH, RC_URN, "SetMute", args, HTTP_TIMEOUT_MS);
			break;
		default:
			snprintf(args, sizeof args, "<InstanceID>0</InstanceID>");
			rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "Play", args, HTTP_TIMEOUT_MS);
			break;
	}
	(void)r;
	start_http_finish(ctx, HK_CMD, host, rc);
}

/* SetAVTransportURI with job.arg1 as the URI; metadata in a static buffer
 * (single job at a time). */
static char cur_metadata[2048];
static void start_set_uri(struct worker_ctx *ctx, const char *host) {
	struct wbuf s;
	wbuf_init(&s, 4096);
	wbuf_printf(&s, "<InstanceID>0</InstanceID><CurrentURI>");
	sb_xml(&s, job.arg1);
	wbuf_printf(&s, "</CurrentURI><CurrentURIMetaData>");
	sb_xml(&s, cur_metadata);
	wbuf_printf(&s, "</CurrentURIMetaData>");
	int rc = http_soap(ctx, host, AVT_PATH, AVT_URN, "SetAVTransportURI",
	                   (s.over || !s.b) ? "" : s.b, HTTP_TIMEOUT_MS);
	wbuf_free(&s);
	start_http_finish(ctx, HK_CMD, host, rc);
}

static void send_step_cmd(struct worker_ctx *ctx, struct sonos *r);
static void state_next(struct worker_ctx *ctx, struct sonos *r);
static void refresh_next(struct worker_ctx *ctx, struct sonos *r);

static int op_is_transport(int op) {
	return op == OP_PLAY || op == OP_PAUSE || op == OP_STOP || op == OP_NEXT || op == OP_PREV
	    || op == OP_INPUT_LINEIN || op == OP_INPUT_TV || op == OP_FAV;
}

/* Send: resolve device+command, (resolve coordinator when transport),
 * then run the command's SOAP call(s). */
static void send_step(struct worker_ctx *ctx) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r && job.cfg_host[0] && w_valid_ipv4(job.cfg_host)) {
			/* Generic-path device this worker has never paired: adopt
			 * the configuration the hub sent with the command. */
			if (sonos_count() >= MAX_SONOS) {
				job_reply_error(ctx, "failed", "This hub already has 8 Sonos speakers.");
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
			snprintf(r->id, sizeof r->id, "%s", job.dev);
			snprintf(r->host, sizeof r->host, "%s", job.cfg_host);
			if (job.cfg_name[0]) {
				snprintf(r->name, sizeof r->name, "%s", job.cfg_name);
				sanitize_text(r->name, sizeof r->name);
			}
			if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sonos speaker");
			job.stage = ST_BROKER1;
			save_chain_start(ctx, 0);
			return;
		}
		if (!r) { job_reply_error(ctx, "invalid", "No such Sonos device."); job_clear(); return; }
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
			if (!f) { job_reply_error(ctx, "invalid", MSG_FAV_GONE); job_clear(); return; }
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
			if (r->has_linein == 0) { job_reply_error(ctx, "invalid", MSG_NO_LINEIN); job_clear(); return; }
			snprintf(job.arg1, sizeof job.arg1, "x-rincon-stream:%s", r->uid);
			cur_metadata[0] = 0;
			job.step = 30;
		} else if (!strcmp(base, "inputtv")) {
			job.op = OP_INPUT_TV;
			if (r->has_tv == 0) { job_reply_error(ctx, "invalid", MSG_NO_TV); job_clear(); return; }
			cur_metadata[0] = 0;
			job.step = 40;
		} else if (!strcmp(base, "poweron")) job.op = OP_PLAY;
		else if (!strcmp(base, "poweroff")) job.op = OP_STOP;
		else if (!strcmp(base, "playpause")) job.op = OP_PLAY;
		else { job_reply_error(ctx, "invalid", "Unknown Sonos command."); job_clear(); return; }
		/* mute is a toggle: read the current mute first */
		if (job.op == OP_MUTE) {
			int rc = http_soap(ctx, r->host, RC_PATH, RC_URN, "GetMute",
			                   "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_MUTEGET, r->host, rc);
			return;
		}
		if (job.op == OP_VOLREL) {
			start_cmd_on(ctx, r, r->host);
			return;
		}
		/* transport-family: go to the coordinator */
		if (!r->coord_host[0]) {
			start_resolve(ctx, r);
			return;
		}
		send_step_cmd(ctx, r);
		return;
	}
	if (job.stage == ST_BROKER1) {
		/* adoption save finished (best effort); restart classification */
		job.stage = ST_START;
		job_step(ctx);
		return;
	}
	job_clear();
}

/* Fire the current transport step on the coordinator. job.step encodes
 * the chain: 0 simple transport, 10/11 favourite-stream, 20..23
 * favourite-queue, 30 line-in, 40 TV. */
static void send_step_cmd(struct worker_ctx *ctx, struct sonos *r) {
	const char *coord = r->coord_host[0] ? r->coord_host : r->host;
	switch (job.op) {
		case OP_PLAY: case OP_PAUSE: case OP_STOP: case OP_NEXT: case OP_PREV:
			start_cmd_on(ctx, r, coord);
			return;
		case OP_INPUT_LINEIN:
			/* uid may have been learned by the resolve just done */
			snprintf(job.arg1, sizeof job.arg1, "x-rincon-stream:%s", r->uid);
			cur_metadata[0] = 0;
			start_set_uri(ctx, coord);
			return;
		case OP_INPUT_TV:
			snprintf(job.arg1, sizeof job.arg1, "x-sonos-htastream:%s:spdif",
			         r->coord_uid[0] ? r->coord_uid : r->uid);
			cur_metadata[0] = 0;
			start_set_uri(ctx, coord);
			return;
		case OP_FAV:
			break;
		default:
			start_cmd_on(ctx, r, coord);
			return;
	}
	/* OP_FAV chains */
	job.op = OP_FAV;
	if (job.step == 10) {
		start_set_uri(ctx, coord);
		return;
	}
	if (job.step == 20) {
		int rc = http_soap(ctx, coord, AVT_PATH, AVT_URN, "RemoveAllTracksFromQueue",
		                   "<InstanceID>0</InstanceID>", HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_CMD, coord, rc);
		return;
	}
	if (job.step == 21) {
		snprintf(job.arg1, sizeof job.arg1, "x-rincon-queue:%s#0",
		         r->coord_uid[0] ? r->coord_uid : r->uid);
		cur_metadata[0] = 0;
		start_set_uri(ctx, coord);
		return;
	}
	if (job.step == 22) {
		/* arg1/metadata were replaced at step 21; rebuild from the fav */
		const char *fid = job.cmd + 4;
		struct fav *ff = fav_by_id(r, fid);
		char uri[384] = "";
		char *md = calloc(1, 2048);
		if (ff) {
			snprintf(uri, sizeof uri, "%s", ff->uri);
			if (md) fav_didl(ff, md, 2048);
		}
		struct wbuf s;
		wbuf_init(&s, 4096);
		wbuf_printf(&s, "<InstanceID>0</InstanceID><EnqueuedURI>");
		sb_xml(&s, uri);
		wbuf_printf(&s, "</EnqueuedURI><EnqueuedURIMetaData>");
		sb_xml(&s, md ? md : "");
		wbuf_printf(&s, "</EnqueuedURIMetaData><DesiredFirstTrackNumberEnqueued>0</DesiredFirstTrackNumberEnqueued><EnqueueAsNext>1</EnqueueAsNext>");
		free(md);
		int rc = http_soap(ctx, coord, AVT_PATH, AVT_URN, "AddURIToQueue",
		                   (s.over || !s.b) ? "" : s.b, HTTP_TIMEOUT_MS);
		wbuf_free(&s);
		start_http_finish(ctx, HK_CMD, coord, rc);
		return;
	}
	/* step 11 (stream fav, URI set) and step 23 (queue fav): Play */
	start_cmd_on(ctx, r, coord);
}

/* Optimistic local state after a successful send. */
static void send_success_update(struct sonos *r, const char *body) {
	r->reachable = 1;
	r->keys_sent++;
	r->last_err[0] = 0;
	switch (job.op) {
		case OP_PLAY: snprintf(r->transport, sizeof r->transport, "PLAYING"); break;
		case OP_PAUSE: snprintf(r->transport, sizeof r->transport, "PAUSED_PLAYBACK"); break;
		case OP_STOP: snprintf(r->transport, sizeof r->transport, "STOPPED"); break;
		case OP_VOLREL: {
			char v[16] = "";
			if (wxml_field(body, "NewVolume", v, sizeof v) == 0 && v[0]) {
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

/* Coordinator command failed at transport level: forget the cached
 * coordinator, re-resolve once, and retry the current step. */
static int send_retry_resolve(struct worker_ctx *ctx, struct sonos *r) {
	if (job.retried) return 0;
	job.retried = 1;
	r->coord_host[0] = 0;
	r->coord_uid[0] = 0;
	job.scratch_host[0] = 0;
	start_resolve(ctx, r);
	return 1;
}

static void parse_zgs_from_body(struct sonos *r, const char *body) {
	char *zgs = malloc(HTTP_RESP_MAX);
	if (!zgs) return;
	if (wxml_field(body, "ZoneGroupState", zgs, HTTP_RESP_MAX) == 0)
		parse_zone_groups(r, zgs);
	free(zgs);
}

static void parse_favs_from_body(struct sonos *r, const char *body, int *got_out) {
	char *result = malloc(HTTP_RESP_MAX);
	if (!result) { if (got_out) *got_out = 0; return; }
	int got = wxml_field(body, "Result", result, HTTP_RESP_MAX) == 0;
	if (got) parse_favourites(r, result);
	free(result);
	if (got_out) *got_out = got;
}

static void send_http_done(struct worker_ctx *ctx, int status, const char *body) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.http_kind == HK_DESC) {
		if (!(status >= 200 && status < 300) || !looks_like_sonos_desc(body)) {
			if (r) set_err(r, MSG_NOT_SONOS);
			job_reply_error(ctx, "unavailable", MSG_NOT_SONOS);
			job_clear();
			return;
		}
		if (r) {
			char keep_name[80];
			snprintf(keep_name, sizeof keep_name, "%s", r->name);
			parse_description(r, body);
			if (keep_name[0] && strcmp(keep_name, "Sonos speaker") && strcmp(keep_name, "Sonos"))
				snprintf(r->name, sizeof r->name, "%s", keep_name);
		}
		/* continue resolving the coordinator, then the command */
		if (job.kind == J_SEND) {
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			if (r) start_resolve(ctx, r);
			else job_clear();
			return;
		}
		job_step(ctx);
		return;
	}
	if (job.http_kind == HK_ZGS) {
		if (r && status >= 200 && status < 300)
			parse_zgs_from_body(r, body);
		if (r && !r->coord_host[0]) {
			snprintf(r->coord_host, sizeof r->coord_host, "%s", r->host);
			snprintf(r->coord_uid, sizeof r->coord_uid, "%s", r->uid);
		}
		job.http_kind = HK_NONE;
		job.scratch_host[0] = 0;
		if (job.kind == J_SEND) {
			if (r) send_step_cmd(ctx, r);
			else job_clear();
			return;
		}
		job_step(ctx);
		return;
	}
	if (job.http_kind == HK_MUTEGET) {
		if (!r) { job_clear(); return; }
		if (!(status >= 200 && status < 300)) {
			if (status == 0) { set_err(r, MSG_UNREACHABLE); job_reply_error(ctx, "unavailable", MSG_UNREACHABLE); }
			else {
				char msg[256];
				fault_message(soap_fault_code(body, status), msg, sizeof msg);
				set_err(r, msg);
				job_reply_error(ctx, "failed", msg);
			}
			job_clear();
			return;
		}
		char v[16] = "";
		int cur = 0;
		if (wxml_field(body, "CurrentMute", v, sizeof v) == 0) cur = atoi(v) ? 1 : 0;
		else if (r->muted >= 0) cur = r->muted;
		job.arg_int = cur ? 0 : 1;
		start_cmd_on(ctx, r, r->host);
		return;
	}
	/* HK_CMD */
	if (!r) { job_clear(); return; }
	if (status >= 200 && status < 300) {
		/* advance favourite chains; finish everything else */
		if (job.op == OP_FAV) {
			if (job.step == 10) { job.step = 11; job.op = OP_PLAY; send_step_cmd(ctx, r); return; }
			if (job.step == 20) { job.step = 21; send_step_cmd(ctx, r); return; }
			if (job.step == 21) { job.step = 22; send_step_cmd(ctx, r); return; }
			if (job.step == 22) { job.step = 23; job.op = OP_PLAY; send_step_cmd(ctx, r); return; }
		}
		/* Favourite completion reports as the favourite, not bare Play. */
		int was_fav = (job.op == OP_PLAY && job.step >= 11);
		send_success_update(r, body);
		if (was_fav) {
			job.op = OP_FAV;
			send_success_update(r, body);
		}
		job_reply_result(ctx, "{\"outcome\":\"sent\"}");
		emit_state_changed(ctx, r);
		job_clear();
		return;
	}
	if (status == 0) {
		/* transport failure: if we aimed at a cached coordinator that is
		 * not this speaker, re-resolve and retry once */
		if (op_is_transport(job.op) && strcmp(job.target_host, r->host) && !job.retried) {
			if (send_retry_resolve(ctx, r)) return;
		}
		r->reachable = 0;
		set_err(r, MSG_UNREACHABLE);
		job_reply_error(ctx, "unavailable", MSG_UNREACHABLE);
		job_clear();
		return;
	}
	{
		char msg[256];
		fault_message(soap_fault_code(body, status), msg, sizeof msg);
		set_err(r, msg);
		job_reply_error(ctx, "failed", msg);
		job_clear();
	}
}

/* state.get for one device: description (when uid unknown), groups,
 * transport + position on the coordinator, volume + mute on the speaker. */
static void state_one_step(struct worker_ctx *ctx) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Sonos device."); job_clear(); return; }
		job.step = 0;
		state_next(ctx, r);
		return;
	}
	job_clear();
}
static void state_next(struct worker_ctx *ctx, struct sonos *r) {
	switch (job.step) {
		case 0:
			if (!r->uid[0]) {
				int rc = http_get(ctx, r->host, DESC_PATH, HTTP_TIMEOUT_MS);
				start_http_finish(ctx, HK_DESC, r->host, rc);
				return;
			}
			job.step = 1;
			state_next(ctx, r);
			return;
		case 1: {
			int rc = http_soap(ctx, r->host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_ZGS, r->host, rc);
			return;
		}
		case 2: {
			const char *coord = r->coord_host[0] ? r->coord_host : r->host;
			int rc = http_soap(ctx, coord, AVT_PATH, AVT_URN, "GetTransportInfo",
			                   "<InstanceID>0</InstanceID>", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_TINFO, coord, rc);
			return;
		}
		case 3: {
			const char *coord = r->coord_host[0] ? r->coord_host : r->host;
			int rc = http_soap(ctx, coord, AVT_PATH, AVT_URN, "GetPositionInfo",
			                   "<InstanceID>0</InstanceID>", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_POS, coord, rc);
			return;
		}
		case 4: {
			int rc = http_soap(ctx, r->host, RC_PATH, RC_URN, "GetVolume",
			                   "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_VOL, r->host, rc);
			return;
		}
		case 5: {
			int rc = http_soap(ctx, r->host, RC_PATH, RC_URN, "GetMute",
			                   "<InstanceID>0</InstanceID><Channel>Master</Channel>", HTTP_TIMEOUT_MS);
			start_http_finish(ctx, HK_MUTEGET, r->host, rc);
			return;
		}
		default: {
			struct wbuf s;
			wbuf_init(&s, FRAME_MAX - 128);
			sb_sonos(&s, r, MAX_FAVS);
			if (s.over) { wbuf_reset(&s); sb_sonos(&s, r, 0); }
			reply_result_buf(ctx, job.id_raw, &s);
			wbuf_free(&s);
			job_clear();
			return;
		}
	}
}
static void state_http_done(struct worker_ctx *ctx, int status, const char *body) {
	struct sonos *r = sonos_by_id(job.dev);
	int ok = status >= 200 && status < 300;
	if (!r) { job_clear(); return; }
	switch (job.http_kind) {
		case HK_DESC:
			if (ok && looks_like_sonos_desc(body)) {
				parse_description(r, body);
				r->reachable = 1;
			}
			job.step = 1;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		case HK_ZGS:
			if (ok) parse_zgs_from_body(r, body);
			if (!r->coord_host[0]) {
				snprintf(r->coord_host, sizeof r->coord_host, "%s", r->host);
				snprintf(r->coord_uid, sizeof r->coord_uid, "%s", r->uid);
			}
			job.step = 2;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		case HK_TINFO:
			if (ok) {
				char v[32] = "";
				r->reachable = 1;
				r->last_err[0] = 0;
				if (wxml_field(body, "CurrentTransportState", v, sizeof v) == 0 && v[0])
					snprintf(r->transport, sizeof r->transport, "%s", v);
			} else if (status == 0 && job.step == 2) {
				/* coordinator silent: answer with what we know */
				r->reachable = 0;
				set_err(r, MSG_UNREACHABLE);
				struct wbuf s;
				wbuf_init(&s, FRAME_MAX - 128);
				sb_sonos(&s, r, 0);
				reply_result_buf(ctx, job.id_raw, &s);
				wbuf_free(&s);
				job_clear();
				return;
			}
			job.step = 3;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		case HK_POS:
			if (ok) {
				char uri[512] = "", md[4096] = "";
				if (wxml_field(body, "TrackURI", uri, sizeof uri) == 0)
					classify_input(r, uri);
				if (wxml_field(body, "TrackMetaData", md, sizeof md) == 0 && md[0])
					didl_title(md, r->track, sizeof r->track);
				else if (!strcmp(r->input, "linein") || !strcmp(r->input, "tv") || !strcmp(r->input, "none"))
					r->track[0] = 0;
			}
			job.step = 4;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		case HK_VOL:
			if (ok) {
				char v[16] = "";
				if (wxml_field(body, "CurrentVolume", v, sizeof v) == 0 && v[0]) {
					int nv = atoi(v);
					if (nv >= 0 && nv <= 100) r->volume = nv;
				}
			}
			job.step = 5;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		case HK_MUTEGET:
			if (ok) {
				char v[16] = "";
				if (wxml_field(body, "CurrentMute", v, sizeof v) == 0)
					r->muted = atoi(v) ? 1 : 0;
			}
			job.step = 6;
			job.http_kind = HK_NONE;
			job.scratch_host[0] = 0;
			state_next(ctx, r);
			return;
		default:
			job_clear();
			return;
	}
}

/* pair.start: description, groups (best effort), favourites (best
 * effort), then save. */
static struct sonos pair_probe;
static void pair_step(struct worker_ctx *ctx) {
	if (job.stage == ST_START) {
		int rc = http_get(ctx, job.scratch_host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_DESC, job.scratch_host, rc);
		return;
	}
	if (job.stage == ST_HTTP1) {
		/* dispatched via pair_http_done */
		job_clear();
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance(ctx)) return;	/* favourites save in flight */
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
		} else {
			pair_st.state = P_IDLE;
		}
		job_clear();
		return;
	}
	job_clear();
}
static void pair_http_done(struct worker_ctx *ctx, int status, const char *body) {
	if (job.http_kind == HK_DESC) {
		if (!(status >= 200 && status < 300) || !looks_like_sonos_desc(body)) {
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
		parse_description(&pair_probe, body);
		/* groups next (best effort), then favourites */
		int rc = http_soap(ctx, pair_probe.host, ZGT_PATH, ZGT_URN, "GetZoneGroupState", "", HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_ZGS, pair_probe.host, rc);
		return;
	}
	if (job.http_kind == HK_ZGS) {
		if (status >= 200 && status < 300)
			parse_zgs_from_body(&pair_probe, body);
		int rc = http_soap(ctx, pair_probe.host, CD_PATH, CD_URN, "Browse",
		                   "<ObjectID>FV:2</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
		                   "<Filter>*</Filter><StartingIndex>0</StartingIndex>"
		                   "<RequestedCount>0</RequestedCount><SortCriteria></SortCriteria>",
		                   HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_BROWSE, pair_probe.host, rc);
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
			make_sonos_id(ctx, pair_probe.uid, r->id);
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
		if (status >= 200 && status < 300)
			parse_favs_from_body(r, body, NULL);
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
		save_chain_start(ctx, 1);
		return;
	}
	job_clear();
}

/* action refresh_choices: favourites from FV:2 (description first when
 * the uid is unknown), persist, reply the device. */
static void refresh_step(struct worker_ctx *ctx) {
	struct sonos *r = sonos_by_id(job.dev);
	if (job.stage == ST_START) {
		if (!r) { job_reply_error(ctx, "invalid", "No such Sonos device."); job_clear(); return; }
		job.step = r->uid[0] ? 1 : 0;
		refresh_next(ctx, r);
		return;
	}
	if (job.stage == ST_BROKER1) {
		if (!save_advance(ctx)) return;	/* favourites save in flight */
	}
	if (job.stage == ST_BROKER1 || job.stage == ST_BROKER2) {
		if (!r) { job_clear(); return; }
		struct wbuf s;
		wbuf_init(&s, FRAME_MAX - 128);
		wbuf_printf(&s, "{\"sonos\":");
		sb_sonos(&s, r, MAX_FAVS);
		if (s.over) { wbuf_reset(&s); wbuf_printf(&s, "{\"sonos\":"); sb_sonos(&s, r, 0); }
		wbuf_printf(&s, "}");
		reply_result_buf(ctx, job.id_raw, &s);
		wbuf_free(&s);
		job_clear();
		return;
	}
	job_clear();
}
static void refresh_next(struct worker_ctx *ctx, struct sonos *r) {
	if (job.step == 0) {
		int rc = http_get(ctx, r->host, DESC_PATH, HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_DESC, r->host, rc);
		return;
	}
	if (job.step == 1) {
		int rc = http_soap(ctx, r->host, CD_PATH, CD_URN, "Browse",
		                   "<ObjectID>FV:2</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
		                   "<Filter>*</Filter><StartingIndex>0</StartingIndex>"
		                   "<RequestedCount>0</RequestedCount><SortCriteria></SortCriteria>",
		                   HTTP_TIMEOUT_MS);
		start_http_finish(ctx, HK_BROWSE, r->host, rc);
		return;
	}
	job_clear();
}
static void refresh_http_done(struct worker_ctx *ctx, int status, const char *body) {
	struct sonos *r = sonos_by_id(job.dev);
	if (!r) { job_clear(); return; }
	if (job.http_kind == HK_DESC) {
		if (status >= 200 && status < 300 && looks_like_sonos_desc(body))
			parse_description(r, body);
		job.step = 1;
		job.http_kind = HK_NONE;
		job.scratch_host[0] = 0;
		refresh_next(ctx, r);
		return;
	}
	if (job.http_kind == HK_BROWSE) {
		if (!(status >= 200 && status < 300)) {
			if (status == 0) {
				r->reachable = 0;
				set_err(r, MSG_UNREACHABLE);
				job_reply_error(ctx, "unavailable", MSG_UNREACHABLE);
			} else {
				char msg[256];
				fault_message(soap_fault_code(body, status), msg, sizeof msg);
				set_err(r, msg);
				job_reply_error(ctx, "failed", msg);
			}
			job_clear();
			return;
		}
		int got = 0;
		parse_favs_from_body(r, body, &got);
		if (got) {
			r->reachable = 1;
			r->last_err[0] = 0;
		}
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 1);
		return;
	}
	job_step(ctx);
}

/* settings.apply: update host/name, save devices. */
static void settings_apply_step(struct worker_ctx *ctx) {
	if (job.stage == ST_START) {
		job.stage = ST_BROKER1;
		save_chain_start(ctx, 0);
		return;
	}
	if (job.stage == ST_BROKER1) {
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
		if (worker_minor(ctx) < 1) { job_reply_result(ctx, "{}"); job_clear(); return; }
		char key[40];
		snprintf(key, sizeof key, "favs-%s", job.dev);
		unsigned seq = worker_vault_delete(ctx, key, job_broker_cb, (void *)(uintptr_t)job_gen);
		if (!seq) { job_reply_result(ctx, "{}"); job_clear(); return; }
		job.stage = ST_BROKER2;
		return;
	}
	if (job.stage == ST_BROKER2) {
		job_reply_result(ctx, "{}");
		job_clear();
		return;
	}
	job_clear();
}

/* HTTP completion dispatch to the active job. */
static void on_http_done(void *owner, const struct worker_http_resp *resp) {
	struct worker_ctx *ctx = (struct worker_ctx *)owner;
	int status = (resp->err == WORKER_HTTP_OK) ? resp->status : 0;
	const char *body = resp->body ? resp->body : "";
	if (job.kind == J_SEND && job.stage == ST_HTTP1) { send_http_done(ctx, status, body); return; }
	if (job.kind == J_STATE_ONE && job.stage == ST_HTTP1) { state_http_done(ctx, status, body); return; }
	if (job.kind == J_PAIR && job.stage == ST_HTTP1) { pair_http_done(ctx, status, body); return; }
	if (job.kind == J_REFRESH && job.stage == ST_HTTP1) { refresh_http_done(ctx, status, body); return; }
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
		memcpy(line, p, len);
		line[len] = 0;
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
				if (!w_valid_ipv4(r->host)) r->used = 0;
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
		memcpy(line, p, len);
		line[len] = 0;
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

static int load_favs_idx = -1;
static void vault_load_favs_next(struct worker_ctx *ctx);

static void vault_favs_cb(struct worker_ctx *ctx, int ok, const char *key,
                          const void *data, size_t len, void *user) {
	(void)key;
	int idx = (int)(intptr_t)user;
	if (ok && data && len > 0 && idx >= 0 && idx < MAX_SONOS && sons[idx].used)
		favs_parse(&sons[idx], (const char *)data);
	vault_load_favs_next(ctx);
}

static void vault_load_favs_next(struct worker_ctx *ctx) {
	while (load_favs_idx + 1 < MAX_SONOS && !sons[load_favs_idx + 1].used) load_favs_idx++;
	load_favs_idx++;
	if (load_favs_idx >= MAX_SONOS) {
		load_favs_idx = -1;
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
		return;
	}
	char key[40];
	favs_key(&sons[load_favs_idx], key, sizeof key);
	if (worker_vault_get(ctx, key, vault_favs_cb, (void *)(intptr_t)load_favs_idx) < 0)
		vault_load_favs_next(ctx);
}

static void vault_devices_cb(struct worker_ctx *ctx, int ok, const char *key,
                             const void *data, size_t len, void *user) {
	(void)key; (void)user;
	if (ok && data && len > 0) devices_parse((const char *)data);
	load_favs_idx = -1;
	vault_load_favs_next(ctx);
}

static void vault_load_start(struct worker_ctx *ctx) {
	if (worker_minor(ctx) < 1) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
		return;
	}
	if (worker_vault_get(ctx, DEVICES_KEY, vault_devices_cb, NULL) < 0) {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
	}
}

/* ---- hub request handling ---- */
static void handle_state_all(struct worker_ctx *ctx, const char *id_raw) {
	static const int limits[] = { MAX_FAVS, 24, 8, 0 };
	struct wbuf s;
	wbuf_init(&s, FRAME_MAX - 128);
	for (size_t pass = 0; pass < sizeof limits / sizeof limits[0]; pass++) {
		wbuf_reset(&s);
		wbuf_printf(&s, "{\"version\":\"%s\",\"sonos\":[", VERSION);
		int first = 1;
		for (int i = 0; i < MAX_SONOS; i++) {
			if (!sons[i].used) continue;
			if (!first) wbuf_printf(&s, ",");
			sb_sonos(&s, &sons[i], limits[pass]);
			first = 0;
		}
		wbuf_printf(&s, "]}");
		if (!s.over) break;
	}
	reply_result_buf(ctx, id_raw, &s);
	wbuf_free(&s);
}
static void pair_json_reply(struct worker_ctx *ctx, const char *id_raw) {
	static const char *const PSTATE[] = { "idle", "connecting", "paired", "failed" };
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"state\":\"%s\",\"tvId\":\"%s\",\"host\":\"%s\",\"name\":",
	            PSTATE[pair_st.state], pair_st.dev_id, pair_st.host);
	wbuf_str(&s, pair_st.name);
	wbuf_printf(&s, ",\"paired\":%s,\"error\":",
	            pair_st.dev_id[0] && sonos_by_id(pair_st.dev_id) ? "true" : "false");
	wbuf_str(&s, pair_st.error);
	wbuf_printf(&s, "}");
	reply_result_buf(ctx, id_raw, &s);
	wbuf_free(&s);
}

/* settings validation shared by validate/apply: fills job fields from the
 * device named in dev when present (host/name fall back to stored). */
static const char *read_job_values(struct job *j, const char *params, const char *pend, struct sonos *existing) {
	j->host[0] = 0;
	j->name[0] = 0;
	wjson_param_str(params, pend, "host", j->host, sizeof j->host);
	wjson_param_str(params, pend, "name", j->name, sizeof j->name);
	if (existing) {
		if (!j->host[0]) snprintf(j->host, sizeof j->host, "%s", existing->host);
		if (!j->name[0]) snprintf(j->name, sizeof j->name, "%s", existing->name);
	}
	if (!w_valid_ipv4(j->host)) return "Enter the Sonos speaker's IPv4 address, such as 192.168.1.40.";
	return NULL;
}

static int enqueue_req(const char *req_id, const char *method,
                       const char *params_json, size_t params_len) {
	if (queue_n >= QUEUE_MAX) return 0;
	struct wbuf s;
	wbuf_init(&s, params_len + strlen(method) + strlen(req_id) + 64);
	wbuf_printf(&s, "{\"id\":%s,\"method\":", req_id);
	wbuf_str(&s, method);
	wbuf_printf(&s, ",\"params\":%.*s}", (int)params_len, params_json ? params_json : "{}");
	if (s.over || !s.b) { wbuf_free(&s); return 0; }
	queue_frames[queue_n++] = s.b;
	return 1;
}

static void start_job_from_frame(struct worker_ctx *ctx, char *frame) {
	const char *end = frame + strlen(frame);
	const char *ve = NULL, *iv = wjson_find(frame, end, "id", &ve);
	char id_raw[24] = "";
	if (iv && ve > iv && (size_t)(ve - iv) < sizeof id_raw) {
		memcpy(id_raw, iv, (size_t)(ve - iv));
		id_raw[ve - iv] = 0;
	}
	const char *pend = NULL;
	const char *params = wjson_find(frame, end, "params", &pend);
	if (!params) { params = "{}"; pend = params + 2; }
	char method[40] = "";
	wjson_str(frame, end, "method", method, sizeof method);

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
		cfg_str(params, pend, "name", job.cfg_name, sizeof job.cfg_name);
		job_step(ctx);
	} else if (!strcmp(method, "state.get")) {
		/* deviceId present here (no-id handled immediately) */
		job.kind = J_STATE_ONE;
		job_step(ctx);
	} else if (!strcmp(method, "pair.start")) {
		job.kind = J_PAIR;
		char host[32] = "", name[80] = "";
		wjson_param_str(params, pend, "host", host, sizeof host);
		wjson_param_str(params, pend, "name", name, sizeof name);
		if (!w_valid_ipv4(host)) {
			worker_reply_err(ctx, id_raw, "invalid", "Enter the Sonos speaker's IPv4 address, such as 192.168.1.40.");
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
		struct sonos *existing = sonos_by_id(job.dev);
		int rev = 0;
		if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
			worker_reply_err(ctx, id_raw, "conflict", "The Sonos settings changed; reload and try again.");
			job_clear();
			return;
		}
		const char *bad = read_job_values(&job, params, pend, existing);
		if (bad) { worker_reply_err(ctx, id_raw, "invalid", bad); job_clear(); return; }
		struct sonos *r = existing;
		if (!r) {
			if (sonos_count() >= MAX_SONOS) {
				worker_reply_err(ctx, id_raw, "conflict", "This hub already has 8 Sonos speakers.");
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
			if (job.dev[0]) snprintf(r->id, sizeof r->id, "%s", job.dev);
			else make_sonos_id(ctx, "", r->id);
			snprintf(job.dev, sizeof job.dev, "%s", r->id);
		}
		snprintf(r->host, sizeof r->host, "%s", job.host);
		if (job.name[0]) {
			snprintf(r->name, sizeof r->name, "%s", job.name);
			sanitize_text(r->name, sizeof r->name);
		}
		if (!r->name[0]) snprintf(r->name, sizeof r->name, "Sonos speaker");
		/* a new address invalidates the cached coordinator */
		r->coord_host[0] = 0;
		r->coord_uid[0] = 0;
		cfg_revision++;
		job.kind = J_SETTINGS_APPLY;
		job_step(ctx);
	} else if (!strcmp(method, "unpair")) {
		job.kind = J_UNPAIR;
		struct sonos *r = sonos_by_id(job.dev);
		if (!r) { worker_reply_ok(ctx, id_raw, "{\"note\":\"no such Sonos speaker\"}"); job_clear(); return; }
		memset(r, 0, sizeof *r);
		cfg_revision++;
		job_step(ctx);
	} else {
		worker_reply_err(ctx, id_raw, "unsupported", "Unknown method.");
		job_clear();
	}
}

/* ---- worker_ops callbacks ---- */
static int sonos_on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	vault_load_start(ctx);
	return 0;
}

static int sonos_on_cmd(struct worker_ctx *ctx, const char *req_id, const struct worker_cmd *cmd) {
	if (!enqueue_req(req_id, "send", cmd->params_json, cmd->params_len))
		worker_reply_err(ctx, req_id, "busy", "The Sonos plugin is busy; try again in a moment.");
	return 0;
}

static int sonos_on_rpc(struct worker_ctx *ctx, const char *req_id,
                        const char *method, const char *params_json, size_t params_len) {
	const char *pend = params_json + params_len;
	if (!strcmp(method, "discover.start")) {
		discover_start(ctx);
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
		worker_reply_err(ctx, req_id, "unsupported",
		                 "A Sonos speaker has no pairing code to enter. Add it by its address.");
		return 0;
	}
	if (!strcmp(method, "state.get")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		if (!dev[0]) {
			handle_state_all(ctx, req_id);
			return 0;
		}
		if (!enqueue_req(req_id, method, params_json, params_len))
			worker_reply_err(ctx, req_id, "busy", "The Sonos plugin is busy; try again in a moment.");
		return 0;
	}
	if (!strcmp(method, "settings.get")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		struct sonos *r = sonos_by_id(dev);
		if (!r) { worker_reply_err(ctx, req_id, "invalid", "No such Sonos device."); return 0; }
		struct wbuf s;
		wbuf_init(&s, 1024);
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"name\":",
		            r->id, cfg_revision, r->host);
		wbuf_str(&s, r->name);
		wbuf_printf(&s, "}}");
		reply_result_buf(ctx, req_id, &s);
		wbuf_free(&s);
		return 0;
	}
	if (!strcmp(method, "settings.validate")) {
		char dev[24] = "";
		p_dev_id(params_json, pend, dev, sizeof dev);
		struct job tmp;
		memset(&tmp, 0, sizeof tmp);
		const char *bad = read_job_values(&tmp, params_json, pend, sonos_by_id(dev));
		if (bad) worker_reply_err(ctx, req_id, "invalid", bad);
		else worker_reply_ok(ctx, req_id, "{\"valid\":true}");
		return 0;
	}
	if (!strcmp(method, "pair.start") || !strcmp(method, "action") ||
	    !strcmp(method, "settings.apply") || !strcmp(method, "unpair")) {
		if (!enqueue_req(req_id, method, params_json, params_len))
			worker_reply_err(ctx, req_id, "busy", "The Sonos plugin is busy; try again in a moment.");
		return 0;
	}
	return -1;
}

static void sonos_on_tick(struct worker_ctx *ctx, uint64_t now_ms) {
	worker_http_tick(&H, (int64_t)now_ms);
	worker_ssdp_tick(&ssdp, (int64_t)now_ms);
	if (vault_loaded && job.kind == J_NONE && queue_n > 0 && !worker_http_active(&H)) {
		char *frame = queue_frames[0];
		memmove(&queue_frames[0], &queue_frames[1], sizeof queue_frames[0] * (size_t)(queue_n - 1));
		queue_n--;
		start_job_from_frame(ctx, frame);
		free(frame);
	}
}

static void sonos_on_shutdown(struct worker_ctx *ctx) {
	(void)ctx;
	worker_http_abort(&H);
	worker_ssdp_stop(&ssdp);
	for (int i = 0; i < queue_n; i++) {
		free(queue_frames[i]);
		queue_frames[i] = NULL;
	}
	queue_n = 0;
}

static const struct worker_ops SONOS_OPS = {
	.plugin_id = "com.melodious.sonos",
	.on_hello = sonos_on_hello,
	.on_cmd = sonos_on_cmd,
	.on_rpc = sonos_on_rpc,
	.on_tick = sonos_on_tick,
	.on_shutdown = sonos_on_shutdown,
	.poll_ms = 50,
};

int main(int argc, char **argv) {
	memset(sons, 0, sizeof sons);
	memset(disc_found, 0, sizeof disc_found);
	job_clear();
	return worker_run(argc, argv, &SONOS_OPS, NULL);
}
