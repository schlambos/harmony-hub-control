/*
 * hub_http_parse.c — one copy of hexval/url_decode/form-value parsing shared
 * by webui/http.c and codex_portal.c.
 */
#include "hub_http_parse.h"

#include <ctype.h>
#include <string.h>

int hub_hex_nibble(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void hub_url_decode_inplace(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '+') {
            *w++ = ' ';
            r++;
        } else if (*r == '%' && isxdigit((unsigned char)r[1]) &&
                   isxdigit((unsigned char)r[2])) {
            *w++ = (char)(hub_hex_nibble(r[1]) * 16 + hub_hex_nibble(r[2]));
            r += 3;
        } else {
            *w++ = *r++;
        }
    }
    *w = 0;
}

int hub_form_value(const char *body, const char *name, char *out, size_t outlen) {
    size_t namelen = strlen(name);
    const char *p = body;
    if (!outlen) return 0;
    out[0] = 0;
    if (!body) return 0;
    while (p && *p) {
        const char *eq = strchr(p, '=');
        const char *amp = strchr(p, '&');
        size_t keylen, vallen;
        if (!eq) return 0;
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
            hub_url_decode_inplace(out);
            return 1;
        }
        p = amp ? amp + 1 : NULL;
    }
    return 0;
}

int hub_query_value(const char *path, const char *name, char *out, size_t outlen) {
    const char *q = strchr(path, '?');
    if (!q) {
        if (outlen) out[0] = 0;
        return 0;
    }
    return hub_form_value(q + 1, name, out, outlen);
}