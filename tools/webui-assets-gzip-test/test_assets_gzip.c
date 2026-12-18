/*
 * The five embedded text assets are stored gzip-9 and go out with
 * Content-Encoding: gzip to a request that asks for it; a request that does
 * not ask for gzip is refused (406), never handed bytes it would misread.
 * Includes the real source and runs each request through handle_client over
 * a socketpair; nothing touches a hub.
 */
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

struct reply {
    int status;
    char *data; /* the whole response, headers and body */
    size_t len;
    size_t header_len;
};

static struct reply get(const char *path, const char *accept_encoding) {
    int sv[2];
    char request[512];
    struct reply r;
    size_t cap = 65536, n = 0;
    ssize_t got;
    char *end;
    pid_t pid;
    memset(&r, 0, sizeof(r));
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return r;
    snprintf(request, sizeof(request),
        "GET %s HTTP/1.1\r\nHost: hub.local:8080\r\n%s%s%sConnection: close\r\n\r\n",
        path, accept_encoding ? "Accept-Encoding: " : "", accept_encoding ? accept_encoding : "",
        accept_encoding ? "\r\n" : "");
    /* The largest answer is the shell JS, far beyond a socket buffer: the
       request runs in a child while this process reads. */
    pid = fork();
    if (pid == 0) {
        close(sv[1]);
        handle_client(sv[0]);
        close(sv[0]);
        _exit(0);
    }
    close(sv[0]);
    send_all(sv[1], request, strlen(request));
    shutdown(sv[1], SHUT_WR);
    r.data = (char *)malloc(cap);
    while (r.data && (got = recv(sv[1], r.data + n, cap - n, 0)) > 0) {
        n += (size_t)got;
        if (n == cap) {
            cap *= 2;
            r.data = (char *)realloc(r.data, cap);
        }
    }
    close(sv[1]);
    if (pid > 0) waitpid(pid, NULL, 0);
    if (!r.data) return r;
    r.len = n;
    r.data[n] = 0;
    sscanf(r.data, "HTTP/%*s %d", &r.status);
    end = strstr(r.data, "\r\n\r\n");
    r.header_len = end ? (size_t)(end + 4 - r.data) : n;
    return r;
}

static void release(struct reply *r) {
    free(r->data);
    r->data = NULL;
}

/* A case-insensitive substring of the header block. */
static int header_has(const struct reply *r, const char *needle) {
    size_t nlen = strlen(needle), i;
    for (i = 0; i + nlen <= r->header_len; i++) {
        if (strncasecmp(r->data + i, needle, nlen) == 0) return 1;
    }
    return 0;
}

static long header_number(const struct reply *r, const char *name) {
    size_t nlen = strlen(name), i;
    for (i = 0; i + nlen < r->header_len; i++) {
        if (strncasecmp(r->data + i, name, nlen) == 0) return strtol(r->data + i + nlen, NULL, 10);
    }
    return -1;
}

static int is_gzip(const char *body, size_t len) {
    return len >= 2 && (unsigned char)body[0] == 0x1f && (unsigned char)body[1] == 0x8b;
}

static void expect(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

struct asset {
    const char *path;
    const unsigned char *data;
    unsigned int len;
};

static const struct asset ASSETS[] = {
    { "/", harmony_index, harmony_index_len },
    { "/index.html", harmony_index, harmony_index_len },
    { "/assets/harmony-shell.css", harmony_shell_css, harmony_shell_css_len },
    { "/assets/harmony-shell.js", harmony_shell_js, harmony_shell_js_len },
    { "/assets/activity-ui.css", activity_ui_css, activity_ui_css_len },
    { "/assets/activity-ui.js", activity_ui_js, activity_ui_js_len },
};

int main(void) {
    static const char *const ASKS[] = {
        "gzip", "gzip, deflate, br", "deflate, gzip", "GZIP", "gzip;q=0.5", "br;q=1.0, gzip;q=0.8",
    };
    static const char *const REFUSES[] = {
        "identity", "deflate", "br", "gzip;q=0", "gzip;q=0.000", "deflate, gzipx",
    };
    size_t i;
    char name[200];
    signal(SIGPIPE, SIG_IGN);
    for (i = 0; i < sizeof(ASSETS) / sizeof(ASSETS[0]); i++) {
        const struct asset *a = &ASSETS[i];
        struct reply r = get(a->path, "gzip, deflate, br");
        const char *body = r.data ? r.data + r.header_len : NULL;
        size_t body_len = r.len - r.header_len;
        snprintf(name, sizeof(name), "%s asked for gzip answers 200", a->path);
        expect(name, r.status == 200, "the status line");
        snprintf(name, sizeof(name), "%s asked for gzip is Content-Encoding: gzip", a->path);
        expect(name, header_has(&r, "Content-Encoding: gzip"), "the header");
        snprintf(name, sizeof(name), "%s asked for gzip is Vary: Accept-Encoding", a->path);
        expect(name, header_has(&r, "Vary: Accept-Encoding"), "the header");
        snprintf(name, sizeof(name), "%s Content-Length is the body length", a->path);
        expect(name, header_number(&r, "Content-Length:") == (long)body_len, "the header");
        snprintf(name, sizeof(name), "%s sends the stored gzip bytes whole", a->path);
        expect(name, body != NULL && body_len == a->len && memcmp(body, a->data, a->len) == 0, "the body");
        snprintf(name, sizeof(name), "%s sends a gzip stream", a->path);
        expect(name, body != NULL && is_gzip(body, body_len), "the body");
        release(&r);

        r = get(a->path, NULL);
        body = r.data ? r.data + r.header_len : NULL;
        body_len = r.len - r.header_len;
        snprintf(name, sizeof(name), "%s without Accept-Encoding answers 406", a->path);
        expect(name, r.status == 406, "the status line");
        snprintf(name, sizeof(name), "%s without Accept-Encoding sends no gzip bytes", a->path);
        expect(name, !header_has(&r, "Content-Encoding") && (body == NULL || !is_gzip(body, body_len)),
            "the answer");
        release(&r);
    }
    for (i = 0; i < sizeof(ASKS) / sizeof(ASKS[0]); i++) {
        struct reply r = get("/assets/harmony-shell.css", ASKS[i]);
        snprintf(name, sizeof(name), "Accept-Encoding: %s takes gzip", ASKS[i]);
        expect(name, r.status == 200 && header_has(&r, "Content-Encoding: gzip"), "the answer");
        release(&r);
    }
    for (i = 0; i < sizeof(REFUSES) / sizeof(REFUSES[0]); i++) {
        struct reply r = get("/assets/harmony-shell.css", REFUSES[i]);
        snprintf(name, sizeof(name), "Accept-Encoding: %s is refused", REFUSES[i]);
        expect(name, r.status == 406, "the status line");
        release(&r);
    }
    {
        struct reply r = get("/api/version", NULL);
        expect("an API route still answers without Accept-Encoding", r.status == 200, "the status line");
        release(&r);
    }
    if (failures) {
        printf("FAIL webui-assets-gzip (%d of %d)\n", failures, checks);
        return 1;
    }
    printf("PASS webui-assets-gzip (%d checks)\n", checks);
    return 0;
}
