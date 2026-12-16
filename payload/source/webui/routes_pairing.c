#include "config_paths.h"
#include "routes_pairing.h"
#include "auth.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_bt.h"
#include "routes_ir.h"

/* -- Pairing status (GET /api/pairing, docs/API.md "Pairing status") ---------
 * Files only: no network probe, so a page may ask often. A failed send that
 * write_send_problem reports as needsPairing leaves a marker
 * <PAIRING_MARKER_DIR>/<deviceId> holding the reason; the next send that
 * works removes it. One file per device, so forked requests never race on a
 * shared file. The markers live in RAM and see only this web app's sends:
 * the paired remote's presses never pass through codex_webui. */
#ifndef PAIRING_MARKER_DIR
#define PAIRING_MARKER_DIR "/var/volatile/codex-pairing"
#endif
#ifndef ENGINE_COOKIES /* the engine's saved IP-device registrations */
#define ENGINE_COOKIES "/data/luaworks/harmonyengine/cookies"
#endif
#ifndef ENGINE_SETTINGS /* the engine's Bluetooth pairings: btAddresses */
#define ENGINE_SETTINGS "/data/luaworks/harmonyengine/settings"
#endif

static int pairing_marker_path(char *path, size_t len, const char *device_id) {
    const char *c;
    if (!device_id || !device_id[0] || strlen(device_id) > 32) return 0;
    for (c = device_id; *c; c++) if (!isdigit((unsigned char)*c)) return 0;
    snprintf(path, len, "%s/%s", PAIRING_MARKER_DIR, device_id);
    return 1;
}

/* A marker holds "<reason>\n<command>": the command that failed, or none
 * when an activity start reported the device. */
void pairing_marker_set(const char *device_id, const char *reason, const char *command) {
    char path[160], tmp[192];
    FILE *f;
    if (!pairing_marker_path(path, sizeof(path), device_id)) return;
    mkdir(PAIRING_MARKER_DIR, 0700);
    /* Written aside and renamed, so a reader never sees half a marker. */
    snprintf(tmp, sizeof(tmp), "%s.%ld", path, (long)getpid());
    f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%s\n%s", reason, command && safe_label(command) ? command : "");
    if (fclose(f) != 0 || rename(tmp, path) != 0) unlink(tmp);
}

/* The reason a marker holds ("" when it holds none this code wrote), and the
 * command that failed; 0 when the device has no marker. */
static int pairing_marker_read_ex(const char *device_id, char *reason, size_t len, char *command, size_t command_len) {
    char path[160], text[192], *nl;
    FILE *f;
    size_t got;
    reason[0] = 0;
    if (command_len) command[0] = 0;
    if (!pairing_marker_path(path, sizeof(path), device_id)) return 0;
    f = fopen(path, "r");
    if (!f) return 0;
    got = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[got] = 0;
    nl = strchr(text, '\n');
    if (nl) {
        *nl = 0;
        if (command_len) snprintf(command, command_len, "%s", nl + 1);
    }
    /* Only the reasons write_send_problem writes. */
    if (strcmp(text, "ip-reauth") == 0 || strcmp(text, "bt-not-connected") == 0) snprintf(reason, len, "%s", text);
    return 1;
}

static int pairing_marker_read(const char *device_id, char *reason, size_t len) {
    return pairing_marker_read_ex(device_id, reason, len, NULL, 0);
}

/* A send worked: the marker goes when it was the command that failed, or
 * when the marker names none. Another command working proves little: a Sony
 * TV's IR commands keep working while its IP ones are refused. A Bluetooth
 * connect failure goes on any send that worked. */
void pairing_marker_clear(const char *device_id, const char *command) {
    char path[160], reason[32], failed[128];
    if (!pairing_marker_read_ex(device_id, reason, sizeof(reason), failed, sizeof(failed))) return;
    /* Any send that got through proves the Bluetooth link works again (the
     * device was only off, say); an IP refusal is per command. */
    if (strcmp(reason, "bt-not-connected") != 0 && failed[0] && (!command || strcmp(failed, command) != 0)) return;
    if (pairing_marker_path(path, sizeof(path), device_id)) unlink(path);
}

/* The device was paired again: its marker goes, whatever failed. */
static void pairing_marker_remove(const char *device_id) {
    char path[160];
    if (pairing_marker_path(path, sizeof(path), device_id)) unlink(path);
}

/* Whether the engine holds a registration cookie for device_id: cookies is
 * {"cookie":{"<deviceId>":{"{cookie}":"auth=…","{renewpin}":"…"}}}. Only
 * presence is ever reported; the cookie and the PIN are credentials. */
static int engine_cookie_present(const char *cookies, const char *device_id) {
    const char *obj, *obj_end, *p;
    char needle[48];
    size_t nlen;
    if (!cookies || !device_id || !device_id[0]) return 0;
    obj = json_top_member(cookies, "cookie");
    if (!obj || *obj != '{') return 0;
    obj_end = find_matching_json(obj, '{', '}');
    if (!obj_end) return 0;
    snprintf(needle, sizeof(needle), "\"%s\"", device_id);
    nlen = strlen(needle);
    for (p = obj; (p = strstr(p, needle)) != NULL && p < obj_end; p += nlen) {
        const char *v = p + nlen, *v_end;
        char cookie[16];
        while (isspace((unsigned char)*v)) v++;
        if (*v != ':') continue; /* a value, not this device's key */
        v++;
        while (isspace((unsigned char)*v)) v++;
        if (*v != '{') return 0;
        v_end = find_matching_json(v, '{', '}');
        if (!v_end) return 0;
        return json_string_range(v, v_end, "{cookie}", cookie, sizeof(cookie));
    }
    return 0;
}

/* Device.Transport as a bitmask, read like the web app's: missing is IR (1);
 * anything but a plain positive whole number (text, a fraction) has no bits. */
static long transport_bits_range(const char *dev_obj, const char *dev_end) {
    const char *p = find_key_range(dev_obj, dev_end, "Transport");
    char *end;
    long v;
    if (!p) return 1;
    p = strchr(p + strlen("\"Transport\""), ':');
    if (!p || p >= dev_end) return 1;
    p++;
    while (p < dev_end && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "null", 4) == 0) return 1;
    if (!isdigit((unsigned char)*p)) return 0;
    v = strtol(p, &end, 10);
    while (end < dev_end && isspace((unsigned char)*end)) end++;
    return (*end == ',' || *end == '}') && v > 0 ? v : 0;
}

/* One device's pairing kind and state from DeviceList and the files above;
 * kind NULL when the device pairs with nothing (IR, Home Assistant, Switch 2). */
static const char *pairing_kind_state_ex(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char *settings, const char **state, char *reason, size_t reason_len);

/* The address the engine paired device_id with ({"btAddresses":{"<id>":
 * "<addr>"}}), into out: 1 when it has one. */
static int engine_bt_address(const char *settings, const char *device_id, char *out, size_t len) {
    const char *obj = settings ? json_top_member(settings, "btAddresses") : NULL, *obj_end;
    if (len) out[0] = 0;
    if (!obj || *obj != '{' || !(obj_end = find_matching_json(obj, '{', '}'))) return 0;
    return json_string_range(obj, obj_end, device_id, out, len);
}

static const char *pairing_kind_state(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char **state, char *reason, size_t reason_len) {
    return pairing_kind_state_ex(dev_obj, dev_end, device_id, cookies, NULL, state, reason, reason_len);
}

static const char *pairing_kind_state_ex(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char *settings, const char **state, char *reason, size_t reason_len) {
    char auto_id[96], bt_address[32];
    const char *kind = NULL, *auto_obj, *reg;
    long transport;
    int marker;
    auto_id[0] = 0;
    auto_obj = find_key_range(dev_obj, dev_end, "AutoDetectedDevice");
    if (auto_obj) {
        auto_obj = strchr(auto_obj + strlen("\"AutoDetectedDevice\""), ':');
        if (auto_obj) {
            auto_obj++;
            while (auto_obj < dev_end && isspace((unsigned char)*auto_obj)) auto_obj++;
        }
        if (auto_obj && auto_obj < dev_end && *auto_obj == '{') {
            const char *auto_end = find_matching_json(auto_obj, '{', '}');
            if (auto_end && auto_end <= dev_end) json_string_range(auto_obj, auto_end, "Id", auto_id, sizeof(auto_id));
        }
    }
    transport = transport_bits_range(dev_obj, dev_end);
    *state = "unknown";
    marker = pairing_marker_read(device_id, reason, reason_len) && reason[0];
    if (strncmp(auto_id, "melodious-androidtv-", 20) == 0) kind = "androidtv";
    else if (strncmp(auto_id, "melodious-webos-", 16) == 0) kind = "webos";
    else if (strncmp(auto_id, "melodious-bt-", 13) == 0) kind = "bt-keyboard";
    else if (strncmp(auto_id, "melodious-", 10) == 0) return NULL;
    else {
        /* A registration template is an object; null (a Roku) or anything
         * else isn't one, and such a device may still be Bluetooth. Same
         * rule as the web app's pairingKindOf. */
        int has_register = 0;
        if (transport > 0 && (transport & 64)) {
            reg = find_key_range(dev_obj, dev_end, "RegisterSection");
            if (reg) {
                reg = strchr(reg + strlen("\"RegisterSection\""), ':');
                if (reg) {
                    reg++;
                    while (reg < dev_end && isspace((unsigned char)*reg)) reg++;
                }
            }
            has_register = reg && reg < dev_end && *reg == '{';
        }
        if (has_register) {
            kind = "ip-register";
            *state = engine_cookie_present(cookies, device_id) ? "paired" : "not-paired";
        } else if (transport > 0 && (transport & 32)) {
            kind = "bluetooth";
            /* An address in DeviceList says the device was paired with some
             * hub, maybe the one this replaced: only a missing one is certain.
             * The engine's own record of pairing it (settings, not in a
             * backup) at that address says it's this hub. */
            char engine_addr[32];
            if (!json_string_range(dev_obj, dev_end, "BTAddress", bt_address, sizeof(bt_address)) ||
                strcmp(bt_address, "00:00:00:00:00:00") == 0) *state = "not-paired";
            else if (engine_bt_address(settings, device_id, engine_addr, sizeof(engine_addr)) &&
                strcasecmp(engine_addr, bt_address) == 0) *state = "paired";
        } else {
            return NULL;
        }
    }
    if (marker) *state = "needs-attention";
    else reason[0] = 0;
    return kind;
}

/* A device's own top-level string member (its Name, not AutoDetectedDevice's
 * or an app's): 1 with it in out. */
static int device_top_string(const char *dev_obj, const char *key, char *out, size_t len) {
    const char *v = json_top_member(dev_obj, key);
    size_t n = 0;
    if (len) out[0] = 0;
    if (!v || *v != '"' || !len) return 0;
    for (v++; *v && *v != '"' && n + 1 < len; v++) {
        if (*v == '\\' && v[1]) {
            v++;
            out[n++] = *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v;
        } else {
            out[n++] = *v;
        }
    }
    out[n] = 0;
    return n > 0;
}

void render_pairing_json(int fd) {
    char *raw, *cookies, *settings;
    const char *p;
    FILE *f;
    int first = 1;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    cookies = read_file_alloc(ENGINE_COOKIES, 65536, NULL);
    settings = read_file_alloc(ENGINE_SETTINGS, 65536, NULL);
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(raw);
        free(cookies);
        free(settings);
        return;
    }
    fputs("{\"ok\":true,\"devices\":[", f);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *kind, *state;
        char device_id[24], reason[32], name[128];
        long id;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        p = dev_end + 1;
        if (id <= 0) continue;
        snprintf(device_id, sizeof(device_id), "%ld", id);
        kind = pairing_kind_state_ex(dev_obj, dev_end, device_id, cookies, settings, &state, reason, sizeof(reason));
        if (!kind) continue;
        device_top_string(dev_obj, "Name", name, sizeof(name));
        fprintf(f, "%s{\"deviceId\":\"%s\",\"kind\":\"%s\",\"state\":\"%s\"", first ? "" : ",", device_id, kind, state);
        if (reason[0]) fprintf(f, ",\"reason\":\"%s\"", reason);
        fputs(",\"name\":", f);
        json_write_string(f, name);
        fputs("}", f);
        first = 0;
    }
    fputs("]}\n", f);
    fclose(f);
    free(raw);
    free(cookies);
    free(settings);
}

/* -- Pairing a device the stock engine pairs (docs/API.md "Pairing") --------
 * Two kinds the stock engine keeps the pairing for, so these routes write
 * the engine's own files:
 *
 *   ip-register  A stock IP device whose DeviceList entry has a
 *                RegisterSection (a Sony Bravia). The hub sends that
 *                template itself: without a code the TV shows one; with
 *                "Authorization: Basic base64(':'+code)" it answers 200 and
 *                Set-Cookie auth=…. The cookie and the code go into the
 *                engine's cookies file (the engine renews the cookie with the
 *                code) and the engine reloads. The engine's own
 *                startippair/finishippair never finished (607, the TV 401).
 *   bluetooth    A stock Bluetooth profile (a Shield). The engine pairs it:
 *                bluetoothunpairing clears the old target, bluetoothpairing
 *                advertises "Harmony Keyboard" (401 = waiting for the person
 *                to pick it on the device), and once picked, bluetoothpairing
 *                again answers 200 with the address, which the engine saves.
 *
 * Each call stands alone (there is no long-lived process between start and
 * finish), so finish takes the address again and checks it again. Nothing
 * here returns or logs the cookie, the code or the Authorization header: the
 * code is a long-lived credential (the engine renews with it).
 */
#ifndef HUB_CLIENT_ID_FILE /* the engine registers with the Wi-Fi MAC */
#define HUB_CLIENT_ID_FILE "/sys/class/net/ath0/address"
#endif
#define IP_REGISTER_CLIENT_NAME "Logitech Harmony" /* what the engine sends */
#define IP_REGISTER_TIMEOUT_S 10
#define SSDP_WAIT_MS 2500
#ifndef BT_PAIRING_SESSION /* one Bluetooth pairing at a time; its time limit */
#define BT_PAIRING_SESSION "/var/volatile/codex-pairing-bt"
#endif
#ifndef BT_PAIRING_LIMIT_S
#define BT_PAIRING_LIMIT_S 180
#endif
#ifndef BT_DISCOVERABLE_OFF_CMD /* tests replace it: it changes the adapter */
#define BT_DISCOVERABLE_OFF_CMD \
    "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | " \
    "sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --dest=org.bluez " \
    "\"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; fi; hciconfig hci0 pscan 2>&1"
#endif


struct pair_target {
    char device_id[24];
    char name[128];
    const char *kind;            /* pairing_kind_state's, or NULL */
    char url[512];               /* RegisterSection, still holding its tokens */
    char method[8];
    char header[1024];
    char body[2048];
    int too_long;                /* a field didn't fit: refuse, don't send half */
    char udn[96];                /* AutoDetectedDevice.Id: the TV's UPnP UDN */
    char search[128];            /* the SSDP search target from its USN */
    char bt_address[32];
};

/* The device's pairing details from DeviceList: 1 when found. */
static int pair_target_load(const char *device_id, struct pair_target *t) {
    char *raw;
    const char *p;
    char *end;
    long wanted;
    int found = 0;
    memset(t, 0, sizeof(*t));
    if (!device_id || !device_id[0] || strlen(device_id) >= sizeof(t->device_id)) return 0;
    wanted = strtol(device_id, &end, 10);
    if (wanted <= 0 || *end) return 0;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *state, *sub, *sub_end;
        char reason[32];
        if (!dev_obj || !dev_end) break;
        p = dev_end + 1;
        if (json_long_range(dev_obj, dev_end, "Id-", 0) != wanted) continue;
        found = 1;
        snprintf(t->device_id, sizeof(t->device_id), "%ld", wanted);
        device_top_string(dev_obj, "Name", t->name, sizeof(t->name));
        t->kind = pairing_kind_state(dev_obj, dev_end, t->device_id, NULL, &state, reason, sizeof(reason));
        json_string_range(dev_obj, dev_end, "BTAddress", t->bt_address, sizeof(t->bt_address));
        sub = find_key_range(dev_obj, dev_end, "RegisterSection");
        sub = sub ? strchr(sub + strlen("\"RegisterSection\""), ':') : NULL;
        if (sub) {
            sub++;
            while (sub < dev_end && isspace((unsigned char)*sub)) sub++;
            sub_end = *sub == '{' ? find_matching_json(sub, '{', '}') : NULL;
            if (sub_end && sub_end <= dev_end) {
                json_string_range(sub, sub_end, "Url", t->url, sizeof(t->url));
                json_string_range(sub, sub_end, "Method", t->method, sizeof(t->method));
                json_string_range(sub, sub_end, "Header", t->header, sizeof(t->header));
                json_string_range(sub, sub_end, "Body", t->body, sizeof(t->body));
                t->too_long = strlen(t->url) + 1 >= sizeof(t->url) || strlen(t->method) + 1 >= sizeof(t->method) ||
                    strlen(t->header) + 1 >= sizeof(t->header) || strlen(t->body) + 1 >= sizeof(t->body);
            }
        }
        sub = find_key_range(dev_obj, dev_end, "AutoDetectedDevice");
        sub = sub ? strchr(sub + strlen("\"AutoDetectedDevice\""), ':') : NULL;
        if (sub) {
            sub++;
            while (sub < dev_end && isspace((unsigned char)*sub)) sub++;
            sub_end = *sub == '{' ? find_matching_json(sub, '{', '}') : NULL;
            if (sub_end && sub_end <= dev_end) {
                char usn[256], *st;
                json_string_range(sub, sub_end, "Id", t->udn, sizeof(t->udn));
                /* USN is "uuid:<udn>::<search target>". */
                if (json_string_range(sub, sub_end, "USN", usn, sizeof(usn)) && (st = strstr(usn, "::")) != NULL &&
                    st[2] && strlen(st + 2) < sizeof(t->search) && !strpbrk(st + 2, "\r\n")) {
                    snprintf(t->search, sizeof(t->search), "%s", st + 2);
                }
            }
        }
        break;
    }
    free(raw);
    return found;
}

/* The device's pairing kind (pairing_kind_state's), or NULL. */
const char *device_pairing_kind(const char *device_id) {
    struct pair_target t;
    return pair_target_load(device_id, &t) ? t.kind : NULL;
}

/* A dotted-quad address on a private network (RFC 1918): a TV on the LAN.
 * Pairing sends a request there, so nothing else is accepted. */
static int pairing_host_allowed(const char *host) {
    struct in_addr a;
    unsigned long v;
    int dots = 0;
    const char *c;
    if (!host || !host[0] || strlen(host) > 15) return 0;
    for (c = host; *c; c++) {
        if (*c == '.') dots++;
        else if (!isdigit((unsigned char)*c)) return 0;
    }
    if (dots != 3 || inet_pton(AF_INET, host, &a) != 1) return 0;
    v = ntohl(a.s_addr);
#ifdef PAIRING_ALLOW_LOOPBACK /* tools/pairing-engine-test's fake TV */
    if ((v >> 24) == 127) return 1;
#endif
    return (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8;
}

/* One MAC file as a validated, lower-cased MAC; 0 when absent/malformed. */
static int read_mac_file(const char *path, char *out, size_t len) {
    char mac[32];
    size_t i;
    mac[0] = 0;
    if (read_text(path, mac, sizeof(mac)) <= 0) return 0;
    chomp(mac);
    if (strlen(mac) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i % 3 == 2 ? mac[i] != ':' : !isxdigit((unsigned char)mac[i])) return 0;
        mac[i] = (char)tolower((unsigned char)mac[i]);
    }
    snprintf(out, len, "%s", mac);
    return 1;
}

/* The hub's client id for registrations: the BUILT-IN radio's Wi-Fi MAC, as
 * the engine sends it (the TV binds the cookie to it, and the engine renews
 * with it). With a USB dongle promoted the built-in is ath9 and ath0 is the
 * dongle, whose MAC must never become the hub's identity; the saved MAC
 * (usb_port_service.sh, at promotion) covers the rename window, and ath0 is
 * the built-in whenever no dongle is primary. */
static int hub_client_id(char *out, size_t len) {
    if (read_mac_file(BUILTIN_ATH9_ADDRESS_FILE, out, len)) return 1;
    if (read_mac_file(BUILTIN_WIFI_MAC_FILE, out, len)) return 1;
    return read_mac_file(HUB_CLIENT_ID_FILE, out, len);
}

struct register_values {
    const char *ip, *client_id, *client_name, *authorization;
};

/* The template with its tokens filled, like the engine's ipmanager: plain
 * substitution; a token this doesn't know stays as it is. -1 when the result
 * doesn't fit. */
static int register_fill(const char *tpl, const struct register_values *v, char *out, size_t len) {
    static const char *names[] = {"{IP}", "{clientId}", "{clientName}", "{Authorization}"};
    const char *vals[4];
    size_t o = 0, i;
    vals[0] = v->ip; vals[1] = v->client_id; vals[2] = v->client_name; vals[3] = v->authorization;
    if (!len) return -1;
    while (*tpl) {
        const char *put = NULL;
        size_t skip = 1, plen;
        for (i = 0; i < 4; i++) {
            size_t nl = strlen(names[i]);
            if (strncmp(tpl, names[i], nl) == 0) {
                put = vals[i] ? vals[i] : "";
                skip = nl;
                break;
            }
        }
        if (!put) {
            if (o + 1 >= len) return -1;
            out[o++] = *tpl;
        } else {
            plen = strlen(put);
            if (o + plen >= len) return -1;
            memcpy(out + o, put, plen);
            o += plen;
        }
        tpl += skip;
    }
    out[o] = 0;
    return 0;
}

/* The URL template must send to the chosen address and nowhere else:
 * "http://{IP}" then an optional ":port", then the path. */
static int register_url_parts(const char *url_tpl, int *port, char *path, size_t path_len) {
    const char *p;
    long n = 80;
    char *end;
    if (strncmp(url_tpl, "http://{IP}", 11) != 0) return 0;
    p = url_tpl + 11;
    if (*p == ':') {
        n = strtol(p + 1, &end, 10);
        if (end == p + 1 || n < 1 || n > 65535) return 0;
        p = end;
    }
    if (*p != '/' || strlen(p) >= path_len) return 0;
    for (end = (char *)p; *end; end++) if ((unsigned char)*end <= ' ' || *end == 0x7f) return 0;
    *port = (int)n;
    snprintf(path, path_len, "%s", p);
    return 1;
}

/* The template's Header member is a JSON object of strings, such as
 * {"Authorization":"{Authorization}"}. Each filled header goes into out as
 * "Name: value\r\n"; one that fills to nothing is left out (no code yet).
 * 0 when the template isn't one this can send. */
static int register_headers(const char *tpl, const struct register_values *v, char *out, size_t len) {
    const char *p = tpl;
    size_t o = 0;
    out[0] = 0;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) return 1; /* no headers */
    if (*p++ != '{') return 0;
    for (;;) {
        char key[48], raw[256], val[256];
        size_t k = 0, r = 0, i;
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p == '}') return 1;
        if (*p++ != '"') return 0;
        while (*p && *p != '"' && k + 1 < sizeof(key)) key[k++] = *p++;
        key[k] = 0;
        if (*p++ != '"') return 0;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p++ != ':') return 0;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p++ != '"') return 0;
        while (*p && *p != '"' && r + 1 < sizeof(raw)) {
            if (*p == '\\') return 0;
            raw[r++] = *p++;
        }
        raw[r] = 0;
        if (*p++ != '"') return 0;
        if (!k) return 0;
        for (i = 0; i < k; i++) if (!isalnum((unsigned char)key[i]) && key[i] != '-') return 0;
        if (strcasecmp(key, "Host") == 0 || strcasecmp(key, "Content-Length") == 0 ||
            strcasecmp(key, "Connection") == 0 || strcasecmp(key, "Transfer-Encoding") == 0) continue;
        if (register_fill(raw, v, val, sizeof(val)) != 0 || strpbrk(val, "\r\n")) return 0;
        if (!val[0]) continue;
        if (o + k + strlen(val) + 5 >= len) return 0;
        o += (size_t)snprintf(out + o, len - o, "%s: %s\r\n", key, val);
    }
}

/* One HTTP request to the TV. The status code, or -1 when nothing answers at
 * that address (connection refused or timed out), -2 when the answer isn't
 * HTTP. The auth cookie from Set-Cookie ("auth=…") goes into cookie. */
static int register_http(const char *host, int port, const char *method, const char *path, const char *headers,
        const char *body, char *cookie, size_t cookie_len) {
    struct sockaddr_in addr;
    struct timeval tv = {IP_REGISTER_TIMEOUT_S, 0};
    char req[5120], resp[8192], hostport[32], *line;
    long long deadline;
    size_t got = 0, blen = body ? strlen(body) : 0;
    int fd, flags, n, status;
    fd_set wf;
    if (cookie_len) cookie[0] = 0;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) return -1;
    if (port == 80) snprintf(hostport, sizeof(hostport), "%s", host);
    else snprintf(hostport, sizeof(hostport), "%s:%d", host, port);
    n = snprintf(req, sizeof(req),
        "%s %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json; charset=UTF-8\r\n%s"
        "Content-Length: %lu\r\nConnection: close\r\n\r\n",
        method, path, hostport, headers, (unsigned long)blen);
    if (n < 0 || (size_t)n + blen >= sizeof(req)) return -2;
    memcpy(req + n, body ? body : "", blen);
    n += (int)blen;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    /* Connect without blocking past the timeout: a TV that's off drops
     * packets instead of refusing. */
    flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = 0;
        socklen_t elen = sizeof(err);
        struct timeval ctv = {5, 0};
        if (errno != EINPROGRESS) { close(fd); return -1; }
        FD_ZERO(&wf);
        FD_SET(fd, &wf);
        if (select(fd + 1, NULL, &wf, NULL, &ctv) <= 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) { close(fd); return -1; }
    }
    fcntl(fd, F_SETFL, flags);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (hold_send_all(fd, (const unsigned char *)req, (size_t)n) != 0) { close(fd); return -1; }
    /* One deadline for the whole answer: SO_RCVTIMEO restarts on every
     * read, and a device that sends a byte at a time would hold the child. */
    deadline = now_unix_ms() + IP_REGISTER_TIMEOUT_S * 1000LL;
    while (got < sizeof(resp) - 1 && now_unix_ms() < deadline) {
        ssize_t r = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        resp[got] = 0;
        if (strstr(resp, "\r\n\r\n")) break; /* the status and headers are all this needs */
    }
    close(fd);
    resp[got] = 0;
    if (strncmp(resp, "HTTP/1.", 7) != 0 || got < 12) return -2;
    status = atoi(resp + 9);
    if (status < 100 || status > 599) return -2;
    for (line = strstr(resp, "\r\n"); line && line[2] && !(line[2] == '\r' && line[3] == '\n'); line = strstr(line + 2, "\r\n")) {
        const char *a = line + 2, *e;
        if (strncasecmp(a, "Set-Cookie:", 11) != 0) continue;
        /* The cookie named auth, first in the header; its value only
         * cookie characters (RFC 6265), so it goes into the engine's JSON
         * file as it is. Anything else is refused. */
        for (a += 11; *a == ' ' || *a == '\t'; a++) {}
        if (strncmp(a, "auth=", 5) != 0) continue;
        for (e = a + 5; *e > 0x20 && *e < 0x7f && *e != '"' && *e != ',' && *e != ';' && *e != '\\'; e++) {}
        if (e > a + 5 && (*e == ';' || *e == '\r' || *e == ' ' || *e == '\t') && (size_t)(e - a) < cookie_len) {
            memcpy(cookie, a, (size_t)(e - a));
            cookie[e - a] = 0;
        }
    }
    return status;
}

/* Stores the TV's cookie and code for device_id in the engine's cookies file,
 * keeping every other device's entry; the engine rewrites the file itself (a
 * renewal, or clearing a refused one), so it is read again right before
 * writing. 0 on success; -1 when the file holds something this won't
 * rewrite. */
static int engine_cookie_store(const char *device_id, const char *cookie, const char *pin) {
    char *raw, *esc_cookie, *esc_pin, *entry;
    const char *obj, *obj_end, *p;
    size_t len = 0, entry_len;
    char needle[48];
    int rc = -1;
    esc_cookie = json_escape_alloc(cookie);
    esc_pin = json_escape_alloc(pin);
    entry_len = strlen(device_id) + (esc_cookie ? strlen(esc_cookie) : 0) + (esc_pin ? strlen(esc_pin) : 0) + 64;
    entry = (char *)malloc(entry_len);
    if (!esc_cookie || !esc_pin || !entry) goto out;
    /* json_escape_alloc returns the string with its quotes. */
    snprintf(entry, entry_len, "\"%s\":{\"{cookie}\":%s,\"{renewpin}\":%s}", device_id, esc_cookie, esc_pin);
    errno = 0;
    raw = read_file_alloc(ENGINE_COOKIES, 65536, &len);
    if (!raw && access(ENGINE_COOKIES, F_OK) == 0) goto out; /* there, but unreadable or too big: keep it */
    if (!raw && errno != ENOENT) goto out;
    for (p = raw; p && *p && isspace((unsigned char)*p); p++) {}
    if (!raw || !*p) {
        char *fresh = (char *)malloc(entry_len + 16);
        free(raw);
        if (!fresh) goto out;
        snprintf(fresh, entry_len + 16, "{\"cookie\":{%s}}", entry);
        rc = write_credentials_atomic(ENGINE_COOKIES, fresh, strlen(fresh));
        free(fresh);
        goto out;
    }
    if (*p != '{' || !find_matching_json(p, '{', '}')) { free(raw); goto out; }
    obj = json_top_member(raw, "cookie");
    if (obj && *obj == '[') {
        /* The engine encodes an emptied table as [] (after clearing a refused
         * registration): that's an empty object. A non-empty array isn't. */
        const char *q = obj + 1, *close;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q != ']') { free(raw); goto out; }
        close = q;
        if (replace_span(&raw, &len, (size_t)(obj - raw), (size_t)(close + 1 - raw), "{}") != 0) { free(raw); goto out; }
        obj = json_top_member(raw, "cookie");
    }
    if (!obj) {
        /* Other members but no cookies yet: add the member first. */
        char *member = (char *)malloc(entry_len + 32);
        const char *q = p + 1;
        while (*q && isspace((unsigned char)*q)) q++;
        if (!member) { free(raw); goto out; }
        snprintf(member, entry_len + 32, "\"cookie\":{%s}%s", entry, *q == '}' ? "" : ",");
        rc = replace_span(&raw, &len, (size_t)(p + 1 - raw), (size_t)(p + 1 - raw), member);
        free(member);
    } else {
        if (*obj != '{' || !(obj_end = find_matching_json(obj, '{', '}'))) { free(raw); goto out; }
        int replaced = 0;
        snprintf(needle, sizeof(needle), "\"%s\"", device_id);
        for (p = obj + 1; (p = strstr(p, needle)) != NULL && p < obj_end; p += strlen(needle)) {
            const char *v = p + strlen(needle), *v_end;
            while (isspace((unsigned char)*v)) v++;
            if (*v != ':') continue;
            v++;
            while (isspace((unsigned char)*v)) v++;
            v_end = *v == '{' ? find_matching_json(v, '{', '}') : NULL;
            if (!v_end || v_end > obj_end) { free(raw); goto out; }
            /* Replace the whole member: its key and value. raw moves. */
            rc = replace_span(&raw, &len, (size_t)(p - raw), (size_t)(v_end + 1 - raw), entry);
            replaced = 1;
            break;
        }
        if (!replaced) {
            const char *q = obj + 1;
            char *member = (char *)malloc(entry_len + 4);
            while (*q && isspace((unsigned char)*q)) q++;
            if (!member) { free(raw); goto out; }
            snprintf(member, entry_len + 4, "%s%s", entry, *q == '}' ? "" : ",");
            rc = replace_span(&raw, &len, (size_t)(obj + 1 - raw), (size_t)(obj + 1 - raw), member);
            free(member);
        }
    }
    if (rc == 0) rc = write_credentials_atomic(ENGINE_COOKIES, raw, len);
    free(raw);
out:
    free(esc_cookie);
    free(esc_pin);
    free(entry);
    return rc;
}

/* The code the engine holds for device_id ({renewpin}), for a TV that
 * registered the hub again without showing one: 1 with it in pin. */
static int engine_cookie_pin(const char *device_id, char *pin, size_t len) {
    char *raw = read_file_alloc(ENGINE_COOKIES, 65536, NULL), needle[48];
    const char *obj, *obj_end, *p;
    int found = 0;
    pin[0] = 0;
    obj = raw ? json_top_member(raw, "cookie") : NULL;
    obj_end = obj && *obj == '{' ? find_matching_json(obj, '{', '}') : NULL;
    snprintf(needle, sizeof(needle), "\"%s\"", device_id);
    for (p = obj_end ? obj + 1 : NULL; p && (p = strstr(p, needle)) != NULL && p < obj_end; p += strlen(needle)) {
        const char *v = p + strlen(needle), *v_end;
        while (isspace((unsigned char)*v)) v++;
        if (*v != ':') continue;
        for (v++; isspace((unsigned char)*v); v++) {}
        v_end = *v == '{' ? find_matching_json(v, '{', '}') : NULL;
        found = v_end && json_string_range(v, v_end, "{renewpin}", pin, len);
        break;
    }
    free(raw);
    return found;
}

/* A Bluetooth address as aa:bb:cc:dd:ee:ff (either case), not all zeros. */
static int bt_address_ok(const char *a) {
    size_t i;
    if (!a || strlen(a) != 17 || strcmp(a, "00:00:00:00:00:00") == 0) return 0;
    for (i = 0; i < 17; i++) if (i % 3 == 2 ? a[i] != ':' : !isxdigit((unsigned char)a[i])) return 0;
    return 1;
}

/* DeviceList's BTAddress for the device, which the Bluetooth pre-connect
 * (find_ir_bluetooth_target) uses: set to the address the engine paired. */
static int device_bt_address_set(const char *device_id, const char *address) {
    char *raw, quoted[24];
    const char *p;
    size_t len;
    long wanted = strtol(device_id, NULL, 10);
    int rc = -1;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *k, *v, *v_end;
        if (!dev_obj || !dev_end) break;
        p = dev_end + 1;
        if (json_long_range(dev_obj, dev_end, "Id-", 0) != wanted) continue;
        k = find_key_range(dev_obj, dev_end, "BTAddress");
        v = k ? strchr(k + strlen("\"BTAddress\""), ':') : NULL;
        if (!v || v >= dev_end) break;
        for (v++; v < dev_end && isspace((unsigned char)*v); v++) {}
        if (strncmp(v, "null", 4) == 0) v_end = v + 4;
        else if (*v == '"' && (v_end = strchr(v + 1, '"')) != NULL && v_end < dev_end) v_end++;
        else break;
        snprintf(quoted, sizeof(quoted), "\"%s\"", address);
        backup_resources();
        if (replace_span(&raw, &len, (size_t)(v - raw), (size_t)(v_end - raw), quoted) == 0 &&
            (rc = write_file_atomic(DEVICE_LIST, raw, len)) == 0) request_resource_reload();
        break;
    }
    free(raw);
    return rc;
}

/* An engine Bluetooth pairing call for the device: its reply code (-1 when
 * the engine didn't answer), the reply in reply. */
static int engine_bt_call(const char *cmd, const char *device_id, char *reply, size_t len) {
    char params[64];
    snprintf(params, sizeof(params), "{\"deviceId\":\"%s\"}", device_id);
    if (harmony_hbus_call(cmd, params, reply, len) != 0 && !strstr(reply, "\"code\"")) return -1;
    return engine_reply_code_or(reply, -1);
}

/* Ends what start began: the hub stops being discoverable, and the time
 * limit below has nothing left to do. */
static void bt_discoverable_off(void) {
    char out[1024];
    unlink(BT_PAIRING_SESSION);
    run_cmd_timed(BT_DISCOVERABLE_OFF_CMD, out, sizeof(out), BT_CMD_TIMEOUT_MS);
}


/* A tab that closes or loses the network during "select" never cancels, so
 * start also leaves a timer: after BT_PAIRING_LIMIT_S it turns
 * discoverability off, unless finish, cancel or a newer start came first
 * (each replaces or removes the session file, which holds a token). */
static void bt_pairing_time_limit(void) {
    char token[48], cmd[1024];
    FILE *f;
    snprintf(token, sizeof(token), "%ld-%ld", (long)getpid(), (long)time(NULL));
    f = fopen(BT_PAIRING_SESSION, "w");
    if (!f) return;
    fputs(token, f);
    fclose(f);
    snprintf(cmd, sizeof(cmd),
        "sleep %d; if [ \"$(cat " BT_PAIRING_SESSION " 2>/dev/null)\" = '%s' ]; then rm -f " BT_PAIRING_SESSION "; "
        BT_DISCOVERABLE_OFF_CMD "; fi",
        BT_PAIRING_LIMIT_S, token);
    /* Detached, not "cmd &": a background shell would keep this request's
     * socket open, so the reply wouldn't end until the timer did. */
    (void)spawn_detached(cmd);
}

static void send_pairing_reply(int fd, const char *status, const char *step, const char *error, const char *extra) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":%s", error ? "false" : "true");
    if (step) fprintf(f, ",\"step\":\"%s\"", step);
    if (error) {
        fputs(",\"error\":", f);
        json_write_string(f, error);
    }
    if (extra) fputs(extra, f);
    fputs("}\n", f);
    fclose(f);
}

/* The device a pairing request names, as a pair target of a kind these
 * routes pair; 0 after answering the request when it isn't one. */
static int pairing_request_target(int fd, const struct request *req, struct pair_target *t) {
    char device_id[24];
    if (json_top_string(req->body ? req->body : "", "deviceId", device_id, sizeof(device_id)) != 1 || !device_id[0]) {
        send_pairing_reply(fd, "400 Bad Request", NULL, "Say which device: deviceId.", NULL);
        return 0;
    }
    if (!pair_target_load(device_id, t)) {
        send_pairing_reply(fd, "404 Not Found", NULL, "There's no such device on this hub.", NULL);
        return 0;
    }
    if (!t->kind || (strcmp(t->kind, "ip-register") != 0 && strcmp(t->kind, "bluetooth") != 0)) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device doesn't pair here. Network TVs and LG TVs pair from their own pages.", NULL);
        return 0;
    }
    return 1;
}

/* The ip-register request: code "" for the first one (the TV shows a code). */
static int ip_register_send(int fd, const struct pair_target *t, const char *host, const char *code, char *cookie, size_t cookie_len) {
    char client_id[24], auth[64], basic[32], path[512], filled[640], headers[1536], body[2560];
    struct register_values v;
    int port, status;
    if (t->too_long || !register_url_parts(t->url, &port, path, sizeof(path)) ||
        !(t->method[0] == 0 || strcmp(t->method, "POST") == 0 || strcmp(t->method, "GET") == 0)) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device's pairing details aren't a kind the hub can send.", NULL);
        return -3;
    }
    if (!hub_client_id(client_id, sizeof(client_id))) {
        send_pairing_reply(fd, "500 Internal Server Error", NULL, "The hub couldn't read its own network address.", NULL);
        return -3;
    }
    auth[0] = 0;
    if (code && code[0]) {
        char userpass[16];
        snprintf(userpass, sizeof(userpass), ":%s", code);
        base64_encode_text(userpass, basic, sizeof(basic));
        snprintf(auth, sizeof(auth), "Basic %s", basic);
    }
    v.ip = host;
    v.client_id = client_id;
    v.client_name = IP_REGISTER_CLIENT_NAME;
    v.authorization = auth;
    /* The path keeps the template's tokens until here. */
    if (register_fill(path, &v, filled, sizeof(filled)) != 0 || strpbrk(filled, " \r\n") ||
        register_fill(t->body, &v, body, sizeof(body)) != 0 ||
        !register_headers(t->header, &v, headers, sizeof(headers))) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device's pairing details aren't a kind the hub can send.", NULL);
        return -3;
    }
    status = register_http(host, port, t->method[0] ? t->method : "POST", filled, headers, body, cookie, cookie_len);
    memset(auth, 0, sizeof(auth));
    memset(basic, 0, sizeof(basic));
    return status;
}

static void ip_register_unreachable(int fd, const char *host, int status) {
    char msg[256];
    if (status == -1) {
        snprintf(msg, sizeof(msg), "Nothing answered at %s. Check that the TV is on and the address is right.", host);
    } else if (status == 403) {
        snprintf(msg, sizeof(msg), "The TV refused. Turn on its IP control: on a Sony, Settings, Network, Home network, "
            "IP control, then set Authentication to Normal (or Normal and Pre-Shared Key).");
    } else if (status == 404) {
        snprintf(msg, sizeof(msg), "The device at %s doesn't take pairing requests. Check the address is the TV's.", host);
    } else if (status < 100) {
        snprintf(msg, sizeof(msg), "The device at %s didn't answer like a TV. Check the address is the TV's.", host);
    } else if (status == 200) {
        snprintf(msg, sizeof(msg), "The TV accepted the hub but sent no registration back. Try again.");
    } else {
        snprintf(msg, sizeof(msg), "The TV answered %d. Check the address is the TV's, and try again.", status);
    }
    send_pairing_reply(fd, "502 Bad Gateway", NULL, msg, NULL);
}

/* The TV registered the hub: keep the cookie and code where the engine
 * reads them, and reload the engine so it does. */
static void ip_register_done(int fd, const struct pair_target *t, const char *cookie, const char *code) {
    if (engine_cookie_store(t->device_id, cookie, code) != 0) {
        send_pairing_reply(fd, "500 Internal Server Error", NULL,
            "The TV accepted the hub, but the hub couldn't save it. Try again.", NULL);
        return;
    }
    request_resource_reload_names("all\n");
    pairing_marker_remove(t->device_id);
    send_pairing_reply(fd, "200 OK", "done", NULL, ",\"reloading\":true");
}

/* The engine paired the device (bluetoothpairing answered 200 with its
 * address): DeviceList gets the address for the pre-connect, and the hub
 * stops being discoverable.
 *
 * #308: pairing again from Settings goes through bluetoothunpairing first.
 * That removes the engine's btAddresses entry but leaves properties.btAddress,
 * so bluetoothpairing connects to the same address, compares equal, and writes
 * nothing (device.lua:492-500). The entry the screen remotes need would stay
 * gone until the next reboot. Put it back now, after every successful pair. */

/* bluetoothd can write linkkeys just after bluetoothpairing answers, and
 * repair_engine_bt_pairing_records() only records a device BlueZ has a key
 * for. Retry for a short, bounded time when the key is not there yet. The
 * child is detached: the pairing reply must not wait on the radio. */
static void bt_pairing_record_retry(const char *address) {
    static const unsigned char delays_s[] = {1, 2, 4};
    char peer[32];
    pid_t pid;
    size_t i;

    if (!bt_address_ok(address)) return;
    snprintf(peer, sizeof(peer), "%s", address);
    pid = fork();
    if (pid != 0) return;
    /* No request descriptors: the reply must end without this child. */
    setsid();
    for (i = 0; i < 256; i++) close((int)i);
    for (i = 0; i < sizeof(delays_s); i++) {
        sleep(delays_s[i]);
        if (bt_link_key_present(peer)) {
            repair_engine_bt_pairing_records();
            break;
        }
    }
    _exit(0);
}

/* Rebuild the record right after a successful engine pair. The reply carries
 * the address the engine connected to; the DeviceList address is the fallback
 * for a reply that leaves it out. */
static void bt_pairing_record_after_pair(const struct pair_target *t, const char *reply) {
    char address[32];
    const char *paired = t->bt_address;

    if (json_string_range(reply, NULL, "bdaddr", address, sizeof(address)) && bt_address_ok(address)) {
        paired = address;
    }
    repair_engine_bt_pairing_records();
    /* The engine wrote it, or it is already there, when BlueZ has the key.
     * Otherwise bluetoothd may not have saved linkkeys yet: retry. */
    if (bt_address_ok(paired) && !bt_link_key_present(paired)) bt_pairing_record_retry(paired);
}

static void bt_paired(int fd, const struct pair_target *t, const char *reply) {
    char address[32];
    if (json_string_range(reply, NULL, "bdaddr", address, sizeof(address)) && bt_address_ok(address) &&
        strcasecmp(address, t->bt_address) != 0) {
        device_bt_address_set(t->device_id, address);
    }
    bt_pairing_record_after_pair(t, reply);
    bt_discoverable_off();
    pairing_marker_remove(t->device_id);
    send_pairing_reply(fd, "200 OK", "done", NULL, NULL);
}

/* POST /api/pairing/start {deviceId, host?}: the device shows a code
 * (ip-register, "code") or offers "Harmony Keyboard" (bluetooth, "select"). */
void render_pairing_start(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "ip-register") == 0) {
        char host[32], cookie[512];
        int status;
        if (json_top_string(req->body, "host", host, sizeof(host)) != 1 || !pairing_host_allowed(host)) {
            send_pairing_reply(fd, "400 Bad Request", NULL,
                "Give the TV's address on your network, four numbers such as 192.168.1.40.", NULL);
            return;
        }
        status = ip_register_send(fd, &t, host, "", cookie, sizeof(cookie));
        if (status == -3) return;
        if (status == 401) {
            send_pairing_reply(fd, "200 OK", "code", NULL, NULL);
        } else if (status == 200 && cookie[0]) {
            /* The TV registered the hub without a code: it knows this hub
             * already. The engine renews with the code it was paired with,
             * so keep that one; without one, the TV has to forget the hub. */
            char pin[16];
            if (engine_cookie_pin(t.device_id, pin, sizeof(pin))) {
                ip_register_done(fd, &t, cookie, pin);
            } else {
                send_pairing_reply(fd, "409 Conflict", NULL,
                    "The TV knows this hub already, so it shows no code, and the hub needs one to keep the TV "
                    "registered. On the TV, remove “Logitech Harmony” from its remote devices (on a Sony: "
                    "Settings, Network, Home network, Remote device settings, Deregister remote device), then "
                    "start again.", ",\"alreadyRegistered\":true");
            }
            memset(pin, 0, sizeof(pin));
        } else {
            ip_register_unreachable(fd, host, status);
        }
        memset(cookie, 0, sizeof(cookie));
        return;
    }
    /* bluetooth: clear the old target, then advertise. */
    stop_bt_pair_agent(); /* one pairing at a time on the radio */
    engine_bt_call("harmony.engine?bluetoothunpairing", t.device_id, reply, sizeof(reply));
    switch (engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply))) {
    case 401:
        bt_pairing_time_limit();
        send_pairing_reply(fd, "200 OK", "select", NULL, NULL);
        return;
    case 200: /* it connected at once */
        bt_paired(fd, &t, reply);
        return;
    default: {
        char extra[48];
        snprintf(extra, sizeof(extra), ",\"engineCode\":%d", engine_reply_code_or(reply, 0));
        bt_discoverable_off();
        send_pairing_reply(fd, "502 Bad Gateway", NULL, "The hub couldn't start Bluetooth pairing. Try again.", extra);
        return;
    }
    }
}

/* POST /api/pairing/finish {deviceId, host?, code?}: ip-register sends the
 * code; bluetooth asks the engine whether the device picked the hub. */
void render_pairing_finish(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "ip-register") == 0) {
        char host[32], code[12], cookie[512];
        size_t i, n;
        int status;
        if (json_top_string(req->body, "host", host, sizeof(host)) != 1 || !pairing_host_allowed(host)) {
            send_pairing_reply(fd, "400 Bad Request", NULL,
                "Give the TV's address on your network, four numbers such as 192.168.1.40.", NULL);
            return;
        }
        n = json_top_string(req->body, "code", code, sizeof(code)) == 1 ? strlen(code) : 0;
        for (i = 0; i < n; i++) if (!isdigit((unsigned char)code[i])) n = 0;
        if (n < 4 || n > 8) {
            send_pairing_reply(fd, "400 Bad Request", NULL, "Type the code from the TV: 4 digits.", NULL);
            return;
        }
        status = ip_register_send(fd, &t, host, code, cookie, sizeof(cookie));
        if (status == -3) {
            memset(code, 0, sizeof(code));
            return;
        }
        if (status == 200 && cookie[0]) {
            ip_register_done(fd, &t, cookie, code);
        } else if (status == 200) {
            send_pairing_reply(fd, "502 Bad Gateway", NULL,
                "The TV accepted the code but sent no registration back. Try again.", NULL);
        } else if (status == 401) {
            /* A Sony shows a new code after a wrong one. */
            send_pairing_reply(fd, "409 Conflict", NULL,
                "The TV didn't accept that code. Ask for a new one and type it.", ",\"wrongCode\":true");
        } else {
            ip_register_unreachable(fd, host, status);
        }
        memset(code, 0, sizeof(code));
        memset(cookie, 0, sizeof(cookie));
        return;
    }
    switch (engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply))) {
    case 200:
        bt_paired(fd, &t, reply);
        return;
    case 401:
        send_pairing_reply(fd, "200 OK", "select", NULL, ",\"waiting\":true");
        return;
    default: {
        char extra[48];
        snprintf(extra, sizeof(extra), ",\"engineCode\":%d", engine_reply_code_or(reply, 0));
        bt_discoverable_off();
        send_pairing_reply(fd, "502 Bad Gateway", NULL, "The hub couldn't check the pairing. Try again.", extra);
        return;
    }
    }
}

/* POST /api/pairing/cancel {deviceId}: stop offering the hub over
 * Bluetooth. Start's bluetoothunpairing made the engine forget the device,
 * but the device keeps its bond: once the link is up, bluetoothpairing
 * answers 200 and the engine saves the address again. The link may still be
 * up. If it is not, the hub connects to the address in DeviceList and asks
 * again only for a Melodious keyboard pairing, by the same rule as before a
 * send (bt_press_preconnect in routes_ir.c). A stock device is left alone:
 * the hub used to connect it as its own saved profile, the wrong type for a
 * Fire TV. The engine then has that device's address again at its next
 * DeviceList load. Nothing to undo for ip-register. */
void render_pairing_cancel(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048], detail[256];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "bluetooth") == 0) {
        int code = engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply));
        if (code != 200 && bt_address_ok(t.bt_address) &&
            ensure_ir_bluetooth_connection(t.device_id, detail, sizeof(detail)) >= 0) {
            code = engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply));
        }
        if (code == 200) {
            bt_paired(fd, &t, reply);
            return;
        }
        bt_discoverable_off();
    }
    send_pairing_reply(fd, "200 OK", NULL, NULL, NULL);
}

/* One SSDP answer: -1 when it isn't about the search target (some devices
 * answer every search), else 1 when its USN line carries the UDN, 0 when
 * not. buf is changed (the USN line is cut at its end). */
static int ssdp_answer_match(char *buf, const char *search, const char *udn) {
    char *usn, *eol;
    if (!ci_find(buf, search)) return -1;
    usn = (char *)ci_find(buf, "\nUSN:");
    if (!usn) return 0;
    eol = strpbrk(usn + 1, "\r\n");
    if (eol) *eol = 0;
    return ci_find(usn, udn) != NULL;
}

/* GET /api/pairing/find?deviceId=: where the device is on the network, by
 * an SSDP search for its search target, matched by its UDN. found lists
 * each private address that answered; match is true for the device's own.
 * searched is false when DeviceList says nothing to search for. */
void render_pairing_find(int fd, const struct request *req) {
    struct pair_target t;
    char device_id[24], hosts[16][16];
    int matches[16], nhosts = 0, i, s = -1;
    FILE *f;
    const char *q = strchr(req->path, '?');
    device_id[0] = 0;
    if (q && strncmp(q + 1, "deviceId=", 9) == 0) {
        size_t n = strspn(q + 10, "0123456789");
        if (n > 0 && n < sizeof(device_id)) {
            memcpy(device_id, q + 10, n);
            device_id[n] = 0;
        }
    }
    if (!device_id[0] || !pair_target_load(device_id, &t)) {
        send_pairing_reply(fd, "404 Not Found", NULL, "There's no such device on this hub.", NULL);
        return;
    }
    if (t.search[0] && t.udn[0] && (s = socket(AF_INET, SOCK_DGRAM, 0)) >= 0) {
        char msg[512];
        struct sockaddr_in to;
        struct ifaddrs *ifs = NULL, *a;
        long long until;
        unsigned char ttl = 2;
        int n = snprintf(msg, sizeof(msg),
            "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n", t.search);
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(1900);
        inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        /* Ask on every LAN interface: the hub has no default route. */
        if (getifaddrs(&ifs) == 0) {
            for (a = ifs; a; a = a->ifa_next) {
                struct in_addr via;
                if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK) ||
                    !(a->ifa_flags & IFF_UP)) continue;
                via = ((struct sockaddr_in *)a->ifa_addr)->sin_addr;
                setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof(via));
                sendto(s, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
            }
            freeifaddrs(ifs);
        }
        sendto(s, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
        until = now_unix_ms() + SSDP_WAIT_MS;
        while (nhosts < 16) {
            char buf[1536], host[16];
            int match;
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            long long left = until - now_unix_ms();
            struct timeval tv;
            fd_set rf;
            ssize_t got;
            int dup = 0;
            if (left <= 0) break;
            tv.tv_sec = (time_t)(left / 1000);
            tv.tv_usec = (suseconds_t)((left % 1000) * 1000);
            FD_ZERO(&rf);
            FD_SET(s, &rf);
            if (select(s + 1, &rf, NULL, NULL, &tv) <= 0) break;
            got = recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &flen);
            if (got <= 0) continue;
            buf[got] = 0;
            if (!inet_ntop(AF_INET, &from.sin_addr, host, sizeof(host)) || !pairing_host_allowed(host)) continue;
            if ((match = ssdp_answer_match(buf, t.search, t.udn)) < 0) continue;
            for (i = 0; i < nhosts; i++) if (strcmp(hosts[i], host) == 0) dup = 1;
            if (dup) {
                for (i = 0; i < nhosts; i++)
                    if (strcmp(hosts[i], host) == 0 && match) matches[i] = 1;
                continue;
            }
            snprintf(hosts[nhosts], sizeof(hosts[nhosts]), "%s", host);
            matches[nhosts] = match;
            nhosts++;
        }
        close(s);
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"searched\":%s,\"found\":[", t.search[0] && t.udn[0] ? "true" : "false");
    for (i = 0; i < nhosts; i++)
        fprintf(f, "%s{\"host\":\"%s\",\"match\":%s}", i ? "," : "", hosts[i], matches[i] ? "true" : "false");
    fputs("]}\n", f);
    fclose(f);
}

