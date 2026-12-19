/*
 * worker_ssdp.h — Non-blocking SSDP M-SEARCH multicast discovery on
 * worker_watch_fd() and small XML tag/attribute helpers for plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_SSDP_H
#define WORKER_SDK_SSDP_H

#include <stddef.h>
#include <stdint.h>

#include "worker_runtime.h"

#define WORKER_SSDP_MAX_TARGETS 4

struct worker_ssdp_reply {
	const char *raw;             /* NUL-terminated UDP datagram */
	size_t raw_len;
	const char *from_ip;         /* sender IPv4 address */
	const char *location;        /* LOCATION header (or "") */
	const char *location_ip;     /* valid IPv4 host from LOCATION, else from_ip */
	const char *st;              /* ST header, fallback NT (or "") */
	const char *usn;             /* USN header (or "") */
	const char *server;          /* SERVER header (or "") */
};

typedef void (*worker_ssdp_reply_cb)(void *owner, const struct worker_ssdp_reply *reply);
typedef void (*worker_ssdp_done_cb)(void *owner);

struct worker_ssdp_cfg {
	const char *const *targets;  /* ST target strings (1..WORKER_SSDP_MAX_TARGETS) */
	size_t ntargets;
	int mx;                      /* MX value (0 -> 2) */
	int window_ms;               /* total discovery window (0 -> 2500) */
	int repeat_ms;               /* resend interval (0 = send once) */
	int match_st;                /* 1 = only pass replies matching a target (ci) */
	int require_location;        /* 1 = skip replies with empty LOCATION */
};

struct worker_ssdp {
	struct worker_ctx *ctx;
	int fd;
	int active;
	const char *targets[WORKER_SSDP_MAX_TARGETS];
	size_t ntargets;
	int mx;
	int repeat_ms;
	int match_st;
	int require_location;
	int64_t until;
	int64_t next_probe;
	worker_ssdp_reply_cb on_reply;
	worker_ssdp_done_cb on_done;
	void *owner;
};

int worker_ssdp_start(struct worker_ssdp *s, struct worker_ctx *ctx,
                      const struct worker_ssdp_cfg *cfg,
                      worker_ssdp_reply_cb on_reply, worker_ssdp_done_cb on_done,
                      void *owner);
void worker_ssdp_tick(struct worker_ssdp *s, int64_t now);
void worker_ssdp_stop(struct worker_ssdp *s);
int worker_ssdp_active(const struct worker_ssdp *s);

int worker_ssdp_header(const char *msg, const char *name, char *out, size_t cap);

void wxml_unescape(char *s);
int wxml_field(const char *xml, const char *tag, char *out, size_t cap);
int wxml_field_trimmed(const char *xml, const char *tag, char *out, size_t cap);
int wxml_attr(const char *tag_start, const char *tag_end, const char *name, char *out, size_t cap);
const char *wxml_find_open(const char *p, const char *end, const char *tag);

#endif
