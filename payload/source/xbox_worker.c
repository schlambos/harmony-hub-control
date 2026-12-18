/*
 * xbox_worker — Xbox One / Xbox Series SmartGlass UDP (port 5050) wake and
 * status plugin worker (docs/PLUGINS.md, docs/XBOX.md, com.melodious.xbox).
 * MIT License, Copyright (c) 2026 Josh Lukens.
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
#include <unistd.h>

#include "plugins/sdk/worker_json.h"
#include "plugins/sdk/worker_runtime.h"
#include "plugins/sdk/worker_util.h"

#define VERSION "1.0.0"
#define MAX_CONSOLES 8
#define CONSOLE_ID_PREFIX "xbox"
#define CONSOLE_ID_MAX 24
#define UDP_PORT 5050
#define SG_DISCOVERY_REQ 0xDD00
#define SG_DISCOVERY_RESP 0xDD01
#define SG_POWERON_REQ 0xDD02
#define SG_CLIENT_ANDROID 0x08
#define SAVE_WAIT_MS 3500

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

/* ================================================================== consoles */

struct console {
	int used;
	char id[CONSOLE_ID_MAX], host[16], liveid[33], name[65];
	unsigned long sends;
	char error[128];
	int on, power_known;
	int64_t last_ok, last_poll;
	int po_active, po_round;
	int64_t po_next;
};

static struct console consoles[MAX_CONSOLES];
static int vault_loaded;
static int load_inflight;
static int64_t load_retry_at;
static unsigned cfg_revision = 1;
static unsigned save_gen;

static struct {
	int used;
	char id_raw[24];
	unsigned gen;
	int64_t deadline;
	int kind; /* 1 settings, 2 unpair, 3 pair-save */
	char console_id[CONSOLE_ID_MAX];
} waiter;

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
		logmsg("console %s (%s) at %s", t->id, t->name, t->host);
	}
}

static void console_id_for(const char *liveid, const char *host, char *out, size_t cap) {
	uint32_t h = w_fnv1a(liveid);
	for (int tries = 0; ; tries++) {
		char cand[CONSOLE_ID_MAX];
		snprintf(cand, sizeof cand, "%s%08x", CONSOLE_ID_PREFIX, h);
		struct console *t = console_by_id(cand);
		if (!t || !strcasecmp(t->liveid, liveid)) { snprintf(out, cap, "%s", cand); return; }
		char material[160];
		snprintf(material, sizeof material, "%s|%s|%d", liveid, host, tries + 1);
		h = w_fnv1a(material);
	}
}

static int console_reachable(const struct console *t) {
	return t->used && t->last_ok && w_now_ms() - t->last_ok < 30000;
}

static const char *power_of(const struct console *t) {
	if (console_reachable(t)) return t->on ? "on" : "standby";
	return t->power_known ? "standby" : "unknown";
}

/* ================================================================== SmartGlass UDP (port 5050) */

static int udp_fd = -1;

struct disc_info {
	char host[16], name[65], liveid[33];
};

static int sg_string(const unsigned char *b, size_t len, size_t off, char *out, size_t cap, size_t *next) {
	if (cap == 0 || off + 2 > len) return -1;
	unsigned n = w_be16(b + off);
	off += 2;
	if (off + n + 1 > len) return -1;
	size_t c = n < cap - 1 ? n : cap - 1;
	memcpy(out, b + off, c);
	out[c] = 0;
	*next = off + n + 1;
	return 0;
}

static int cert_liveid(const unsigned char *cert, size_t len, char *out, size_t cap) {
	static const unsigned char oid_cn[] = { 0x06, 0x03, 0x55, 0x04, 0x03 };
	for (size_t i = 0; i + sizeof oid_cn <= len; i++) {
		if (memcmp(cert + i, oid_cn, sizeof oid_cn)) continue;
		size_t p = i + sizeof oid_cn;
		if (p + 2 > len) continue;
		unsigned tag = cert[p++];
		if (tag != 0x0c && tag != 0x13 && tag != 0x16 && tag != 0x14) continue;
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
	if (len < 6 || w_be16(b) != SG_DISCOVERY_RESP) { DBG("discovery reply: bad type/length (%zu bytes)", len); return -1; }
	size_t elen = len;
	unsigned uplen = w_be16(b + 2);
	if (uplen && 6u + uplen < elen) elen = 6u + uplen;
	if (elen < 12) { DBG("discovery reply: payload too short (%zu)", elen); return -1; }
	size_t next = 0;
	memset(di, 0, sizeof *di);
	if (sg_string(b, elen, 12, di->name, sizeof di->name, &next) < 0) { DBG("discovery reply: bad name string"); return -1; }
	w_sanitize_name(di->name);
	if (next + 16 + 4 + 2 > elen) { DBG("discovery reply: truncated before certificate"); return -1; }
	size_t off = next + 16 + 4;
	unsigned clen = w_be16(b + off);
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
	w_put_be16(out, SG_DISCOVERY_REQ);
	w_put_be16(out + 2, 10);
	w_put_be16(out + 4, 0);
	w_put_be16(out + 10, SG_CLIENT_ANDROID);
	w_put_be16(out + 12, 0);
	w_put_be16(out + 14, 2);
	return 16;
}

static size_t build_poweron_req(unsigned char *out, size_t cap, const char *liveid) {
	size_t n = strlen(liveid);
	if (cap < 6 + 2 + n + 1) return 0;
	w_put_be16(out, SG_POWERON_REQ);
	w_put_be16(out + 2, (unsigned)(2 + n + 1));
	w_put_be16(out + 4, 0);
	w_put_be16(out + 6, (unsigned)n);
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

static int send_sg_set(const unsigned char *pkt, size_t n, const char *host) {
	if (udp_fd < 0 || !n) return 0;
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

static int send_discovery_set(const char *host) {
	unsigned char pkt[16];
	size_t n = build_discovery_req(pkt, sizeof pkt);
	return send_sg_set(pkt, n, host);
}

static int send_poweron_set(struct console *t) {
	if (!t->liveid[0]) return 0;
	unsigned char pkt[64];
	size_t n = build_poweron_req(pkt, sizeof pkt, t->liveid);
	return send_sg_set(pkt, n, t->host);
}

static int udp_open(void) {
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		logmsg("no UDP socket: %s", strerror(errno));
		return -1;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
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
	char host[16];
	char console_id[CONSOLE_ID_MAX];
	int64_t deadline, next_send;
	int sends;
	int got;
	struct disc_info got_info;
	struct disc_info found[FOUND_MAX];
	int nfound;
} uop;

static void udp_recv_drain(struct worker_ctx *ctx, int fd, short revents, void *user) {
	(void)ctx; (void)fd; (void)revents; (void)user;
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
			if (uop.host[0] && strcmp(ip, uop.host)) continue;
			uop.got = 1;
			uop.got_info = di;
		}
	}
}

static void uop_stop(struct worker_ctx *ctx) {
	uop.kind = UOP_NONE;
	if (udp_fd >= 0) worker_unwatch_fd(ctx, udp_fd);
}

static void uop_start(struct worker_ctx *ctx, int kind, const char *host,
                      const char *console_id, int64_t window_ms) {
	memset(&uop, 0, sizeof uop);
	uop.kind = kind;
	if (host) snprintf(uop.host, sizeof uop.host, "%s", host);
	if (console_id) snprintf(uop.console_id, sizeof uop.console_id, "%s", console_id);
	int64_t now = w_now_ms();
	uop.deadline = now + window_ms;
	uop.next_send = now;
	uop.sends = 0;
	if (udp_fd >= 0) worker_watch_fd(ctx, udp_fd, POLLIN, udp_recv_drain, NULL);
}

/* ================================================================== vault & waiters */

static void waiter_finish(struct worker_ctx *ctx, int ok);

static void on_vault_saved(struct worker_ctx *ctx, int ok, const char *key,
                           const void *data, size_t len, void *user) {
	(void)key; (void)data; (void)len;
	unsigned gen = (unsigned)(uintptr_t)user;
	if (waiter.used && gen >= waiter.gen) waiter_finish(ctx, ok);
}

static unsigned vault_save_consoles(struct worker_ctx *ctx) {
	char buf[MAX_CONSOLES * 192];
	int n = consoles_serialize(buf, sizeof buf);
	unsigned gen = ++save_gen;
	worker_vault_set(ctx, "consoles.tsv", buf, (size_t)(n > 0 ? n : 0),
	                 on_vault_saved, (void *)(uintptr_t)gen);
	return gen;
}

static void on_vault_loaded(struct worker_ctx *ctx, int ok, const char *key,
                            const void *data, size_t len, void *user) {
	(void)key; (void)len; (void)user;
	load_inflight = 0;
	if (!ok) {
		load_retry_at = w_now_ms() + 2000;
		return;
	}
	if (data) {
		char *copy = malloc(len + 1);
		if (copy) {
			memcpy(copy, data, len);
			copy[len] = 0;
			consoles_parse(copy);
			free(copy);
		}
		for (int i = 0; i < MAX_CONSOLES; i++)
			if (consoles[i].used) worker_state_dirty(ctx, consoles[i].id);
	}
	vault_loaded = 1;
	worker_set_ready(ctx, 1);
}

static void load_next(struct worker_ctx *ctx) {
	if (vault_loaded || load_inflight || worker_minor(ctx) < 1) return;
	if (w_now_ms() < load_retry_at) return;
	if (worker_vault_get(ctx, "consoles.tsv", on_vault_loaded, NULL) == 0)
		load_inflight = 1;
	else
		load_retry_at = w_now_ms() + 500;
}

/* ================================================================== pairing */

enum { P_IDLE, P_CONNECTING, P_VERIFY, P_PAIRED, P_FAILED };
static const char *PSTATE[] = { "idle", "connecting", "checking", "paired", "failed" };

static struct {
	int state;
	char host[16], name[80], error[160], console_id[CONSOLE_ID_MAX];
	int64_t started;
	int saving;
} pair;

static void pair_json(struct wbuf *s) {
	wbuf_printf(s, "{\"state\":\"%s\",\"host\":\"%s\",\"name\":", PSTATE[pair.state], pair.host);
	wbuf_str(s, pair.name);
	wbuf_printf(s, ",\"error\":");
	wbuf_str(s, pair.error);
	wbuf_printf(s, ",\"consoleId\":\"%s\"}", pair.console_id);
}

static void pair_fail(struct worker_ctx *ctx, const char *msg) {
	if (uop.kind == UOP_PAIR) uop_stop(ctx);
	pair.state = P_FAILED;
	pair.saving = 0;
	snprintf(pair.error, sizeof pair.error, "%s", msg ? msg : "Adding the Xbox failed.");
	logmsg("pairing failed: %s", pair.error);
}

static void pair_got_reply(struct worker_ctx *ctx) {
	struct disc_info *di = &uop.got_info;
	uop_stop(ctx);
	struct console *t = console_by_liveid(di->liveid);
	if (!t) t = console_by_host(pair.host);
	if (!t) {
		for (int i = 0; i < MAX_CONSOLES && !t; i++) if (!consoles[i].used) t = &consoles[i];
	}
	if (!t) { pair_fail(ctx, "This hub already has 8 Xbox consoles. Remove one first."); return; }
	if (!t->used) {
		memset(t, 0, sizeof *t);
		t->used = 1;
	}
	snprintf(t->host, sizeof t->host, "%s", pair.host);
	snprintf(t->liveid, sizeof t->liveid, "%s", di->liveid);
	if (pair.name[0]) snprintf(t->name, sizeof t->name, "%s", pair.name);
	else snprintf(t->name, sizeof t->name, "%s", di->name);
	w_sanitize_name(t->name);
	if (!t->name[0]) snprintf(t->name, sizeof t->name, "Xbox");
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
	int64_t now = w_now_ms();
	t->last_ok = now;
	t->last_poll = now;
	t->power_known = 1;
	t->on = 1;
	t->error[0] = 0;
	worker_state_dirty(ctx, t->id);
	snprintf(pair.console_id, sizeof pair.console_id, "%s", t->id);
	unsigned gen = vault_save_consoles(ctx);
	pair.saving = 1;
	pair.state = P_VERIFY;
	waiter.used = 1;
	waiter.id_raw[0] = 0;
	waiter.kind = 3;
	waiter.gen = gen;
	waiter.deadline = now + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", t->id);
}

static void udp_finish(struct worker_ctx *ctx) {
	int kind = uop.kind;
	uop_stop(ctx);
	int64_t now = w_now_ms();
	if (kind == UOP_PAIR) {
		if (uop.got) {
			pair_got_reply(ctx);
			return;
		}
		pair_fail(ctx, "No Xbox answered at that address. Turn the Xbox on first, and check the "
		               "address in its Settings > General > Network settings.");
		return;
	}
	if (kind == UOP_POLL) {
		struct console *t = console_by_id(uop.console_id);
		if (t) {
			t->power_known = 1;
			worker_state_dirty(ctx, t->id);
			if (uop.got) {
				t->on = 1;
				t->last_ok = now;
				t->error[0] = 0;
				if (uop.got_info.liveid[0] && strcasecmp(uop.got_info.liveid, t->liveid)) {
					snprintf(t->liveid, sizeof t->liveid, "%s", uop.got_info.liveid);
					vault_save_consoles(ctx);
				}
			} else {
				t->on = 0;
			}
		}
		return;
	}
}

static void udp_step(struct worker_ctx *ctx, int64_t now) {
	if (uop.kind == UOP_NONE) return;
	if (pair.state == P_CONNECTING && uop.kind == UOP_PAIR && uop.got) {
		udp_finish(ctx);
		return;
	}
	if (now >= uop.next_send) {
		send_discovery_set(uop.kind == UOP_DISCOVER ? "" : uop.host);
		uop.sends++;
		uop.next_send = now + (uop.kind == UOP_PAIR ? 600 : 500);
	}
	if (now >= uop.deadline) udp_finish(ctx);
}

/* ================================================================== hub requests */

static void p_console_id(const char *params, const char *pend, char *id, size_t cap) {
	id[0] = 0;
	if (wjson_param_str(params, pend, "deviceId", id, cap) < 0 || !id[0])
		wjson_param_str(params, pend, "id", id, cap);
	if (!id[0]) wjson_param_str(params, pend, "device", id, cap);
}

static void wb_console(struct wbuf *s, const struct console *t) {
	wbuf_printf(s, "{\"id\":\"%s\",\"name\":", t->id);
	wbuf_str(s, t->name);
	wbuf_printf(s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"connected\":%s,\"on\":%s,\"power\":\"%s\","
	               "\"paired\":%s,\"sends\":%lu,\"error\":",
	            t->host, t->liveid, console_reachable(t) ? "true" : "false",
	            console_reachable(t) && t->on ? "true" : "false", power_of(t),
	            t->liveid[0] ? "true" : "false", t->sends);
	wbuf_str(s, t->error);
	wbuf_printf(s, "}");
}

static void status_json(struct wbuf *s) {
	wbuf_printf(s, "{\"version\":\"%s\",\"identity\":\"%s\",\"consoles\":[",
	            VERSION, vault_loaded ? "ready" : "preparing");
	int first = 1;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		if (!consoles[i].used) continue;
		wbuf_printf(s, "%s", first ? "" : ",");
		wb_console(s, &consoles[i]);
		first = 0;
	}
	wbuf_printf(s, "]}");
}

static void reply_pair(struct worker_ctx *ctx, const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 1024);
	pair_json(&s);
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static int on_cmd(struct worker_ctx *ctx, const char *id_raw, const struct worker_cmd *cmd) {
	struct console *t = console_by_id(cmd->device_id);
	if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such Xbox."); return 0; }

	char norm[64];
	size_t nn = 0;
	for (const char *p = cmd->command_id; *p && nn < sizeof norm - 1; p++)
		if (*p != ' ') norm[nn++] = (char)tolower((unsigned char)*p);
	norm[nn] = 0;

	if (!strcmp(norm, "poweroff") || !strcmp(norm, "sleep")) {
		worker_reply_err(ctx, id_raw, "unavailable",
			"Turning off over the network isn't available for this Xbox. "
			"Use the IR Xbox device to turn it off.");
		return 0;
	}
	if (strcmp(norm, "poweron") && strcmp(norm, "wake")) {
		logmsg("unknown command: %s %s", cmd->device_id, cmd->command_id);
		worker_reply_err(ctx, id_raw, "invalid", "unknown Xbox or command");
		return 0;
	}
	if (!strcmp(cmd->phase, "release")) {
		worker_reply_ok(ctx, id_raw, "{\"outcome\":\"queued\"}");
		return 0;
	}
	if (!t->liveid[0]) {
		worker_reply_err(ctx, id_raw, "unavailable",
			"This Xbox hasn't been found since it was added, so the hub doesn't know "
			"how to wake it. Turn it on and check its status, or remove and re-add it.");
		return 0;
	}
	int64_t now = w_now_ms();
	if (!t->po_active && t->on && t->last_ok && now - t->last_ok < 15000) {
		worker_reply_ok(ctx, id_raw, "{\"outcome\":\"queued\"}");
		return 0;
	}
	if (!t->po_active) {
		t->po_active = 1;
		t->po_round = 0;
		t->po_next = 0;
	}
	worker_reply_ok(ctx, id_raw, "{\"outcome\":\"queued\"}");
	return 0;
}

static void console_po_step(struct worker_ctx *ctx, struct console *t, int64_t now) {
	if (!t->po_active) return;
	if (t->po_round == 0 || now >= t->po_next) {
		int sent = send_poweron_set(t);
		t->sends += (unsigned long)(sent > 0 ? sent : 0);
		if (sent == 0)
			snprintf(t->error, sizeof t->error, "couldn't send the wake-up packets");
		else
			t->error[0] = 0;
		worker_state_dirty(ctx, t->id);
		t->po_round++;
		if (t->po_round >= 3) t->po_active = 0;
		else t->po_next = now + 100;
	}
}

static void on_state_get(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct wbuf s;
	wbuf_init(&s, 8192);
	if (dev[0]) {
		struct console *t = console_by_id(dev);
		if (!t) { wbuf_free(&s); worker_reply_err(ctx, id_raw, "invalid", "No such Xbox."); return; }
		wb_console(&s, t);
	} else {
		status_json(&s);
	}
	if (s.over || !s.b) worker_reply_err(ctx, id_raw, "failed", "The Xbox list is too large to send.");
	else worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static void reply_discover(struct worker_ctx *ctx, const char *id_raw) {
	struct wbuf s;
	wbuf_init(&s, 8192);
	wbuf_printf(&s, "{\"searching\":%s,\"found\":[", uop.kind == UOP_DISCOVER ? "true" : "false");
	int first = 1;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (!t->used) continue;
		wbuf_printf(&s, "%s{\"name\":", first ? "" : ",");
		wbuf_str(&s, t->name);
		wbuf_printf(&s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"paired\":\"%s\"}", t->host, t->liveid, t->id);
		first = 0;
	}
	for (int i = 0; i < uop.nfound; i++) {
		struct disc_info *di = &uop.found[i];
		if (console_by_host(di->host) || console_by_liveid(di->liveid)) continue;
		wbuf_printf(&s, "%s{\"name\":", first ? "" : ",");
		wbuf_str(&s, di->name);
		wbuf_printf(&s, ",\"host\":\"%s\",\"liveId\":\"%s\",\"paired\":\"\"}", di->host, di->liveid);
		first = 0;
	}
	wbuf_printf(&s, "]}");
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	else worker_reply_err(ctx, id_raw, "failed", "The Xbox list is too large to send.");
	wbuf_free(&s);
}

static void on_discover_start(struct worker_ctx *ctx, const char *id_raw) {
	if (uop.kind == UOP_DISCOVER || uop.kind != UOP_NONE) {
		reply_discover(ctx, id_raw);
		return;
	}
	uop.nfound = 0;
	uop_start(ctx, UOP_DISCOVER, "", NULL, 2500);
	reply_discover(ctx, id_raw);
}

static void on_pair_start(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char host[40] = "", name[80] = "";
	wjson_param_str(params, pend, "host", host, sizeof host);
	wjson_param_str(params, pend, "name", name, sizeof name);
	if (!host[0]) wjson_param_str(params, pend, "candidateId", host, sizeof host);
	if (!w_valid_ipv4(host)) {
		worker_reply_err(ctx, id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40.");
		return;
	}
	struct console *known = console_by_host(host);
	if (!known && console_count() >= MAX_CONSOLES) {
		worker_reply_err(ctx, id_raw, "conflict", "This hub already has 8 Xbox consoles.");
		return;
	}
	memset(&pair, 0, sizeof pair);
	snprintf(pair.host, sizeof pair.host, "%s", host);
	snprintf(pair.name, sizeof pair.name, "%s", name);
	w_sanitize_name(pair.name);
	pair.started = w_now_ms();
	if (known && known->name[0] && !pair.name[0]) snprintf(pair.name, sizeof pair.name, "%s", known->name);
	uop_start(ctx, UOP_PAIR, pair.host, NULL, 4000);
	pair.state = P_CONNECTING;
	reply_pair(ctx, id_raw);
}

static void on_pair_cancel(struct worker_ctx *ctx, const char *id_raw) {
	if (uop.kind == UOP_PAIR) uop_stop(ctx);
	pair.state = P_IDLE;
	pair.saving = 0;
	pair.error[0] = 0;
	pair.console_id[0] = 0;
	reply_pair(ctx, id_raw);
}

static void on_settings_get(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such Xbox."); return; }
	struct wbuf s;
	wbuf_init(&s, 1024);
	wbuf_printf(&s, "{\"device\":\"%s\",\"revision\":%u,\"values\":{\"host\":\"%s\",\"name\":",
	            t->id, cfg_revision, t->host);
	wbuf_str(&s, t->name);
	wbuf_printf(&s, "}}");
	if (!s.over && s.b) worker_reply_ok(ctx, id_raw, s.b);
	wbuf_free(&s);
}

static void on_settings_validate(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char host[40] = "";
	if (wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0] && !w_valid_ipv4(host)) {
		worker_reply_err(ctx, id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40.");
		return;
	}
	worker_reply_ok(ctx, id_raw, "{\"valid\":true}");
}

static void on_settings_apply(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "", host[40] = "", name[80] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { worker_reply_err(ctx, id_raw, "invalid", "No such Xbox."); return; }
	int rev = 0;
	if (wjson_param_int(params, pend, "revision", &rev) == 0 && rev != (int)cfg_revision) {
		worker_reply_err(ctx, id_raw, "conflict", "The Xbox settings changed; reload and try again.");
		return;
	}
	int has_host = wjson_param_str(params, pend, "host", host, sizeof host) == 0 && host[0];
	int has_name = wjson_param_str(params, pend, "name", name, sizeof name) == 0 && name[0];
	if (has_host && !w_valid_ipv4(host)) {
		worker_reply_err(ctx, id_raw, "invalid", "Enter the Xbox's IPv4 address, such as 192.168.1.40.");
		return;
	}
	if (waiter.used) { worker_reply_err(ctx, id_raw, "busy", "The hub is still saving the last change."); return; }
	if (has_host) { snprintf(t->host, sizeof t->host, "%s", host); t->last_ok = 0; t->power_known = 0; t->last_poll = 0; }
	if (has_name) { snprintf(t->name, sizeof t->name, "%s", name); w_sanitize_name(t->name); }
	worker_state_dirty(ctx, t->id);
	cfg_revision++;
	unsigned gen = vault_save_consoles(ctx);
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 1;
	waiter.gen = gen;
	waiter.deadline = w_now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", dev);
}

static void on_unpair(struct worker_ctx *ctx, const char *id_raw, const char *params, const char *pend) {
	char dev[CONSOLE_ID_MAX] = "";
	p_console_id(params, pend, dev, sizeof dev);
	struct console *t = console_by_id(dev);
	if (!t) { worker_reply_ok(ctx, id_raw, "{\"note\":\"no such Xbox\"}"); return; }
	if (waiter.used) { worker_reply_err(ctx, id_raw, "busy", "The hub is still saving the last change."); return; }
	logmsg("forgot Xbox %s (%s)", t->id, t->name);
	worker_state_forget(ctx, t->id);
	memset(t, 0, sizeof *t);
	unsigned gen = vault_save_consoles(ctx);
	waiter.used = 1;
	snprintf(waiter.id_raw, sizeof waiter.id_raw, "%s", id_raw);
	waiter.kind = 2;
	waiter.gen = gen;
	waiter.deadline = w_now_ms() + SAVE_WAIT_MS;
	snprintf(waiter.console_id, sizeof waiter.console_id, "%s", dev);
}

static void waiter_finish(struct worker_ctx *ctx, int ok) {
	if (!waiter.used) return;
	int kind = waiter.kind;
	char id_raw[24];
	snprintf(id_raw, sizeof id_raw, "%s", waiter.id_raw);
	waiter.used = 0;
	if (kind == 3) {
		pair.saving = 0;
		if (ok) pair.state = P_PAIRED;
		else if (pair.state == P_VERIFY) pair_fail(ctx, "Couldn't save the Xbox on the hub.");
		return;
	}
	if (!id_raw[0]) return;
	if (!ok) worker_reply_err(ctx, id_raw, "failed", "Couldn't save the settings on the hub.");
	else worker_reply_ok(ctx, id_raw, "{}");
}

static int on_hello(struct worker_ctx *ctx, const char *hello_json, size_t len) {
	(void)hello_json; (void)len;
	if (worker_minor(ctx) >= 1) {
		load_next(ctx);
	} else {
		vault_loaded = 1;
		worker_set_ready(ctx, 1);
	}
	return 0;
}

static int on_rpc(struct worker_ctx *ctx, const char *id_raw, const char *method,
                  const char *params, size_t params_len) {
	const char *pend = params + params_len;
	if (!strcmp(method, "state.get")) on_state_get(ctx, id_raw, params, pend);
	else if (!strcmp(method, "discover.start")) on_discover_start(ctx, id_raw);
	else if (!strcmp(method, "discover.status")) reply_discover(ctx, id_raw);
	else if (!strcmp(method, "discover.cancel")) {
		if (uop.kind == UOP_DISCOVER) uop_stop(ctx);
		reply_discover(ctx, id_raw);
	} else if (!strcmp(method, "pair.start")) on_pair_start(ctx, id_raw, params, pend);
	else if (!strcmp(method, "pair.status")) reply_pair(ctx, id_raw);
	else if (!strcmp(method, "pair.cancel")) on_pair_cancel(ctx, id_raw);
	else if (!strcmp(method, "pair.submit")) reply_pair(ctx, id_raw);
	else if (!strcmp(method, "settings.get")) on_settings_get(ctx, id_raw, params, pend);
	else if (!strcmp(method, "settings.validate")) on_settings_validate(ctx, id_raw, params, pend);
	else if (!strcmp(method, "settings.apply")) on_settings_apply(ctx, id_raw, params, pend);
	else if (!strcmp(method, "unpair")) on_unpair(ctx, id_raw, params, pend);
	else return -1;
	return 0;
}

static void emit_states(struct worker_ctx *ctx) {
	if (!worker_ready_sent(ctx) || worker_minor(ctx) < 1) return;
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (!t->used) continue;
		char buf[640];
		struct wbuf s;
		wbuf_init_fixed(&s, buf, sizeof buf);
		wbuf_printf(&s, "{\"deviceId\":\"%s\",\"reachable\":%s,\"fresh\":%s,"
		                "\"on\":%s,\"paired\":%s,\"connected\":%s,\"power\":\"%s\",\"keys_sent\":%lu,\"host\":\"%s\"",
		            t->id, console_reachable(t) ? "true" : "false", console_reachable(t) ? "true" : "false",
		            console_reachable(t) && t->on ? "true" : "false",
		            t->liveid[0] ? "true" : "false", console_reachable(t) ? "true" : "false",
		            power_of(t), t->sends, t->host);
		wbuf_printf(&s, ",\"name\":");
		wbuf_str(&s, t->name);
		wbuf_printf(&s, ",\"error\":");
		wbuf_str(&s, t->error);
		wbuf_printf(&s, "}");
		if (!s.over) worker_emit_state_changed(ctx, t->id, buf);
	}
}

static void on_tick(struct worker_ctx *ctx, uint64_t now_u64) {
	int64_t now = (int64_t)now_u64;
	udp_step(ctx, now);
	for (int i = 0; i < MAX_CONSOLES; i++) {
		struct console *t = &consoles[i];
		if (t->used) console_po_step(ctx, t, now);
	}
	if (vault_loaded && uop.kind == UOP_NONE) {
		for (int i = 0; i < MAX_CONSOLES; i++) {
			struct console *t = &consoles[i];
			if (!t->used || t->po_active) continue;
			if (!t->last_poll || now - t->last_poll >= 15000) {
				t->last_poll = now;
				uop_start(ctx, UOP_POLL, t->host, t->id, 1300);
				break;
			}
		}
	}
	load_next(ctx);
	if (waiter.used && now >= waiter.deadline) waiter_finish(ctx, 0);
	emit_states(ctx);
}

static const struct worker_ops xbox_ops = {
	.plugin_id = "com.melodious.xbox",
	.on_hello = on_hello,
	.on_cmd = on_cmd,
	.on_rpc = on_rpc,
	.on_tick = on_tick,
	.poll_ms = 50,
};

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) opt_verbose = 1;
		else if (!strcmp(argv[i], "--udp-port") && i + 1 < argc) opt_udp_port = atoi(argv[++i]);
	}
	memset(&pair, 0, sizeof pair);
	udp_fd = udp_open();
	int rc = worker_run(argc, argv, &xbox_ops, NULL);
	if (udp_fd >= 0) close(udp_fd);
	return rc;
}
