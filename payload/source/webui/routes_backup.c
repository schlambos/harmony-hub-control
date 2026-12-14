#include "config_paths.h"
#include "routes_backup.h"
#include "auth.h"
#include "engine.h"
#include "html_legacy.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_activities.h"
#include "routes_bt.h"
#include "routes_ir.h"
#include "sysconfig.h"

/* Activity time restrictions in backups; defined with their API further down. */
/* Room for the largest file the limits allow (64 activities x 8 times). */
#define RESTRICTIONS_IMPORT_MAX (128 * 1024)

/* ---- The owner bundle ---------------------------------------------------
 *
 * {"format":"harmony-owner-bundle-v3","formatVersion":3,
 *  "source":{"hubId":"<this hub's /data/codex/hub_id>"},
 *  "files":{"<member>":"<text, or base64 for .png>", ...}}
 *
 * v1 had its members at the top level and v2 moved them under "files"; both
 * still restore. v3 adds the source hub (so a restore knows whether it comes
 * back to the same hub) and the members v2 left out: time zone and NTP,
 * two-screen and multi-remote configs, the remote's settings, favourites,
 * capabilities and custom backgrounds ("resources/..."), and the Logitech-era
 * account files ("account/...", which hold tokens). The patched hal_remotes
 * binary is the installer's, never the bundle's.
 *
 * Members are read from the bundle's text in place and decoded one at a
 * time, so a restore never holds more than the body and one member.     */
#define BUNDLE_FORMAT_VERSION 3
#define BUNDLE_FORMAT_NAME "harmony-owner-bundle-v3"

#define BACKUP_RESOURCE_PREFIX "resources/"
#define BACKUP_ACCOUNT_PREFIX "account/"
#define BACKUP_MAX_EXTRA_RESOURCES 128

/* A string member of the bundle as it sits in the text: the bytes between
   the quotes, still escaped. */
struct bspan {
    const char *p;
    size_t n;
};

static const char *bundle_skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    return p;
}

/* p is at an opening quote: the byte after its closing quote, or NULL. */
static const char *bundle_string_end(const char *p, struct bspan *inner) {
    const char *start = ++p;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        p++;
    }
    if (*p != '"') return NULL;
    if (inner) {
        inner->p = start;
        inner->n = (size_t)(p - start);
    }
    return p + 1;
}

/* Steps over one JSON value of any kind; NULL when it is malformed. */
static const char *bundle_skip_value(const char *p) {
    p = bundle_skip_ws(p);
    if (*p == '"') return bundle_string_end(p, NULL);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; *p; p++) {
            if (*p == '"') {
                p = bundle_string_end(p, NULL);
                if (!p) return NULL;
                p--;
            } else if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                if (--depth == 0) return p + 1;
            }
        }
        return NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

/* Iterates the members of the object that starts at *cursor's '{' (call
   first with the '{'): the next member whose value is a string, as its key
   and value spans. 0 at the end of the object or on malformed text. */
static int bundle_next(const char **cursor, struct bspan *key, struct bspan *val) {
    const char *p = *cursor;
    p = bundle_skip_ws(p);
    if (*p == '{') p++;
    for (;;) {
        p = bundle_skip_ws(p);
        while (*p == ',') p = bundle_skip_ws(p + 1);
        if (*p != '"') return 0;
        p = bundle_string_end(p, key);
        if (!p) return 0;
        p = bundle_skip_ws(p);
        if (*p != ':') return 0;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') {
            p = bundle_string_end(p, val);
            if (!p) return 0;
            *cursor = p;
            return 1;
        }
        p = bundle_skip_value(p);
        if (!p) return 0;
    }
}

/* Where a bundle's members live: the "files" object (v2, v3), or the top
   level itself (v1). */
static const char *bundle_members_root(const char *bundle) {
    const char *files = json_top_member(bundle, "files");
    if (files) {
        files = bundle_skip_ws(files);
        if (*files == '{') return files;
    }
    return bundle_skip_ws(bundle);
}

static int bundle_key_is(const struct bspan *key, const char *name) {
    size_t n = strlen(name);
    return key->n == n && strncmp(key->p, name, n) == 0;
}

/* The string member `name` (an exact, escape-free key): 1 and its value. */
static int bundle_member(const char *root, const char *name, struct bspan *val) {
    const char *cur = root;
    struct bspan key;
    while (bundle_next(&cur, &key, val)) {
        if (bundle_key_is(&key, name)) return 1;
    }
    val->p = NULL;
    val->n = 0;
    return 0;
}

/* The member's text with its JSON escapes undone, in a new buffer the caller
   frees. The decoded text is never longer than the span. */
static char *bundle_decode(const struct bspan *s, size_t *outlen) {
    char *out = (char *)malloc(s->n + 1);
    size_t w = 0, i = 0;
    if (!out) return NULL;
    while (i < s->n) {
        unsigned char c = (unsigned char)s->p[i++];
        if (c != '\\' || i >= s->n) {
            out[w++] = (char)c;
            continue;
        }
        c = (unsigned char)s->p[i++];
        switch (c) {
        case 'n': out[w++] = '\n'; break;
        case 't': out[w++] = '\t'; break;
        case 'r': out[w++] = '\r'; break;
        case 'b': out[w++] = '\b'; break;
        case 'f': out[w++] = '\f'; break;
        case 'u': {
            unsigned long cp = 0;
            int k, ok = 1;
            for (k = 0; k < 4 && ok; k++) {
                int h = i + (size_t)k < s->n ? s->p[i + (size_t)k] : -1;
                if (h >= '0' && h <= '9') cp = cp * 16 + (unsigned long)(h - '0');
                else if (h >= 'a' && h <= 'f') cp = cp * 16 + (unsigned long)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp = cp * 16 + (unsigned long)(h - 'A' + 10);
                else ok = 0;
            }
            if (!ok) { out[w++] = 'u'; break; }
            i += 4;
            /* A surrogate pair is one code point. */
            if (cp >= 0xd800 && cp < 0xdc00 && i + 6 <= s->n && s->p[i] == '\\' && s->p[i + 1] == 'u') {
                unsigned long lo = 0;
                int good = 1;
                for (k = 0; k < 4; k++) {
                    int h = s->p[i + 2 + (size_t)k];
                    if (h >= '0' && h <= '9') lo = lo * 16 + (unsigned long)(h - '0');
                    else if (h >= 'a' && h <= 'f') lo = lo * 16 + (unsigned long)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') lo = lo * 16 + (unsigned long)(h - 'A' + 10);
                    else good = 0;
                }
                if (good && lo >= 0xdc00 && lo < 0xe000) {
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                    i += 6;
                }
            }
            if (cp < 0x80) {
                out[w++] = (char)cp;
            } else if (cp < 0x800) {
                out[w++] = (char)(0xc0 | (cp >> 6));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            } else if (cp < 0x10000) {
                out[w++] = (char)(0xe0 | (cp >> 12));
                out[w++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            } else {
                out[w++] = (char)(0xf0 | (cp >> 18));
                out[w++] = (char)(0x80 | ((cp >> 12) & 0x3f));
                out[w++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            }
            break;
        }
        default: out[w++] = (char)c; break; /* \" \\ \/ */
        }
    }
    out[w] = 0;
    if (outlen) *outlen = w;
    return out;
}

static const char BASE64_DIGITS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void bundle_write_base64(FILE *f, const unsigned char *d, size_t n) {
    size_t i;
    for (i = 0; i + 2 < n; i += 3) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[((d[i] & 3) << 4) | (d[i + 1] >> 4)], f);
        fputc(BASE64_DIGITS[((d[i + 1] & 15) << 2) | (d[i + 2] >> 6)], f);
        fputc(BASE64_DIGITS[d[i + 2] & 63], f);
    }
    if (i + 1 == n) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[(d[i] & 3) << 4], f);
        fputs("==", f);
    } else if (i + 2 == n) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[((d[i] & 3) << 4) | (d[i + 1] >> 4)], f);
        fputc(BASE64_DIGITS[(d[i + 1] & 15) << 2], f);
        fputc('=', f);
    }
}

/* Base64 text (whitespace allowed) to bytes in a new buffer, or NULL. */
static unsigned char *bundle_decode_base64(const char *in, size_t n, size_t *outlen) {
    unsigned char *out = (unsigned char *)malloc(n / 4 * 3 + 4);
    size_t i, w = 0;
    unsigned int acc = 0;
    int bits = 0, pad = 0;
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        const char *at;
        unsigned char c = (unsigned char)in[i];
        if (isspace(c)) continue;
        if (c == '=') { pad++; continue; }
        if (pad || c == 0 || !(at = strchr(BASE64_DIGITS, c))) {
            free(out);
            return NULL;
        }
        acc = (acc << 6) | (unsigned int)(at - BASE64_DIGITS);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[w++] = (unsigned char)((acc >> bits) & 0xff);
        }
    }
    if (outlen) *outlen = w;
    return out;
}

/* Valid JSON for any text: control characters are \u-escaped, which
   json_write_string() leaves raw. */
static int backup_resource_name_ok(const char *name, int *is_png) {
    size_t n = strlen(name), i;
    if (is_png) *is_png = 0;
    if (n == 0 || n > 120) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') return 0;
    }
    if (strcmp(name, "Settings.json") == 0 || strcmp(name, "ContentUser.json") == 0 ||
        strcmp(name, "CapabilityList.json") == 0 || strcmp(name, "index.json") == 0) return 1;
    if ((strncmp(name, "CD_", 3) == 0 || strncmp(name, "CS_", 3) == 0) && n > 8 &&
        strcmp(name + n - 5, ".json") == 0) {
        for (i = 3; i < n - 5; i++) if (!isdigit((unsigned char)name[i])) return 0;
        return 1;
    }
    /* <accountId>_<uuid>.png and its _small.png */
    if (n > 8 && strcmp(name + n - 4, ".png") == 0 && isdigit((unsigned char)name[0])) {
        i = 0;
        while (i < n && isdigit((unsigned char)name[i])) i++;
        if (i >= n || name[i] != '_') return 0;
        if (is_png) *is_png = 1;
        return 1;
    }
    return 0;
}

static int backup_name_cmp(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

/* The resource index without the Context entry (its etag spells out the
   account holder's details); the others are image and favourites entries a
   restore merges back in. A new buffer, or NULL. */
static char *backup_index_for_export(const char *text) {
    struct sbuf out = {NULL, 0, 0};
    const char *cur = bundle_skip_ws(text);
    struct bspan key, val;
    int first = 1;
    if (sbuf_append(&out, "{", 1) != 0) return NULL;
    while (bundle_next(&cur, &key, &val)) {
        if (bundle_key_is(&key, "Context")) continue;
        if ((!first && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) {
            free(out.buf);
            return NULL;
        }
        first = 0;
    }
    if (sbuf_append(&out, "}", 1) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

struct bundle_out {
    FILE *f;
    int count;
};

static void bundle_member_start(struct bundle_out *o, const char *key) {
    if (o->count++) fputc(',', o->f);
    json_write_string_strict(o->f, key, strlen(key));
    fputc(':', o->f);
}

/* A text file as a member; absent files add no member (an empty one would
   read as "restore nothing" and an old hub as "missing"). With raw_text the
   member is written even when empty, for the core members every reader
   expects. */
static void bundle_emit_file(struct bundle_out *o, const char *key, const char *path, int always) {
    size_t len = 0;
    char *data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data && !always) return;
    bundle_member_start(o, key);
    json_write_string_strict(o->f, data ? data : "", data ? len : 0);
    free(data);
}

static void bundle_emit_secret_file(struct bundle_out *o, const char *key, const char *path, int mqtt) {
    size_t len = 0;
    char *data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (data && !webui_auth_is_enabled()) {
        char *redacted = mqtt ? redact_json_password(data) : redact_wpa_psk(data);
        free(data);
        data = redacted; /* NULL: omit the secret rather than bundle it raw (B3) */
        len = data ? strlen(data) : 0;
    }
    bundle_member_start(o, key);
    json_write_string_strict(o->f, data ? data : "", data ? len : 0);
    free(data);
}

static void bundle_emit_resource(struct bundle_out *o, const char *name, int is_png) {
    char path[320], key[160];
    size_t len = 0;
    char *data;
    snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, name);
    data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data) return;
    if (strcmp(name, "index.json") == 0) {
        char *filtered = backup_index_for_export(data);
        free(data);
        data = filtered;
        len = data ? strlen(data) : 0;
        if (!data) return;
    }
    snprintf(key, sizeof(key), BACKUP_RESOURCE_PREFIX "%s", name);
    bundle_member_start(o, key);
    if (is_png) {
        fputc('"', o->f);
        bundle_write_base64(o->f, (const unsigned char *)data, len);
        fputc('"', o->f);
    } else {
        json_write_string_strict(o->f, data, len);
    }
    free(data);
}

void send_bundle_download(int fd) {
    const char *hdr =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Cache-Control: no-store\r\n"
        "Content-Disposition: attachment; filename=\"harmony-owner-bundle.json\"\r\n"
        "Connection: close\r\n\r\n";
    struct bundle_out out;
    char hub_id[64];
    char names[BACKUP_MAX_EXTRA_RESOURCES][128];
    int name_count = 0, i;
    DIR *dir;
    struct dirent *ent;
    send_all(fd, hdr, strlen(hdr));
    out.f = fdopen(dup(fd), "w");
    out.count = 0;
    if (!out.f) return;
    if (!load_hub_id(hub_id, sizeof(hub_id))) hub_id[0] = 0;
    fprintf(out.f, "{\"format\":\"%s\",\"formatVersion\":%d,\"source\":{\"hubId\":", BUNDLE_FORMAT_NAME,
        BUNDLE_FORMAT_VERSION);
    json_write_string_strict(out.f, hub_id, strlen(hub_id));
    /* The Logitech account files hold sign-in tokens, so like the Wi-Fi PSK
       and MQTT password they leave the hub only for an authenticated caller:
       with web sign-in off they are omitted and the bundle says why, so a
       restore can name them as skipped instead of silently lacking them. */
    if (!webui_auth_is_enabled()) fputs("},\"accountFiles\":\"omitted-signin-off\",\"files\":{", out.f);
    else fputs("},\"files\":{", out.f);
    bundle_emit_file(&out, "DeviceList.json", DEVICE_LIST, 1);
    bundle_emit_file(&out, "FunctionList.json", FUNCTION_LIST, 1);
    bundle_emit_file(&out, "ProtocolList.json", PROTOCOL_LIST, 1);
    bundle_emit_file(&out, "ActivityList.json", ACTIVITY_LIST, 1);
    bundle_emit_file(&out, "MapList.json", MAP_LIST, 1);
    bundle_emit_file(&out, "AutomationConfig.json", AUTOMATION_CONFIG, 1);
    bundle_emit_secret_file(&out, "mqtt-config.json", MQTT_CONFIG, 1);
    bundle_emit_secret_file(&out, "wpa_supplicant.conf", WPA_CONFIG, 0);
    bundle_emit_file(&out, "bt-devices.json", BT_DEVICE_STORE, 1);
    {
        char *text = restrictions_backup_text();
        const char *body = text ? text : "{\"version\":1,\"activities\":{}}";
        bundle_member_start(&out, "activity-restrictions.json");
        json_write_string_strict(out.f, body, strlen(body));
        free(text);
    }
    {
        const char *cloud = load_cloud_blocker() ? "1\n" : "0\n";
        bundle_member_start(&out, "cloud-blocker.conf");
        json_write_string_strict(out.f, cloud, strlen(cloud));
    }
    bundle_emit_file(&out, "timezone.conf", TIMEZONE_CONFIG, 0);
    bundle_emit_file(&out, "ntp_servers.conf", NTP_SERVERS_CONFIG, 0);
    bundle_emit_file(&out, "two_screen.conf", BACKUP_TWO_SCREEN_CONF, 0);
    bundle_emit_file(&out, "multi_remote.conf", BACKUP_MULTI_REMOTE_CONF, 0);
    dir = opendir(RESOURCES_DIR);
    if (dir) {
        while ((ent = readdir(dir)) != NULL && name_count < BACKUP_MAX_EXTRA_RESOURCES) {
            if (backup_resource_name_ok(ent->d_name, NULL) && strlen(ent->d_name) < sizeof(names[0])) {
                snprintf(names[name_count++], sizeof(names[0]), "%s", ent->d_name);
            }
        }
        closedir(dir);
    }
    qsort(names, (size_t)name_count, sizeof(names[0]), backup_name_cmp);
    for (i = 0; i < name_count; i++) {
        int is_png = 0;
        backup_resource_name_ok(names[i], &is_png);
        bundle_emit_resource(&out, names[i], is_png);
    }
    /* Logitech-era account files: they hold tokens, so a bundle is secret
       material (the Backup page says so); a restore writes them 0600. They
       are included only when web sign-in is on (see the accountFiles marker
       above); with sign-in off anyone on the LAN could download them. */
    if (webui_auth_is_enabled()) {
        char path[320];
        snprintf(path, sizeof(path), "%s/Context.json", RESOURCES_DIR);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "Context.json", path, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "preferences", ACCOUNT_PREFERENCES_FILE, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "statedigest", ACCOUNT_STATEDIGEST_FILE, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "policymgr.json", ACCOUNT_POLICYMGR_FILE, 0);
    }
    fputs("}}\n", out.f);
    fclose(out.f);
}

static char *trim_payload(char *s) {
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

static int looks_like_json_object(const char *s) {
    const char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s != '{') return 0;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    return end > s && end[-1] == '}';
}

static const char *import_path_for_target(const char *target) {
    if (strcmp(target, "devices") == 0) return DEVICE_LIST;
    if (strcmp(target, "functions") == 0) return FUNCTION_LIST;
    if (strcmp(target, "protocols") == 0) return PROTOCOL_LIST;
    if (strcmp(target, "activities") == 0) return ACTIVITY_LIST;
    if (strcmp(target, "maps") == 0) return MAP_LIST;
    if (strcmp(target, "automation") == 0) return AUTOMATION_CONFIG;
    if (strcmp(target, "mqtt") == 0) return MQTT_CONFIG;
    if (strcmp(target, "wifi") == 0) return WPA_CONFIG;
    if (strcmp(target, "cloud") == 0) return CLOUD_BLOCKER_CONFIG;
    if (strcmp(target, "bluetooth") == 0) return BT_DEVICE_STORE;
    if (strcmp(target, "restrictions") == 0) return ACTIVITY_RESTRICTIONS;
    return NULL;
}

static const char *import_label_for_target(const char *target) {
    if (strcmp(target, "bundle") == 0) return "backup bundle";
    if (strcmp(target, "devices") == 0) return "DeviceList.json";
    if (strcmp(target, "functions") == 0) return "FunctionList.json";
    if (strcmp(target, "protocols") == 0) return "ProtocolList.json";
    if (strcmp(target, "activities") == 0) return "ActivityList.json";
    if (strcmp(target, "maps") == 0) return "MapList.json";
    if (strcmp(target, "automation") == 0) return "AutomationConfig.json";
    if (strcmp(target, "mqtt") == 0) return "MQTT config";
    if (strcmp(target, "wifi") == 0) return "Wi-Fi config";
    if (strcmp(target, "cloud") == 0) return "cloud blocker setting";
    if (strcmp(target, "bluetooth") == 0) return "Bluetooth devices";
    if (strcmp(target, "restrictions") == 0) return "time restrictions";
    return "import";
}

static int validate_import_payload(const char *target, const char *payload, char *msg, size_t msglen) {
    if (!payload[0]) {
        snprintf(msg, msglen, "Import payload is empty.");
        return -1;
    }
    if (strcmp(target, "bundle") == 0) {
        if (looks_like_json_object(payload) &&
            (strstr(payload, "harmony-owner-bundle-v1") || strstr(payload, "harmony-owner-bundle-v2") ||
             strstr(payload, "harmony-owner-bundle-v3")) &&
            strstr(payload, "\"DeviceList.json\"")) return 0;
        snprintf(msg, msglen, "Bundle import must be a harmony-owner-bundle-v1, v2 or v3 JSON export.");
        return -1;
    }
    if (strcmp(target, "wifi") == 0) {
        if (strstr(payload, "network={") && strstr(payload, "ssid=")) return 0;
        snprintf(msg, msglen, "Wi-Fi import must look like a wpa_supplicant config with a network block and ssid.");
        return -1;
    }
    if (strcmp(target, "cloud") == 0) {
        if (cloud_value_known(payload)) return 0;
        snprintf(msg, msglen, "Cloud blocker import must be 1, 0, on, off, true, false, enabled, or disabled.");
        return -1;
    }
    if (strcmp(target, "bluetooth") == 0) {
        if (looks_like_json_object(payload) && strstr(payload, "\"devices\"")) return 0;
        snprintf(msg, msglen, "Bluetooth devices import must be a JSON object with a devices list.");
        return -1;
    }
    if (strcmp(target, "restrictions") == 0) return import_restrictions(payload, 0, msg, msglen);
    if (!looks_like_json_object(payload)) {
        snprintf(msg, msglen, "%s import must be a JSON object.", import_label_for_target(target));
        return -1;
    }
    if (strcmp(target, "devices") == 0 && !strstr(payload, "\"DevicesWithFeatures\"")) {
        snprintf(msg, msglen, "DeviceList import must contain DevicesWithFeatures.");
        return -1;
    }
    if (strcmp(target, "functions") == 0 && !strstr(payload, "\"FunctionMaps\"")) {
        snprintf(msg, msglen, "FunctionList import must contain FunctionMaps.");
        return -1;
    }
    if (strcmp(target, "protocols") == 0 && !strstr(payload, "\"Protocols\"")) {
        snprintf(msg, msglen, "ProtocolList import must contain Protocols.");
        return -1;
    }
    if (strcmp(target, "activities") == 0 && !strstr(payload, "\"Activities\"")) {
        snprintf(msg, msglen, "ActivityList import must contain Activities.");
        return -1;
    }
    if (strcmp(target, "maps") == 0 && !strstr(payload, "\"ButtonMaps\"")) {
        snprintf(msg, msglen, "MapList import must contain ButtonMaps.");
        return -1;
    }
    if (strcmp(target, "mqtt") == 0 && (!strstr(payload, "\"broker\"") || !strstr(payload, "\"baseTopic\""))) {
        snprintf(msg, msglen, "MQTT import must contain broker and baseTopic.");
        return -1;
    }
    return 0;
}

/* Import readiness. /import writes resource files straight to /data/resources
 * and only then asks the codexactivity plugin to reload them. A file written
 * before the plugin's blank-hub check has run has no resource-index entry, so
 * the check takes the hub for one that was set up, never creates the entries,
 * and harmonyengine boots without an account: every command then answers 560
 * "Account config data is not available". The plugin's worker reports when
 * direct writes are safe (payload/activity/codexactivity.lua, configReady):
 * engine listening, no stock sync, blank-hub check done, no reload pending.
 * Its file carries the boot uptime it was written at; the worker rewrites it
 * about every 2 s, so a file that has not moved for CONFIG_READY_STALE_S
 * means the worker is stuck or gone (a save can hold it for over 45 s).
 * The form field force=1 restores anyway: the way out when the engine or the
 * plugin never comes up, which would otherwise block restores for good. */
#ifndef CONFIG_READY_FILE
#define CONFIG_READY_FILE "/var/volatile/codex-config-ready.json"
#define HUB_CONFIG_READY_DEFAULT_PATH 1
#else
#define HUB_CONFIG_READY_DEFAULT_PATH 0
#endif
#ifndef CONFIG_READY_UPTIME_FILE
#define CONFIG_READY_UPTIME_FILE "/proc/uptime"
#endif
#define CONFIG_READY_STALE_S 150
#define CONFIG_READY_BOOT_GRACE_S 600
/* How long a bundle that turns cloud blocking on waits for the plugin to run
   its blank-hub check under the new setting (handle_import_bundle). */
#ifndef CONFIG_READY_MODE_WAIT_S
#define CONFIG_READY_MODE_WAIT_S 30
#endif
#define CONFIG_READY_STARTING_MSG \
    "The hub is still starting up. Restoring a backup is possible once its setup " \
    "engine is running, usually within two minutes of a reboot."
/* Appended to the result of a restore forced while the hub was not ready. */
#define CONFIG_READY_FORCED_NOTE \
    " The hub was not ready yet: reboot it and check that its devices respond."

static long boot_uptime_seconds(void) {
    char uptime[128];
    if (read_text(CONFIG_READY_UPTIME_FILE, uptime, sizeof(uptime)) <= 0) return -1;
    return atol(uptime);
}

/* The plugin's report when it exists and is fresh: 1 with its text in `text`,
 * 0 when there is none, -1 when it is stale (the worker is stuck or gone). */
static int config_ready_report(char *text, size_t text_len) {
    long now = boot_uptime_seconds(), stamp;
    if (read_text(CONFIG_READY_FILE, text, text_len) <= 0) return 0;
    stamp = json_top_int(text, "uptime", -1);
    if (now >= 0 && (stamp < 0 || stamp > now || now - stamp > CONFIG_READY_STALE_S)) return -1;
    return 1;
}

/* 1 when imports may run. Otherwise 0, with a stable reason code and a
 * sentence for the person importing. */
static int hub_config_ready(char *reason, size_t reason_len, char *message, size_t message_len) {
    char text[256], code[48];
    long now = boot_uptime_seconds();
    int report = config_ready_report(text, sizeof(text));
    code[0] = 0;
    if (report == 0) {
        if (now >= 0 && now < CONFIG_READY_BOOT_GRACE_S) {
            snprintf(reason, reason_len, "starting");
            snprintf(message, message_len, CONFIG_READY_STARTING_MSG);
        } else {
            snprintf(reason, reason_len, "plugin-not-running");
            snprintf(message, message_len,
                "The hub's activity plugin is not running, so a restored backup could not be "
                "loaded. Reboot the hub, wait two minutes and try again.");
        }
        return 0;
    }
    if (report < 0) {
        snprintf(reason, reason_len, "plugin-not-responding");
        snprintf(message, message_len,
            "The hub's activity plugin has not reported for a while: it may still be saving a "
            "large change. Try again in a minute, or reboot the hub if this persists.");
        return 0;
    }
    /* Top-level readers: the plugin's JSON encoder orders keys freely, and
       json_bool() would match "ready" inside "reason":"ready". */
    if (json_top_bool(text, "ready", 0)) {
        snprintf(reason, reason_len, "ready");
        if (message_len) message[0] = 0;
        return 1;
    }
    if (json_top_string(text, "reason", code, sizeof(code)) != 1 || strcmp(code, "ready") == 0) {
        snprintf(code, sizeof(code), "starting");
    }
    snprintf(reason, reason_len, "%s", code);
    if (strcmp(code, "resource-sync") == 0) {
        snprintf(message, message_len,
            "The hub is syncing its setup. Try again when the sync has finished.");
    } else if (strcmp(code, "blank-hub-check") == 0) {
        snprintf(message, message_len,
            "The hub is still preparing its configuration store (first start after an install "
            "or a reset). Try again in a minute.");
    } else if (strcmp(code, "store-setup-failed") == 0) {
        snprintf(message, message_len,
            "The hub could not prepare its configuration store on this start. Reboot the hub, "
            "wait two minutes and try again.");
    } else if (strcmp(code, "reload-pending") == 0) {
        snprintf(message, message_len,
            "The hub is still loading its last change. Try again in a few seconds.");
    } else {
        snprintf(message, message_len, CONFIG_READY_STARTING_MSG);
    }
    return 0;
}

/* Whether the plugin's fresh report says it runs in local mode (cloud
 * blocker on): 1 or 0, or -1 when there is no fresh report or no such field. */
static int config_ready_local_mode(void) {
    char text[256];
    if (config_ready_report(text, sizeof(text)) != 1) return -1;
    return json_top_bool(text, "localMode", -1);
}

/* Targets that land in /data/resources and need the engine to load them. The
 * settings targets (Wi-Fi, MQTT, cloud blocker, Bluetooth, time restrictions)
 * are read by their own services and are safe at any time. */
static int import_target_needs_ready_hub(const char *target) {
    return strcmp(target, "bundle") == 0 || strcmp(target, "devices") == 0 ||
        strcmp(target, "functions") == 0 || strcmp(target, "protocols") == 0 ||
        strcmp(target, "activities") == 0 || strcmp(target, "maps") == 0 ||
        strcmp(target, "automation") == 0;
}

/* GET /api/config-ready: what the Backup view polls before it unlocks a
 * restore. Read-only and cheap (one small RAM file and /proc/uptime). */
void render_config_ready_json(int fd) {
    char reason[48], message[256];
    int ready = hub_config_ready(reason, sizeof(reason), message, sizeof(message));
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"ready\":%s,\"reason\":", ready ? "true" : "false");
    json_write_string(f, reason);
    fputs(",\"message\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

int hub_writer_unavailable(
    int *is_starting,
    int *retry_after_s,
    char *reason_out,
    size_t reason_len,
    char *msg,
    size_t msg_len
) {
    char text[256], reason[48], detail[256];
    struct stat st;
    long now = boot_uptime_seconds();
    int report = config_ready_report(text, sizeof(text));
    int wait_s = 5, starting = 0;

    if (is_starting) *is_starting = 0;
    if (retry_after_s) *retry_after_s = 0;
    if (reason_out && reason_len) reason_out[0] = 0;
    if (msg && msg_len) msg[0] = 0;

    if (report == 0 && HUB_CONFIG_READY_DEFAULT_PATH &&
            (stat(INIT_LOG, &st) != 0 || stat("/pkg/codexactivity/codexactivity.lua", &st) != 0)) {
        /* Standalone unit tests and hub-emu don't run the Lua activity plugin
           (hub-emu seeds a fake INIT_LOG without installing codexactivity.lua),
           so absent readiness state must not block their emulated writer. */
        return 0;
    }
    if (hub_config_ready(reason, sizeof(reason), detail, sizeof(detail))) {
        return 0;
    }
    if (reason_out && reason_len) snprintf(reason_out, reason_len, "%s", reason);
    if (strcmp(reason, "starting") == 0) {
        starting = 1;
        if (now >= 0 && now < 45) {
            wait_s = (int)(45 - now);
            if (wait_s < 5) wait_s = 5;
            if (wait_s > 15) wait_s = 15;
        } else {
            wait_s = 5;
        }
    } else if (strcmp(reason, "engine-starting") == 0 ||
            strcmp(reason, "blank-hub-check") == 0 ||
            strcmp(reason, "reload-pending") == 0) {
        starting = 1;
        wait_s = 5;
    } else if (strcmp(reason, "resource-sync") == 0) {
        starting = 1;
        wait_s = 10;
    } else {
        wait_s = 15;
    }
    if (is_starting) *is_starting = starting;
    if (retry_after_s) *retry_after_s = wait_s;
    if (msg && msg_len) {
        if (starting) {
            snprintf(msg, msg_len, "the hub is still starting; try again in %d seconds", wait_s);
        } else {
            snprintf(msg, msg_len, "%s", detail[0] ? detail : "the hub is not ready yet; try again");
        }
    }
    return 1;
}

/* After a bundle turned cloud blocking on for a hub in cloud mode: whether
 * the plugin reports local mode and ready within CONFIG_READY_MODE_WAIT_S,
 * which means its blank-hub check has run under the new setting. */
static int wait_for_local_mode_ready(void) {
    char reason[48], message[256];
    int i;
    for (i = 0; i <= CONFIG_READY_MODE_WAIT_S * 4; i++) {
        if (config_ready_local_mode() == 1 &&
            hub_config_ready(reason, sizeof(reason), message, sizeof(message))) {
            return 1;
        }
        if (i < CONFIG_READY_MODE_WAIT_S * 4) usleep(250000);
    }
    return 0;
}


/* ---- Restoring a backup -------------------------------------------------
 *
 * Both front doors (the legacy form POST /import and the raw JSON POST
 * /api/import) end here. A bundle is checked member by member before the
 * first write, then restored member by member: each one is decoded into its
 * own buffer, written, and freed, so the peak is the body plus the biggest
 * member rather than a buffer per member.                                  */

struct import_opts {
    int force;        /* restore although the hub is not ready yet */
    int accounts;     /* also bring the Logitech account files from another hub */
    int devices_only; /* a bundle: only devices, with their functions and protocols */
};

enum { IMPORT_SOURCE_UNKNOWN = 0, IMPORT_SOURCE_SAME, IMPORT_SOURCE_OTHER };

struct import_result {
    int status;      /* 200, or the HTTP status of the refusal */
    int relation;    /* IMPORT_SOURCE_* of a bundle */
    int forced;
    int reboot;      /* something restored only takes effect after a reboot */
    char msg[512];
    char restored[768]; /* what came back, one per line */
    char skipped[768];  /* what was left alone and why, one per line */
};

static void import_list_add(char *list, size_t cap, const char *item) {
    size_t n = strlen(list);
    if (n + 2 >= cap) return;
    if (n) list[n++] = '\n';
    snprintf(list + n, cap - n, "%s", item);
}

static void import_result_init(struct import_result *r) {
    memset(r, 0, sizeof(*r));
    r->status = 200;
}

/* Whether a restore into `target` has to wait for the hub: 1 with the
 * reason in `message`; otherwise 0, with *forced set when it goes ahead on
 * a hub that is not ready because the caller asked to. */
static int import_not_ready(const char *target, int force, int *forced, char *message, size_t message_len) {
    char reason[48];
    *forced = 0;
    if (!import_target_needs_ready_hub(target)) return 0;
    if (hub_config_ready(reason, sizeof(reason), message, message_len)) return 0;
    if (force) {
        *forced = 1;
        return 0;
    }
    return 1;
}

static void mkdir_parent(const char *path) {
    char dir[320];
    char *p;
    snprintf(dir, sizeof(dir), "%s", path);
    for (p = dir + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(dir, 0755);
            *p = '/';
        }
    }
}

/* ProtocolIds the device list's commands use, and whether this hub's
 * ProtocolList defines each (its "Id-"). The ones it does not are why a
 * devices-only restore leaves network and Home Assistant commands failing
 * until their protocols come too. Fills `out` with up to 6 of them. */
static int protocol_list_defines_id(const char *list, const char *id) {
    const char *p = list;
    size_t n = strlen(id);
    while (list && (p = strstr(p, "\"Id-\"")) != NULL) {
        p += 5;
        p = bundle_skip_ws(p);
        if (*p != ':') continue;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') p++;
        if (strncmp(p, id, n) == 0 && !isalnum((unsigned char)p[n])) return 1;
    }
    return 0;
}

static int devices_missing_protocols(const char *devices, char *out, size_t outlen) {
    char *list = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    char seen[64][24];
    int seen_count = 0, missing = 0, i;
    const char *p = devices;
    out[0] = 0;
    while ((p = strstr(p, "\"ProtocolId\"")) != NULL) {
        char id[24];
        size_t n = 0;
        p += 12;
        p = bundle_skip_ws(p);
        if (*p != ':') continue;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') p++;
        while (isdigit((unsigned char)*p) && n < sizeof(id) - 1) id[n++] = *p++;
        id[n] = 0;
        if (!n) continue;
        for (i = 0; i < seen_count; i++) if (strcmp(seen[i], id) == 0) break;
        if (i < seen_count || seen_count >= 64) continue;
        snprintf(seen[seen_count++], sizeof(seen[0]), "%s", id);
        if (!protocol_list_defines_id(list, id)) {
            if (missing < 6) {
                size_t used = strlen(out);
                snprintf(out + used, outlen - used, "%s%s", used ? ", " : "", id);
            }
            missing++;
        }
    }
    free(list);
    return missing;
}

/* Text edits on a JSON object's top-level members, for the account files. */
static char *json_replace_top_member(const char *json, const char *key, const char *raw) {
    const char *start = json_top_member(json, key), *end;
    struct sbuf out = {NULL, 0, 0};
    if (!start) return NULL;
    end = bundle_skip_value(start);
    if (!end) return NULL;
    if (sbuf_append(&out, json, (size_t)(start - json)) != 0 ||
        sbuf_append(&out, raw, strlen(raw)) != 0 ||
        sbuf_append(&out, end, strlen(end)) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

/* Every run of digits equal to `from` (not part of a longer number) becomes
 * `to`: the hub's own numeric id inside the source hub's account files. */
static char *replace_digit_run(const char *text, const char *from, const char *to) {
    struct sbuf out = {NULL, 0, 0};
    size_t flen = strlen(from);
    const char *p = text;
    if (!flen) return NULL;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            while (isdigit((unsigned char)*q)) q++;
            if ((size_t)(q - p) == flen && strncmp(p, from, flen) == 0) {
                if (sbuf_append(&out, to, strlen(to)) != 0) { free(out.buf); return NULL; }
            } else if (sbuf_append(&out, p, (size_t)(q - p)) != 0) {
                free(out.buf);
                return NULL;
            }
            p = q;
        } else if (sbuf_append(&out, p, 1) != 0) {
            free(out.buf);
            return NULL;
        } else {
            p++;
        }
    }
    if (!out.buf) out.buf = strdup("");
    return out.buf;
}

/* The numeric remoteId inside a preferences file, "" when none. */
static void account_remote_id(const char *prefs, char *out, size_t outlen) {
    const char *v = json_top_member(prefs, "remoteId");
    size_t n = 0;
    out[0] = 0;
    if (!v) return;
    if (*v == '"') v++;
    while (isdigit((unsigned char)*v) && n + 1 < outlen) out[n++] = *v++;
    out[n] = 0;
}

/* One member as text in a new buffer (NULL when absent or empty). */
static char *bundle_member_text(const char *root, const char *key, size_t *len) {
    struct bspan s;
    if (!bundle_member(root, key, &s) || !s.n) return NULL;
    return bundle_decode(&s, len);
}

static int write_member_file(const char *root, const char *key, const char *path, int secret, int newline) {
    size_t len = 0;
    char *data = bundle_member_text(root, key, &len);
    int rc;
    if (!data) return -1;
    mkdir_parent(path);
    rc = write_file_atomic_ex(path, data, len, newline, secret ? 0600 : 0644);
    free(data);
    return rc;
}

static int bundle_has_member(const char *root, const char *key) {
    struct bspan s;
    return bundle_member(root, key, &s) && s.n > 0;
}

static int config_flag_text_ok(const char *text) {
    size_t n = 0;
    if (!text[0]) return 0;
    for (; text[n]; n++) {
        if (!isalnum((unsigned char)text[n]) && !isspace((unsigned char)text[n])) return 0;
    }
    return n < 32;
}

/* timezone.conf is two lines: the IANA name, then the POSIX rule. */
static int timezone_text_ok(const char *text) {
    char zone[80], posix[100];
    const char *nl = strchr(text, '\n');
    size_t zl = nl ? (size_t)(nl - text) : strlen(text);
    if (zl == 0 || zl >= sizeof(zone)) return 0;
    memcpy(zone, text, zl);
    zone[zl] = 0;
    snprintf(posix, sizeof(posix), "%s", nl ? nl + 1 : "");
    chomp(posix);
    return safe_tz_value(zone, "_+-/", 64) && safe_tz_value(posix, "<>+-,.:/", 80);
}

static int bundle_check_member(const char *root, const char *key, const char *target,
                               char *msg, size_t msglen) {
    struct bspan s;
    char *text;
    int rc;
    if (!bundle_member(root, key, &s) || !s.n) return 0;
    if (s.n > MAX_RESOURCE_FILE || (strcmp(target, "restrictions") == 0 && s.n > RESTRICTIONS_IMPORT_MAX)) {
        snprintf(msg, msglen, "%s in the bundle is too large.", key);
        return -1;
    }
    text = bundle_decode(&s, NULL);
    if (!text) {
        snprintf(msg, msglen, "Not enough memory to import bundle.");
        return -1;
    }
    rc = validate_import_payload(target, text, msg, msglen);
    free(text);
    return rc;
}

/* Checks the v3 members before anything is written, so a damaged image or
 * config can't leave a restore half done. Unknown names are ignored. */
static int bundle_check_extras(const char *root, int accounts_apply, char *msg, size_t msglen) {
    const char *cur = root;
    struct bspan key, val;
    while (bundle_next(&cur, &key, &val)) {
        char name[160], *text;
        int is_png = 0;
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        if (strcmp(name, "timezone.conf") == 0 || strcmp(name, "ntp_servers.conf") == 0 ||
            strcmp(name, "two_screen.conf") == 0 || strcmp(name, "multi_remote.conf") == 0) {
            if (!val.n) continue;
            text = bundle_decode(&val, NULL);
            if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
            if (strcmp(name, "timezone.conf") == 0 && !timezone_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's time zone is not valid.");
                free(text);
                return -1;
            }
            if (strcmp(name, "ntp_servers.conf") == 0) {
                char servers[NTP_SERVERS_MAX * (NTP_HOST_MAX + 1) + 1];
                if (normalize_ntp_servers(text, servers, sizeof(servers)) < 0) {
                    snprintf(msg, msglen, "The bundle's NTP servers are not valid.");
                    free(text);
                    return -1;
                }
            }
            if (name[0] == 't' && name[1] == 'w' && name[2] == 'o' && !config_flag_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's two-screen setting is not valid.");
                free(text);
                return -1;
            }
            if (name[0] == 'm' && !config_flag_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's multi-remote setting is not valid.");
                free(text);
                return -1;
            }
            free(text);
        } else if (strncmp(name, BACKUP_RESOURCE_PREFIX, strlen(BACKUP_RESOURCE_PREFIX)) == 0) {
            const char *file = name + strlen(BACKUP_RESOURCE_PREFIX);
            if (!backup_resource_name_ok(file, &is_png) || !val.n) continue;
            if (val.n > MAX_RESOURCE_FILE * 4 / 3 + 16) {
                snprintf(msg, msglen, "%s in the bundle is too large.", name);
                return -1;
            }
            if (is_png) {
                size_t blen = 0;
                unsigned char *bin = bundle_decode_base64(val.p, val.n, &blen);
                int ok = bin && blen > 8 && memcmp(bin, "\x89PNG", 4) == 0;
                free(bin);
                if (!ok) {
                    snprintf(msg, msglen, "%s in the bundle is not a PNG image.", name);
                    return -1;
                }
            } else {
                text = bundle_decode(&val, NULL);
                if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
                if (!looks_like_json_object(text)) {
                    snprintf(msg, msglen, "%s in the bundle must be a JSON object.", name);
                    free(text);
                    return -1;
                }
                free(text);
            }
        } else if (accounts_apply && strncmp(name, BACKUP_ACCOUNT_PREFIX, strlen(BACKUP_ACCOUNT_PREFIX)) == 0) {
            if (!val.n) continue;
            text = bundle_decode(&val, NULL);
            if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
            if (!looks_like_json_object(text)) {
                snprintf(msg, msglen, "%s in the bundle must be a JSON object.", name);
                free(text);
                return -1;
            }
            free(text);
        }
    }
    return 0;
}

/* The resource index is merged, never replaced: the engine keeps the list
 * entries (DeviceList, MapList, ...) in step with its own files, so only the
 * entries for files this restore wrote come from the backup. */
static int resource_index_eligible(const char *key) {
    char file[160];
    char path[320];
    int png = 0;
    if (strcmp(key, "index") == 0 || strlen(key) > 110) return 0;
    snprintf(file, sizeof(file), "%s.json", key);
    if (backup_resource_name_ok(file, &png)) {
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, file);
        return access(path, F_OK) == 0;
    }
    snprintf(file, sizeof(file), "%s.png", key);
    if (backup_resource_name_ok(file, &png)) {
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, file);
        return access(path, F_OK) == 0;
    }
    return 0;
}

static int merge_resource_index(const struct bspan *backup_index) {
    char index_path[320];
    char *src = bundle_decode(backup_index, NULL);
    char *dst;
    struct sbuf out = {NULL, 0, 0};
    const char *cur;
    struct bspan key, val;
    int count = 0, rc = -1;
    if (!src) return -1;
    snprintf(index_path, sizeof(index_path), "%s/index.json", RESOURCES_DIR);
    dst = read_file_alloc(index_path, MAX_RESOURCE_FILE, NULL);
    if (sbuf_append(&out, "{", 1) != 0) goto done;
    cur = dst ? bundle_skip_ws(dst) : "{}";
    while (bundle_next(&cur, &key, &val)) {
        char name[160];
        struct bspan other;
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        /* Replaced by the backup's entry when it has one for a file restored here. */
        if (resource_index_eligible(name) && bundle_member(src, name, &other)) continue;
        if ((count++ && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) goto done;
    }
    cur = bundle_skip_ws(src);
    while (bundle_next(&cur, &key, &val)) {
        char name[160];
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        if (!resource_index_eligible(name)) continue;
        if ((count++ && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) goto done;
    }
    if (sbuf_append(&out, "}", 1) != 0) goto done;
    rc = write_file_atomic_ex(index_path, out.buf, out.len, 0, -1);
done:
    free(out.buf);
    free(dst);
    free(src);
    return rc;
}

/* "resources/..." members: the remote's settings, favourites, capabilities,
 * background images and the resource index (merged last). */
static void restore_extra_resources(const char *root, struct import_result *r) {
    const char *cur = root;
    struct bspan key, val, index_span = {NULL, 0};
    int count = 0, failed = 0;
    while (bundle_next(&cur, &key, &val)) {
        char name[160], path[320];
        int is_png = 0;
        size_t len = 0;
        char *data;
        if (key.n >= sizeof(name) || key.n <= strlen(BACKUP_RESOURCE_PREFIX) ||
            strncmp(key.p, BACKUP_RESOURCE_PREFIX, strlen(BACKUP_RESOURCE_PREFIX)) != 0) continue;
        memcpy(name, key.p + strlen(BACKUP_RESOURCE_PREFIX), key.n - strlen(BACKUP_RESOURCE_PREFIX));
        name[key.n - strlen(BACKUP_RESOURCE_PREFIX)] = 0;
        if (!backup_resource_name_ok(name, &is_png) || !val.n) continue;
        if (strcmp(name, "index.json") == 0) {
            index_span = val;
            continue;
        }
        data = is_png ? (char *)bundle_decode_base64(val.p, val.n, &len) : bundle_decode(&val, &len);
        if (!data) { failed++; continue; }
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, name);
        mkdir_parent(path);
        if (write_file_atomic_ex(path, data, len, 0, -1) == 0) count++;
        else failed++;
        free(data);
    }
    if (index_span.p && merge_resource_index(&index_span) != 0) failed++;
    if (count) {
        import_list_add(r->restored, sizeof(r->restored), "Remote settings, favourites and backgrounds");
        r->reboot = 1;
    }
    if (failed) import_list_add(r->skipped, sizeof(r->skipped),
        "Some remote settings or backgrounds could not be written");
}

/* "account/..." members: the Logitech-era account files. Written 0600 and
 * never logged. Another hub's files keep this hub's own numeric id
 * (preferences' remoteId, and the id inside its cloudAuth, challengeSecret
 * and reqChannel), and policymgr.json must come with preferences or the
 * engine refuses every request offline with 401. */
static void restore_account_files(const char *root, int relation, const char *src_id, struct import_result *r) {
    char dst_id[64] = "";
    char path[320];
    char *text, *next;
    size_t len = 0;
    int have_policy, wrote = 0;
    int same = relation == IMPORT_SOURCE_SAME;
    struct bspan s;
    if (!load_hub_id(dst_id, sizeof(dst_id))) dst_id[0] = 0;
    /* policymgr.json first: preferences depend on it. */
    if (bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "policymgr.json")) {
        if (write_member_file(root, BACKUP_ACCOUNT_PREFIX "policymgr.json", ACCOUNT_POLICYMGR_FILE, 1, 0) == 0) wrote++;
    }
    snprintf(path, sizeof(path), "%s/Context.json", RESOURCES_DIR);
    if (bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "Context.json")) {
        if (write_member_file(root, BACKUP_ACCOUNT_PREFIX "Context.json", path, 1, 0) == 0) wrote++;
    }
    have_policy = access(ACCOUNT_POLICYMGR_FILE, F_OK) == 0;
    if (bundle_member(root, BACKUP_ACCOUNT_PREFIX "preferences", &s) && s.n) {
        if (!have_policy) {
            import_list_add(r->skipped, sizeof(r->skipped),
                "Logitech account preferences (no policymgr.json came with them: the engine would refuse every request offline)");
        } else if ((text = bundle_decode(&s, &len)) != NULL) {
            if (!same) {
                char source_remote[64];
                snprintf(source_remote, sizeof(source_remote), "%s", src_id);
                if (!source_remote[0]) account_remote_id(text, source_remote, sizeof(source_remote));
                if (!dst_id[0] || !source_remote[0]) {
                    import_list_add(r->skipped, sizeof(r->skipped),
                        "Logitech account preferences (this hub's id or the backup's is unknown)");
                    free(text);
                    text = NULL;
                } else {
                    char *moved = replace_digit_run(text, source_remote, dst_id);
                    free(text);
                    text = moved;
                    if (text) {
                        /* remoteId stays a number: the engine needs it numeric. */
                        next = json_replace_top_member(text, "remoteId", dst_id);
                        if (next) { free(text); text = next; }
                    }
                }
            }
            if (text) {
                mkdir_parent(ACCOUNT_PREFERENCES_FILE);
                if (write_file_atomic_ex(ACCOUNT_PREFERENCES_FILE, text, strlen(text), 0, 0600) == 0) wrote++;
                free(text);
            }
        }
    }
    if (bundle_member(root, BACKUP_ACCOUNT_PREFIX "statedigest", &s) && s.n &&
        (text = bundle_decode(&s, &len)) != NULL) {
        /* The backup's running activity is not running here: reset it. */
        static const struct { const char *key, *raw; } RESET[] = {
            {"activityId", "\"-1\""}, {"activityStatus", "0"}, {"runningZoneList", "[]"},
            {"runningActivityList", "\"\""},
        };
        size_t i;
        if (!same && dst_id[0] && src_id[0]) {
            char *moved = replace_digit_run(text, src_id, dst_id);
            if (moved) { free(text); text = moved; }
        }
        for (i = 0; i < sizeof(RESET) / sizeof(RESET[0]); i++) {
            next = json_replace_top_member(text, RESET[i].key, RESET[i].raw);
            if (next) { free(text); text = next; }
        }
        mkdir_parent(ACCOUNT_STATEDIGEST_FILE);
        if (write_file_atomic_ex(ACCOUNT_STATEDIGEST_FILE, text, strlen(text), 0, 0600) == 0) wrote++;
        free(text);
    }
    if (wrote) {
        import_list_add(r->restored, sizeof(r->restored), "Logitech account files");
        r->reboot = 1;
    }
}

static void bundle_restore(const char *bundle, const struct import_opts *o, struct import_result *r) {
    static const char *const REQUIRED[] = {
        "DeviceList.json", "FunctionList.json", "ProtocolList.json", "mqtt-config.json", "wpa_supplicant.conf",
    };
    const char *root = bundle_members_root(bundle);
    char format[48] = "", src_id[64] = "", dst_id[64] = "";
    char cloud[32] = "", *cloud_value;
    char refusal[256] = "";
    int version = json_top_int(bundle, "formatVersion", 0);
    int bundle_accounts, accounts_apply, accounts_omitted = 0, devices_only = o->devices_only, forced = 0;
    size_t i;
    struct bspan s;
    char *text, *mqtt_restored = NULL, *wifi_restored = NULL;
    const char *mqtt_out, *wifi_out;
    import_result_init(r);
    if (!version) {
        json_top_string(bundle, "format", format, sizeof(format));
        if (strstr(format, "-v3")) version = 3;
        else if (strstr(format, "-v2")) version = 2;
        else version = 1;
    }
    /* Which hub it was taken on. */
    {
        const char *source = json_top_member(bundle, "source");
        if (source && *source == '{') {
            const char *cur = source;
            struct bspan k, v;
            while (bundle_next(&cur, &k, &v)) {
                if (bundle_key_is(&k, "hubId") && v.n && v.n < sizeof(src_id)) {
                    memcpy(src_id, v.p, v.n);
                    src_id[v.n] = 0;
                }
            }
        }
    }
    if (src_id[0] && load_hub_id(dst_id, sizeof(dst_id))) {
        r->relation = strcmp(src_id, dst_id) == 0 ? IMPORT_SOURCE_SAME : IMPORT_SOURCE_OTHER;
    } else {
        r->relation = IMPORT_SOURCE_UNKNOWN;
    }
    bundle_accounts = bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "preferences") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "policymgr.json") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "statedigest") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "Context.json");
    accounts_apply = !devices_only && bundle_accounts && (r->relation == IMPORT_SOURCE_SAME || o->accounts);
    /* Exported with web sign-in off: the account files were left out on
       purpose (the marker says so), so name them as skipped. A bundle that
       carries the files anyway ignores the marker. */
    {
        char marker[32] = "";
        json_top_string(bundle, "accountFiles", marker, sizeof(marker));
        accounts_omitted = !bundle_accounts && strcmp(marker, "omitted-signin-off") == 0;
    }

    /* 1. Presence, without copying anything. */
    for (i = 0; i < sizeof(REQUIRED) / sizeof(REQUIRED[0]); i++) {
        if (!bundle_has_member(root, REQUIRED[i])) {
            r->status = 400;
            snprintf(r->msg, sizeof(r->msg), "Bundle is missing %s.", REQUIRED[i]);
            return;
        }
    }
    if (version >= 2 && (!bundle_has_member(root, "ActivityList.json") ||
            !bundle_has_member(root, "MapList.json") || !bundle_has_member(root, "AutomationConfig.json"))) {
        r->status = 400;
        snprintf(r->msg, sizeof(r->msg), "Version 2 bundle is missing ActivityList, MapList, or AutomationConfig.");
        return;
    }
    /* 2. Validation, one member at a time. */
    if (bundle_check_member(root, "DeviceList.json", "devices", refusal, sizeof(refusal)) != 0 ||
        bundle_check_member(root, "FunctionList.json", "functions", refusal, sizeof(refusal)) != 0 ||
        bundle_check_member(root, "ProtocolList.json", "protocols", refusal, sizeof(refusal)) != 0) goto invalid;
    if (!devices_only) {
        if (bundle_check_member(root, "mqtt-config.json", "mqtt", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "wpa_supplicant.conf", "wifi", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "ActivityList.json", "activities", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "MapList.json", "maps", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "AutomationConfig.json", "automation", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "bt-devices.json", "bluetooth", refusal, sizeof(refusal)) != 0 ||
            /* Bundles from before time restrictions have no entry and leave them as they are. */
            bundle_check_member(root, "activity-restrictions.json", "restrictions", refusal, sizeof(refusal)) != 0) goto invalid;
        if (bundle_member(root, "cloud-blocker.conf", &s) && s.n) {
            text = bundle_decode(&s, NULL);
            if (text) {
                snprintf(cloud, sizeof(cloud), "%s", text);
                free(text);
            }
        }
        cloud_value = trim_payload(cloud);
        if (cloud_value[0] && validate_import_payload("cloud", cloud_value, refusal, sizeof(refusal)) != 0) goto invalid;
        if (bundle_check_extras(root, accounts_apply, refusal, sizeof(refusal)) != 0) goto invalid;
    } else {
        cloud_value = trim_payload(cloud);
    }
    /* 3. After the per-file checks, so a malformed bundle gets its own error;
       before any backup or write. */
    if (import_not_ready("bundle", o->force, &forced, refusal, sizeof(refusal))) {
        r->status = 503;
        snprintf(r->msg, sizeof(r->msg), "%s", refusal);
        return;
    }
    r->forced = forced;
    /* The blank-hub check only runs in local mode. A bundle that turns cloud
       blocking on for a hub in cloud mode saves the blocker first and waits
       for the plugin to run the check under it: with the blocker written
       last, the check would find the restored files, take the hub for one
       that was set up and leave them without index entries. */
    if (!devices_only && cloud_value[0] && cloud_value_enabled(cloud_value) && config_ready_local_mode() == 0) {
        if (save_cloud_blocker(1) != 0) {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Failed to save the cloud blocker setting; nothing was restored.");
            return;
        }
        if (!o->force && !wait_for_local_mode_ready()) {
            r->status = 503;
            snprintf(r->msg, sizeof(r->msg),
                "Cloud blocking is now on, as the backup asks, and the hub is preparing its local "
                "configuration store. Nothing else was restored yet: restore the backup again in a minute.");
            return;
        }
    }
    backup_resources();
    backup_settings();
    /* 4. Restore, one member at a time. */
    if (write_member_file(root, "DeviceList.json", DEVICE_LIST, 0, 0) != 0 ||
        write_member_file(root, "FunctionList.json", FUNCTION_LIST, 0, 0) != 0 ||
        write_member_file(root, "ProtocolList.json", PROTOCOL_LIST, 0, 0) != 0) goto write_failed;
    import_list_add(r->restored, sizeof(r->restored), "Devices, functions and protocols");
    if (devices_only) {
        if (accounts_omitted) import_list_add(r->skipped, sizeof(r->skipped), "Logitech account files (not in this backup)");
        request_resource_reload_names("all\n");
        snprintf(r->msg, sizeof(r->msg),
            "Devices restored with their functions and protocols. Everything else was left as it is.%s",
            forced ? CONFIG_READY_FORCED_NOTE : "");
        return;
    }
    if ((bundle_has_member(root, "ActivityList.json") &&
            write_member_file(root, "ActivityList.json", ACTIVITY_LIST, 0, 0) != 0) ||
        (bundle_has_member(root, "MapList.json") &&
            write_member_file(root, "MapList.json", MAP_LIST, 0, 0) != 0) ||
        (bundle_has_member(root, "AutomationConfig.json") &&
            write_member_file(root, "AutomationConfig.json", AUTOMATION_CONFIG, 0, 0) != 0)) goto write_failed;
    import_list_add(r->restored, sizeof(r->restored), "Activities, button maps and automation");
    /* A redacted backup (exported with sign-in off) keeps the secrets
       already stored on this hub instead of overwriting them. */
    text = bundle_member_text(root, "mqtt-config.json", NULL);
    if (!text) goto write_failed;
    mqtt_restored = mqtt_payload_with_restored_password(text);
    mqtt_out = mqtt_restored ? mqtt_restored : text;
    if (write_file_atomic_ex(MQTT_CONFIG, mqtt_out, strlen(mqtt_out), 0, 0600) != 0) {
        free(text);
        free(mqtt_restored);
        goto write_failed;
    }
    free(text);
    free(mqtt_restored);
    chmod(MQTT_CONFIG, 0600);
    import_list_add(r->restored, sizeof(r->restored), "MQTT settings");
    if (r->relation == IMPORT_SOURCE_OTHER) {
        import_list_add(r->skipped, sizeof(r->skipped), "Wi-Fi (this hub keeps its own network)");
    } else {
        text = bundle_member_text(root, "wpa_supplicant.conf", NULL);
        if (!text) goto write_failed;
        wifi_restored = wifi_payload_with_restored_psk(text);
        wifi_out = wifi_restored ? wifi_restored : text;
        if (write_file_atomic_ex(WPA_CONFIG, wifi_out, strlen(wifi_out), 0, 0600) != 0) {
            free(text);
            free(wifi_restored);
            goto write_failed;
        }
        free(text);
        free(wifi_restored);
        chmod(WPA_CONFIG, 0600);
        import_list_add(r->restored, sizeof(r->restored), "Wi-Fi");
    }
    if (bundle_has_member(root, "bt-devices.json")) {
        text = bundle_member_text(root, "bt-devices.json", NULL);
        if (r->relation == IMPORT_SOURCE_OTHER) {
            /* Link keys don't transfer: the other hub's pairings are wrong here. */
            import_list_add(r->skipped, sizeof(r->skipped), "Bluetooth devices (pairings do not transfer between hubs)");
        } else if (text && write_file_atomic_ex(BT_DEVICE_STORE, text, strlen(text), 0, 0644) != 0) {
            free(text);
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save Bluetooth devices.");
            return;
        } else if (text) {
            chmod(BT_DEVICE_STORE, 0644);
            import_list_add(r->restored, sizeof(r->restored), "Bluetooth devices");
        }
        free(text);
    }
    if (bundle_has_member(root, "activity-restrictions.json")) {
        text = bundle_member_text(root, "activity-restrictions.json", NULL);
        if (text && import_restrictions(text, 1, refusal, sizeof(refusal)) != 0) {
            free(text);
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save the time restrictions.");
            return;
        }
        free(text);
    }
    if (cloud_value[0] && save_cloud_blocker(cloud_value_enabled(cloud_value)) != 0) {
        r->status = 500;
        snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save the cloud blocker setting.");
        return;
    }
    /* v3 members. */
    if (bundle_has_member(root, "timezone.conf") &&
        write_member_file(root, "timezone.conf", TIMEZONE_CONFIG, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "Time zone");
    }
    if (bundle_has_member(root, "ntp_servers.conf") &&
        write_member_file(root, "ntp_servers.conf", NTP_SERVERS_CONFIG, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "NTP servers");
    }
    if (bundle_has_member(root, "two_screen.conf") &&
        write_member_file(root, "two_screen.conf", BACKUP_TWO_SCREEN_CONF, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "Two-screen setting");
        r->reboot = 1;
    }
    if (bundle_has_member(root, "multi_remote.conf")) {
        /* Switching multi-remote off is refused while two remotes of one model
           are paired (the stock hal would hang its radio): never turn it off here. */
        char *want = bundle_member_text(root, "multi_remote.conf", NULL);
        char have[16] = "";
        read_text(BACKUP_MULTI_REMOTE_CONF, have, sizeof(have));
        chomp(have);
        if (want) chomp(want);
        if (want && strcmp(want, "0") == 0 && strcmp(have, "1") == 0) {
            import_list_add(r->skipped, sizeof(r->skipped), "Multi-remote off (left on: switch it off in Remotes)");
        } else if (write_member_file(root, "multi_remote.conf", BACKUP_MULTI_REMOTE_CONF, 0, 0) == 0) {
            import_list_add(r->restored, sizeof(r->restored), "Multi-remote setting");
            r->reboot = 1;
        }
        free(want);
    }
    restore_extra_resources(root, r);
    if (bundle_accounts) {
        if (accounts_apply) {
            restore_account_files(root, r->relation, src_id, r);
        } else {
            import_list_add(r->skipped, sizeof(r->skipped),
                "Logitech account files (tick \"Also bring the Logitech account files\" to include them)");
        }
    } else if (accounts_omitted) {
        import_list_add(r->skipped, sizeof(r->skipped), "Logitech account files (not in this backup)");
    }
    request_resource_reload_names("DeviceList\nFunctionList\nProtocolList\nActivityList\nMapList\nAutomationConfig\n");
    /* #308: an imported config brings BTAddress but not the engine's pairing
       record, so every remote with a screen refuses the device. Rebuild what
       is missing now rather than at the next restart. */
    repair_engine_bt_pairing_records();
    snprintf(r->msg, sizeof(r->msg), "Backup bundle imported. Reboot when ready if Wi-Fi settings changed.%s",
        forced ? CONFIG_READY_FORCED_NOTE : "");
    return;

invalid:
    r->status = 400;
    snprintf(r->msg, sizeof(r->msg), "%s", refusal[0] ? refusal : "Bundle import failed.");
    return;
write_failed:
    r->status = 500;
    snprintf(r->msg, sizeof(r->msg), "Failed to import owner bundle.");
}

/* One resource or setting from its own file (a target other than "bundle").
 * `payload` has been validated. */
static void import_single_target(const char *target, const char *payload, const struct import_opts *o,
                                 struct import_result *r) {
    const char *path = import_path_for_target(target);
    char msg[256];
    char *restored = NULL;
    const char *out = payload;
    int forced = 0;
    import_result_init(r);
    /* After validation, so a malformed file gets its own error; before any write. */
    if (import_not_ready(target, o->force, &forced, r->msg, sizeof(r->msg))) {
        r->status = 503;
        return;
    }
    r->forced = forced;
    if (strcmp(target, "restrictions") == 0) {
        /* Rewritten from the parsed values, never stored as uploaded. */
        backup_settings();
        if (import_restrictions(payload, 1, msg, sizeof(msg)) == 0) {
            snprintf(r->msg, sizeof(r->msg), "Time restrictions imported. They apply from the next activity start.");
        } else {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "%s", msg);
        }
        return;
    }
    /* A redacted export (taken with sign-in off) keeps the secret already
       stored on this hub instead of overwriting it with the placeholder. */
    if (strcmp(target, "wifi") == 0) restored = wifi_payload_with_restored_psk(payload);
    else if (strcmp(target, "mqtt") == 0) restored = mqtt_payload_with_restored_password(payload);
    if (restored) out = restored;
    if (strcmp(target, "devices") == 0 || strcmp(target, "functions") == 0 ||
        strcmp(target, "protocols") == 0 || strcmp(target, "activities") == 0 ||
        strcmp(target, "maps") == 0 || strcmp(target, "automation") == 0) {
        backup_resources();
    } else {
        backup_settings();
    }
    if (write_file_atomic(path, out, strlen(out)) != 0) {
        r->status = 500;
        snprintf(r->msg, sizeof(r->msg), "Failed to import %s.", import_label_for_target(target));
        free(restored);
        return;
    }
    free(restored);
    if (strcmp(target, "mqtt") == 0) {
        chmod(MQTT_CONFIG, 0600);
        trigger_mqtt_discover();
        snprintf(r->msg, sizeof(r->msg), "MQTT settings imported. The bridge will reconnect when it notices the config change.");
    } else if (strcmp(target, "wifi") == 0) {
        chmod(WPA_CONFIG, 0600);
        snprintf(r->msg, sizeof(r->msg), "Wi-Fi settings imported. Reboot when ready to use them.");
    } else if (strcmp(target, "cloud") == 0) {
        if (save_cloud_blocker(cloud_value_enabled(payload)) != 0) {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Failed to import cloud blocker setting.");
        } else {
            snprintf(r->msg, sizeof(r->msg), "Cloud blocker setting imported and its egress mode applied.");
        }
    } else if (strcmp(target, "bluetooth") == 0) {
        chmod(BT_DEVICE_STORE, 0644);
        snprintf(r->msg, sizeof(r->msg), "Bluetooth devices imported.");
    } else {
        char missing[64] = "";
        int missing_count = 0;
        if (strcmp(target, "activities") == 0 || strcmp(target, "maps") == 0 ||
            strcmp(target, "automation") == 0) {
            request_resource_reload_names("ActivityList\nMapList\nAutomationConfig\n");
        } else {
            /* A device list is only as good as the protocols loaded with it:
               the engine reads devices first and the protocol table after, so a
               devices-only (or functions-only) restore asks for the whole,
               ordered load. Home Assistant and network commands, whose
               protocols are not the built-in IR ones, then work straight away. */
            request_resource_reload_names("all\n");
            if (strcmp(target, "devices") == 0) missing_count = devices_missing_protocols(payload, missing, sizeof(missing));
        }
        snprintf(r->msg, sizeof(r->msg), "Imported %s and requested a Harmony resource reload.%s",
            import_label_for_target(target), forced ? CONFIG_READY_FORCED_NOTE : "");
        if (missing_count) {
            size_t used = strlen(r->msg);
            snprintf(r->msg + used, sizeof(r->msg) - used,
                " %d protocol%s these devices use %s not on this hub (%s): restore ProtocolList.json too, "
                "or restore the full backup, or their commands will fail.",
                missing_count, missing_count == 1 ? "" : "s", missing_count == 1 ? "is" : "are", missing);
        }
    }
    import_list_add(r->restored, sizeof(r->restored), import_label_for_target(target));
}

static void import_run(const char *target, char *payload, const struct import_opts *o, struct import_result *r) {
    if (strcmp(target, "bundle") == 0) bundle_restore(payload, o, r);
    else import_single_target(target, payload, o, r);
}

static const char *import_relation_name(int relation) {
    return relation == IMPORT_SOURCE_SAME ? "same-hub" :
        relation == IMPORT_SOURCE_OTHER ? "other-hub" : "unknown";
}

/* The result as the summary line the legacy page and the apps show. */
static void import_result_summary(struct import_result *r) {
    size_t used = strlen(r->msg);
    if (r->status != 200) return;
    if (r->relation == IMPORT_SOURCE_OTHER && used + 4 < sizeof(r->msg)) {
        snprintf(r->msg + used, sizeof(r->msg) - used,
            " This backup came from a different hub: this hub kept its own identity and network.");
        used = strlen(r->msg);
    }
    if (r->skipped[0] && used + 4 < sizeof(r->msg)) {
        char *p;
        char list[sizeof(r->skipped)];
        snprintf(list, sizeof(list), "%s", r->skipped);
        for (p = list; *p; p++) if (*p == '\n') *p = ';';
        snprintf(r->msg + used, sizeof(r->msg) - used, " Skipped: %s.", list);
        used = strlen(r->msg);
    }
    if (r->reboot && used + 4 < sizeof(r->msg)) {
        snprintf(r->msg + used, sizeof(r->msg) - used,
            " Reboot the hub to load the restored remote settings, account files and two-screen setting.");
    }
}

static void json_write_lines(FILE *f, const char *lines) {
    const char *p = lines;
    int first = 1;
    fputc('[', f);
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (!first) fputc(',', f);
        json_write_string_strict(f, p, n);
        first = 0;
        p += n + (nl ? 1 : 0);
    }
    fputc(']', f);
}

static void import_api_status_line(int status, char *out, size_t outlen) {
    const char *text = status == 200 ? "200 OK" : status == 400 ? "400 Bad Request" :
        status == 503 ? "503 Service Unavailable" : "500 Internal Server Error";
    snprintf(out, outlen, "%s", text);
}

static void send_import_busy(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (!f) return;
    fputs("{\"ok\":false,\"reason\":\"busy\",\"error\":\"Another restore is running. Try again in a minute.\"}\n", f);
    fclose(f);
}

/* POST /api/import?target=bundle[&force=1][&accounts=1][&only=devices]: the
 * backup is the raw request body (Content-Type: application/json), so it
 * needs no URL-encoding and fits MAX_IMPORT_BODY. Answers JSON. */
void handle_api_import(int fd, const struct request *req) {
    char target[64], flag[8], only[16], status_line[40];
    struct import_opts o;
    struct import_result r;
    FILE *f;
    char *payload;
    memset(&o, 0, sizeof(o));
    if (!request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    if (req->import_busy) {
        send_import_busy(fd);
        return;
    }
    query_value(req->path, "target", target, sizeof(target));
    if (!target[0]) snprintf(target, sizeof(target), "bundle");
    query_value(req->path, "force", flag, sizeof(flag));
    o.force = strcmp(flag, "1") == 0;
    query_value(req->path, "accounts", flag, sizeof(flag));
    o.accounts = strcmp(flag, "1") == 0;
    query_value(req->path, "only", only, sizeof(only));
    o.devices_only = strcmp(only, "devices") == 0;
    if ((!import_path_for_target(target) && strcmp(target, "bundle") != 0) ||
        strcmp(target, "wifi") == 0 || strcmp(target, "cloud") == 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"Unknown or unsupported import target. Wi-Fi and the cloud blocker go through /import.\"}\n", f);
        fclose(f);
        return;
    }
    if (!req->body || !req->body_len) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The request has no backup in its body.\"}\n", f);
        fclose(f);
        return;
    }
    payload = trim_payload(req->body);
    if (validate_import_payload(target, payload, r.msg, sizeof(r.msg)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fputs("}\n", f);
        fclose(f);
        return;
    }
    import_run(target, payload, &o, &r);
    import_result_summary(&r);
    import_api_status_line(r.status, status_line, sizeof(status_line));
    f = send_json_start(fd, status_line);
    if (!f) return;
    if (r.status == 200) {
        fputs("{\"ok\":true,\"message\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fprintf(f, ",\"target\":\"%s\",\"source\":\"%s\",\"forced\":%s,\"rebootRecommended\":%s,\"restored\":",
            target, import_relation_name(r.relation), r.forced ? "true" : "false", r.reboot ? "true" : "false");
        json_write_lines(f, r.restored);
        fputs(",\"skipped\":", f);
        json_write_lines(f, r.skipped);
        fputs("}\n", f);
    } else {
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fputs("}\n", f);
    }
    fclose(f);
}

void handle_import(int fd, const struct request *req) {
    char target[64], msg[256], flag[8], only[16];
    char *payload_buf, *payload;
    struct import_opts o;
    struct import_result r;
    int lock;
    if (req->body_truncated) {
        render_page(fd, "Import payload was too large for this device-side form. Use a smaller file or import one resource at a time.");
        return;
    }
    memset(&o, 0, sizeof(o));
    form_value(req->body, "target", target, sizeof(target));
    form_value(req->body, "force", flag, sizeof(flag));
    o.force = strcmp(flag, "1") == 0;
    form_value(req->body, "accounts", flag, sizeof(flag));
    o.accounts = strcmp(flag, "1") == 0;
    form_value(req->body, "only", only, sizeof(only));
    o.devices_only = strcmp(only, "devices") == 0;
    if (!import_path_for_target(target) && strcmp(target, "bundle") != 0) {
        render_page(fd, "Unknown import target.");
        return;
    }
    payload_buf = (char *)malloc(MAX_REQUEST_BODY);
    if (!payload_buf) {
        render_page(fd, "Not enough memory to receive import payload.");
        return;
    }
    form_value(req->body, "payload", payload_buf, MAX_REQUEST_BODY);
    payload = trim_payload(payload_buf);
    if (validate_import_payload(target, payload, msg, sizeof(msg)) != 0) {
        render_page(fd, msg);
        free(payload_buf);
        return;
    }
    lock = import_lock_take();
    if (lock == IMPORT_LOCK_BUSY) {
        render_message(fd, "503 Service Unavailable", "Another restore is running. Try again in a minute.");
        free(payload_buf);
        return;
    }
    import_run(target, payload, &o, &r);
    if (lock >= 0) close(lock);
    import_result_summary(&r);
    if (r.status == 503) render_message(fd, "503 Service Unavailable", r.msg);
    else render_page(fd, r.msg[0] ? r.msg : "Import failed.");
    free(payload_buf);
}

