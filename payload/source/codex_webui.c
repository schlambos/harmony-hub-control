#include "webui/config_paths.h"
#include "webui/assets.c"
static void analyze_capture_storage(const char *raw_code, const char *keycode_in, const char *nec_in, const char *protocol_text, char *mode_out, size_t mode_len, char *keycode_out, size_t keycode_len, char *nec_out, size_t nec_len, int *protocol_id_out, char *summary, size_t summary_len);
static int is_harmony_raw(const char *s);
static int capture_reply_is_empty(const char *s);
static int hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen);
static int split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen);
static int capture_ir_via_hal(char *raw, size_t rawlen);
static int repair_known_protocols_for_current_commands(void);
static int safe_bt_addr(const char *s);
static int bt_type_allowed(const char *type);
static void read_bthid_profile(char *type, size_t typelen);
static void save_bthid_target(const char *type, const char *bdaddr);
static void save_bthid_profile(const char *type);
static int bt_connection_active(const char *wanted, char *raw, size_t rawlen);
static int bt_connection_authenticated(const char *wanted, char *raw, size_t rawlen);
static int wait_for_bt_connection(const char *bdaddr, int timeout_seconds, char *raw, size_t rawlen);
static void ensure_bt_hid_control_runtime(void);
static int load_bt_link_key(const char *bdaddr);
static int bt_native_code(const char *reply);
static int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen);
static long long now_unix_ms(void);
static int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms);
static int repair_engine_bt_pairing_records(void);
static int file_md5(const char *path, char *out, size_t outlen);
static int multi_remote_off_pending(void);
static int run_bt_saved_script(const char *type, const char *bdaddr, const char *script, int gap_ms, char *out, size_t outlen);
struct bt_inventory;
static int bt_harmony_commit(const struct bt_inventory *inv, int dry_run, char *reply, size_t reply_len, char *msg, size_t msg_len);
static int bt_harmony_cleanup_retained(struct bt_inventory *inv, const char *reply);
static int bt_harmony_name_publishable(const char *raw);
static int webui_auth_ok(const struct request *req);
static int engine_reply_code_or(const char *reply, int missing);
static int load_cloud_blocker(void);
static char *redact_wpa_psk(const char *raw);
static char *redact_json_password(const char *raw);
static void trigger_mqtt_discover(void);
static void render_page(int fd, const char *message);
static const char *device_pairing_kind(const char *device_id);
static void pairing_marker_set(const char *device_id, const char *reason, const char *command);
static void pairing_marker_clear(const char *device_id, const char *command);
static int load_ir_inventory(struct ir_inventory *inv);
static void destroy_ir_inventory(struct ir_inventory *inv);
static int load_bt_inventory(struct bt_inventory *inv);
static int find_ir_device_by_name(const char *name, char *device_id, size_t device_id_len);
static int ensure_builtin_protocol_for_id(int protocol_id);
static int protocol_list_has_id(const char *raw, int protocol_id);
static void render_message(int fd, const char *status, const char *message);
static int bt_link_key_present(const char *address);
static void stop_bt_pair_agent(void);
static int hold_send_all(int fd, const unsigned char *data, size_t len);
static int multi_remote_active(void);
#include "webui/io.c"
#include "webui/proc.c"
#include "webui/http.c"
#include "webui/auth.c"
#include "webui/json.c"
#include "webui/semjson.c"
#include "webui/engine.c"
#include "webui/routes_tv_lan.c"
#include "webui/routes_activities.c"
#include "webui/routes_ir.c"
#include "webui/routes_catalog.c"
#include "webui/routes_pairing.c"
#include "webui/sysconfig.c"
#include "webui/html_legacy.c"
#include "webui/routes_backup.c"
#include "webui/routes_remotes.c"
#include "webui/routes_network.c"
#include "webui/routes_bt.c"
static void handle_client(int client) {
    struct request req;
    int switch2_loopback, webos_loopback, bt_loopback;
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
    /* Local Harmony engine (ipmanager.lua on 127.0.0.1) posts Switch 2 wake,
       LG webOS and hub Bluetooth keyboard commands without Web UI Basic Auth
       headers. */
    switch2_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/switch2/cmd") == 0 && peer_is_loopback(client));
    webos_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/webos/cmd") == 0 && peer_is_loopback(client));
    bt_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/bt-webhook") == 0 && peer_is_loopback(client));
    if (!switch2_loopback && !webos_loopback && !bt_loopback && !webui_auth_ok(&req)) {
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
    if (strcmp(req.method, "GET") == 0 && (strcmp(req.path, "/") == 0 || strcmp(req.path, "/index.html") == 0)) {
        render_harmony_shell(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.css") == 0) {
        send_embedded_asset(client, harmony_shell_css, harmony_shell_css_len, "text/css; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.js") == 0) {
        send_embedded_asset(client, harmony_shell_js, harmony_shell_js_len, "application/javascript; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.css") == 0) {
        send_embedded_asset(client, activity_ui_css, activity_ui_css_len, "text/css; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.js") == 0) {
        send_embedded_asset(client, activity_ui_js, activity_ui_js_len, "application/javascript; charset=utf-8");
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
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/devices") == 0) {
        if (request_same_origin_json(&req)) render_switch2_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/cmd") == 0) {
        if (switch2_loopback || request_same_origin_json(&req)) render_switch2_cmd_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/devices") == 0) {
        if (request_same_origin_json(&req)) render_webos_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/home-control/devices") == 0) {
        render_home_control_devices_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/home-control/remove") == 0) {
        if (request_same_origin_json(&req)) render_home_control_remove_json(client, &req);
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
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        render_usb_eth_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/network-overview") == 0) {
        render_network_overview_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        if (request_same_origin_json(&req)) render_usb_eth_set_json(client, &req);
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

/* Live request children, capped at MAX_WEBUI_CHILDREN (B6). */
static volatile sig_atomic_t webui_children = 0;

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

static void start_bthid_keyboard_runtime(void) {
    pid_t pid;
    if (access("/data/codex/bin/codex_bthid_keyboard", X_OK) != 0) return;
    pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c",
              "mkdir -p /cache/bin; "
              "ln -sf /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard; "
              "if ! ps | grep '[c]odex_bthid_keyboard' >/dev/null 2>&1; then "
              "/data/codex/bin/codex_bthid_keyboard </dev/null >> /cache/codex-bthid-keyboard.log 2>&1 & "
              "fi",
              (char *)NULL);
        _exit(127);
    }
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
#ifdef CODEX_WEBUI_SEMANTIC_TEST
static int touch_probe_hosts_case(const char *name, const char *current, int enabled, const char *expected) {
    char out[512];
    int len = touch_probe_hosts_text(current, enabled, out, sizeof(out));
    if (len < 0 || strcmp(out, expected) != 0) {
        fprintf(stderr, "FAIL Touch sync probe hosts: %s\n  got: %s\n", name, len < 0 ? "(overflow)" : out);
        return 1;
    }
    return 0;
}

static int semantic_test_case(
    const char *name,
    const char *left,
    const char *right,
    int expected
) {
    int actual = json_semantically_matches(
        left, strlen(left), right, strlen(right));
    if (actual != expected) {
        fprintf(stderr, "FAIL %s: expected %d, got %d\n",
            name, expected, actual);
        return 1;
    }
    return 0;
}

/* Remote images: the plain-string scanner the batch upload walks with, and
   PNG staging at an exact size or any size up to 512x512. */
static int remote_images_cases(void) {
    const char *obj = "{\"name\":\"ci_ab-01\",\"image\":\"data:image/png;base64,QUJD\",\"esc\":\"a\\\"b\"}";
    const char *end = obj + strlen(obj);
    const char *v = NULL, *v_end = NULL;
    char dir[] = "/tmp/codex-images-XXXXXX", path[96], msg[256];
    int failures = 0;
    if (!json_plain_string_in(obj, end, "name", &v, &v_end) || v_end - v != 8 || strncmp(v, "ci_ab-01", 8) != 0) {
        fputs("FAIL remote images: name is read from an array object\n", stderr);
        failures++;
    }
    if (!json_plain_string_in(obj, end, "image", &v, &v_end) || strncmp(v, "data:image/png;base64,QUJD", 26) != 0) {
        fputs("FAIL remote images: image is read as a data URL\n", stderr);
        failures++;
    }
    if (json_plain_string_in(obj, end, "esc", &v, &v_end) || json_plain_string_in(obj, end, "missing", &v, &v_end) ||
            json_plain_string_in(obj, obj + 10, "image", &v, &v_end)) {
        fputs("FAIL remote images: escaped, missing or out-of-range values are refused\n", stderr);
        failures++;
    }
    if (!mkdtemp(dir)) {
        fputs("FAIL remote images: no temporary directory\n", stderr);
        return failures + 1;
    }
    snprintf(path, sizeof(path), "%s/p.png", dir);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAEYAAABGCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) != 0 ||
            access(path, F_OK) != 0) {
        fprintf(stderr, "FAIL remote images: a 70x70 icon is staged (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAACMAAAAjCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "must be 70x70")) {
        fputs("FAIL remote images: a wrong icon size is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAADYAAAAyCAYAAAA=", 0, 0, path, "logo",
            msg, sizeof(msg)) != 0) {
        fprintf(stderr, "FAIL remote images: a 54x50 logo is staged at any size (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAlgAAABGCAYAAAA=", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "at most 512x512")) {
        fputs("FAIL remote images: an image over 512 a side is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("R0lGODlheHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "isn't a PNG") || stage_png_text("", 0, 0, path, "logo", msg, sizeof(msg)) == 0) {
        fputs("FAIL remote images: not a PNG, or nothing, is refused\n", stderr);
        failures++;
    }
    unlink(path);
    rmdir(dir);
    return failures;
}

/* Favorite channels: the device id check and the request a POST becomes. */
static int favorites_cases(void) {
    char out[1024], small[64], msg[256];
    const char *body =
        "{\"logos\":[\"QUJD\"],\"etag\":\"\\\"e-1\\\"\",\"deviceId\":\"555\","
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    const char *want =
        "{\"id\":\"r1\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\",\"etag\":\"\\\"e-1\\\"\","
        "\"logoFiles\":[\"/var/volatile/codex-favorite-logo-7-0.png\",\"/var/volatile/codex-favorite-logo-7-1.png\"],"
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    int failures = 0, n;
    if (!favorites_device_ok("555") || !favorites_device_ok("123456789012") || favorites_device_ok("") ||
            favorites_device_ok("1234567890123") || favorites_device_ok("5a") || favorites_device_ok("../5") ||
            favorites_device_ok(NULL)) {
        fputs("FAIL favorites: device ids are 1 to 12 digits\n", stderr);
        failures++;
    }
    n = favorites_commit_request(body, "r1", 7L, 2, out, sizeof(out), msg, sizeof(msg));
    if (n != (int)strlen(want) || strcmp(out, want) != 0) {
        fprintf(stderr, "FAIL favorites: the request keeps etag and positions as sent (%s)\n", out);
        failures++;
    }
    n = favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[]}", "r2", 7L, 0,
        out, sizeof(out), msg, sizeof(msg));
    if (n < 0 || strcmp(out, "{\"id\":\"r2\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\","
            "\"logoFiles\":[],\"positions\":[]}") != 0) {
        fprintf(stderr, "FAIL favorites: no etag and no favorites is a request too (%s)\n", out);
        failures++;
    }
    if (favorites_commit_request("{\"deviceId\":555,\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"5x\",\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":{}}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[{\"name\":\"x\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"etag\":\"open,\\\"positions\\\":[]}", "r",
                7L, 0, out, sizeof(out), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a bad device id, missing, odd or unfinished positions are refused\n", stderr);
        failures++;
    }
    if (favorites_commit_request(body, "r1", 7L, 2, small, sizeof(small), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a request that doesn't fit is refused\n", stderr);
        failures++;
    }
    if (!path_is("/api/favorites?deviceId=5", "/api/favorites") || path_is("/api/favoritesX", "/api/favorites")) {
        fputs("FAIL favorites: route matching\n", stderr);
        failures++;
    }
    return failures;
}

int main(void) {
    const char *ordered =
        "{\"b\":[1,{\"path\":\"a\\/b\",\"face\":\"\\uD83D\\uDE00\"}],"
        "\"a\":1,\"enabled\":true,\"empty\":null}";
    const char *reordered =
        "{\"empty\":null,\"enabled\":true,\"a\":1.0,"
        "\"b\":[1.0,{\"face\":\"\xf0\x9f\x98\x80\",\"path\":\"a/b\"}]}";
    int failures = 0;
    failures += semantic_test_case(
        "object order, escapes, unicode, and number form",
        ordered, reordered, 1);
    failures += semantic_test_case(
        "array order remains significant",
        "{\"items\":[1,2,3]}", "{\"items\":[3,2,1]}", 0);
    failures += semantic_test_case(
        "different nested value",
        "{\"item\":{\"value\":1}}", "{\"item\":{\"value\":2}}", 0);
    failures += semantic_test_case(
        "invalid JSON is not equal",
        "{\"item\":1}", "{\"item\":1", 0);
    if (!is_resource_backup_name("20260726_224354") ||
        is_resource_backup_name("settings_20260726_224354") ||
        is_resource_backup_name("20260726-224354")) {
        fputs("FAIL resource backup retention name filter\n", stderr);
        failures++;
    }
    if (bt_native_code("{\"id\":1,\"code\":200,\"connected\":false}") != 200 ||
        !bt_native_reply_ok("{\"id\":1,\"code\":200}") ||
        bt_native_reply_ok("{\"id\":1,\"code\":505}") ||
        bt_native_code("{\"id\":1}") != -1) {
        fputs("FAIL Bluetooth native response validation\n", stderr);
        failures++;
    }
    {
        char addr[32];
        if (extract_bt_addr_from_text(
                "Connections:\n< ACL 00:00:00:00:00:00 handle 0", addr, sizeof(addr)) ||
            !extract_bt_addr_from_text(
                "Connections:\n< ACL 00:04:4B:72:67:03 handle 1", addr, sizeof(addr)) ||
            strcmp(addr, "00:04:4B:72:67:03") != 0) {
            fputs("FAIL Bluetooth placeholder address filtering\n", stderr);
            failures++;
        }
    }
    {
        const char *stock = "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n";
        const char *probe = TOUCH_PROBE_LINE "\n";
        char with[256], other[256], out[64];
        snprintf(with, sizeof(with), "%s%s", stock, probe);
        snprintf(other, sizeof(other), "%s%s10.0.0.5\tnas\n", stock, probe);
        failures += touch_probe_hosts_case("adds the line when enabled", stock, 1, with);
        failures += touch_probe_hosts_case("adding twice is a no-op", with, 1, with);
        failures += touch_probe_hosts_case("removes the line when disabled", with, 0, stock);
        failures += touch_probe_hosts_case("leaves a stock file alone when disabled", stock, 0, stock);
        failures += touch_probe_hosts_case("keeps other lines and moves ours last", other, 1,
            "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n10.0.0.5\tnas\n" TOUCH_PROBE_LINE "\n");
        failures += touch_probe_hosts_case("ends an unterminated last line",
            "127.0.0.1\tlocalhost", 0, "127.0.0.1\tlocalhost\n");
        if (touch_probe_hosts_text(stock, 1, out, sizeof(out)) != -1) {
            fputs("FAIL Touch sync probe hosts: overflow is refused\n", stderr);
            failures++;
        }
    }
    failures += remote_images_cases();
    failures += favorites_cases();
    if (!path_is("/api/remote-images", "/api/remote-images") ||
            !path_is("/api/remote-images?offset=3", "/api/remote-images") ||
            !path_is("/api/remote-images/image?name=x", "/api/remote-images/image") ||
            !path_is("/api/remote-images/image", "/api/remote-images/image") ||
            path_is("/api/remote-imagesX", "/api/remote-images") ||
            path_is("/api/remote-images/image", "/api/remote-images") ||
            path_is("/api/remote-images/images", "/api/remote-images/image") ||
            path_is("/api/remote-image", "/api/remote-images")) {
        fputs("FAIL remote images: route matching\n", stderr);
        failures++;
    }
    if (failures) return 1;
    puts("PASS semantic JSON, resource backup, Bluetooth native response, Touch sync probe hosts, remote images, favorites and route matching validation");
    return 0;
}
#else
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
    ensure_bt_hid_control_runtime();
    start_bthid_keyboard_runtime();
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
    if (listen(fd, 8) != 0) {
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
#endif
