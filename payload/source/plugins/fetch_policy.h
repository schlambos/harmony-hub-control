#ifndef PLUGINS_FETCH_POLICY_H
#define PLUGINS_FETCH_POLICY_H

#include <stddef.h>
#include <stdint.h>

#define FETCH_URL_MAX 2048
#define FETCH_HOST_MAX 64
#define FETCH_MAX_REDIRECTS 3

struct fetch_url {
    char host[FETCH_HOST_MAX];
    char target[FETCH_URL_MAX];
};

struct fetch_response {
    int status;
    long long content_length; /* -1 when absent */
    int chunked;
    char location[FETCH_URL_MAX];
};

/* https://host/target only: no userinfo, port or fragment, lower-case host
 * letters, digits, '.' and '-', no control or shell-special bytes. NULL when
 * accepted, else an error code. */
const char *fetch_url_parse(const char *url, struct fetch_url *out);

/* The entry URL: github.com, /schlambos/melodious-plugins/releases/download/<tag>/<asset>,
 * and nothing else (no query, no "..", tag and asset use [A-Za-z0-9._-]). */
int fetch_entry_allowed(const struct fetch_url *url);

/* The hosts a release download may redirect to. */
int fetch_redirect_host_allowed(const char *host);

/* Loopback, RFC 1918, link-local and 0.0.0.0/8 (which connects to loopback).
 * `addr` is host byte order. */
int fetch_address_refused(uint32_t addr);

/* Status line and the headers the fetch needs. 0 on success, -1 when the
 * block is malformed (bad status line, repeated or non-numeric length). */
int fetch_parse_response(const char *head, size_t len, struct fetch_response *out);

#endif
