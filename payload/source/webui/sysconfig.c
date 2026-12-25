#include "config_paths.h"
#include "sysconfig.h"
#include "sysread.h"
#include "auth.h"
#include "engine.h"
#include "html_legacy.h"
#include "http.h"
#include "hub_broker.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_ir.h"
#include "routes_remotes.h"
#include "routes_ble.h"
#include "wifi_mode.h"

/* Binaries GET /api/update-status reports. The hub does not install updates
 * over HTTP: the installer (install_webui.py) does, over SSH. */
static const char *UPDATE_FILES[] = {
    "codex_webui",
    "codex_bthid_keyboard",
    "codex_bt_pair_agent",
    "codex_ble",
    "codex_usbeth",
    "codex_hal_ltcp",
    "codex_hbus",
    "codex_hubd",
    "codex_portal",
    "codex_dhcpd",
    "melodious-usbd"
};

/* The restart after the answer is sent. The tests replace it. */
#ifndef SYSTEM_REBOOT_CMD
#define SYSTEM_REBOOT_CMD "(sleep 3; sync; /sbin/reboot) >/dev/null 2>&1 &"
#endif

int cloud_value_enabled(const char *raw) {
    char value[32];
    size_t i = 0;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    while (*raw && !isspace((unsigned char)*raw) && i < sizeof(value) - 1) {
        value[i++] = (char)tolower((unsigned char)*raw++);
    }
    value[i] = 0;
    if (!value[0]) return 1;
    return !(strcmp(value, "0") == 0 ||
             strcmp(value, "off") == 0 ||
             strcmp(value, "false") == 0 ||
             strcmp(value, "disabled") == 0 ||
             strcmp(value, "allow") == 0 ||
             strcmp(value, "allowed") == 0);
}

int cloud_value_known(const char *raw) {
    char value[32];
    size_t i = 0;
    while (*raw && isspace((unsigned char)*raw)) raw++;
    while (*raw && !isspace((unsigned char)*raw) && i < sizeof(value) - 1) {
        value[i++] = (char)tolower((unsigned char)*raw++);
    }
    value[i] = 0;
    return strcmp(value, "1") == 0 ||
           strcmp(value, "on") == 0 ||
           strcmp(value, "true") == 0 ||
           strcmp(value, "enabled") == 0 ||
           strcmp(value, "block") == 0 ||
           strcmp(value, "blocked") == 0 ||
           strcmp(value, "0") == 0 ||
           strcmp(value, "off") == 0 ||
           strcmp(value, "false") == 0 ||
           strcmp(value, "disabled") == 0 ||
           strcmp(value, "allow") == 0 ||
           strcmp(value, "allowed") == 0;
}


int load_cloud_blocker(void) {
    char raw[32];
    if (read_text(CLOUD_BLOCKER_CONFIG, raw, sizeof(raw)) <= 0) return 1;
    return cloud_value_enabled(raw);
}

/* The Harmony Touch's Sync menu first asks hal for wifi.status, which
   resolves ping.myharmony.com and connects to it on ports 80 and 443. With
   the cloud blocked both connects fail and the Touch gives up ("Unable to
   connect to MyHarmony") before it asks the hub for anything. While the
   blocker is on, that name points at the hub itself and the probe sink
   below accepts those connects. Only hal resolves this name: the hub's own
   online check resolves its discovery server instead. */

/* hosts text with our line dropped, then added back when enabled. Other
   lines keep their order and bytes; every line ends in a newline. Returns
   the length, or -1 when it doesn't fit. */
int touch_probe_hosts_text(const char *current, int enabled, char *out, size_t outlen) {
    size_t used = 0;
    const char *line = current ? current : "";
    while (*line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        int ours = 0;
        const char *hit = strstr(line, TOUCH_PROBE_MARK);
        if (hit && (size_t)(hit - line) < len) ours = 1;
        if (!ours) {
            if (used + len + 1 >= outlen) return -1;
            memcpy(out + used, line, len);
            used += len;
            out[used++] = '\n';
        }
        line += len;
        if (*line == '\n') line++;
    }
    if (enabled) {
        size_t len = strlen(TOUCH_PROBE_LINE);
        if (used + len + 1 >= outlen) return -1;
        memcpy(out + used, TOUCH_PROBE_LINE, len);
        used += len;
        out[used++] = '\n';
    }
    if (used >= outlen) return -1;
    out[used] = 0;
    return (int)used;
}

/* Rewrites /etc/hosts only when our line has to come or go. */
void sync_touch_probe_hosts(int enabled) {
    char current[4096], next[4096 + sizeof(TOUCH_PROBE_LINE) + 2];
    int n = read_text(HOSTS_FILE, current, sizeof(current));
    int len;
    if (n < 0 || n >= (int)sizeof(current) - 1) return;
    len = touch_probe_hosts_text(current, enabled, next, sizeof(next));
    if (len <= 0 || strcmp(next, current) == 0) return;
    next[len - 1] = 0; /* write_file_atomic adds the final newline */
    if (write_file_atomic(HOSTS_FILE, next, (size_t)len - 1) != 0) {
        /* Some mounts refuse a rename over /etc/hosts; rewrite it in place. */
        FILE *f = fopen(HOSTS_FILE, "w");
        next[len - 1] = '\n';
        if (!f || fwrite(next, 1, (size_t)len, f) != (size_t)len || fflush(f) != 0 ||
                fsync(fileno(f)) != 0) {
            if (f) fclose(f);
            fprintf(stderr, "codex_webui: could not %s the Touch sync probe in %s: %s\n",
                enabled ? "add" : "remove", HOSTS_FILE, strerror(errno));
            return;
        }
        fclose(f);
    }
    chmod(HOSTS_FILE, 0644);
    fprintf(stderr, "codex_webui: Touch sync probe %s %s\n",
        enabled ? "added to" : "removed from", HOSTS_FILE);
}

int save_cloud_blocker(int enabled) {
    const char *value = enabled ? "1" : "0";
    if (write_file_atomic(CLOUD_BLOCKER_CONFIG, value, strlen(value)) != 0) return -1;
    chmod(CLOUD_BLOCKER_CONFIG, 0644);
    sync_touch_probe_hosts(enabled);
    if (access(OFFLINE_EGRESS_GUARD, X_OK) == 0) {
        system(OFFLINE_EGRESS_GUARD " >/dev/null 2>&1");
    }
    return 0;
}

/* The IANA name and POSIX TZ rule come from the browser's tz table; accept
   only the characters tzdata uses so they are safe to store and parse. */
int safe_tz_value(const char *s, const char *extra, size_t max) {
    size_t n = strlen(s);
    if (n == 0 || n > max) return 0;
    for (; *s; s++) {
        if (!isalnum((unsigned char)*s) && !strchr(extra, *s)) return 0;
    }
    return 1;
}

/* netservicestarter.lua reads this (zone, then rule) to answer the activity
   engine's TimeServer requests offline. An empty zone clears it. */
int save_timezone(const char *zone, const char *posix) {
    char data[192];
    if (!zone[0]) {
        if (unlink(TIMEZONE_CONFIG) != 0 && errno != ENOENT) return -1;
        return 0;
    }
    snprintf(data, sizeof(data), "%s\n%s", zone, posix);
    if (write_file_atomic(TIMEZONE_CONFIG, data, strlen(data)) != 0) return -1;
    chmod(TIMEZONE_CONFIG, 0644);
    return 0;
}

void send_timezone_download(int fd) {
    char hdr[512], body[192];
    if (read_text(TIMEZONE_CONFIG, body, sizeof(body)) <= 0) body[0] = 0;
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        (unsigned long)strlen(body));
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
}

/* Splits a list of custom NTP servers (commas, spaces or new lines between them)
   into out, one per line. Each is a host name or IPv4 address: a letter or
   digit, then letters, digits, dots and dashes, as netservicestarter.lua
   accepts. Returns the number of servers (0 for an empty list), or -1 when
   one isn't valid or there are more than NTP_SERVERS_MAX. */
int normalize_ntp_servers(const char *in, char *out, size_t out_size) {
    size_t used = 0;
    int count = 0;
    out[0] = 0;
    while (*in) {
        const char *start;
        size_t n, i;
        while (*in == ',' || isspace((unsigned char)*in)) in++;
        if (!*in) break;
        start = in;
        while (*in && *in != ',' && !isspace((unsigned char)*in)) in++;
        n = (size_t)(in - start);
        if (n > NTP_HOST_MAX || !isalnum((unsigned char)start[0])) return -1;
        for (i = 1; i < n; i++) {
            unsigned char ch = (unsigned char)start[i];
            if (!isalnum(ch) && ch != '.' && ch != '-') return -1;
        }
        if (++count > NTP_SERVERS_MAX || used + n + 2 > out_size) return -1;
        memcpy(out + used, start, n);
        used += n;
        out[used++] = '\n';
        out[used] = 0;
    }
    return count;
}

/* An empty list removes the file: the default public servers again. */
int save_ntp_servers(const char *servers) {
    if (!servers[0]) {
        if (unlink(NTP_SERVERS_CONFIG) != 0 && errno != ENOENT) return -1;
        return 0;
    }
    if (write_file_atomic(NTP_SERVERS_CONFIG, servers, strlen(servers)) != 0) return -1;
    chmod(NTP_SERVERS_CONFIG, 0644);
    return 0;
}

void send_ntp_download(int fd) {
    char hdr[512], body[NTP_SERVERS_MAX * (NTP_HOST_MAX + 1) + 64];
    if (read_text(NTP_SERVERS_CONFIG, body, sizeof(body)) <= 0) body[0] = 0;
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        (unsigned long)strlen(body));
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
}

void send_cloud_download(int fd) {
    char hdr[512];
    const char *body = load_cloud_blocker() ? "1\n" : "0\n";
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"cloud-blocker.conf\"\r\nConnection: close\r\n\r\n",
        (unsigned long)strlen(body));
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
}

void send_bt_devices_download(int fd) {
    char hdr[512];
    char *data;
    const char *empty = "{\"version\":1,\"devices\":[]}\n";
    size_t len = 0;
    int owned = 1;
    data = read_file_alloc(BT_DEVICE_STORE, MAX_RESOURCE_FILE, &len);
    if (!data) {
        data = (char *)empty;
        len = strlen(empty);
        owned = 0;
    }
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"bt-devices.json\"\r\nConnection: close\r\n\r\n",
        (unsigned long)len);
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, data, len);
    if (owned) free(data);
}

void load_mqtt(struct mqtt_config *cfg) {
    char raw[8192];
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = 0;
    cfg->ha_discovery = 1;
    cfg->port = 1883;
    cfg->poll_seconds = 10;
    cfg->keep_alive = 60;
    strcpy(cfg->base_topic, "harmony/hub");
    strcpy(cfg->discovery_prefix, "homeassistant");
    strcpy(cfg->client_id, "harmony-local-mqtt");
    strcpy(cfg->name, "Harmony Hub");
    if (read_text(MQTT_CONFIG, raw, sizeof(raw)) <= 0) return;
    cfg->enabled = json_bool(raw, "enabled", cfg->enabled);
    cfg->ha_discovery = json_bool(raw, "haDiscovery", cfg->ha_discovery);
    cfg->port = json_int(raw, "port", cfg->port);
    cfg->poll_seconds = json_int(raw, "pollSeconds", cfg->poll_seconds);
    cfg->keep_alive = json_int(raw, "keepAlive", cfg->keep_alive);
    json_string(raw, "host", cfg->host, sizeof(cfg->host));
    json_string(raw, "username", cfg->username, sizeof(cfg->username));
    json_string(raw, "password", cfg->password, sizeof(cfg->password));
    json_string(raw, "baseTopic", cfg->base_topic, sizeof(cfg->base_topic));
    json_string(raw, "discoveryPrefix", cfg->discovery_prefix, sizeof(cfg->discovery_prefix));
    json_string(raw, "clientId", cfg->client_id, sizeof(cfg->client_id));
    json_string(raw, "name", cfg->name, sizeof(cfg->name));
}

int save_mqtt(const struct mqtt_config *cfg) {
    /* 0600 from creation: the file holds the broker password (B15). */
    int fd = open(MQTT_CONFIG ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    FILE *f;
    if (fd < 0) return -1;
    fchmod(fd, 0600);
    f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(MQTT_CONFIG ".new"); return -1; }
    fprintf(f, "{");
    fprintf(f, "\"baseTopic\":"); json_write_string(f, cfg->base_topic); fprintf(f, ",");
    fprintf(f, "\"broker\":{\"host\":"); json_write_string(f, cfg->host);
    fprintf(f, ",\"password\":"); json_write_string(f, cfg->password);
    fprintf(f, ",\"port\":%d,\"username\":", cfg->port); json_write_string(f, cfg->username);
    fprintf(f, "},");
    fprintf(f, "\"clientId\":"); json_write_string(f, cfg->client_id); fprintf(f, ",");
    fprintf(f, "\"discoveryPrefix\":"); json_write_string(f, cfg->discovery_prefix); fprintf(f, ",");
    fprintf(f, "\"enabled\":%s,", cfg->enabled ? "true" : "false");
    fprintf(f, "\"haDiscovery\":%s,", cfg->ha_discovery ? "true" : "false");
    fprintf(f, "\"keepAlive\":%d,", cfg->keep_alive);
    fprintf(f, "\"name\":"); json_write_string(f, cfg->name); fprintf(f, ",");
    fprintf(f, "\"pollSeconds\":%d", cfg->poll_seconds);
    fprintf(f, "}\n");
    if (fclose(f) != 0) { unlink(MQTT_CONFIG ".new"); return -1; }
    if (rename(MQTT_CONFIG ".new", MQTT_CONFIG) != 0) { unlink(MQTT_CONFIG ".new"); return -1; }
    sync();
    return 0;
}

static void parse_wpa_quoted(const char *raw, const char *key, char *out, size_t outlen) {
    char needle[32];
    const char *p;
    char *w = out;
    snprintf(needle, sizeof(needle), "%s=", key);
    p = strstr(raw, needle);
    out[0] = 0;
    if (!p) return;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return;
    p++;
    while (*p && *p != '"' && (size_t)(w - out) + 1 < outlen) {
        if (*p == '\\' && p[1]) p++;
        *w++ = *p++;
    }
    *w = 0;
}

/* Feature-detect SAE instead of assuming it from the kernel string alone:
 * WIFI_SAE_MARKER is written to /ram by the 6.18 initramfs only after it has
 * hash-verified the mtd5 module store, and that image only ships together
 * with the wolfSSL (SAE-capable) supplicant in the store. A stock 2.6.31 hub
 * and a pre-WPA3 6.18 image both fail this. */
int wifi_sae_supported(void) {
    char release[128];
    release[0] = 0;
    read_text(WIFI_OSRELEASE_FILE, release, sizeof(release));
    release[strcspn(release, "\r\n")] = 0;
    return wifi_sae_supported_pure(release, access(WIFI_SAE_MARKER, F_OK) == 0);
}

/* The regulatory country from usb_wifi_dongle.conf (COUNTRY=DE), validated:
 * "" when the file, the line or the value is not exactly two uppercase
 * letters. save_wifi writes it as wpa_supplicant's global country= line. */
void wifi_configured_country(char *out, size_t outlen) {
    char raw[512], v[16];
    out[0] = 0;
    if (outlen < 3) return;
    if (read_text(USB_WIFI_DONGLE_CONF, raw, sizeof(raw)) <= 0) return;
    config_line_value(raw, "COUNTRY", v, sizeof(v));
    if (wifi_country_valid(v)) snprintf(out, outlen, "%s", v);
}

void load_wifi(struct wifi_config *cfg) {
    char raw[4096];
    memset(cfg, 0, sizeof(*cfg));
    if (read_text(WPA_CONFIG, raw, sizeof(raw)) <= 0) return;
    parse_wpa_quoted(raw, "ssid", cfg->ssid, sizeof(cfg->ssid));
    parse_wpa_quoted(raw, "psk", cfg->psk, sizeof(cfg->psk));
    if (!cfg->psk[0]) {
        /* WPA3-only profiles carry the credential as sae_password=. */
        parse_wpa_quoted(raw, "sae_password", cfg->psk, sizeof(cfg->psk));
    }
    {
        const char *cs, *ce;
        if (wifi_find_key_values(raw, "country", &cs, &ce) &&
            (size_t)(ce - cs) == 2) {
            char ctry[4];
            memcpy(ctry, cs, 2);
            ctry[2] = 0;
            if (wifi_country_valid(ctry)) snprintf(cfg->country, sizeof(cfg->country), "%s", ctry);
        }
    }
    cfg->hidden = strstr(raw, "scan_ssid=1") != NULL;
    cfg->open = strstr(raw, "key_mgmt=NONE") != NULL;
    cfg->security = cfg->open ? WIFI_SEC_WPA2 : wifi_security_from_config(raw);
}

static void wpa_write_quoted(FILE *f, const char *s) {
    fputc('"', f);
    while (*s) {
        unsigned char c = (unsigned char)*s;
        /* Never let a control character (incl. \n / \r) break out of the
           quoted wpa_supplicant value and inject a new config line. */
        if (c < 0x20 || c == 0x7f) {
            s++;
            continue;
        }
        if (*s == '"' || *s == '\\') fputc('\\', f);
        fputc(*s, f);
        s++;
    }
    fputc('"', f);
}

static int valid_wifi_ssid(const char *s) {
    size_t n = strlen(s), i;
    if (n < 1 || n > 32) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) return 0;
    }
    return 1;
}

static int valid_wifi_password(const char *s) {
    size_t n = strlen(s), i;
    if (n == 64) {
        for (i = 0; i < n; i++) {
            if (!isxdigit((unsigned char)s[i])) break;
        }
        if (i == n) return 1; /* raw 64-hex PSK */
    }
    if (n < 8 || n > 63) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e) return 0;
    }
    return 1;
}

int save_wifi(const struct wifi_config *cfg) {
    int security = cfg->open ? WIFI_SEC_WPA2 : cfg->security;
    /* Defense in depth (the form handler refuses earlier with a readable
     * message): never write an SAE profile this hub's supplicant cannot
     * parse. The active file is left untouched. */
    if (!cfg->open && security != WIFI_SEC_WPA2 && !wifi_sae_supported()) return -1;
    /* 0600 from creation: the file holds the Wi-Fi PSK (B15). */
    int fd = open(WPA_CONFIG ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    FILE *f;
    if (fd < 0) return -1;
    fchmod(fd, 0600);
    f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(WPA_CONFIG ".new"); return -1; }
    fprintf(f, "ctrl_interface=/var/run/wpa_supplicant\n");
    fprintf(f, "ap_scan=1\n");
    {
        char country[4];
        /* The form's country wins; otherwise the dongle conf's COUNTRY=.
         * Omitted when neither is a valid code: byte-identical stock output. */
        if (wifi_country_valid(cfg->country)) snprintf(country, sizeof(country), "%s", cfg->country);
        else wifi_configured_country(country, sizeof(country));
        if (country[0]) fprintf(f, "country=%s\n", country);
    }
    if (!cfg->open && security == WIFI_SEC_TRANSITION) {
        /* sae_pwe=2 covers both H2E and hunting-and-pecking routers;
         * sae_check_mfp guards transition mode against picking SAE where
         * PMF is unavailable (REVIEW_WPA3_PMF.md). */
        fprintf(f, "sae_pwe=2\n");
        fprintf(f, "sae_check_mfp=1\n");
    } else if (!cfg->open && security == WIFI_SEC_WPA3) {
        fprintf(f, "sae_pwe=2\n");
    }
    fprintf(f, "\n");
    fprintf(f, "network={\n\tssid=");
    wpa_write_quoted(f, cfg->ssid);
    fprintf(f, "\n");
    if (cfg->hidden) fprintf(f, "\tscan_ssid=1\n");
    if (cfg->open) {
        fprintf(f, "\tkey_mgmt=NONE\n");
    } else if (security == WIFI_SEC_TRANSITION) {
        fprintf(f, "\tproto=RSN\n\tkey_mgmt=WPA-PSK SAE\n\tieee80211w=1\n\tpsk=");
        wpa_write_quoted(f, cfg->psk);
        fprintf(f, "\n");
    } else if (security == WIFI_SEC_WPA3) {
        fprintf(f, "\tproto=RSN\n\tkey_mgmt=SAE\n\tieee80211w=2\n\tsae_password=");
        wpa_write_quoted(f, cfg->psk);
        fprintf(f, "\n");
    } else {
        fprintf(f, "\tkey_mgmt=WPA-PSK\n\tpsk=");
        wpa_write_quoted(f, cfg->psk);
        fprintf(f, "\n");
    }
    fprintf(f, "}\n");
    if (fclose(f) != 0) { unlink(WPA_CONFIG ".new"); return -1; }
    if (rename(WPA_CONFIG ".new", WPA_CONFIG) != 0) { unlink(WPA_CONFIG ".new"); return -1; }
    sync();
    return 0;
}

/* --- Secret redaction for exports (issue #88) -------------------------
   While web UI sign-in is off, anyone on the LAN can read the exports, so
   the Wi-Fi PSK and MQTT password are served as REDACTED_SECRET. With
   sign-in on, the caller already authenticated and gets full backups.
   Restoring a redacted file keeps the secret stored on the hub. */
/* Find the next Wi-Fi secret value at or after `from`: a psk= (WPA2 and
   transition) or sae_password= (WPA3-only) assignment. On success *span is
   the start of the key, *prefix_end is where its value starts (the opening
   quote when quoted), [*vstart, *vend) is the raw value without quotes, and
   *span_end is one past the value (past the closing quote when quoted). */
static int find_psk_value(const char *from, const char **span, const char **prefix_end,
                          const char **vstart, const char **vend, const char **span_end) {
    static const char *const keys[] = { "psk=", "sae_password=" };
    const char *p = from;
    for (;;) {
        const char *best = NULL;
        size_t best_len = 0, ki;
        for (ki = 0; ki < sizeof(keys) / sizeof(keys[0]); ki++) {
            const char *cand = strstr(p, keys[ki]);
            while (cand && cand != from && cand[-1] != '\n' && cand[-1] != '\r' &&
                   cand[-1] != '\t' && cand[-1] != ' ') {
                cand = strstr(cand + strlen(keys[ki]), keys[ki]);
            }
            if (cand && (!best || cand < best)) {
                best = cand;
                best_len = strlen(keys[ki]);
            }
        }
        if (!best) return 0;
        {
            const char *q = best + best_len;
            while (*q == ' ' || *q == '\t') q++;
            *span = best;
            *prefix_end = q;
            if (*q == '"') {
                const char *v = q + 1;
                *vstart = v;
                while (*v && *v != '"') {
                    if (*v == '\\' && v[1]) v++;
                    v++;
                }
                *vend = v;
                *span_end = *v == '"' ? v + 1 : v;
            } else {
                const char *v = q;
                *vstart = v;
                while (*v && *v != '\n' && *v != '\r' && *v != ' ' && *v != '\t') v++;
                *vend = v;
                *span_end = v;
            }
            return 1;
        }
    }
}

char *redact_wpa_psk(const char *raw) {
    struct sbuf out = {NULL, 0, 0};
    const char *p = raw, *span, *pe, *vs, *ve, *se;
    while (find_psk_value(p, &span, &pe, &vs, &ve, &se)) {
        if (sbuf_append(&out, p, (size_t)(span - p)) != 0) goto oom;
        if (ve == vs) {
            if (sbuf_append(&out, span, (size_t)(se - span)) != 0) goto oom;
        } else {
            /* Keep the key as written (psk= or sae_password=); both are
             * secrets and neither may leak while sign-in is off. */
            if (sbuf_append(&out, span, (size_t)(pe - span)) != 0 ||
                sbuf_append(&out, "\"" REDACTED_SECRET "\"",
                            strlen("\"" REDACTED_SECRET "\"")) != 0) goto oom;
        }
        p = se;
    }
    if (sbuf_append(&out, p, strlen(p)) != 0) goto oom;
    return out.buf;
oom:
    free(out.buf);
    return NULL;
}

/* Find the next "password":"..." string value at or after `from`. */
static int find_json_password_value(const char *from, const char **vstart,
                                    const char **vend, const char **span_end) {
    const char *p = from;
    while ((p = strstr(p, "\"password\"")) != NULL) {
        const char *q = strchr(p + 10, ':');
        if (!q) return 0;
        q++;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q != '"') {
            p += 10;
            continue;
        }
        q++;
        *vstart = q;
        while (*q && *q != '"') {
            if (*q == '\\' && q[1]) q++;
            q++;
        }
        *vend = q;
        *span_end = *q == '"' ? q + 1 : q;
        return 1;
    }
    return 0;
}

char *redact_json_password(const char *raw) {
    struct sbuf out = {NULL, 0, 0};
    const char *p = raw, *vs, *ve, *se;
    while (find_json_password_value(p, &vs, &ve, &se)) {
        if (ve == vs) {
            /* Empty password: nothing to hide here, but a later password
               still needs redacting, so copy this one and keep going. */
            if (sbuf_append(&out, p, (size_t)(ve - p)) != 0) goto oom;
            p = ve;
            continue;
        }
        if (sbuf_append(&out, p, (size_t)(vs - p)) != 0) goto oom;
        if (sbuf_append(&out, REDACTED_SECRET, strlen(REDACTED_SECRET)) != 0) goto oom;
        p = ve;
    }
    if (sbuf_append(&out, p, strlen(p)) != 0) goto oom;
    return out.buf;
oom:
    free(out.buf);
    return NULL;
}

static int sbuf_append_wpa_escaped(struct sbuf *sb, const char *s) {
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7f) {
            s++;
            continue;
        }
        if ((*s == '"' || *s == '\\') && sbuf_append(sb, "\\", 1) != 0) return -1;
        if (sbuf_append(sb, s, 1) != 0) return -1;
        s++;
    }
    return 0;
}

/* If `payload` is a redacted Wi-Fi export and the hub still has a PSK,
   return a copy with the hub's PSK spliced back in; NULL otherwise. */
char *wifi_payload_with_restored_psk(const char *payload) {
    const char *span, *pe, *vs, *ve, *se;
    struct wifi_config cur;
    struct sbuf out = {NULL, 0, 0};
    if (!find_psk_value(payload, &span, &pe, &vs, &ve, &se)) return NULL;
    if ((size_t)(ve - vs) != strlen(REDACTED_SECRET) ||
        strncmp(vs, REDACTED_SECRET, (size_t)(ve - vs)) != 0) return NULL;
    load_wifi(&cur);
    if (!cur.psk[0] || cur.open) return NULL;
    /* Splice under the payload's own key (psk= or sae_password=): the
     * credential load_wifi read back is mode-agnostic. */
    if (sbuf_append(&out, payload, (size_t)(span - payload)) != 0 ||
        sbuf_append(&out, span, (size_t)(pe - span)) != 0 ||
        sbuf_append(&out, "\"", 1) != 0 ||
        sbuf_append_wpa_escaped(&out, cur.psk) != 0 ||
        sbuf_append(&out, "\"", 1) != 0 ||
        sbuf_append(&out, se, strlen(se)) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

/* Same preservation for a redacted MQTT export. */
char *mqtt_payload_with_restored_password(const char *payload) {
    char value[256];
    const char *vs, *ve, *se;
    struct mqtt_config cur;
    struct sbuf out = {NULL, 0, 0};
    json_string(payload, "password", value, sizeof(value));
    if (strcmp(value, REDACTED_SECRET) != 0) return NULL;
    if (!find_json_password_value(payload, &vs, &ve, &se)) return NULL;
    load_mqtt(&cur);
    if (!cur.password[0]) return NULL;
    if (sbuf_append(&out, payload, (size_t)(vs - payload)) != 0 ||
        sbuf_append_json_escaped(&out, cur.password) != 0 ||
        sbuf_append(&out, ve, strlen(ve)) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

void send_secret_download(int fd, const char *path, const char *filename,
                                 const char *ctype, int mqtt) {
    char hdr[512];
    char *data, *redacted = NULL;
    const char *body;
    size_t len = 0;
    if (webui_auth_is_enabled()) {
        send_file_download(fd, path, filename, ctype);
        return;
    }
    data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data) {
        send_text(fd, "404 Not Found", "file not available\n");
        return;
    }
    redacted = mqtt ? redact_json_password(data) : redact_wpa_psk(data);
    if (!redacted) {
        /* Fail closed: never serve the raw secret when redaction could
           not run (B3). */
        free(data);
        send_text(fd, "500 Internal Server Error", "could not prepare a redacted download\n");
        return;
    }
    body = redacted;
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"%s\"\r\nConnection: close\r\n\r\n",
        ctype, (unsigned long)strlen(body), filename);
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
    free(redacted);
    free(data);
}

void trigger_mqtt_discover(void) {
    char hub_id[64];
    char escaped[128];
    char cmd[384];
    if (!load_hub_id(hub_id, sizeof(hub_id))) return;
    shell_escape_single(hub_id, escaped, sizeof(escaped));
    snprintf(cmd, sizeof(cmd),
        CODEX_HBUS_BIN " '%s' harmony.automation?discover '{\"gatewayType\":\"codexmqtt\"}' >/dev/null 2>&1 &",
        escaped);
    system(cmd);
}

int tcp_established(const char *host, int port) {
    FILE *f;
    char line[256];
    struct in_addr addr;
    unsigned long want_addr;
    if (!host[0] || inet_aton(host, &addr) == 0) return 0;
    want_addr = ntohl(addr.s_addr);
    f = fopen("/proc/net/tcp", "r");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned long rem_addr, rem_port, state;
        if (sscanf(line, " %*d: %*X:%*X %lX:%lX %lX", &rem_addr, &rem_port, &state) == 3) {
            if (rem_addr == want_addr && rem_port == (unsigned long)port && state == 1) {
                fclose(f);
                return 1;
            }
        }
    }
    fclose(f);
    return 0;
}


void handle_mqtt(int fd, const struct request *req) {
    struct mqtt_config old, cfg;
    char tmp[256];
    load_mqtt(&old);
    cfg = old;
    cfg.enabled = form_checked(req->body, "enabled");
    cfg.ha_discovery = form_checked(req->body, "haDiscovery");
    form_value(req->body, "host", cfg.host, sizeof(cfg.host));
    form_value(req->body, "username", cfg.username, sizeof(cfg.username));
    form_value(req->body, "baseTopic", cfg.base_topic, sizeof(cfg.base_topic));
    form_value(req->body, "discoveryPrefix", cfg.discovery_prefix, sizeof(cfg.discovery_prefix));
    form_value(req->body, "clientId", cfg.client_id, sizeof(cfg.client_id));
    form_value(req->body, "name", cfg.name, sizeof(cfg.name));
    form_value(req->body, "port", tmp, sizeof(tmp));
    cfg.port = atoi(tmp);
    if (cfg.port <= 0) cfg.port = 1883;
    form_value(req->body, "pollSeconds", tmp, sizeof(tmp));
    cfg.poll_seconds = atoi(tmp);
    if (cfg.poll_seconds <= 0) cfg.poll_seconds = 10;
    form_value(req->body, "keepAlive", tmp, sizeof(tmp));
    cfg.keep_alive = atoi(tmp);
    if (cfg.keep_alive <= 0) cfg.keep_alive = 60;
    form_value(req->body, "password", tmp, sizeof(tmp));
    if (tmp[0] || !form_checked(req->body, "keep_password")) {
        strncpy(cfg.password, tmp, sizeof(cfg.password) - 1);
        cfg.password[sizeof(cfg.password) - 1] = 0;
    }
    if (save_mqtt(&cfg) == 0) {
        trigger_mqtt_discover();
        render_page(fd, "MQTT settings saved. The bridge will reconnect when it notices the config change.");
    } else {
        render_page(fd, "Failed to save MQTT settings.");
    }
}

void handle_wifi(int fd, const struct request *req) {
    struct wifi_config old, cfg;
    char tmp[256], apply[32], sec[32], msg[640];
    load_wifi(&old);
    cfg = old;
    form_value(req->body, "ssid", cfg.ssid, sizeof(cfg.ssid));
    form_value(req->body, "password", tmp, sizeof(tmp));
    cfg.hidden = form_checked(req->body, "hidden");
    cfg.open = form_checked(req->body, "open");
    /* Absent security field = a legacy caller (or a form from before this
     * setting existed): keep the loaded config's mode, which is WPA2 for
     * every pre-existing stock config. Present-but-unknown is an error. */
    form_value(req->body, "country", cfg.country, sizeof(cfg.country));
    if (cfg.country[0] && !wifi_country_valid(cfg.country)) {
        render_page(fd, "Wi-Fi country must be two uppercase letters (like DE), or blank.");
        return;
    }
    form_value(req->body, "security", sec, sizeof(sec));
    if (sec[0]) {
        int s = wifi_security_from_name(sec);
        if (s < 0) {
            render_page(fd, "Wi-Fi security must be WPA2, transition or WPA3-only.");
            return;
        }
        cfg.security = s;
    }
    if (tmp[0] || !form_checked(req->body, "keep_password")) {
        strncpy(cfg.psk, tmp, sizeof(cfg.psk) - 1);
        cfg.psk[sizeof(cfg.psk) - 1] = 0;
    }
    if (!cfg.ssid[0]) {
        render_page(fd, "Wi-Fi SSID is required.");
        return;
    }
    if (!valid_wifi_ssid(cfg.ssid)) {
        render_page(fd, "Wi-Fi SSID must be 1-32 bytes with no control characters.");
        return;
    }
    if (!cfg.open && cfg.security != WIFI_SEC_WPA2 && !wifi_sae_supported()) {
        render_page(fd, "WPA3 needs the newer hub kernel. On this hub, choose WPA2 instead.");
        return;
    }
    if (!cfg.open && !cfg.psk[0]) {
        render_page(fd, "Wi-Fi password is required unless Open network is checked.");
        return;
    }
    if (!cfg.open && cfg.security == WIFI_SEC_WPA2 && !valid_wifi_password(cfg.psk)) {
        render_page(fd, "Wi-Fi password must be 8-63 printable ASCII characters or a 64-digit hex PSK.");
        return;
    }
    if (!cfg.open && cfg.security != WIFI_SEC_WPA2 &&
        !wifi_password_ok_for_security(cfg.psk, cfg.security)) {
        if (wifi_is_hex64(cfg.psk)) {
            render_page(fd, "Wi-Fi password must be 8-63 printable ASCII characters for WPA3: a raw 64-digit hex PSK works only with WPA2.");
        } else {
            render_page(fd, "Wi-Fi password must be 8-63 printable ASCII characters for WPA3.");
        }
        return;
    }
    if (save_wifi(&cfg) != 0) {
        render_page(fd, "Failed to save Wi-Fi settings.");
        return;
    }
    form_value(req->body, "apply", apply, sizeof(apply));
    /* The rescue limitation: the built-in emergency-recovery Wi-Fi is
     * WPA2-only, so a WPA3-only network cannot be rejoined from it; the
     * button-started recovery hotspot is the way back. Say so at save time. */
    const char *note = (!cfg.open && cfg.security == WIFI_SEC_WPA3)
        ? " Note: with WPA3-only, the hub's built-in WPA2 emergency-recovery Wi-Fi cannot join this network; if it fails, use the button-started recovery hotspot."
        : "";
    if (strcmp(apply, "reboot") == 0) {
        snprintf(msg, sizeof(msg), "Wi-Fi settings saved. Rebooting now.%s", note);
        render_page(fd, msg);
        sync();
        system("/sbin/reboot >/dev/null 2>&1 &");
    } else {
        snprintf(msg, sizeof(msg), "Wi-Fi settings saved. Reboot when ready to use them.%s", note);
        render_page(fd, msg);
    }
}

void handle_system(int fd, const struct request *req) {
    char action[64];
    form_value(req->body, "action", action, sizeof(action));
    if (strcmp(action, "reboot") == 0) {
        render_message(fd, "200 OK", "Rebooting now.");
        shutdown(fd, SHUT_WR);
        if (system(SYSTEM_REBOOT_CMD) != 0) {}
    } else if (strcmp(action, "cloud") == 0 || strcmp(action, "cloud_reboot") == 0) {
        int enabled = form_checked(req->body, "cloudBlocker");
        if (save_cloud_blocker(enabled) != 0) {
            render_page(fd, "Failed to save cloud blocker setting.");
            return;
        }
        if (strcmp(action, "cloud_reboot") == 0) {
            render_page(fd, enabled ? "Cloud blocker enabled. Rebooting now." : "Cloud blocker disabled. Rebooting now.");
            sync();
            system("/sbin/reboot >/dev/null 2>&1 &");
        } else {
            render_page(fd, enabled ? "Cloud blocker enabled and LAN-only egress applied." : "Cloud blocker disabled and the saved WAN route restored.");
        }
    } else if (strcmp(action, "auth") == 0) {
        struct webui_auth_config old, cfg;
        char username[64], password[128];
        load_webui_auth(&old);
        cfg = old;
        cfg.enabled = form_checked(req->body, "authEnabled");
        form_value(req->body, "authUsername", username, sizeof(username));
        form_value(req->body, "authPassword", password, sizeof(password));
        if (username[0]) snprintf(cfg.username, sizeof(cfg.username), "%s", username);
        if (password[0]) snprintf(cfg.password, sizeof(cfg.password), "%s", password);
        if (!safe_auth_field(cfg.username, 0)) {
            render_page(fd, "Username is required and cannot contain a colon.");
            return;
        }
        if (cfg.enabled && !cfg.password[0]) {
            render_page(fd, "Enter a password before enabling web UI sign-in.");
            return;
        }
        if (cfg.password[0] && !safe_auth_field(cfg.password, 1)) {
            render_page(fd, "Password cannot contain control characters.");
            return;
        }
        if (save_webui_auth(&cfg) != 0) {
            render_page(fd, "Failed to save web UI sign-in setting.");
            return;
        }
        render_page(fd, cfg.enabled ? "Web UI sign-in enabled. Your browser may ask you to sign in again on the next page load." : "Web UI sign-in disabled.");
    } else if (strcmp(action, "timezone") == 0) {
        char zone[72], posix[96];
        form_value(req->body, "timezone", zone, sizeof(zone));
        form_value(req->body, "tzPosix", posix, sizeof(posix));
        chomp(zone);
        chomp(posix);
        if (zone[0] && (!safe_tz_value(zone, "_+-/", 64) ||
                        !safe_tz_value(posix, "<>+-,.:/", 80))) {
            render_page(fd, "That time zone is not valid.");
            return;
        }
        if (save_timezone(zone, posix) != 0) {
            render_page(fd, "Failed to save the time zone.");
            return;
        }
        render_page(fd, zone[0] ? "Time zone saved. Schedules and sunrise/sunset use it within a minute." : "Time zone cleared.");
    } else if (strcmp(action, "ntp") == 0) {
        char input[1024], servers[NTP_SERVERS_MAX * (NTP_HOST_MAX + 1) + 1];
        int n;
        form_value(req->body, "ntpServers", input, sizeof(input));
        /* A full buffer was cut short by form_value: refuse it, don't save a part. */
        n = strlen(input) >= sizeof(input) - 1 ? -1 : normalize_ntp_servers(input, servers, sizeof(servers));
        if (n < 0) {
            render_page(fd, "That NTP server is not valid. Use up to 3 host names or IPv4 addresses.");
            return;
        }
        if (save_ntp_servers(servers) != 0) {
            render_page(fd, "Failed to save the custom NTP server.");
            return;
        }
        render_page(fd, n ? "Custom NTP server saved. The hub asks it within a minute." : "Custom NTP server cleared. The hub uses the default public NTP servers.");
    } else if (strcmp(action, "rediscover") == 0) {
        trigger_mqtt_discover();
        render_page(fd, "MQTT discovery reload requested.");
    } else {
        render_page(fd, "Unknown system action.");
    }
}

/* System view probe (GET /api/system-status): firmware, uptime, memory,
 * uname, mounts, processes, recent local logs and the sign-in mode, all
 * read-only and bounded.  BusyBox has no tail and run_cmd() keeps only the
 * head of long output, so each log is cut to its newest lines with awk;
 * otherwise the append-only init log would show only its oldest boots. */

static void load_uptime_label(char *out, size_t outlen) {
    char uptime[128];
    long seconds, days, hours, minutes;
    read_text("/proc/uptime", uptime, sizeof(uptime));
    chomp(uptime);
    seconds = atol(uptime);
    days = seconds / 86400;
    hours = (seconds % 86400) / 3600;
    minutes = (seconds % 3600) / 60;
    if (days > 0) snprintf(out, outlen, "%ldd %ldh %ldm", days, hours, minutes);
    else snprintf(out, outlen, "%ldh %ldm", hours, minutes);
}

static void mem_total_value(const char *memory, char *out, size_t outlen) {
    const char *start = strstr(memory, "MemTotal:");
    const char *end;
    size_t len;
    if (!outlen) return;
    out[0] = 0;
    if (!start) return;
    start += strlen("MemTotal:");
    while (*start == ' ' || *start == '\t') start++;
    end = strchr(start, '\n');
    if (!end) end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1])) end--;
    len = (size_t)(end - start);
    if (len >= outlen) len = outlen - 1;
    memcpy(out, start, len);
    out[len] = 0;
}

/* The broker's health, additively: which lanes are up, how often each had to
   reconnect, how many requests ended not sent / outcome unknown / timed out,
   the broker's resident size, and how many request children fell back to
   Phase A's in-process client.  "running":false is the normal answer on a
   hub that does not start codex_hubd at all. */
static void write_broker_status(FILE *f) {
    char text[2048];
    struct stat st;
    long fallbacks = 0;
    if (stat(HUB_BROKER_FALLBACK_COUNT, &st) == 0) fallbacks = (long)st.st_size;
    if (hub_broker_status(text, sizeof(text)) == HUBD_OK && text[0] == '{') {
        fprintf(f, "{\"running\":true,\"fallbacks\":%ld,\"health\":%s}",
            fallbacks, text);
    } else {
        fprintf(f, "{\"running\":false,\"fallbacks\":%ld}", fallbacks);
    }
}

void render_system_status_json(int fd) {
    enum {
        SYSTEM_MEMORY_BYTES = 4096,
        SYSTEM_DETAIL_BYTES = 6144,
        SYSTEM_LOG_BYTES = 12288,
        SYSTEM_BREADCRUMB_BYTES = 8192
    };
    char firmware[128], uptime[80], mem_total[80], uname_text[512];
    char memory[SYSTEM_MEMORY_BYTES], mounts[SYSTEM_DETAIL_BYTES];
    char processes[SYSTEM_DETAIL_BYTES], logs[SYSTEM_LOG_BYTES];
    char last_boot[SYSTEM_BREADCRUMB_BYTES];
    struct webui_auth_config auth;
    FILE *f;

    read_text("/etc/version", firmware, sizeof(firmware));
    chomp(firmware);
    load_uptime_label(uptime, sizeof(uptime));
    /* Direct reads (sysread.c): no uname, cat, mount, ps or awk per poll. */
    sys_uname_text(uname_text, sizeof(uname_text));
    sys_meminfo_text(memory, sizeof(memory));
    sys_mounts_text(mounts, sizeof(mounts));
    sys_processes_text(processes, sizeof(processes));
    sys_ram_log_sections(logs, sizeof(logs));
    /* The one Melodious file on flash: boots and error-level lines from
       before this boot. Read-only here; codex_breadcrumb.sh appends to it. */
    sys_breadcrumb_section(last_boot, sizeof(last_boot));
    chomp(uname_text);
    chomp(memory);
    chomp(mounts);
    chomp(processes);
    chomp(logs);
    chomp(last_boot);
    if (!logs[0]) snprintf(logs, sizeof(logs), "no matching logs");
    mem_total_value(memory, mem_total, sizeof(mem_total));
    load_webui_auth(&auth);

    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"firmware\":", f);
    json_write_string(f, firmware[0] ? firmware : "unknown");
    fputs(",\"uptime\":", f); json_write_string(f, uptime);
    fputs(",\"memTotal\":", f); json_write_string(f, mem_total);
    fputs(",\"memory\":", f); json_write_string(f, memory);
    fputs(",\"uname\":", f); json_write_string(f, uname_text);
    fputs(",\"mounts\":", f); json_write_string(f, mounts);
    fputs(",\"processes\":", f); json_write_string(f, processes);
    fputs(",\"logs\":", f); json_write_string(f, logs);
    fputs(",\"lastBoot\":", f); json_write_string(f, last_boot);
    fputs(",\"authMode\":", f);
    json_write_string(f, auth.enabled ? "sign-in required" : "open on local network");
    fputs(",\"broker\":", f);
    write_broker_status(f);
    fputs("}\n", f);
    fclose(f);
}

static void update_dest_path(const char *name, char *out, size_t outlen) {
    snprintf(out, outlen, CODEX_BIN_DIR "/%s", name);
}

void render_update_status_json(int fd) {
    FILE *f = send_json_start(fd, "200 OK");
    size_t i;
    struct stat st;
    char path[256], md5[40];
    if (!f) return;
    fputs("{\"ok\":true,\"version\":\"" MELODIOUS_VERSION "\",\"repo\":\"https://github.com/schlambos/harmony-hub-control\",\"files\":[", f);
    for (i = 0; i < sizeof(UPDATE_FILES) / sizeof(UPDATE_FILES[0]); i++) {
        if (i) fputc(',', f);
        update_dest_path(UPDATE_FILES[i], path, sizeof(path));
        fputs("{\"name\":", f); json_write_string(f, UPDATE_FILES[i]);
        if (stat(path, &st) == 0) {
            fputs(",\"present\":true,\"size\":", f); fprintf(f, "%ld", (long)st.st_size);
            if (file_md5(path, md5, sizeof(md5)) == 0) {
                fputs(",\"md5\":", f); json_write_string(f, md5);
            }
        } else {
            fputs(",\"present\":false,\"size\":0", f);
        }
        fputc('}', f);
    }
    fputs("]}\n", f);
    fclose(f);
}

/* USB Ethernet's hal copy, which lets a remote's Sync work with Wi-Fi off
 * (issue #705). rcS.local builds and binds it at boot. */
#define HAL_COPY_MD5 "81faddb4cd088d3e1b25bd43f70bda38"
#define HAL_COPY_STOCK_MD5 "a3fdd823440c43f36e235fe51c45f008"
#define HAL_COPY_MULTI_MD5 "cafdd7930309c7d74a6a41a87642f0c1"
#define HAL_COPY_FLASH_NEED (363640 + 128 * 1024)

/* "bound" once it runs for USB Ethernet. Until then what the next restart
 * starts from: "current", "old" or "missing"; or "blocked" when rcS.local
 * would leave it out. NULL while USB Ethernet is off. */
static const char *hal_copy_state(void) {
    char conf[512], gates[8] = "", tries[16], md5[40] = "";
    struct statvfs st;
    if (read_text("/data/codex/usb_eth.conf", conf, sizeof(conf)) <= 0 || !strstr(conf, "ENABLED=1")) return NULL;
    file_md5("/usr/bin/hal", md5, sizeof(md5));
    read_text("/var/run/codex_hal_gates", gates, sizeof(gates));
    if (strcmp(md5, HAL_COPY_MD5) == 0 && strlen(gates) > 3 && gates[3] == '1') return "bound";
    if (!gates[0] && strcmp(md5, HAL_COPY_STOCK_MD5) != 0 && strcmp(md5, HAL_COPY_MULTI_MD5) != 0) return "blocked";
    if (read_text("/data/codex/hal_remotes.tries", tries, sizeof(tries)) > 0 && atoi(tries) >= 3) return "blocked";
    md5[0] = 0;
    if (file_md5("/data/codex/bin/hal_remotes", md5, sizeof(md5)) == 0 && strcmp(md5, HAL_COPY_MD5) == 0) return "current";
    if (statvfs("/data", &st) == 0 &&
        (unsigned long long)st.f_bavail * st.f_frsize < HAL_COPY_FLASH_NEED) return "blocked";
    return md5[0] ? "old" : "missing";
}

/* GET /api/version: which Melodious release this hub runs and what its API
 * offers, so an app can say "update the hub" before a feature fails. Hubs
 * older than 1.3.0 answer 404 here. */
void render_version_json(int fd) {
    static const char *features[] = {
        "activity-save",
        "activity-sync",
        "androidtv-devices",
        "androidtv-inputs",
        "roku-devices",
        "catalog-import",
        "device-commands",
        "device-screen",
        "device-settings",
        "favorites",
        "firetv-devices",
        "sonos-devices",
        "sony-devices",
        "denon-devices",
        "heos-devices",
        "ha-devices",
        "ha-devices-v2",
        "ha-state",
        "ha-automation",
        "home-control-devices",
        "import-raw",
        "irdb-import",
        "remote-background",
        "remote-diagnostics",
        "remote-pair",
        "remote-images",
        "switch2-wake",
        "wol-devices",
        "xbox-devices"
    };
    FILE *f = send_json_start(fd, "200 OK");
    const char *hal_copy;
    size_t i;
    if (!f) return;
    fputs("{\"ok\":true,\"product\":\"melodious\",\"version\":\"" MELODIOUS_VERSION "\",", f);
    fprintf(f, "\"api\":%d,\"update\":{\"protocol\":0},\"features\":[", MELODIOUS_API_LEVEL);
    for (i = 0; i < sizeof(features) / sizeof(features[0]); i++) {
        if (i) fputc(',', f);
        json_write_string(f, features[i]);
    }
    /* Only with the Linux 6.18 kernel's light driver (hub_night_mode_supported);
       on the stock kernel the apps show the setting disabled. */
    if (hub_night_mode_supported()) {
        fputc(',', f);
        json_write_string(f, "night-mode");
    }
    /* W7: advertised only when codex_ble is bound to the USB BLE dongle
       (hci1); its service starts only on the 6.18 kernel, so stock 2.6.31
       hubs omit this and the apps show BLE disabled. */
    if (ble_daemon_bound()) {
        fputc(',', f);
        json_write_string(f, "ble-devices");
    }
    {
        int sae = wifi_sae_supported();
        if (sae) fputs(",\"wifi-wpa3\"", f);
        fprintf(f, "],\"wifiSaeSupported\":%s", sae ? "true" : "false");
    }
    /* External USB Wi-Fi (5 GHz): 6.18 only, from the running kernel release
       (routes_network.c usb_wifi_supported, same major>=6 rule without the
       supplicant marker: the dongle stack is the module set, not the
       supplicant). Stock hubs omit the feature and report false. */
    {
        char release[128];
        const char *rp;
        long major = 0;
        int k6 = 0;
        release[0] = 0;
        read_text(WIFI_OSRELEASE_FILE, release, sizeof(release));
        release[strcspn(release, "\r\n")] = 0;
        rp = release;
        if (*rp && isdigit((unsigned char)*rp)) {
            while (isdigit((unsigned char)*rp)) {
                major = major * 10 + (*rp++ - '0');
                if (major > 1000) break;
            }
            k6 = major >= 6;
        }
        fprintf(f, ",\"usbWifiSupported\":%s", k6 ? "true" : "false");
    }
    /* The protocols a catalog import can add by itself, so an app's preview
     * counts exactly what this hub accepts (apps assume older hubs only have
     * Toshiba 32 Bit and MemorexO1 32 Bit, without bundled protocols). */
    fputs(",\"catalogProtocols\":{\"bundled\":true,\"builtin\":[", f);
    for (i = 0; i < (size_t)BUILTIN_PROTOCOL_COUNT; i++) {
        if (i) fputc(',', f);
        json_write_string(f, BUILTIN_PROTOCOLS[i].name);
    }
    {
        char hub_id[64];
        fputs("]},\"hubId\":", f);
        if (!load_hub_id(hub_id, sizeof(hub_id))) hub_id[0] = 0;
        json_write_string(f, hub_id);
    }
    /* Whether web sign-in is on: with it off, /export/bundle omits the
       Logitech account files, and the Backup screen says so. */
    fprintf(f, ",\"webuiAuthEnabled\":%s", webui_auth_is_enabled() ? "true" : "false");
    /* The Wired Ethernet page says when Sync with Wi-Fi off needs a restart. */
    hal_copy = hal_copy_state();
    if (hal_copy) fprintf(f, ",\"halCopy\":\"%s\"", hal_copy);
    fputs("}\n", f);
    fclose(f);
}

