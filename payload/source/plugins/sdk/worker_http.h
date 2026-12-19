/*
 * worker_http.h — Non-blocking HTTP/1.1 (and HTTP/1.0) client on worker_watch_fd()
 * with optional BearSSL TLS (-DWORKER_HTTP_TLS) for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_HTTP_H
#define WORKER_SDK_HTTP_H

#include <stddef.h>
#include <stdint.h>

#include "worker_runtime.h"
#ifdef WORKER_HTTP_TLS
#include "worker_tls.h"
#endif

#define WORKER_HTTP_DEFAULT_TIMEOUT_MS 2000
#define WORKER_HTTP_DEFAULT_MAX_RESP 24576
#define WORKER_HTTP_REQ_MAX 20480

enum worker_http_err {
	WORKER_HTTP_OK = 0,
	WORKER_HTTP_ERR_SOCKET = -1,
	WORKER_HTTP_ERR_TIMEOUT = -2,
	WORKER_HTTP_ERR_CONNECT = -3,
	WORKER_HTTP_ERR_IO = -4,
	WORKER_HTTP_ERR_TOO_LARGE = -5,
	WORKER_HTTP_ERR_TLS = -6,
	WORKER_HTTP_ERR_BAD_REQ = -7,
	WORKER_HTTP_ERR_BAD_STATUS = -8,
	WORKER_HTTP_ERR_OOM = -9,
};

struct worker_http_header {
	const char *name;
	const char *value;
};

struct worker_http_req {
	const char *method;          /* "GET", "POST", ... */
	const char *addr;            /* IPv4 literal for connect() */
	int port;
	const char *host_hdr;        /* Host header value (defaults to addr) */
	const char *path;            /* path + optional query string */
	const char *http_version;    /* NULL -> "HTTP/1.1" */
	const struct worker_http_header *headers;
	size_t nheaders;
	const char *content_type;    /* optional Content-Type header */
	const void *body;            /* optional request body */
	size_t body_len;
	int send_content_length;     /* emit Content-Length even when body_len == 0 */
	int eof_only;                /* 1 = read until EOF (HTTP/1.0 mode; ignore CL/chunked) */
	int error_on_overflow;       /* 1 = fail with WORKER_HTTP_ERR_TOO_LARGE, 0 = truncate */
	int timeout_ms;              /* overall deadline (0 -> 2000 ms) */
	int connect_timeout_ms;      /* connect-phase deadline (0 -> timeout_ms) */
	int max_resp;                /* max total response bytes (0 -> 24576) */
	int use_tls;                 /* requires -DWORKER_HTTP_TLS */
	int tls_mode;                /* WORKER_TLS_SELF_SIGNED or WORKER_TLS_PINNED_SHA256 */
	const unsigned char *tls_pin_sha256;
	const char *tls_sni;         /* optional SNI hostname (< 120 chars sent) */
};

struct worker_http_resp {
	int err;                     /* enum worker_http_err */
	int status;                  /* HTTP status code, or 0 on transport error */
	const char *raw;             /* raw response (headers intact + body area), NUL-terminated */
	size_t raw_len;
	const char *headers;         /* pointer to raw (length hdr_len) */
	size_t hdr_len;
	const char *body;            /* decoded body (dechunked if chunked & !eof_only), NUL-terminated */
	size_t body_len;
	int chunked;
	int content_length;          /* -1 if absent */
	int truncated;
};

typedef void (*worker_http_cb)(void *owner, const struct worker_http_resp *resp);

struct worker_http {
	struct worker_ctx *ctx;
	int fd;
	int active;
	int connecting;
	int use_tls;
	int tls_up;
	int eof_only;
	int error_on_overflow;
	int hdr_parsed;
	size_t hdr_len;
	size_t body_off;
	int status;
	int content_length;
	int chunked;
	int truncated;
	size_t max_resp;
	int64_t deadline;
	int64_t connect_deadline;
	char *req;
	size_t req_len;
	size_t req_sent;
	char *resp;
	size_t resp_len;
	size_t resp_cap;
#ifdef WORKER_HTTP_TLS
	struct worker_tls *tls;
#endif
	worker_http_cb on_done;
	void *owner;
};

int worker_http_start(struct worker_http *h, struct worker_ctx *ctx,
                      const struct worker_http_req *req,
                      worker_http_cb on_done, void *owner);
void worker_http_tick(struct worker_http *h, int64_t now);
void worker_http_abort(struct worker_http *h);
int worker_http_active(const struct worker_http *h);
int worker_http_header(const struct worker_http_resp *resp, const char *name,
                       char *out, size_t cap);

#endif
