#include "fetch_policy.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define ENTRY_HOST "github.com"
#define ENTRY_PREFIX "/schlambos/melodious-plugins/releases/download/"
#define SEGMENT_MAX 96

static int target_byte_ok(unsigned char c)
{
    return c > 0x20 && c < 0x7f && !strchr("\\\"'<>`#{}|^", c);
}

const char *fetch_url_parse(const char *url, struct fetch_url *out)
{
    static const char scheme[] = "https://";
    if (!url || strncmp(url, scheme, sizeof(scheme) - 1)) return "redirect_refused";
    const char *host = url + sizeof(scheme) - 1;
    size_t n = strlen(url);
    if (n >= FETCH_URL_MAX) return "redirect_refused";
    size_t hlen = 0;
    while (host[hlen] && host[hlen] != '/') {
        unsigned char c = (unsigned char)host[hlen];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-')) return "redirect_refused";
        hlen++;
    }
    if (!hlen || hlen >= FETCH_HOST_MAX || host[0] == '.' || host[0] == '-' || host[hlen] != '/')
        return "redirect_refused";
    const char *target = host + hlen;
    for (const char *p = target; *p; p++)
        if (!target_byte_ok((unsigned char)*p)) return "redirect_refused";
    memcpy(out->host, host, hlen);
    out->host[hlen] = '\0';
    memcpy(out->target, target, strlen(target) + 1);
    return NULL;
}

static int segment_ok(const char *s, size_t len)
{
    if (!len || len > SEGMENT_MAX || s[0] == '.') return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) return 0;
        if (c == '.' && i && s[i - 1] == '.') return 0;
    }
    return 1;
}

int fetch_entry_allowed(const struct fetch_url *url)
{
    if (strcmp(url->host, ENTRY_HOST) ||
        strncmp(url->target, ENTRY_PREFIX, sizeof(ENTRY_PREFIX) - 1)) return 0;
    const char *tag = url->target + sizeof(ENTRY_PREFIX) - 1;
    const char *slash = strchr(tag, '/');
    if (!slash || strchr(slash + 1, '/')) return 0;
    return segment_ok(tag, (size_t)(slash - tag)) && segment_ok(slash + 1, strlen(slash + 1));
}

int fetch_redirect_host_allowed(const char *host)
{
    return !strcmp(host, "release-assets.githubusercontent.com") ||
           !strcmp(host, "objects.githubusercontent.com") ||
           !strcmp(host, "github-releases.githubusercontent.com");
}

int fetch_address_refused(uint32_t a)
{
    return (a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) == 10 ||
           (a >> 20) == 0xac1 || (a >> 16) == 0xc0a8 || (a >> 16) == 0xa9fe;
}

static int header_is(const char *line, size_t len, const char *name, const char **value)
{
    size_t n = strlen(name);
    if (len <= n || line[n] != ':' || strncasecmp(line, name, n)) return 0;
    const char *v = line + n + 1;
    const char *end = line + len;
    while (v < end && (*v == ' ' || *v == '\t')) v++;
    *value = v;
    return 1;
}

int fetch_parse_response(const char *head, size_t len, struct fetch_response *out)
{
    memset(out, 0, sizeof(*out));
    out->content_length = -1;
    if (len < 12 || strncmp(head, "HTTP/1.", 7) || (head[7] != '0' && head[7] != '1') || head[8] != ' ' ||
        head[9] < '1' || head[9] > '5' || head[10] < '0' || head[10] > '9' || head[11] < '0' || head[11] > '9')
        return -1;
    out->status = (head[9] - '0') * 100 + (head[10] - '0') * 10 + (head[11] - '0');
    const char *p = memchr(head, '\n', len);
    int seen_length = 0;
    while (p) {
        const char *line = p + 1;
        const char *end = memchr(line, '\n', (size_t)(head + len - line));
        if (!end) break;
        size_t l = (size_t)(end - line);
        if (l && line[l - 1] == '\r') l--;
        if (!l) break;
        const char *v;
        if (header_is(line, l, "content-length", &v)) {
            size_t vl = (size_t)(line + l - v);
            if (!vl || vl > 10 || seen_length) return -1;
            long long n = 0;
            for (size_t i = 0; i < vl; i++) {
                if (v[i] < '0' || v[i] > '9') return -1;
                n = n * 10 + (v[i] - '0');
            }
            out->content_length = n;
            seen_length = 1;
        } else if (header_is(line, l, "transfer-encoding", &v)) {
            out->chunked = 1;
        } else if (header_is(line, l, "location", &v)) {
            size_t vl = (size_t)(line + l - v);
            if (!vl || vl >= sizeof(out->location) || out->location[0]) return -1;
            memcpy(out->location, v, vl);
            out->location[vl] = '\0';
        }
        p = end;
    }
    return 0;
}
