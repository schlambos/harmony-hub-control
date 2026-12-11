/* W7 USB BLE dongle routes: proxy /api/ble/* to codex_ble on
 * 127.0.0.1:8098 (hci1 via HCI_CHANNEL_USER; hci0/hal untouched).
 * Auth and Origin checks match the other management routes: main.c only
 * calls these after webui_auth_ok, and POSTs additionally require
 * request_same_origin_json there. Bond key material never passes through
 * here: codex_ble's /bonds answers identities and flags only. */
#include "config_paths.h"
#include "routes_ble.h"
#include "routes_tv_lan.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include <sys/utsname.h>

#define BLE_DAEMON_PORT 8098
#define BLE_REPLY_MAX 32768

/* Relay method+path (and body) to codex_ble; 0 when it answered JSON. */
static int ble_relay_raw(const char *method, const char *path,
                         const char *req_body, size_t body_len, int timeout_s,
                         char *reply, size_t reply_cap, size_t *reply_len) {
    struct sockaddr_in addr;
    struct timeval tv = {timeout_s, 0};
    char head[384];
    size_t got = 0;
    int sock = -1, n;
    char *body;
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(BLE_DAEMON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(sock);
        return -1;
    }
    n = snprintf(head, sizeof(head),
        "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
        "Content-Length: %u\r\n\r\n", method, path, (unsigned)body_len);
    if (n <= 0 || (size_t)n >= sizeof(head)) { close(sock); return -1; }
    if (send(sock, head, (size_t)n, MSG_NOSIGNAL) != n) { close(sock); return -1; }
    if (body_len && send(sock, req_body, body_len, MSG_NOSIGNAL) != (ssize_t)body_len) {
        close(sock);
        return -1;
    }
    while (got + 1 < reply_cap) {
        ssize_t r = recv(sock, reply + got, reply_cap - 1 - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(sock);
    reply[got] = 0;
    body = strstr(reply, "\r\n\r\n");
    if (!body || body[4] != '{') return -1;
    *reply_len = got - (size_t)(body + 4 - reply);
    memmove(reply, body + 4, *reply_len);
    reply[*reply_len] = 0;
    return 0;
}

static int ble_proxy_timeout_s(const char *path) {
    /* Leave headroom for codex_ble's job timeout plus any callback waits.
     * Scan and service discovery may include a query string. */
    if (strncmp(path, "/scan", 5) == 0) return 17; /* 3 + 10 + 2 s */
    if (strcmp(path, "/pair") == 0 || strcmp(path, "/gatt/connect") == 0)
        return 22; /* 5 + 10 + 5 s */
    if (strncmp(path, "/gatt/services", 14) == 0) return 27; /* 5 + 6 + 8 + 6 s */
    if (strcmp(path, "/gatt/read") == 0) return 13; /* 5 + 6 s */
    if (strcmp(path, "/status") == 0 || strcmp(path, "/bonds") == 0) return 3;
    return 8; /* unpair, other GATT operations, and HOGP */
}

void render_ble_proxy(int fd, const struct request *req, const char *method, const char *path) {
    char *reply = (char *)malloc(BLE_REPLY_MAX + 1);
    size_t reply_len = 0;
    size_t body_len = req->body ? req->body_len : 0;
    FILE *f;
    if (!reply) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) { fputs("{\"ok\":false,\"error\":\"out of memory\"}\n", f); fclose(f); }
        return;
    }
    if (body_len > 4096) body_len = 4096;
    if (ble_relay_raw(method, path, req->body, body_len, ble_proxy_timeout_s(path),
                      reply, BLE_REPLY_MAX, &reply_len) != 0) {
        free(reply);
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"The hub's USB Bluetooth LE service "
                  "(codex_ble) isn't answering. It needs the newer hub kernel, a "
                  "supported USB BLE dongle on hci1, and Bluetooth LE turned on "
                  "in Settings.\"}\n", f);
            fclose(f);
        }
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs(reply, f);
        fputc('\n', f);
        fclose(f);
    }
    free(reply);
}

/* 1 when codex_ble is up and bound to hci1. Short probe for the Switch 2
 * wake route and the /api/version capability flag. */
int ble_daemon_bound(void) {
    static char reply[1024];
    size_t reply_len = 0;
    if (ble_relay_raw("GET", "/status", NULL, 0, 2, reply, sizeof(reply), &reply_len) != 0)
        return 0;
    {
        const char *b = strstr(reply, "\"bound\"");
        if (!b) return 0;
        b = strchr(b + 7, ':');
        if (!b) return 0;
        b++;
        while (*b == ' ' || *b == '\t') b++;
        return strncmp(b, "true", 4) == 0;
    }
}

/* Try the Switch 2 wake burst over hci1 through codex_ble. Returns 1 when
 * the daemon accepted it; the caller then skips the hci0 burst. */
int ble_try_switch2_wake(const char *json_body) {
    static char reply[512];
    size_t reply_len = 0;
    if (!json_body) return 0;
    if (ble_relay_raw("POST", "/cmd", json_body, strlen(json_body), 2,
                      reply, sizeof(reply), &reply_len) != 0)
        return 0;
    return strstr(reply, "\"ok\":true") != NULL;
}

void render_ble_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitBleDevices", "Bluetooth LE");
}

/* --- USB BLE dongle enable (Settings toggle) --------------------------
 * /data/codex/usb_ble_dongle.conf ENABLED=1 is what ble_service.sh and
 * usb_port_service.sh read at boot. POST saves the setting for the next
 * restart, with the dongle already plugged in. Supported only on the 6.18 kernel;
 * on stock 2.6.31 the setting is reported unsupported and never written
 * as something the hub could act on. */
#define BLE_DONGLE_CONF "/data/codex/usb_ble_dongle.conf"

static int ble_kernel_supported(void) {
    struct utsname un;
    if (uname(&un) != 0) return 0;
    return un.release[0] == '6' && un.release[1] == '.';
}

static int ble_conf_enabled(void) {
    char raw[64];
    if (read_text(BLE_DONGLE_CONF, raw, sizeof(raw)) <= 0) return 0;
    return strstr(raw, "ENABLED=1") != NULL;
}

static void send_ble_enable_json(int fd, const char *status) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"supported\":%s,\"enabled\":%s,\"bound\":%s}\n",
            ble_kernel_supported() ? "true" : "false",
            ble_conf_enabled() ? "true" : "false",
            ble_daemon_bound() ? "true" : "false");
    fclose(f);
}

void render_ble_enable_json(int fd) {
    send_ble_enable_json(fd, "200 OK");
}

void render_ble_enable_set_json(int fd, const struct request *req) {
    FILE *f;
    int want;
    if (!ble_kernel_supported()) {
        f = send_json_start(fd, "409 Conflict");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"USB Bluetooth LE needs the newer hub kernel.\"}\n", f);
            fclose(f);
        }
        return;
    }
    want = json_bool(req->body, "enabled", -1);
    if (want < 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"enabled (true or false) is required\"}\n", f); fclose(f); }
        return;
    }
    {
        char conf[32];
        snprintf(conf, sizeof(conf), "ENABLED=%d\n", want ? 1 : 0);
        if (write_file_atomic(BLE_DONGLE_CONF, conf, strlen(conf)) != 0) {
            f = send_json_start(fd, "500 Internal Server Error");
            if (f) { fputs("{\"ok\":false,\"error\":\"could not save the Bluetooth LE setting\"}\n", f); fclose(f); }
            return;
        }
    }
    send_ble_enable_json(fd, "200 OK");
}
