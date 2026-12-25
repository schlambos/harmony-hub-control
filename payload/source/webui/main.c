#include "config_paths.h"
#include "assets.h"
#include "auth.h"
#include "html_legacy.h"
#include "http.h"
#include "routes_activities.h"
#include "routes_backup.h"
#include "routes_bt.h"
#include "routes_ble.h"
#include "routes_catalog.h"
#include "routes_ir.h"
#include "routes_network.h"
#include "routes_pairing.h"
#include "routes_plugins.h"
#include "routes_remote_diag.h"
#include "routes_remotes.h"
#include "routes_tv_lan.h"
#include "sysconfig.h"

/* The last two request slots are for staying reachable, not for work: while
   the general cap is taken, only these routes start. The shell and its assets
   are on it so an app can still open against a hub whose writer is busy. */
static int request_path_is_health(const struct request *req) {
    static const char *const health[] = {
        "/", "/index.html",
        "/assets/harmony-shell.css", "/assets/harmony-shell.js",
        "/assets/activity-ui.css", "/assets/activity-ui.js",
        "/api/version", "/api/config-ready", "/api/system-status",
        "/api/update-status", "/api/activity-state", NULL
    };
    int i;
    for (i = 0; health[i] != NULL; i++) {
        if (strcmp(req->path, health[i]) == 0) return 1;
    }
    return strncmp(req->path, "/api/state", 10) == 0 &&
        (req->path[10] == 0 || req->path[10] == '?');
}

/* How long this request may run before its child is ended. Long enough for
   the route it is: an import, a remote-diagnostics capture or a pairing
   window outlast the ordinary budget on purpose. */
static int request_deadline_seconds(const struct request *req) {
    if (request_is_import_route(req)) return REQUEST_LONG_DEADLINE_S;
    if (path_is(req->path, "/api/remotes/diagnostics")) return 600;
    if (strcmp(req->path, "/api/remote-pair") == 0) return 300;
    return REQUEST_DEADLINE_S;
}

/* Only the forked request child arms these (main sets the flag): a child
   still serving a request when its deadline passes exits, flock and all, so
   a trickling or vanished client cannot keep a slot forever. */
static int request_deadline_armed = 0;

static void request_deadline_handler(int signo) {
    (void)signo;
    _exit(0);
}

static void arm_request_deadline(int seconds) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = request_deadline_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGALRM, &sa, NULL);
    request_deadline_armed = 1;
    alarm((unsigned int)seconds);
}

static volatile sig_atomic_t webui_children;

static void handle_client(int client) {
    struct request req;
    struct timeval tv;
    int switch2_loopback, webos_loopback, bt_loopback, wol_loopback;
    /* A client that sends nothing, or stops reading, holds this child for at
       most the socket timeouts (and, in a request child, the read deadline
       armed by main) instead of forever. */
    tv.tv_sec = CLIENT_RECV_TIMEOUT_S;
    tv.tv_usec = 0;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    tv.tv_sec = CLIENT_SEND_TIMEOUT_S;
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int read_rc = read_request(client, &req);
    if (read_rc == -2) {
        send_text(client, "414 URI Too Long", "uri too long\n");
        free_request(&req);
        return;
    }
    if (read_rc != 0) {
        free_request(&req);
        return;
    }
    /* Over the general cap only health routes run: this child was forked
       because the parent still had a reserved slot, and handing it back with
       a busy answer is what keeps that slot reserved. webui_children is the
       count before this child (the parent counts itself after the fork). */
    if (!request_path_is_health(&req) && webui_children >= WEBUI_GENERAL_CHILDREN) {
        send_text(client, "503 Service Unavailable", "hub busy, try again\n");
        free_request(&req);
        return;
    }
    if (request_deadline_armed) alarm((unsigned int)request_deadline_seconds(&req));
    /* Local Harmony engine (ipmanager.lua on 127.0.0.1) posts Switch 2 wake,
       LG webOS, Wake-on-LAN and hub Bluetooth keyboard commands without Web UI
       Basic Auth headers. */
    switch2_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/switch2/cmd") == 0 && peer_is_loopback(client));
    webos_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/webos/cmd") == 0 && peer_is_loopback(client));
    bt_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/bt-webhook") == 0 && peer_is_loopback(client));
    wol_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/wol/cmd") == 0 && peer_is_loopback(client));
    if (!switch2_loopback && !webos_loopback && !bt_loopback && !wol_loopback && !webui_auth_ok(&req)) {
        send_auth_required(client);
        free_request(&req);
        return;
    }
    if (req.body_truncated) {
        send_payload_too_large(client, &req);
        free_request(&req);
        return;
    }
    /* B2: every state-changing POST (all POST routes below) refuses a
       cross-site Origin. Routes that already require
       request_same_origin_json keep that stricter check as well. */
    if (strcmp(req.method, "POST") == 0 && !request_origin_matches_host(&req)) {
        send_origin_refused(client, &req);
        free_request(&req);
        return;
    }
    if (req.low_memory) {
        send_insufficient_memory(client, &req, NULL);
        free_request(&req);
        return;
    }
    if (strcmp(req.method, "GET") == 0 && (strcmp(req.path, "/") == 0 || strcmp(req.path, "/index.html") == 0)) {
        render_harmony_shell(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.css") == 0) {
        send_harmony_shell_css(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.js") == 0) {
        send_harmony_shell_js(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.css") == 0) {
        send_activity_ui_css(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.js") == 0) {
        send_activity_ui_js(client, &req);
    } else if (strcmp(req.method, "GET") == 0 &&
        (path_is(req.path, "/api/plugins/v1") || path_is(req.path, "/api/plugins/v1/health") ||
         path_is(req.path, "/api/plugins/v1/devices"))) {
        render_plugins(client, &req);
    } else if (strcmp(req.method, "POST") == 0 &&
        (path_is(req.path, "/api/plugins/v1/devices") || path_is(req.path, "/api/plugins/v1/pair") ||
         path_is(req.path, "/api/plugins/v1/inspect") || path_is(req.path, "/api/plugins/v1/install") ||
         path_is(req.path, "/api/plugins/v1/install-from-repo") ||
         path_is(req.path, "/api/plugins/v1/rollback") || path_is(req.path, "/api/plugins/v1/remove"))) {
        render_plugins(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-config") == 0) {
        render_activity_config_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/pairing") == 0) {
        render_pairing_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/pairing/find", 17) == 0 &&
            (req.path[17] == '?' || req.path[17] == 0)) {
        render_pairing_find(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/start") == 0) {
        if (request_same_origin_json(&req)) render_pairing_start(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/finish") == 0) {
        if (request_same_origin_json(&req)) render_pairing_finish(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/cancel") == 0) {
        if (request_same_origin_json(&req)) render_pairing_cancel(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-state") == 0) {
        render_activity_state_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-run") == 0) {
        render_activity_run_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-save") == 0) {
        render_activity_save_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-settings") == 0) {
        render_device_settings_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-state") == 0) {
        render_device_state_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/device-state") == 0) {
        render_device_state_get_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-webhook") == 0) {
        if (bt_loopback || request_same_origin_json(&req)) render_bt_webhook_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-harmony-device") == 0) {
        render_bt_harmony_device_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ha-devices") == 0) {
        render_ha_devices_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ha-state") == 0) {
        render_ha_state_post_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/ha-state", 13) == 0 &&
        (req.path[13] == 0 || req.path[13] == '?')) {
        render_ha_state_get_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/devices") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/status") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/discover") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/pair-status") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-finish") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/finish");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/forget") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/rename") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/androidtv/inputs", 21) == 0 &&
        (req.path[21] == 0 || req.path[21] == '?')) {
        render_androidtv_inputs_get(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/inputs") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_inputs_set(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/try") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/try");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/input-presets") == 0) {
        render_androidtv_presets(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/firetv/devices") == 0) {
        if (request_same_origin_json(&req)) render_firetv_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/firetv/status") == 0) {
        render_firetv_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/firetv/discover") == 0) {
        render_firetv_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/firetv/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_firetv_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/firetv/pair-status") == 0) {
        render_firetv_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/firetv/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_firetv_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/firetv/forget") == 0) {
        if (request_same_origin_json(&req)) render_firetv_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/firetv/rename") == 0) {
        if (request_same_origin_json(&req)) render_firetv_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/devices") == 0) {
        if (request_same_origin_json(&req)) render_sonos_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sonos/status") == 0) {
        render_sonos_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sonos/discover") == 0) {
        render_sonos_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_sonos_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sonos/pair-status") == 0) {
        render_sonos_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_sonos_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/refresh") == 0) {
        if (request_same_origin_json(&req)) render_sonos_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/forget") == 0) {
        if (request_same_origin_json(&req)) render_sonos_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sonos/rename") == 0) {
        if (request_same_origin_json(&req)) render_sonos_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/devices") == 0) {
        if (request_same_origin_json(&req)) render_sony_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sony/status") == 0) {
        render_sony_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sony/discover") == 0) {
        render_sony_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_sony_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/sony/pair-status") == 0) {
        render_sony_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_sony_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/refresh") == 0) {
        if (request_same_origin_json(&req)) render_sony_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/forget") == 0) {
        if (request_same_origin_json(&req)) render_sony_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/sony/rename") == 0) {
        if (request_same_origin_json(&req)) render_sony_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/enigma2/devices") == 0) {
        if (request_same_origin_json(&req)) render_enigma2_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/enigma2/status") == 0) {
        render_enigma2_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/enigma2/discover") == 0) {
        render_enigma2_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/enigma2/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_enigma2_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/enigma2/pair-status") == 0) {
        render_enigma2_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/enigma2/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_enigma2_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/enigma2/forget") == 0) {
        if (request_same_origin_json(&req)) render_enigma2_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/enigma2/rename") == 0) {
        if (request_same_origin_json(&req)) render_enigma2_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/devices") == 0) {
        if (request_same_origin_json(&req)) render_denon_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/heos-devices") == 0) {
        if (request_same_origin_json(&req)) render_heos_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/denon/status") == 0) {
        render_denon_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/denon/discover") == 0) {
        render_denon_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/denon/discover-status") == 0) {
        render_denon_proxy(client, &req, "GET", "/discover/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_denon_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/denon/pair-status") == 0) {
        render_denon_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_denon_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/refresh") == 0) {
        if (request_same_origin_json(&req)) render_denon_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/forget") == 0) {
        if (request_same_origin_json(&req)) render_denon_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/denon/rename") == 0) {
        if (request_same_origin_json(&req)) render_denon_proxy(client, &req, "POST", "/rename");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/xbox/devices") == 0) {
        if (request_same_origin_json(&req)) render_xbox_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/xbox/status") == 0) {
        render_xbox_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/xbox/discover") == 0) {
        render_xbox_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/xbox/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_xbox_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/xbox/pair-status") == 0) {
        render_xbox_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/xbox/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_xbox_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/xbox/forget") == 0) {
        if (request_same_origin_json(&req)) render_xbox_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/xbox/rename") == 0) {
        if (request_same_origin_json(&req)) render_xbox_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/ble/enable") == 0) {
        render_ble_enable_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/enable") == 0) {
        if (request_same_origin_json(&req)) render_ble_enable_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/devices") == 0) {
        if (request_same_origin_json(&req)) render_ble_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/ble/status") == 0) {
        render_ble_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/ble/scan", 13) == 0 &&
        (req.path[13] == 0 || req.path[13] == '?')) {
        render_ble_proxy(client, &req, "GET", req.path + 8);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/pair") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/pair");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/unpair") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/unpair");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/ble/bonds") == 0) {
        render_ble_proxy(client, &req, "GET", "/bonds");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/hogp/start") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/hogp/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/hogp/stop") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/hogp/stop");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/hogp/key") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/hogp/key");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/gatt/connect") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/gatt/connect");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/gatt/disconnect") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/gatt/disconnect");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/ble/gatt/services", 22) == 0 &&
        (req.path[22] == 0 || req.path[22] == '?')) {
        render_ble_proxy(client, &req, "GET", req.path + 8);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/gatt/read") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/gatt/read");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/gatt/write") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/gatt/write");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ble/gatt/subscribe") == 0) {
        if (request_same_origin_json(&req)) render_ble_proxy(client, &req, "POST", "/gatt/subscribe");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/devices") == 0) {
        if (request_same_origin_json(&req)) render_switch2_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/cmd") == 0) {
        if (switch2_loopback || request_same_origin_json(&req)) render_switch2_cmd_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/wol/devices") == 0) {
        if (request_same_origin_json(&req)) render_wol_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/wol/cmd") == 0) {
        if (wol_loopback || request_same_origin_json(&req)) render_wol_cmd_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/devices") == 0) {
        if (request_same_origin_json(&req)) render_webos_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/home-control/devices") == 0) {
        render_home_control_devices_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/home-control/remove") == 0) {
        if (request_same_origin_json(&req)) render_home_control_remove_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/home-control/restore") == 0) {
        if (request_same_origin_json(&req)) render_home_control_restore_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/cmd") == 0) {
        if (webos_loopback || request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/cmd");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/webos/status") == 0) {
        render_webos_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/save") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/save");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/webos/pair-status") == 0) {
        render_webos_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/refresh") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/forget") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/devices") == 0) {
        if (request_same_origin_json(&req)) render_roku_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/roku/status") == 0) {
        render_roku_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/roku/discover") == 0) {
        render_roku_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_roku_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/roku/pair-status") == 0) {
        render_roku_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_roku_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/refresh") == 0) {
        if (request_same_origin_json(&req)) render_roku_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/forget") == 0) {
        if (request_same_origin_json(&req)) render_roku_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/roku/rename") == 0) {
        if (request_same_origin_json(&req)) render_roku_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/cmd") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/cmd");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/samsung/status") == 0) {
        render_samsung_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/save") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/save");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/samsung/pair-status") == 0) {
        render_samsung_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/pair-submit") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/pair/submit");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/refresh") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/samsung/forget") == 0) {
        if (request_same_origin_json(&req)) render_samsung_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-screen") == 0) {
        render_device_screen_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-sync") == 0) {
        render_activity_sync_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/inventory") == 0) {
        render_inventory_json(client);
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/state", 10) == 0 &&
        (req.path[10] == 0 || req.path[10] == '?')) {
        render_state_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/config-ready") == 0) {
        render_config_ready_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/system-status") == 0) {
        render_system_status_json(client);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) &&
        strncmp(req.path, "/api/device-commands", 20) == 0 &&
        (req.path[20] == 0 || req.path[20] == '?')) {
        render_device_commands_json(client, &req);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) &&
        strncmp(req.path, "/api/remotecentral-fetch", 24) == 0 &&
        (req.path[24] == 0 || req.path[24] == '?')) {
        render_remotecentral_fetch_json(client, &req);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) && strcmp(req.path, "/api/capture") == 0) {
        render_capture_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-send") == 0) {
        render_ir_send_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/led") == 0) {
        render_led_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/remotes") == 0) {
        render_remotes_json(client);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/remotes/diagnostics")) {
        render_remote_diag_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remotes/diagnostics") == 0) {
        if (request_same_origin_json(&req)) render_remote_diag_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-model") == 0) {
        if (request_same_origin_json(&req)) render_remote_model_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-pair") == 0) {
        render_remote_pair_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-unpair") == 0) {
        if (request_same_origin_json(&req)) render_remote_unpair_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/remote-background") == 0) {
        render_remote_background_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/remote-background/image", 28) == 0 &&
        (req.path[28] == 0 || req.path[28] == '?')) {
        render_remote_background_image(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-background") == 0) {
        if (request_same_origin_json(&req)) render_remote_background_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/remote-images")) {
        render_remote_images_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/remote-images/image")) {
        render_remote_image(client, &req, 1);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-images") == 0) {
        if (request_same_origin_json(&req)) render_remote_images_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-icon") == 0) {
        if (request_same_origin_json(&req)) render_activity_icon_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/favorites")) {
        render_favorites_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/favorites") == 0) {
        if (request_same_origin_json(&req)) render_favorites_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-restrictions") == 0) {
        render_activity_restrictions_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-restrictions") == 0) {
        if (request_same_origin_json(&req)) render_activity_restrictions_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/multi-remote") == 0) {
        render_multi_remote_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/multi-remote") == 0) {
        if (request_same_origin_json(&req)) render_multi_remote_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/night-mode") == 0) {
        render_night_mode_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/night-mode") == 0) {
        if (request_same_origin_json(&req)) render_night_mode_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        render_usb_eth_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/network-overview") == 0) {
        render_network_overview_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/usb-wifi") == 0) {
        render_usb_wifi_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        if (request_same_origin_json(&req)) render_usb_eth_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/usb-wifi") == 0) {
        if (request_same_origin_json(&req)) render_usb_wifi_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-test-learned") == 0) {
        render_ir_test_learned_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-batch-send") == 0) {
        render_ir_batch_send_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-cancel") == 0) {
        render_ir_cancel_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-lab-target") == 0) {
        render_ir_lab_target_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-lab-clear") == 0) {
        render_ir_lab_clear_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-call") == 0) {
        render_bluetooth_call_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/bt-text-status") == 0) {
        render_bluetooth_text_status_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-text") == 0) {
        render_bluetooth_text_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-saved-command") == 0) {
        render_bt_saved_command_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/version") == 0) {
        render_version_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/update-status") == 0) {
        render_update_status_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/irdb-import") == 0) {
        render_irdb_import_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/catalog-import") == 0) {
        render_catalog_import_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/bundle") == 0) {
        send_bundle_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/devices") == 0) {
        send_file_download(client, DEVICE_LIST, "DeviceList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/functions") == 0) {
        send_file_download(client, FUNCTION_LIST, "FunctionList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/protocols") == 0) {
        send_file_download(client, PROTOCOL_LIST, "ProtocolList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/activities") == 0) {
        send_file_download(client, ACTIVITY_LIST, "ActivityList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/maps") == 0) {
        send_file_download(client, MAP_LIST, "MapList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/automation") == 0) {
        send_file_download(client, AUTOMATION_CONFIG, "AutomationConfig.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/mqtt") == 0) {
        send_secret_download(client, MQTT_CONFIG, "mqtt-config.json", "application/json", 1);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/wifi") == 0) {
        send_secret_download(client, WPA_CONFIG, "wpa_supplicant.conf", "text/plain", 0);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/cloud") == 0) {
        send_cloud_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/timezone") == 0) {
        send_timezone_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/ntp") == 0) {
        send_ntp_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/bluetooth") == 0) {
        send_bt_devices_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/restrictions") == 0) {
        send_restrictions_download(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/mqtt") == 0) {
        handle_mqtt(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/wifi") == 0) {
        handle_wifi(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/system") == 0) {
        handle_system(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/import") == 0) {
        handle_import(client, &req);
    } else if (request_is_import_route(&req)) {
        handle_api_import(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/send") == 0) {
        handle_ir_send(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/device") == 0) {
        handle_ir_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/new-device") == 0) {
        handle_ir_new_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/command") == 0) {
        handle_ir_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/update-command") == 0) {
        handle_ir_update_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/irdb-import") == 0) {
        handle_irdb_import(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/capture") == 0) {
        handle_ir_capture(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/delete-device") == 0) {
        handle_ir_delete_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/delete-command") == 0) {
        handle_ir_delete_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/device") == 0) {
        handle_bt_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/delete-device") == 0) {
        handle_bt_delete_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/command") == 0) {
        handle_bt_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/delete-command") == 0) {
        handle_bt_delete_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/send-command") == 0) {
        handle_bt_send_command(client, &req);
    } else {
        send_text(client, "404 Not Found", "not found\n");
    }
    free_request(&req);
}

/* Live request children, capped at MAX_WEBUI_CHILDREN (B6); counted by the
   parent, read by each child for the reserved-slot rule in handle_client. */

static int webui_child_slot_available(void) {
    return webui_children < MAX_WEBUI_CHILDREN;
}

static void reap_children(void) {
    int saved_errno = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        if (webui_children > 0) webui_children--;
    }
    errno = saved_errno;
}

static void handle_sigchld(int signo) {
    (void)signo;
    reap_children();
}

static int touch_probe_listen(unsigned short port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in addr;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        fprintf(stderr, "codex_webui: Touch sync probe can't listen on 127.0.0.1:%u: %s\n",
            (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* Accepts and closes the Touch sync probe's connects (see
   sync_touch_probe_hosts) on 127.0.0.1:80 and :443, in its own process so
   the web server's loop is untouched. Loopback only: nothing on the LAN
   sees these ports. It ends with its parent. */
static void start_touch_probe_sink(void) {
    int fds[2], i;
    pid_t pid = fork();
    if (pid != 0) return;
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    fds[0] = touch_probe_listen(80);
    fds[1] = touch_probe_listen(443);
    if (fds[0] < 0 && fds[1] < 0) _exit(1);
    while (1) {
        fd_set rfds;
        int maxfd = -1;
        FD_ZERO(&rfds);
        for (i = 0; i < 2; i++) {
            if (fds[i] < 0) continue;
            FD_SET(fds[i], &rfds);
            if (fds[i] > maxfd) maxfd = fds[i];
        }
        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) < 0) continue;
        for (i = 0; i < 2; i++) {
            if (fds[i] >= 0 && FD_ISSET(fds[i], &rfds)) {
                int client = accept(fds[i], NULL, NULL);
                if (client >= 0) close(client);
            }
        }
    }
}

#ifndef CODEX_WEBUI_NO_MAIN
/* codex_breadcrumb.sh's boot line needs the Melodious version, which is
   compiled in here and readable nowhere else on the hub. Published into RAM,
   so it costs no flash and never runs again after start-up. */
static void publish_melodious_version(void) {
    FILE *f = fopen(MELODIOUS_VERSION_FILE, "w");
    if (!f) return;
    fputs(MELODIOUS_VERSION "\n", f);
    fclose(f);
}

int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    int fd, one = 1;
    struct sigaction sa;
    struct sockaddr_in addr;
    signal(SIGPIPE, SIG_IGN);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigchld;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    publish_melodious_version();
    /* The Bluetooth keyboard helpers are only any use to a hub that has a
       keyboard target, and a 32 MB hub idles with a few MB to spare: without
       one they stay off until pairing or connecting starts them
       (routes_bt.c; docs/ARCHITECTURE.md, "What runs while the hub is idle"). */
    if (bt_keyboard_configured()) ensure_bt_keyboard_runtime();
    /* #308: a device whose pairing the engine never recorded is refused by
       every remote with a screen. Rebuild the records that are missing. */
    repair_engine_bt_pairing_records();
    sync_touch_probe_hosts(load_cloud_blocker());
    start_touch_probe_sink();
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        return 1;
    }
    /* A deeper queue than the child cap: a burst of presses and polls waits
       in the accept queue instead of being reset before the parent can
       answer 503 (#550). The cap itself is unchanged. */
    if (listen(fd, 32) != 0) {
        perror("listen");
        return 1;
    }
    fprintf(stderr, "codex_webui listening on %d\n", port);
    while (1) {
        int client;
        pid_t pid;
        reap_children();
        client = accept(fd, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            continue;
        }
        if (!webui_child_slot_available()) {
            /* Over the cap: answer 503 in the parent instead of forking
               another ~2-3 MiB child (B6). */
            send_text(client, "503 Service Unavailable", "hub busy, try again\n");
            close(client);
            continue;
        }
        {
            /* SIGCHLD blocked across fork + count, so a child that exits
               instantly is not reaped before it is counted. */
            sigset_t chld_mask, prev_mask;
            sigemptyset(&chld_mask);
            sigaddset(&chld_mask, SIGCHLD);
            sigprocmask(SIG_BLOCK, &chld_mask, &prev_mask);
            pid = fork();
            if (pid == 0) {
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
                close(fd);
                arm_request_deadline(REQUEST_READ_DEADLINE_S);
                handle_client(client);
                close(client);
                _exit(0);
            }
            if (pid > 0) webui_children++;
            sigprocmask(SIG_SETMASK, &prev_mask, NULL);
        }
        if (pid < 0) {
            handle_client(client);
        }
        close(client);
    }
}
#endif
