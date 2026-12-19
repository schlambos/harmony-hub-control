#define _GNU_SOURCE
#include "fetch.h"
#include "fetch_policy.h"
#include "package.h"
#include "supervisor.h"
#include "wire.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <net/route.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "bearssl.h"

#ifdef PLUGIN_FETCH_TEST_ROOTS
/* TEST BUILDS ONLY (tools/plugins/build_test_service.sh): trust the test CA in
 * this header instead of the embedded roots, and let MELODIOUS_FETCH_TEST_NOW,
 * _TOTAL_MS and _CONNECT_MS set the clock and the two time limits.
 * tools/plugins/test_no_test_switch.py proves the shipped plugin-service
 * carries neither the marker nor the macro name. */
#include PLUGIN_FETCH_TEST_ROOTS
static char fetch_test_marker[] = "MELODIOUS_TEST_ONLY=PLUGIN_FETCH_TEST_ROOTS";
#else
#include "fetch_roots.h"
#endif

#define CONNECT_MS 8000
#define TOTAL_MS 60000
#define HEAD_MAX 16384
#define MAX_ADDRS 4
#define CLOCK_MIN 1767225600LL /* 2026-01-01, the clock sync's NTP_MIN_VALID */
#define GATEWAY_STATE "/var/volatile/codex-default-gateway"
#define LAN_DEV_FILE "/var/run/codex-lan-dev"
#define STAGE_DIR "/var/volatile"
#define STAGE_PREFIX "melodious-plugin-fetch."
#define FETCH_LOCK STAGE_DIR "/melodious-plugin-fetch.lock"
#define ROUTE_STATE STAGE_DIR "/melodious-plugin-fetch.route"

static uint64_t deadline;
static unsigned total_ms = TOTAL_MS, connect_ms = CONNECT_MS;
static int sock = -1;
static int timed_out;

static struct {
    br_ssl_client_context cc;
    br_x509_minimal_context xc;
    br_sslio_context io;
    unsigned char buf[BR_SSL_BUFSIZE_BIDI];
} tls;
static char head[HEAD_MAX + 1];

static long long wall_clock(void)
{
#ifdef PLUGIN_FETCH_TEST_ROOTS
    const char *forced = getenv("MELODIOUS_FETCH_TEST_NOW");
    if (forced) return strtoll(forced, NULL, 10);
#endif
    return (long long)time(NULL);
}

static uint64_t remaining(void)
{
    uint64_t now = plugin_now();
    return now >= deadline ? 0 : deadline - now;
}

/* 1 ready, 0 timed out (the limit, or the whole fetch), -1 failed or stopping. */
static int wait_fd(int fd, short events, unsigned limit_ms)
{
    for (;;) {
        if (plugin_stopping) return -1;
        uint64_t left = remaining();
        if (!left) {
            timed_out = 1;
            return 0;
        }
        unsigned ms = left < limit_ms ? (unsigned)left : limit_ms;
        struct pollfd p = {.fd = fd, .events = events};
        int rc = poll(&p, 1, (int)ms);
        if (rc > 0) return 1;
        if (rc == 0) {
            if (limit_ms >= left) timed_out = 1;
            return 0;
        }
        if (errno != EINTR) return -1;
    }
}

static int tls_read(void *ctx, unsigned char *data, size_t len)
{
    (void)ctx;
    for (;;) {
        if (wait_fd(sock, POLLIN, total_ms) <= 0) return -1;
        ssize_t n = read(sock, data, len);
        if (n > 0) return (int)n;
        if (n == 0 || (errno != EINTR && errno != EAGAIN)) return -1;
    }
}

static int tls_write(void *ctx, const unsigned char *data, size_t len)
{
    (void)ctx;
    for (;;) {
        if (wait_fd(sock, POLLOUT, total_ms) <= 0) return -1;
        ssize_t n = send(sock, data, len, MSG_NOSIGNAL);
        if (n > 0) return (int)n;
        if (n == 0 || (errno != EINTR && errno != EAGAIN)) return -1;
    }
}

/* The IPv4 addresses of `host` by the libc resolver, in a child so a dead
 * resolver costs the whole-fetch deadline and no more. */
static const char *resolve(const char *host, uint32_t *addrs, int *count)
{
    int fds[2];
    if (pipe(fds) < 0) return "dns_failed";
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return "dns_failed";
    }
    if (pid == 0) {
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *list = NULL;
        close(fds[0]);
        if (getaddrinfo(host, NULL, &hints, &list) == 0) {
            int n = 0;
            for (struct addrinfo *a = list; a && n < MAX_ADDRS; a = a->ai_next, n++) {
                uint32_t ip = ((struct sockaddr_in *)a->ai_addr)->sin_addr.s_addr;
                if (write(fds[1], &ip, sizeof(ip)) != sizeof(ip)) break;
            }
        }
        _exit(0);
    }
    close(fds[1]);
    unsigned char raw[MAX_ADDRS * 4];
    size_t used = 0;
    while (used < sizeof(raw) && wait_fd(fds[0], POLLIN, total_ms) > 0) {
        ssize_t n = read(fds[0], raw + used, sizeof(raw) - used);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(fds[0]);
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    *count = (int)(used / 4);
    if (*count == 0) return timed_out ? "timeout" : "dns_failed";
    for (int i = 0; i < *count; i++) {
        memcpy(&addrs[i], raw + i * 4, 4);
        if (fetch_address_refused(ntohl(addrs[i]))) return "address_refused";
    }
    return NULL;
}

static int default_route_exists(void)
{
    FILE *f = fopen("/proc/net/route", "r");
    char line[256];
    int found = 0;
    if (!f) return 0;
    if (!fgets(line, sizeof(line), f)) line[0] = '\0';
    while (fgets(line, sizeof(line), f)) {
        char dest[16];
        unsigned flags;
        if (sscanf(line, "%*s %15s %*s %x", dest, &flags) == 2 && !strcmp(dest, "00000000") && (flags & RTF_GATEWAY))
            found = 1;
    }
    fclose(f);
    return found;
}

static int device_has_route(const char *dev)
{
    FILE *f = fopen("/proc/net/route", "r");
    char line[256], name[16];
    int found = 0;
    if (!f) return 0;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%15s", name) == 1 && !strcmp(name, dev)) found = 1;
    fclose(f);
    return found;
}

/* As netservicestarter.lua's lanDev(): the USB Ethernet adapter while the
 * service names it and it has a route, else Wi-Fi. */
static void lan_dev(char *out, size_t cap)
{
    char line[32] = "";
    FILE *f = fopen(LAN_DEV_FILE, "r");
    if (f) {
        if (!fgets(line, sizeof(line), f)) line[0] = '\0';
        fclose(f);
    }
    line[strcspn(line, "\r\n")] = '\0';
    size_t n = strlen(line), digits = 0;
    if (!strncmp(line, "eth", 3) || !strncmp(line, "usb", 3)) {
        while (3 + digits < n && line[3 + digits] >= '0' && line[3 + digits] <= '9') digits++;
        if (digits < 1 || digits > 2 || n != 3 + digits) line[0] = '\0';
    } else {
        line[0] = '\0';
    }
    snprintf(out, cap, "%s", line[0] && device_has_route(line) ? line : "ath0");
}

static int route_ioctl(unsigned long request, uint32_t ip, uint32_t gateway, const char *dev)
{
    struct rtentry rt;
    memset(&rt, 0, sizeof(rt));
    struct sockaddr_in *dst = (struct sockaddr_in *)&rt.rt_dst;
    struct sockaddr_in *gw = (struct sockaddr_in *)&rt.rt_gateway;
    struct sockaddr_in *mask = (struct sockaddr_in *)&rt.rt_genmask;
    dst->sin_family = gw->sin_family = mask->sin_family = AF_INET;
    dst->sin_addr.s_addr = ip;
    gw->sin_addr.s_addr = gateway;
    mask->sin_addr.s_addr = htonl(0xffffffffU);
    rt.rt_flags = RTF_UP | RTF_HOST | RTF_GATEWAY;
    rt.rt_dev = (char *)dev;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int rc = ioctl(s, request, &rt);
    close(s);
    return rc;
}

struct host_route {
    int added;
    uint32_t ip, gateway;
    char dev[16];
};

static void route_forget(void)
{
    unlink(ROUTE_STATE);
}

static void route_remember(const struct host_route *r)
{
    FILE *f = fopen(ROUTE_STATE, "w");
    if (!f) return;
    fprintf(f, "%u %u %s\n", r->ip, r->gateway, r->dev);
    fclose(f);
}

static void route_close(struct host_route *r)
{
    if (r->added) route_ioctl(SIOCDELRT, r->ip, r->gateway, r->dev);
    if (r->added) route_forget();
    r->added = 0;
}

/* A fetch that was killed before it removed its route leaves one line here;
 * the next fetch removes that route before it adds its own. */
static void route_sweep(void)
{
    FILE *f = fopen(ROUTE_STATE, "r");
    unsigned ip, gateway;
    char dev[16];
    if (!f) return;
    if (fscanf(f, "%u %u %15s", &ip, &gateway, dev) == 3) route_ioctl(SIOCDELRT, ip, gateway, dev);
    fclose(f);
    route_forget();
}

/* A fetch that was killed leaves its staging file in RAM; the lock is held
 * here, so no other fetch owns one. */
static void stage_sweep(void)
{
    DIR *d = opendir(STAGE_DIR);
    struct dirent *e;
    char path[PATH_MAX];
    if (!d) return;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, STAGE_PREFIX, sizeof(STAGE_PREFIX) - 1) &&
            snprintf(path, sizeof(path), "%s/%s", STAGE_DIR, e->d_name) < (int)sizeof(path))
            unlink(path);
    closedir(d);
}

/* With the cloud blocker on, the guard keeps no default route, so a public
 * address has none to use. As the NTP query does: one host route through the
 * saved gateway for the length of this connection, and never a default route.
 * With a default route present (blocker off) nothing is added. */
static const char *route_open(struct host_route *r, uint32_t ip)
{
    char saved[32] = "", dev[16];
    struct in_addr gateway;
    memset(r, 0, sizeof(*r));
    if (default_route_exists()) return NULL;
    FILE *f = fopen(GATEWAY_STATE, "r");
    if (f) {
        if (!fgets(saved, sizeof(saved), f)) saved[0] = '\0';
        fclose(f);
    }
    saved[strcspn(saved, "\r\n")] = '\0';
    if (inet_pton(AF_INET, saved, &gateway) != 1) return "no_gateway";
    lan_dev(dev, sizeof(dev));
    int rc = route_ioctl(SIOCADDRT, ip, gateway.s_addr, dev);
    /* A stale adapter name: Wi-Fi can still reach the gateway. */
    if (rc < 0 && errno != EEXIST && strcmp(dev, "ath0")) {
        snprintf(dev, sizeof(dev), "ath0");
        rc = route_ioctl(SIOCADDRT, ip, gateway.s_addr, dev);
    }
    if (rc < 0 && errno != EEXIST) return "route_failed";
    if (rc == 0) {
        r->added = 1;
        r->ip = ip;
        r->gateway = gateway.s_addr;
        snprintf(r->dev, sizeof(r->dev), "%s", dev);
        route_remember(r);
    }
    return NULL;
}

static const char *connect_to(uint32_t ip)
{
    struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(443), .sin_addr.s_addr = ip};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "connect_failed";
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return "connect_failed";
    }
    int err = 0;
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        if (errno != EINPROGRESS) {
            err = errno;
        } else if (wait_fd(fd, POLLOUT, connect_ms) <= 0) {
            err = ETIMEDOUT;
        } else {
            socklen_t len = sizeof(err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0) err = errno;
        }
    }
    if (err) {
        close(fd);
        return err == ETIMEDOUT ? "timeout" : "connect_failed";
    }
    sock = fd;
    return NULL;
}

static int entropy(unsigned char *out, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY);
    size_t got = 0;
    while (fd >= 0 && got < len) {
        ssize_t n = read(fd, out + got, len - got);
        if (n <= 0 && errno != EINTR) break;
        if (n > 0) got += (size_t)n;
    }
    if (fd >= 0) close(fd);
    return got == len;
}

static const char *tls_open(const char *host)
{
    static const uint16_t suites[] = {
        BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
    };
    unsigned char seed[32];
    long long now = wall_clock();
    br_ssl_client_zero(&tls.cc);
    br_ssl_engine_set_versions(&tls.cc.eng, BR_TLS12, BR_TLS12);
    br_x509_minimal_init(&tls.xc, &br_sha256_vtable, fetch_trust_anchors, FETCH_TRUST_ANCHORS);
    br_ssl_engine_set_suites(&tls.cc.eng, suites, sizeof(suites) / sizeof(suites[0]));
    br_ssl_engine_set_default_rsavrfy(&tls.cc.eng);
    br_ssl_engine_set_default_ecdsa(&tls.cc.eng);
    br_x509_minimal_set_rsa(&tls.xc, br_ssl_engine_get_rsavrfy(&tls.cc.eng));
    br_x509_minimal_set_ecdsa(&tls.xc, br_ssl_engine_get_ec(&tls.cc.eng), br_ssl_engine_get_ecdsa(&tls.cc.eng));
    br_ssl_engine_set_hash(&tls.cc.eng, br_sha256_ID, &br_sha256_vtable);
    br_ssl_engine_set_hash(&tls.cc.eng, br_sha384_ID, &br_sha384_vtable);
    br_x509_minimal_set_hash(&tls.xc, br_sha256_ID, &br_sha256_vtable);
    br_x509_minimal_set_hash(&tls.xc, br_sha384_ID, &br_sha384_vtable);
    br_x509_minimal_set_hash(&tls.xc, br_sha512_ID, &br_sha512_vtable);
    br_x509_minimal_set_time(&tls.xc, (uint32_t)(now / 86400 + 719528), (uint32_t)(now % 86400));
    br_ssl_engine_set_x509(&tls.cc.eng, &tls.xc.vtable);
    br_ssl_engine_set_prf_sha256(&tls.cc.eng, &br_tls12_sha256_prf);
    br_ssl_engine_set_default_aes_gcm(&tls.cc.eng);
    br_ssl_engine_set_buffer(&tls.cc.eng, tls.buf, sizeof(tls.buf), 1);
    if (!entropy(seed, sizeof(seed))) return "tls_failed";
    br_ssl_engine_inject_entropy(&tls.cc.eng, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    if (!br_ssl_client_reset(&tls.cc, host, 0)) return "tls_failed";
    br_sslio_init(&tls.io, &tls.cc.eng, tls_read, NULL, tls_write, NULL);
    return NULL;
}

/* What went wrong on the TLS connection, as an error code. A certificate the
 * roots do not vouch for, a wrong name and a bad date are the X.509 codes. */
static const char *tls_error(void)
{
    int err = br_ssl_engine_last_error(&tls.cc.eng);
    if (timed_out) return "timeout";
    if (err > BR_ERR_X509_OK && err <= BR_ERR_X509_NOT_TRUSTED) return "certificate_refused";
    return err == BR_ERR_OK ? "bad_response" : "tls_failed";
}

struct body {
    int fd;
    size_t want, got;
    br_sha256_context sha;
};

static int body_write(struct body *b, const unsigned char *data, size_t len)
{
    br_sha256_update(&b->sha, data, len);
    while (len) {
        ssize_t n = write(b->fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

/* One request on one connection. The response head is parsed into `resp`; for
 * a 200 the body is streamed to the staging file, which must come to exactly
 * `want` bytes. A redirect or an error status has its body ignored. */
static const char *exchange(const struct fetch_url *url, struct fetch_response *resp, struct body *body)
{
    char request[FETCH_URL_MAX + 256];
    int n = snprintf(request, sizeof(request),
                     "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: melodious-plugin-service\r\n"
                     "Accept: application/octet-stream\r\n\r\n", url->target, url->host);
    if (n <= 0 || (size_t)n >= sizeof(request)) return "redirect_refused";
    if (br_sslio_write_all(&tls.io, request, (size_t)n) < 0 || br_sslio_flush(&tls.io) < 0) return tls_error();
    size_t used = 0, end = 0;
    while (!end) {
        int r = br_sslio_read(&tls.io, head + used, HEAD_MAX - used);
        if (r <= 0) return tls_error();
        used += (size_t)r;
        head[used] = '\0';
        char *stop = strstr(head, "\r\n\r\n");
        if (stop) end = (size_t)(stop - head) + 4;
        else if (used >= HEAD_MAX) return "bad_response";
    }
    if (fetch_parse_response(head, end, resp) < 0 || resp->chunked) return "bad_response";
    if (resp->status != 200) return NULL;
    if (resp->content_length > (long long)PLUGIN_PACKAGE_MAX) return "package_too_large";
    if (resp->content_length >= 0 && (size_t)resp->content_length != body->want) return "size_mismatch";
    br_sha256_init(&body->sha);
    body->got = 0;
    size_t first = used - end;
    if (first > body->want) return "size_mismatch";
    if (first && body_write(body, (unsigned char *)head + end, first) < 0) return "staging_failed";
    body->got = first;
    unsigned char chunk[4096];
    /* With a length the body is done when that many bytes are in; without one it
     * runs to the server's close, which must be clean. */
    while (resp->content_length < 0 || body->got < body->want) {
        size_t room = body->want + 1 - body->got;
        int r = br_sslio_read(&tls.io, chunk, room < sizeof(chunk) ? room : sizeof(chunk));
        if (r <= 0) {
            if (resp->content_length < 0 && br_ssl_engine_last_error(&tls.cc.eng) == BR_ERR_OK) break;
            return timed_out ? "timeout" : (br_ssl_engine_last_error(&tls.cc.eng) ? tls_error() : "read_failed");
        }
        if (body->got + (size_t)r > body->want) return "size_mismatch";
        if (body_write(body, chunk, (size_t)r) < 0) return "staging_failed";
        body->got += (size_t)r;
    }
    return body->got == body->want ? NULL : "size_mismatch";
}

static const char *one_hop(const struct fetch_url *url, struct fetch_response *resp, struct body *body)
{
    uint32_t addrs[MAX_ADDRS];
    int count = 0;
    struct host_route route = {0};
    const char *err = resolve(url->host, addrs, &count);
    if (err) return err;
    err = "connect_failed";
    for (int i = 0; i < count; i++) {
        const char *e = route_open(&route, addrs[i]);
        if (e) return e;
        err = connect_to(addrs[i]);
        if (!err) break;
        route_close(&route);
    }
    if (err) return err;
    err = tls_open(url->host);
    if (!err) err = exchange(url, resp, body);
    close(sock);
    sock = -1;
    route_close(&route);
    return err;
}

static int redirect_status(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static int http_status;

/* The entry URL, then at most three redirects, each https and to a host on
 * the list; anything else is refused before a socket is opened for it. */
static const char *attempt(const struct fetch_url *entry, struct body *body)
{
    struct fetch_url url = *entry;
    for (int hops = 0;; hops++) {
        struct fetch_response resp;
        if (lseek(body->fd, 0, SEEK_SET) < 0 || ftruncate(body->fd, 0) < 0) return "staging_failed";
        const char *err = one_hop(&url, &resp, body);
        if (err) return err;
        if (resp.status == 200) return NULL;
        if (!redirect_status(resp.status)) {
            http_status = resp.status;
            return resp.status == 404 ? "not_found" : "http_error";
        }
        if (hops == FETCH_MAX_REDIRECTS || !resp.location[0]) return "redirect_refused";
        if (fetch_url_parse(resp.location, &url) || !fetch_redirect_host_allowed(url.host)) return "redirect_refused";
    }
}

static int retryable(const char *error)
{
    return !strcmp(error, "dns_failed") || !strcmp(error, "connect_failed") || !strcmp(error, "timeout") ||
           !strcmp(error, "tls_failed") || !strcmp(error, "read_failed") || !strcmp(error, "route_failed");
}

static int fail(const char *error)
{
    if (!strcmp(error, "http_error")) printf("{\"ok\":false,\"error\":\"http_error\",\"status\":%d}\n", http_status);
    else printf("{\"ok\":false,\"error\":\"%s\"}\n", error);
    return 1;
}

static int hex_digest(const char *hex, unsigned char out[32])
{
    if (strlen(hex) != 64) return 0;
    for (int i = 0; i < 64; i++) {
        char c = hex[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return 0;
        if (i & 1) out[i / 2] |= (unsigned char)v;
        else out[i / 2] = (unsigned char)(v << 4);
    }
    return 1;
}

int plugin_fetch_main(int argc, char **argv, const char *root, int memory_ok)
{
    struct fetch_url entry;
    unsigned char want_sha[32];
    if ((argc != 5 && argc != 6) || geteuid() != 0) return fail("invalid_operation");
    int ensuring = argc == 6;
    if (ensuring && strcmp(argv[5], "--ensure")) return fail("invalid_operation");
    char *end = NULL;
    unsigned long size = strtoul(argv[4], &end, 10);
    if (!argv[4][0] || *end || size < 8 || size > PLUGIN_PACKAGE_MAX || !hex_digest(argv[3], want_sha))
        return fail("invalid_fetch_request");
    if (fetch_url_parse(argv[2], &entry) || !fetch_entry_allowed(&entry)) return fail("url_refused");
    if (!memory_ok) return fail("insufficient_memory");
    if (wall_clock() < CLOCK_MIN) return fail("clock_not_set");
#ifdef PLUGIN_FETCH_TEST_ROOTS
    /* Keep the test-build marker reachable under --gc-sections. */
    if (!((volatile char *)fetch_test_marker)[0]) return fail("invalid_operation");
    if (getenv("MELODIOUS_FETCH_TEST_TOTAL_MS")) total_ms = (unsigned)strtoul(getenv("MELODIOUS_FETCH_TEST_TOTAL_MS"), NULL, 10);
    if (getenv("MELODIOUS_FETCH_TEST_CONNECT_MS")) connect_ms = (unsigned)strtoul(getenv("MELODIOUS_FETCH_TEST_CONNECT_MS"), NULL, 10);
#endif

    int lock = open(FETCH_LOCK, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
    if (lock < 0) return fail("storage_unavailable");
    if (flock(lock, LOCK_EX | LOCK_NB) < 0) {
        close(lock);
        return fail("fetch_busy");
    }
    route_sweep();
    stage_sweep();
    char stage[] = STAGE_DIR "/" STAGE_PREFIX "XXXXXX";
    int fd = mkstemp(stage);
    if (fd < 0) {
        close(lock);
        return fail("staging_failed");
    }
    struct body body = {.fd = fd, .want = size};
    deadline = plugin_now() + total_ms;
    const char *error = attempt(&entry, &body);
    if (error && retryable(error) && !plugin_stopping && remaining()) {
        timed_out = 0;
        error = attempt(&entry, &body);
    }
    if (!error) {
        unsigned char got_sha[32];
        br_sha256_out(&body.sha, got_sha);
        if (memcmp(got_sha, want_sha, sizeof(got_sha))) error = "hash_mismatch";
    }
    if (close(fd) < 0 && !error) error = "staging_failed";
    int rc;
    if (error) {
        rc = fail(error);
    } else {
        char *install_argv[] = {argv[0], ensuring ? "--ensure" : "--install", stage, NULL};
        rc = plugin_package_main(3, install_argv, root, memory_ok);
    }
    unlink(stage);
    close(lock);
    return rc;
}
