#include "config_paths.h"
#include "http.h"
#include "auth.h"
#include "io.h"

void html(FILE *f, const char *s) {
    while (*s) {
        switch (*s) {
        case '&': fputs("&amp;", f); break;
        case '<': fputs("&lt;", f); break;
        case '>': fputs("&gt;", f); break;
        case '"': fputs("&quot;", f); break;
        case '\'': fputs("&#39;", f); break;
        default: fputc(*s, f); break;
        }
        s++;
    }
}

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void url_decode(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '+') {
            *w++ = ' ';
            r++;
        } else if (*r == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            *w++ = (char)(hexval(r[1]) * 16 + hexval(r[2]));
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

void form_value(const char *body, const char *name, char *out, size_t outlen) {
    size_t namelen = strlen(name);
    const char *p = body;
    if (!outlen) return;
    out[0] = 0;
    if (!body) return;
    while (p && *p) {
        const char *eq = strchr(p, '=');
        const char *amp = strchr(p, '&');
        size_t keylen, vallen;
        if (!eq) return;
        if (amp && amp < eq) {
            p = amp + 1;
            continue;
        }
        keylen = (size_t)(eq - p);
        if (keylen == namelen && strncmp(p, name, namelen) == 0) {
            const char *vstart = eq + 1;
            const char *vend = amp ? amp : p + strlen(p);
            vallen = (size_t)(vend - vstart);
            if (vallen >= outlen) vallen = outlen - 1;
            memcpy(out, vstart, vallen);
            out[vallen] = 0;
            url_decode(out);
            return;
        }
        p = amp ? amp + 1 : NULL;
    }
}

void query_value(const char *path, const char *name, char *out, size_t outlen) {
    const char *q = strchr(path, '?');
    if (!q) {
        if (outlen) out[0] = 0;
        return;
    }
    form_value(q + 1, name, out, outlen);
}

int form_checked(const char *body, const char *name) {
    char tmp[8];
    form_value(body, name, tmp, sizeof(tmp));
    return tmp[0] != 0;
}

int content_length(const char *headers) {
    /* Only a real Content-Length header counts: the name must start a
       header line inside the header block. A substring in the request
       line, another header's value, or the body must not desync the
       body framing (B6). */
    const char *block_end = strstr(headers, "\r\n\r\n");
    const char *limit = block_end ? block_end + 4 : headers + strlen(headers);
    const char *p = headers;
    while (p < limit && *p) {
        const char *eol = strchr(p, '\n');
        if (!eol || eol >= limit) eol = limit;
        if ((size_t)(eol - p) >= 15 && strncasecmp(p, "content-length:", 15) == 0) {
            const char *v = p + 15;
            long value;
            char *end;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            errno = 0;
            value = strtol(v, &end, 10);
            if (errno != 0 || end == v || value < 0) return 0;
            if (value > MAX_IMPORT_BODY) return MAX_IMPORT_BODY + 1;
            return (int)value;
        }
        p = eol < limit ? eol + 1 : limit;
    }
    return 0;
}

static int status_is_503(const char *status) {
    return status != NULL && strncmp(status, "503", 3) == 0;
}

static int retry_after_seconds = 0;

void http_set_retry_after(int seconds) {
    retry_after_seconds = seconds > 0 ? seconds : 0;
}

/* The Retry-After line of a 503, or nothing for any other status. */
static const char *retry_after_header(const char *status, char *out, size_t outlen) {
    out[0] = 0;
    if (!status_is_503(status)) return out;
    if (retry_after_seconds > 0) snprintf(out, outlen, "Retry-After: %d\r\n", retry_after_seconds);
    else snprintf(out, outlen, "Retry-After: " WEBUI_RETRY_AFTER_S "\r\n");
    return out;
}

void send_text(int fd, const char *status, const char *body) {
    char hdr[256], retry[40];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %s\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\nConnection: close\r\n%s\r\n",
        status, retry_after_header(status, retry, sizeof(retry)));
    send(fd, hdr, strlen(hdr), 0);
    send(fd, body, strlen(body), 0);
}

void send_all(int fd, const char *data, size_t len) {
    while (len > 0) {
        ssize_t sent = send(fd, data, len, 0);
        if (sent <= 0) return;
        data += sent;
        len -= (size_t)sent;
    }
}

/* Only a real IPv4 answer may be copied into a sockaddr_in (B4). musl's
   gethostbyname only ever returns AF_INET, so the bad-length case is not
   reachable with a conforming resolver; the check stays anyway. */
static int hostent_ipv4_ok(const struct hostent *he) {
    return he && he->h_addrtype == AF_INET &&
        he->h_length == (int)sizeof(struct in_addr) &&
        he->h_addr_list && he->h_addr_list[0];
}

int http_get_body(const char *host, const char *path, char **body, size_t max_body, char *err, size_t errlen) {
    struct hostent *he;
    struct sockaddr_in addr;
    struct timeval tv;
    int fd, status = 0;
    char req[1024];
    char *buf, *hdr_end, *p;
    size_t cap = max_body + 8192, n = 0, body_len;
    ssize_t got;
    *body = NULL;
    if (errlen) err[0] = 0;
    he = gethostbyname(host);
    if (!hostent_ipv4_ok(he)) {
        snprintf(err, errlen, "dns failed");
        return -1;
    }
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(err, errlen, "socket failed");
        return -1;
    }
    tv.tv_sec = 8;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(80);
    memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        snprintf(err, errlen, "connect failed");
        return -1;
    }
    snprintf(req, sizeof(req),
        "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: HarmonyHubControl/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n",
        path, host);
    send_all(fd, req, strlen(req));
    buf = (char *)malloc(cap + 1);
    if (!buf) {
        close(fd);
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    while (n < cap) {
        got = recv(fd, buf + n, cap - n, 0);
        if (got <= 0) break;
        n += (size_t)got;
    }
    close(fd);
    buf[n] = 0;
    if (n == cap) {
        free(buf);
        snprintf(err, errlen, "response too large");
        return -1;
    }
    sscanf(buf, "HTTP/%*s %d", &status);
    hdr_end = strstr(buf, "\r\n\r\n");
    if (!hdr_end || status != 200) {
        free(buf);
        snprintf(err, errlen, "http %d", status);
        return -1;
    }
    p = hdr_end + 4;
    while (*p && isspace((unsigned char)*p)) p++;
    body_len = strlen(p);
    if (body_len > max_body) {
        free(buf);
        snprintf(err, errlen, "body too large");
        return -1;
    }
    *body = (char *)malloc(body_len + 1);
    if (!*body) {
        free(buf);
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    memcpy(*body, p, body_len + 1);
    free(buf);
    return 0;
}

void send_file_download(int fd, const char *path, const char *filename, const char *ctype) {
    char hdr[512];
    char *data;
    size_t len = 0;
    data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data) {
        send_text(fd, "404 Not Found", "file not available\n");
        return;
    }
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
        ctype, (unsigned long)len, filename);
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, data, len);
    free(data);
}

FILE *send_json_start(int fd, const char *status) {
    char hdr[256], retry[40];
    FILE *f;
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %s\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\n%s\r\n",
        status, retry_after_header(status, retry, sizeof(retry)));
    send(fd, hdr, strlen(hdr), 0);
    f = fdopen(dup(fd), "w");
    return f;
}

void peer_ip_string(int fd, char *out, size_t outlen) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (!outlen) return;
    snprintf(out, outlen, "local");
    if (getpeername(fd, (struct sockaddr *)&addr, &len) == 0 &&
            addr.sin_family == AF_INET) {
        if (!inet_ntop(AF_INET, &addr.sin_addr, out, (socklen_t)outlen)) {
            snprintf(out, outlen, "local");
        }
    }
}

int peer_is_loopback(int fd) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (getpeername(fd, (struct sockaddr *)&addr, &len) == 0 &&
            addr.sin_family == AF_INET) {
        return ntohl(addr.sin_addr.s_addr) == INADDR_LOOPBACK;
    }
    return 0;
}

void send_embedded_asset(
    int fd,
    const struct request *req,
    const unsigned char *data,
    unsigned int len,
    const char *content_type
) {
    char hdr[384];
    if (!req->accepts_gzip) {
        /* The assets are stored gzip-9 only: a request that does not ask for
           gzip is refused, never handed bytes it would misread. */
        static const char refused[] =
            "HTTP/1.1 406 Not Acceptable\r\nContent-Type: text/plain\r\nVary: Accept-Encoding\r\n"
            "Cache-Control: no-store\r\nConnection: close\r\n\r\n"
            "This hub serves its web interface gzip-encoded; ask for it with Accept-Encoding: gzip.\n";
        send_all(fd, refused, sizeof(refused) - 1);
        return;
    }
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Encoding: gzip\r\nVary: Accept-Encoding\r\n"
        "Content-Length: %u\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
        content_type, len);
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, (const char *)data, (size_t)len);
}

/* The request path is route, alone or followed by a query. The length comes
   from route itself, so a renamed route can't leave a stale count behind. */
int path_is(const char *path, const char *route) {
    size_t n = strlen(route);
    return strncmp(path, route, n) == 0 && (path[n] == 0 || path[n] == '?');
}

void free_request(struct request *req) {
    if (!req) return;
    free(req->body);
    req->body = NULL;
    req->body_len = 0;
    if (req->import_locked) {
        close(req->import_lock_fd); /* closing releases the flock */
        req->import_locked = 0;
    }
}

/* One restore at a time: two would interleave their file writes, and each
   holds its body and a decoded member in memory. Non-blocking. Returns the
   open descriptor the caller closes when done; -1 when another restore
   holds the lock (the only "busy" answer); -2 when no lock could be made
   (no lock file), which must not stop a restore. */
int import_lock_take(void) {
    int fd = open(IMPORT_LOCK_FILE, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return IMPORT_LOCK_UNAVAILABLE;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int busy = errno == EWOULDBLOCK;
        close(fd);
        return busy ? IMPORT_LOCK_BUSY : IMPORT_LOCK_UNAVAILABLE;
    }
    return fd;
}

int request_is_import_route(const struct request *req) {
    return strcmp(req->method, "POST") == 0 && strncmp(req->path, "/api/import", 11) == 0 &&
        (req->path[11] == 0 || req->path[11] == '?');
}

static int request_is_activity_save_route(const struct request *req) {
    return strcmp(req->method, "POST") == 0 && path_is(req->path, "/api/activity-save");
}

/* A header's value without surrounding blanks; a value too long for dst is
 * stored as "\x01", which matches nothing. */
void request_header_copy(char *dst, size_t size, const char *v, const char *end) {
    while (v < end && (*v == ' ' || *v == '\t')) v++;
    while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
    if ((size_t)(end - v) >= size) {
        snprintf(dst, size, "\x01");
        return;
    }
    memcpy(dst, v, (size_t)(end - v));
    dst[end - v] = 0;
}

/* Routes that change the hub's radio or reboot it take only a JSON request
 * from the hub's own pages: a Content-Type of application/json can't be sent
 * cross-site without a CORS preflight, which this server never approves, and
 * a browser's Origin, when present, must be this host. Clients that aren't
 * browsers send no Origin. Without this, any web page open on the LAN could
 * post a text/plain body here while sign-in is off. */
int request_same_origin_json(const struct request *req) {
    const char *ct = req->content_type, *o = req->origin;
    size_t n = strlen("application/json");
    if (strncasecmp(ct, "application/json", n) != 0 ||
        (ct[n] != 0 && ct[n] != ';' && ct[n] != ' ' && ct[n] != '\t')) return 0;
    if (!req->has_origin) return 1;
    if (strncasecmp(o, "http://", 7) == 0) o += 7;
    else if (strncasecmp(o, "https://", 8) == 0) o += 8;
    else return 0;
    return req->host[0] && strcasecmp(o, req->host) == 0;
}

/* B2 (D4a): for every state-changing POST, an Origin header, when the
   request carries one, must name this host. Browsers always send Origin
   on POSTs, so a page on another LAN site is refused here even with a
   plain form body; clients that are not browsers (curl, scripts, Home
   Assistant's aiohttp, the desktop shell's forwarder, Android's OkHttp,
   the engine's loopback posts) send no Origin and are unaffected. The
   captive portal is a separate binary (codex_portal) and never calls
   this server. A "null" or non-http(s) Origin matches nothing. */
int request_origin_matches_host(const struct request *req) {
    const char *o = req->origin;
    size_t n;
    if (!req->has_origin) return 1;
    if (strncasecmp(o, "http://", 7) == 0) o += 7;
    else if (strncasecmp(o, "https://", 8) == 0) o += 8;
    else return 0;
    n = strcspn(o, "/");
    if (!req->host[0]) return 0;
    return strlen(req->host) == n && strncasecmp(o, req->host, n) == 0;
}

void send_origin_refused(int fd, const struct request *req) {
    /* API routes answer with the same refusal body the same-origin JSON
       guard has always used, so the web app shows one message for 403s. */
    if (strncmp(req->path, "/api/", 5) == 0) {
        send_cross_site_refused(fd);
        return;
    }
    send_text(fd, "403 Forbidden", "cross-site request refused\n");
}

void send_cross_site_refused(int fd) {
    FILE *f = send_json_start(fd, "403 Forbidden");
    if (!f) return;
    fputs("{\"ok\":false,\"error\":\"This change takes a JSON request (Content-Type: application/json) "
        "from the hub's own web app.\"}\n", f);
    fclose(f);
}

/* True when an Accept-Encoding value lists gzip with a non-zero q. A request
   that does not ask for gzip gets no gzip bytes. */
static int accept_encoding_has_gzip(const char *v, const char *end) {
    while (v < end) {
        const char *tok, *param;
        while (v < end && (*v == ' ' || *v == '\t' || *v == ',')) v++;
        tok = v;
        while (v < end && *v != ',' && *v != ';' && *v != ' ' && *v != '\t') v++;
        if (v - tok != 4 || strncasecmp(tok, "gzip", 4) != 0) {
            while (v < end && *v != ',') v++;
            continue;
        }
        for (param = v; param < end && *param != ','; param++) {
            if (*param == ';' && end - param >= 4 && (param[1] == 'q' || param[1] == 'Q') && param[2] == '=') {
                char *num_end;
                double q = strtod(param + 3, &num_end);
                if (num_end > param + 3 && num_end <= end && q <= 0.0) return 0;
            }
        }
        return 1;
    }
    return 0;
}

/* Parse a NUL-terminated HTTP request header buffer buf (length n) into req.
   Returns 1 when no complete header block ("\r\n\r\n") is present yet, 0 when
   parsed (setting *header_len_out and *content_length_out when non-NULL), -1
   on malformed request lines, or -2 when the request path exceeds req->path. */
int parse_http_request(
    char *buf,
    int n,
    struct request *req,
    int *header_len_out,
    int *content_length_out
) {
    char *header_end, *line_end, *p;
    int orig_clen, header_len;
    if (!buf || !req || n <= 0) return -1;
    header_end = strstr(buf, "\r\n\r\n");
    if (!header_end) return 1;
    memset(req, 0, sizeof(*req));
    header_len = (int)(header_end + 4 - buf);
    orig_clen = content_length(buf);
    if (orig_clen < 0) orig_clen = 0;
    line_end = strstr(buf, "\r\n");
    if (!line_end) return -1;
    *line_end = 0;
    {
        /* Checked by hand, not sscanf: %255s would silently
           truncate an over-long path and route the request to
           the wrong handler. -2 tells handle_client to answer
           414 (B6). */
        char *sp = strchr(buf, ' ');
        char *path_end;
        if (!sp || (size_t)(sp - buf) >= sizeof(req->method)) {
            *line_end = '\r';
            return -1;
        }
        memcpy(req->method, buf, (size_t)(sp - buf));
        req->method[sp - buf] = 0;
        while (*sp == ' ') sp++;
        path_end = strchr(sp, ' ');
        if (!path_end) path_end = line_end;
        if ((size_t)(path_end - sp) >= sizeof(req->path)) {
            *line_end = '\r';
            return -2;
        }
        memcpy(req->path, sp, (size_t)(path_end - sp));
        req->path[path_end - sp] = 0;
        if (!req->method[0] || !req->path[0]) {
            *line_end = '\r';
            return -1;
        }
    }
    *line_end = '\r';
    p = line_end + 2;
    while (p < header_end) {
        char *e = strstr(p, "\r\n");
        if (!e) break;
        if (strncasecmp(p, "Authorization:", 14) == 0) {
            char *v = p + 14;
            while (*v == ' ' || *v == '\t') v++;
            snprintf(req->auth, sizeof(req->auth), "%.*s", (int)(e - v), v);
        } else if (strncasecmp(p, "Content-Type:", 13) == 0) {
            request_header_copy(req->content_type, sizeof(req->content_type), p + 13, e);
        } else if (strncasecmp(p, "Origin:", 7) == 0) {
            req->has_origin = 1;
            request_header_copy(req->origin, sizeof(req->origin), p + 7, e);
        } else if (strncasecmp(p, "Host:", 5) == 0) {
            request_header_copy(req->host, sizeof(req->host), p + 5, e);
        } else if (strncasecmp(p, "Accept-Encoding:", 16) == 0) {
            if (accept_encoding_has_gzip(p + 16, e)) req->accepts_gzip = 1;
        }
        p = e + 2;
    }
    if (header_len_out) *header_len_out = header_len;
    if (content_length_out) *content_length_out = orig_clen;
    return 0;
}

static void drain_request_body(int fd, size_t remaining) {
    char sink[4096];
    while (remaining > 0) {
        size_t chunk = remaining > sizeof(sink) ? sizeof(sink) : remaining;
        ssize_t r = recv(fd, sink, chunk, 0);
        if (r <= 0) break;
        remaining -= (size_t)r;
    }
}

static void http_write_json_string(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fputc('\\', f);
            fputc(c, f);
        } else if (c == '\n') {
            fputs("\\n", f);
        } else if (c == '\r') {
            fputs("\\r", f);
        } else if (c == '\t') {
            fputs("\\t", f);
        } else if (c >= 0x20) {
            fputc(c, f);
        }
    }
    fputc('"', f);
}

int read_request(int fd, struct request *req) {
    char *buf;
    int n = 0, orig_clen = 0, header_len = 0;
    size_t body_cap;
    memset(req, 0, sizeof(*req));
    buf = (char *)malloc(MAX_REQUEST_HEADER);
    if (!buf) return -1;
    while (n < MAX_REQUEST_HEADER - 1) {
        int got = recv(fd, buf + n, MAX_REQUEST_HEADER - 1 - n, 0);
        int parsed;
        if (got <= 0) {
            free(buf);
            return -1;
        }
        n += got;
        buf[n] = 0;
        parsed = parse_http_request(buf, n, req, &header_len, &orig_clen);
        if (parsed == 1) continue;
        if (parsed < 0) {
            free(buf);
            return parsed;
        }
        /* Raw restores and activity saves take more than MAX_REQUEST_BODY.
           Only a restore waits its turn: while another restore runs (or the
           caller may not use the hub), its body is not read at all. */
        body_cap = request_is_import_route(req) ? MAX_IMPORT_BODY
            : request_is_activity_save_route(req) ? MAX_ACTIVITY_SAVE_BODY : MAX_REQUEST_BODY;
        if (orig_clen > 0) {
            size_t want = (size_t)orig_clen > body_cap ? body_cap : (size_t)orig_clen;
            size_t have = (size_t)(n > header_len ? n - header_len : 0), got_total;
            if (request_is_import_route(req) && webui_auth_ok(req)) {
                req->import_lock_fd = import_lock_take();
                if (req->import_lock_fd == IMPORT_LOCK_BUSY) {
                    req->import_busy = 1;
                    free(buf);
                    return 0;
                }
                req->import_locked = req->import_lock_fd >= 0;
            }
            if (!request_is_import_route(req) && (size_t)orig_clen <= body_cap && want >= 131072) {
                long total_kb = 0, usable_kb = 0;
                if (sys_memory_kb(&total_kb, &usable_kb) == 0 &&
                        usable_kb < (long)(want / 1024) + 3072) {
                    size_t rem = (size_t)orig_clen > have ? (size_t)orig_clen - have : 0;
                    drain_request_body(fd, rem);
                    req->low_memory = 1;
                    free(buf);
                    return 0;
                }
            }
            req->body = (char *)malloc(want + 1);
            if (!req->body) {
                if ((size_t)orig_clen <= body_cap) {
                    size_t rem = (size_t)orig_clen > have ? (size_t)orig_clen - have : 0;
                    drain_request_body(fd, rem);
                    req->low_memory = 1;
                    free(buf);
                    return 0;
                }
                free(buf);
                return -1;
            }
            if (have > want) have = want;
            memcpy(req->body, buf + header_len, have);
            got_total = have;
            /* The rest comes straight into the body buffer: the header
               buffer never holds a body. */
            while (got_total < want) {
                ssize_t r = recv(fd, req->body + got_total, want - got_total, 0);
                if (r <= 0) break;
                got_total += (size_t)r;
            }
            req->body[got_total] = 0;
            req->body_len = got_total;
            if (got_total < (size_t)orig_clen) req->body_truncated = 1;
        }
        free(buf);
        return 0;
    }
    free(buf);
    return -1;
}

void send_payload_too_large(int fd, const struct request *req) {
    if (strncmp(req->path, "/api/", 5) == 0) {
        FILE *f = send_json_start(fd, "413 Payload Too Large");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"request body is too large for this hub\"}\n", f);
        fclose(f);
        return;
    }
    send_text(fd, "413 Payload Too Large", "request body is too large for this hub\n");
}

void send_insufficient_memory(int fd, const struct request *req, const char *detail) {
    /* Every 507 refusal says what to do next, including when a caller
       passes its own detail (a staging failure's "not enough memory or
       space to stage ..."): nothing was changed, try again in a moment,
       and restart the hub if it keeps happening. */
    char msg[512];
    const char *what = (detail && detail[0]) ? detail : "Not enough free memory on this hub right now to save safely";
    if (strstr(what, "try again") && strstr(what, "restart the hub")) {
        snprintf(msg, sizeof(msg), "%s", what);
    } else {
        char head[256];
        size_t head_len;
        snprintf(head, sizeof(head), "%s", what);
        head_len = strlen(head);
        while (head_len && (head[head_len - 1] == '.' || head[head_len - 1] == ' ')) head[--head_len] = 0;
        snprintf(msg, sizeof(msg),
            "%s. Nothing was changed; try again in a moment, and restart the hub if it keeps happening.",
            head);
    }
    if (req && strncmp(req->path, "/api/", 5) == 0) {
        FILE *f = send_json_start(fd, "507 Insufficient Storage");
        if (!f) return;
        fputs("{\"ok\":false,\"saved\":false,\"localOnly\":true,\"error\":", f);
        http_write_json_string(f, msg);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    {
        char text[600];
        snprintf(text, sizeof(text), "%s\n", msg);
        send_text(fd, "507 Insufficient Storage", text);
    }
}

