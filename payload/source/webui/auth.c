#include "config_paths.h"
#include "auth.h"
#include "http.h"
#include "io.h"

int safe_auth_field(const char *s, int allow_colon) {
    if (!s || !*s) return 0;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c < 32 || c == 127) return 0;
        if (!allow_colon && c == ':') return 0;
    }
    return 1;
}

void load_webui_auth(struct webui_auth_config *cfg) {
    char raw[512], value[160];
    memset(cfg, 0, sizeof(*cfg));
    strcpy(cfg->username, "admin");
    if (read_text(WEBUI_AUTH_CONFIG, raw, sizeof(raw)) <= 0) return;
    if (config_line_value(raw, "enabled", value, sizeof(value))) cfg->enabled = atoi(value) ? 1 : 0;
    if (config_line_value(raw, "username", value, sizeof(value)) && safe_auth_field(value, 0)) {
        snprintf(cfg->username, sizeof(cfg->username), "%s", value);
    }
    if (config_line_value(raw, "password", value, sizeof(value)) && safe_auth_field(value, 1)) {
        snprintf(cfg->password, sizeof(cfg->password), "%s", value);
    }
    if (cfg->enabled && (!cfg->username[0] || !cfg->password[0])) cfg->enabled = 0;
}

int save_webui_auth(const struct webui_auth_config *cfg) {
    char data[384], user[64], pass[128];
    snprintf(user, sizeof(user), "%s", cfg->username);
    snprintf(pass, sizeof(pass), "%s", cfg->password);
    clean_config_value(user);
    clean_config_value(pass);
    snprintf(data, sizeof(data), "enabled=%d\nusername=%s\npassword=%s\n",
        cfg->enabled ? 1 : 0, user, pass);
    if (write_file_atomic_secret(WEBUI_AUTH_CONFIG, data, strlen(data)) != 0) return -1;
    return 0;
}

int webui_auth_is_enabled(void) {
    struct webui_auth_config cfg;
    load_webui_auth(&cfg);
    return cfg.enabled;
}

static int b64_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int base64_decode_text(const char *in, char *out, size_t outlen) {
    /* The accumulator must be unsigned and masked: a signed int left-shifted
       past its sign bit is undefined behaviour, and six base64 characters
       (36 bits) get there on any real Authorization header or data: URL. */
    unsigned int val = 0;
    int valb = -8;
    size_t w = 0;
    if (!outlen) return -1;
    while (*in && *in != '\r' && *in != '\n') {
        int d;
        if (*in == '=') break;
        if (isspace((unsigned char)*in)) {
            in++;
            continue;
        }
        d = b64_value(*in++);
        if (d < 0) return -1;
        val = ((val << 6) | (unsigned int)d) & 0xffffffu;
        valb += 6;
        if (valb >= 0) {
            if (w + 1 >= outlen) return -1;
            out[w++] = (char)((val >> valb) & 0xff);
            valb -= 8;
        }
    }
    out[w] = 0;
    return (int)w;
}

/* Constant-time string equality: the run time depends only on the
   lengths, never on where the strings first differ (B15). */
static int ct_streq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b), n = la > lb ? la : lb, i;
    unsigned int diff = (la != lb) ? 1u : 0u;
    for (i = 0; i < n; i++) {
        unsigned char ca = i < la ? (unsigned char)a[i] : 0;
        unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
        diff |= (unsigned int)(ca ^ cb);
    }
    return diff == 0;
}

int webui_auth_ok(const struct request *req) {
    struct webui_auth_config cfg;
    char decoded[256], expected[256];
    const char *prefix = "Basic ";
    load_webui_auth(&cfg);
    if (!cfg.enabled) return 1;
    if (strncasecmp(req->auth, prefix, strlen(prefix)) != 0) return 0;
    if (base64_decode_text(req->auth + strlen(prefix), decoded, sizeof(decoded)) < 0) return 0;
    snprintf(expected, sizeof(expected), "%s:%s", cfg.username, cfg.password);
    return ct_streq(decoded, expected);
}

void send_auth_required(int fd) {
    const char *body = "authentication required\n";
    char hdr[384];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 401 Unauthorized\r\n"
        "WWW-Authenticate: Basic realm=\"Harmony Hub Control\", charset=\"UTF-8\"\r\n"
        "Content-Type: text/plain\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        (unsigned long)strlen(body));
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
}

void base64_encode_text(const char *in, char *out, size_t outlen) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in), i, o = 0;
    for (i = 0; i < n && o + 5 < outlen; i += 3) {
        unsigned v = (unsigned char)in[i] << 16;
        if (i + 1 < n) v |= (unsigned char)in[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = i + 1 < n ? tbl[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? tbl[v & 63] : '=';
    }
    out[o] = 0;
}

