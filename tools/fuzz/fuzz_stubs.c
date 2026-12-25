/* Weak no-op stubs for non-parser webui modules (assets, html_legacy, proc,
   engine, cross-route calls) so standalone fuzz targets compile quickly without
   linking embedded assets or spawning hub commands / network I/O. */
#include "config_paths.h"
#include "assets.h"
#include "auth.h"
#include "engine.h"
#include "html_legacy.h"
#include "hub_broker.h"
#include "http.h"
#include "hub_ltcp.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_activities.h"
#include "routes_backup.h"
#include "routes_bt.h"
#include "routes_catalog.h"
#include "routes_ir.h"
#include "routes_network.h"
#include "routes_pairing.h"
#include "routes_remotes.h"
#include "routes_tv_lan.h"
#include "semjson.h"
#include "sysconfig.h"
#include "sysread.h"

#define FUZZ_WEAK __attribute__((weak))

/* assets.h */
FUZZ_WEAK void render_harmony_shell(int fd, const struct request *req) { (void)fd; (void)req; }
FUZZ_WEAK void send_harmony_shell_css(int fd, const struct request *req) { (void)fd; (void)req; }
FUZZ_WEAK void send_harmony_shell_js(int fd, const struct request *req) { (void)fd; (void)req; }
FUZZ_WEAK void send_activity_ui_css(int fd, const struct request *req) { (void)fd; (void)req; }
FUZZ_WEAK void send_activity_ui_js(int fd, const struct request *req) { (void)fd; (void)req; }
FUZZ_WEAK void write_remote_skin_jpg_b64(FILE *f) { (void)f; }

/* html_legacy.h */
FUZZ_WEAK void render_page(int fd, const char *message) { (void)fd; (void)message; }
FUZZ_WEAK void render_message(int fd, const char *status, const char *message) { (void)fd; (void)status; (void)message; }

/* proc.h */
FUZZ_WEAK void shell_escape_single(const char *s, char *out, size_t outlen) {
    if (out && outlen) snprintf(out, outlen, "%s", s ? s : "");
}
FUZZ_WEAK int run_cmd(const char *cmd, char *out, size_t outlen) {
    (void)cmd; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms) {
    (void)cmd; (void)timeout_ms; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int load_hub_id(char *hub_id, size_t hub_id_len) {
    if (hub_id && hub_id_len) snprintf(hub_id, hub_id_len, "fuzz-hub");
    return 0;
}
FUZZ_WEAK int harmony_hbus_call(const char *command, const char *params, char *reply, size_t reply_len) {
    (void)command; (void)params; if (reply && reply_len) reply[0] = 0; return -1;
}
FUZZ_WEAK int hub_engine_call(const char *hub_id, const char *command, const char *params, char *reply, size_t reply_len) {
    (void)hub_id; (void)command; (void)params; if (reply && reply_len) reply[0] = 0; return -1;
}
FUZZ_WEAK int hub_engine_call_helper(const char *hub_id, const char *command, const char *params, char *reply, size_t reply_len) {
    (void)hub_id; (void)command; (void)params; if (reply && reply_len) reply[0] = 0; return -1;
}
FUZZ_WEAK int spawn_detached(const char *cmd) { (void)cmd; return -1; }
FUZZ_WEAK int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen) {
    (void)cmd_name; (void)params_json; (void)timeout; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int run_hal_json_binary_sequence(const char *cmd_name, const char *params_json, const char *sequence, int timeout, int gap_ms, int press_ms, char *out, size_t outlen) {
    (void)cmd_name; (void)params_json; (void)sequence; (void)timeout; (void)gap_ms; (void)press_ms;
    if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int run_hal_long_call(const char *cmd_name, const char *params_json,
                                int timeout_seconds, int bin_hex, char *out, size_t outlen) {
    (void)cmd_name; (void)params_json; (void)timeout_seconds; (void)bin_hex;
    if (out && outlen) out[0] = 0;
    return -1;
}
FUZZ_WEAK int hub_ltcp_once(const char *cmd, const char *data, int timeout,
        const char *payload_hex, char *response, size_t response_len, int bin_hex, long long deadline_ms) {
    (void)cmd; (void)data; (void)timeout; (void)payload_hex; (void)bin_hex; (void)deadline_ms;
    if (response && response_len) response[0] = 0;
    return HUB_LTCP_CONNECT_FAILED;
}
FUZZ_WEAK int file_md5(const char *path, char *out, size_t outlen) {
    (void)path; if (out && outlen) out[0] = 0; return -1;
}

/* hub_broker.h: no broker socket in a fuzz target. */
FUZZ_WEAK int hub_broker_call(unsigned op, unsigned flags, const char *hub_id,
                              const char *cmd, const char *data, const char *aux,
                              int timeout_ms, int gap_ms, int press_ms, char *out, size_t outlen) {
    (void)op; (void)flags; (void)hub_id; (void)cmd; (void)data; (void)aux;
    (void)timeout_ms; (void)gap_ms; (void)press_ms;
    if (out && outlen) out[0] = 0;
    return HUBD_UNAVAILABLE;
}
FUZZ_WEAK int hub_broker_status(char *out, size_t outlen) {
    if (out && outlen) out[0] = 0;
    return HUBD_UNAVAILABLE;
}
FUZZ_WEAK int hub_broker_present(void) { return 0; }

/* engine.h */
FUZZ_WEAK int is_resource_backup_name(const char *name) { (void)name; return 0; }
FUZZ_WEAK void prune_resource_backups(int keep) { (void)keep; }
FUZZ_WEAK int is_settings_backup_name(const char *name) { (void)name; return 0; }
FUZZ_WEAK void prune_settings_backups(int keep) { (void)keep; }
FUZZ_WEAK void request_resource_reload_names(const char *names) { (void)names; }
FUZZ_WEAK void request_resource_reload(void) {}
FUZZ_WEAK void backup_resources(void) {}
FUZZ_WEAK void backup_resources_to(char *dir_out, size_t dir_out_len) {
    if (dir_out && dir_out_len) dir_out[0] = 0;
}
FUZZ_WEAK void backup_settings(void) {}
FUZZ_WEAK void activity_revision(const char *a, size_t al, const char *m, size_t ml, const char *f, size_t fl, char *out, size_t outlen) {
    (void)a; (void)al; (void)m; (void)ml; (void)f; (void)fl;
    if (out && outlen) snprintf(out, outlen, "0");
}
FUZZ_WEAK int offline_writer_lock(void) { return -1; }
FUZZ_WEAK int offline_writer_unavailable(char *msg, size_t msglen, int *retry_after_s) {
    if (msg && msglen) msg[0] = 0; if (retry_after_s) *retry_after_s = 0; return 0;
}
FUZZ_WEAK void send_writer_unavailable(int fd, int why, const char *msg, int retry_after_s) {
    (void)fd; (void)why; (void)msg; (void)retry_after_s;
}
FUZZ_WEAK int offline_writer_request(const char *r, size_t rl, const char *id, char *rep, size_t replen, char *msg, size_t msglen) {
    (void)r; (void)rl; (void)id; if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_writer_request_sized(const char *r, size_t rl, const char *id, char *rep, size_t replen, size_t max_response, char *msg, size_t msglen) {
    (void)r; (void)rl; (void)id; (void)max_response;
    if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_writer_request_timed(const char *r, size_t rl, const char *id, char *rep, size_t replen, size_t max_response, char *msg, size_t msglen, int lock_wait_ms, int answer_wait_ms) {
    (void)r; (void)rl; (void)id; (void)max_response; (void)lock_wait_ms; (void)answer_wait_ms;
    if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_writer_request_locked(const char *r, size_t rl, const char *id, char *rep, size_t replen, char *msg, size_t msglen) {
    (void)r; (void)rl; (void)id; if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_writer_wait_locked(const char *id, char *rep, size_t replen, size_t max_response, char *msg, size_t msglen, int answer_wait_ms) {
    (void)id; (void)max_response; (void)answer_wait_ms;
    if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK void offline_activity_stage_cleanup(void) {}
FUZZ_WEAK int offline_activity_stage_and_submit(const char *a, size_t al, const char *m, size_t ml, const char *f, size_t fl, const char *br, const char *bd, int ac, int mc, int fc, char *rid, size_t ridl, char *msg, size_t msglen) {
    (void)a; (void)al; (void)m; (void)ml; (void)f; (void)fl; (void)br; (void)bd; (void)ac; (void)mc; (void)fc;
    if (rid && ridl) rid[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_activity_commit_locked(const char *a, size_t al, const char *m, size_t ml, const char *f, size_t fl, const char *br, int ac, int mc, int fc, char *rep, size_t replen, char *msg, size_t msglen) {
    (void)a; (void)al; (void)m; (void)ml; (void)f; (void)fl; (void)br; (void)ac; (void)mc; (void)fc;
    if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int offline_activity_commit(const char *a, size_t al, const char *m, size_t ml, const char *f, size_t fl, int ac, int mc, int fc, char *rep, size_t replen, char *msg, size_t msglen) {
    (void)a; (void)al; (void)m; (void)ml; (void)f; (void)fl; (void)ac; (void)mc; (void)fc;
    if (rep && replen) rep[0] = 0; if (msg && msglen) msg[0] = 0; return -1;
}
FUZZ_WEAK int engine_reply_code(const char *reply) {
    return reply ? json_int(reply, "code", 0) : 0;
}
FUZZ_WEAK void write_send_problem(FILE *f, const char *d, const char *c, const char *r, int b) {
    (void)f; (void)d; (void)c; (void)r; (void)b;
}
FUZZ_WEAK int engine_reply_code_or(const char *reply, int missing) {
    int c = engine_reply_code(reply); return c ? c : missing;
}
FUZZ_WEAK int send_result_of(const char *reply) { (void)reply; return SEND_OK; }
FUZZ_WEAK void send_writer_reply(int fd, int rc, const char *rep, const char *msg, const char *fb) {
    (void)fd; (void)rc; (void)rep; (void)msg; (void)fb;
}

/* Cross-module weak stubs for routes/sysconfig/semjson */
FUZZ_WEAK int cloud_value_enabled(const char *raw) {
    return raw && (strcmp(raw, "1") == 0 || strcasecmp(raw, "on") == 0 ||
                   strcasecmp(raw, "true") == 0 || strcasecmp(raw, "enabled") == 0);
}
FUZZ_WEAK int cloud_value_known(const char *raw) {
    if (!raw) return 0;
    return strcmp(raw, "1") == 0 || strcmp(raw, "0") == 0 ||
           strcasecmp(raw, "on") == 0 || strcasecmp(raw, "off") == 0 ||
           strcasecmp(raw, "true") == 0 || strcasecmp(raw, "false") == 0 ||
           strcasecmp(raw, "enabled") == 0 || strcasecmp(raw, "disabled") == 0;
}
FUZZ_WEAK int load_cloud_blocker(void) { return 1; }
FUZZ_WEAK int hub_night_mode_supported(void) { return 0; }
FUZZ_WEAK int ble_daemon_bound(void) { return 0; }
FUZZ_WEAK int ble_try_switch2_wake(const char *b) { (void)b; return 0; }
FUZZ_WEAK int touch_probe_hosts_text(const char *c, int e, char *o, size_t ol) {
    (void)c; (void)e; if (o && ol) o[0] = 0; return 0;
}
FUZZ_WEAK void sync_touch_probe_hosts(int enabled) { (void)enabled; }
FUZZ_WEAK int save_cloud_blocker(int enabled) { (void)enabled; return -1; }
FUZZ_WEAK int safe_tz_value(const char *s, const char *extra, size_t max) {
    (void)s; (void)extra; (void)max; return 1;
}
FUZZ_WEAK int save_timezone(const char *z, const char *p) { (void)z; (void)p; return -1; }
FUZZ_WEAK int normalize_ntp_servers(const char *in, char *out, size_t out_size) {
    (void)in; if (out && out_size) out[0] = 0; return 0;
}
FUZZ_WEAK int save_ntp_servers(const char *s) { (void)s; return -1; }
FUZZ_WEAK void load_mqtt(struct mqtt_config *cfg) { if (cfg) memset(cfg, 0, sizeof(*cfg)); }
FUZZ_WEAK int save_mqtt(const struct mqtt_config *cfg) { (void)cfg; return -1; }
FUZZ_WEAK void load_wifi(struct wifi_config *cfg) { if (cfg) memset(cfg, 0, sizeof(*cfg)); }
FUZZ_WEAK int save_wifi(const struct wifi_config *cfg) { (void)cfg; return -1; }
FUZZ_WEAK char *redact_wpa_psk(const char *raw) { return raw ? strdup(raw) : NULL; }
FUZZ_WEAK char *redact_json_password(const char *raw) { return raw ? strdup(raw) : NULL; }
FUZZ_WEAK char *wifi_payload_with_restored_psk(const char *p) { return p ? strdup(p) : NULL; }
FUZZ_WEAK char *mqtt_payload_with_restored_password(const char *p) { return p ? strdup(p) : NULL; }
FUZZ_WEAK void send_secret_download(int fd, const char *p, const char *fn, const char *ct, int m) {
    (void)fd; (void)p; (void)fn; (void)ct; (void)m;
}
FUZZ_WEAK void trigger_mqtt_discover(void) {}
FUZZ_WEAK int tcp_established(const char *h, int p) { (void)h; (void)p; return 0; }

FUZZ_WEAK int written_resource_matches(const char *p, const char *e, size_t el) { (void)p; (void)e; (void)el; return 0; }

FUZZ_WEAK char *restrictions_backup_text(void) { return NULL; }
FUZZ_WEAK int import_restrictions(const char *payload, int save, char *msg, size_t msglen) {
    (void)payload; (void)save; if (msg && msglen) msg[0] = 0; return -1;
}

FUZZ_WEAK void pairing_marker_set(const char *d, const char *r, const char *c) { (void)d; (void)r; (void)c; }
FUZZ_WEAK void pairing_marker_clear(const char *d, const char *c) { (void)d; (void)c; }
FUZZ_WEAK const char *device_pairing_kind(const char *d) { (void)d; return NULL; }

FUZZ_WEAK int load_bt_inventory(struct bt_inventory *inv) { if (inv) memset(inv, 0, sizeof(*inv)); return 0; }
FUZZ_WEAK int safe_bt_addr(const char *s) { (void)s; return 0; }
FUZZ_WEAK int extract_bt_addr_from_text(const char *t, char *o, size_t ol) { (void)t; if (o && ol) o[0] = 0; return 0; }
FUZZ_WEAK int bt_connection_active(const char *w, char *r, size_t rl) { (void)w; if (r && rl) r[0] = 0; return 0; }
FUZZ_WEAK int bt_connection_authenticated(const char *w, char *r, size_t rl) { (void)w; if (r && rl) r[0] = 0; return 0; }
FUZZ_WEAK int wait_for_bt_connection(const char *b, int t, char *r, size_t rl) { (void)b; (void)t; if (r && rl) r[0] = 0; return 0; }
FUZZ_WEAK void ensure_bt_hid_control_runtime(void) {}
FUZZ_WEAK int bt_keyboard_configured(void) { return 0; }
FUZZ_WEAK void start_bthid_keyboard_runtime(void) {}
FUZZ_WEAK void ensure_bt_keyboard_runtime(void) {}
FUZZ_WEAK int load_bt_link_key(const char *b) { (void)b; return 0; }
FUZZ_WEAK int bt_link_key_present(const char *a) { (void)a; return 0; }
FUZZ_WEAK int repair_engine_bt_pairing_records(void) { return 0; }
FUZZ_WEAK void stop_bt_pair_agent(void) {}
FUZZ_WEAK int bt_type_allowed(const char *t) { (void)t; return 0; }
FUZZ_WEAK void read_bthid_profile(char *t, size_t tl) { if (t && tl) t[0] = 0; }
FUZZ_WEAK void save_bthid_target(const char *t, const char *b) { (void)t; (void)b; }
FUZZ_WEAK void save_bthid_profile(const char *t) { (void)t; }
FUZZ_WEAK int bt_native_code(const char *r) { (void)r; return 0; }
FUZZ_WEAK int bt_native_reply_ok(const char *r) { (void)r; return 0; }

FUZZ_WEAK const struct builtin_protocol BUILTIN_PROTOCOLS[BUILTIN_PROTOCOL_COUNT] = {
    {0, "", ""}, {0, "", ""}, {0, "", ""}, {0, "", ""}, {0, "", ""}, {0, "", ""}, {0, "", ""}
};
FUZZ_WEAK char *protocol_list_cache = NULL;
FUZZ_WEAK void scan_command_array(const char *a, const char *ae, int *c, long *m) { (void)a; (void)ae; if (c) *c = 0; if (m) *m = 0; }
FUZZ_WEAK int command_array_has_name(const char *a, const char *ae, const char *n) { (void)a; (void)ae; (void)n; return 0; }
FUZZ_WEAK int command_fragment_has_name(const char *f, const char *n) { (void)f; (void)n; return 0; }
FUZZ_WEAK void scan_ir_resource_stats_from_raw(const char *r, int *dc, int *tc, long *md, long *mc) {
    (void)r; if (dc) *dc = 0; if (tc) *tc = 0; if (md) *md = 0; if (mc) *mc = 0;
}
FUZZ_WEAK int scan_ir_resource_stats(int *dc, int *tc, long *md, long *mc) {
    if (dc) *dc = 0; if (tc) *tc = 0; if (md) *md = 0; if (mc) *mc = 0; return -1;
}
FUZZ_WEAK int load_ir_inventory(struct ir_inventory *inv) { if (inv) memset(inv, 0, sizeof(*inv)); return 0; }
FUZZ_WEAK void destroy_ir_inventory(struct ir_inventory *inv) { (void)inv; }
FUZZ_WEAK int find_ir_device_by_name(const char *n, char *id, size_t idl) { (void)n; if (id && idl) id[0] = 0; return 0; }
FUZZ_WEAK int builtin_protocol_index_by_id(int id) { (void)id; return -1; }
FUZZ_WEAK int builtin_protocol_index_by_name(const char *n) { (void)n; return -1; }
FUZZ_WEAK int protocol_list_has_id(const char *r, int id) { (void)r; (void)id; return 0; }
FUZZ_WEAK int ensure_protocol_object(int id, const char *j) { (void)id; (void)j; return -1; }
FUZZ_WEAK int ensure_builtin_protocol_for_id(int id) { (void)id; return -1; }
FUZZ_WEAK int find_device_command_array(const char *r, const char *d, const char **a, const char **ae) {
    (void)r; (void)d; if (a) *a = NULL; if (ae) *ae = NULL; return 0;
}
FUZZ_WEAK int replace_span(char **pd, size_t *pl, size_t s, size_t e, const char *rep) {
    (void)pd; (void)pl; (void)s; (void)e; (void)rep; return -1;
}
FUZZ_WEAK int protocol_id_in_list(const char *r, const char *n) { (void)r; (void)n; return -1; }
FUZZ_WEAK int extract_keycode_protocol_name(const char *k, char *o, size_t ol) { (void)k; if (o && ol) o[0] = 0; return 0; }
FUZZ_WEAK char *build_ir_command_json(long id, const char *n, const char *m, int pid, const char *c, const char *rc) {
    (void)id; (void)n; (void)m; (void)pid; (void)c; (void)rc; return NULL;
}
FUZZ_WEAK int safe_raw_import_value(const char *s) { (void)s; return 0; }
FUZZ_WEAK int append_text(char **b, size_t *l, size_t *c, const char *t, int cm) {
    (void)b; (void)l; (void)c; (void)t; (void)cm; return -1;
}
FUZZ_WEAK void format_irdb_import_result(char *m, size_t ml, int s, int i, int sk, int r) {
    (void)s; (void)i; (void)sk; (void)r; if (m && ml) m[0] = 0;
}
FUZZ_WEAK void add_missing_protocol_name(char *l, size_t ll, const char *n) { (void)l; (void)ll; (void)n; }
FUZZ_WEAK void format_catalog_missing_protocol_result(char *m, size_t ml, const char *n, int s, int i, int sk, int r) {
    (void)n; (void)s; (void)i; (void)sk; (void)r; if (m && ml) m[0] = 0;
}
FUZZ_WEAK void log_bt_route(const char *e, const char *a, const char *t, const char *b, const char *d) {
    (void)e; (void)a; (void)t; (void)b; (void)d;
}
FUZZ_WEAK int ensure_bt_address_connection(const char *l, const char *a, const char *p, char *d, size_t dl) {
    (void)l; (void)a; (void)p; if (d && dl) d[0] = 0; return -1;
}
FUZZ_WEAK int ensure_ir_bluetooth_connection(const char *id, char *d, size_t dl) {
    (void)id; if (d && dl) d[0] = 0; return -1;
}
FUZZ_WEAK long long hold_now_ms(void) { return 0; }
FUZZ_WEAK int hold_send_all(int fd, const unsigned char *d, size_t l) { (void)fd; (void)d; (void)l; return -1; }
FUZZ_WEAK void read_ha_state_snapshot(long *v, int *s, char **st, size_t *stl) {
    if (v) *v = 0; if (s) *s = 0; if (st) *st = NULL; if (stl) *stl = 0;
}
FUZZ_WEAK int favorites_device_ok(const char *id) { (void)id; return 0; }
FUZZ_WEAK int stage_png_text(const char *t, unsigned long w, unsigned long h, const char *p, const char *wh, char *m, size_t ml) {
    (void)t; (void)w; (void)h; (void)p; (void)wh; if (m && ml) m[0] = 0; return -1;
}

/* sysread.h: the direct reads never run in a fuzz target. */
FUZZ_WEAK int sys_uname_text(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_meminfo_text(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_mounts_text(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_processes_text(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_engine_running(void) { return -1; }
FUZZ_WEAK int sys_ifconfig_text(const char *ifname, char *out, size_t outlen) {
    (void)ifname; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int sys_info_text(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_log_tail(const char *path, int lines, char *out, size_t outlen) {
    (void)path; (void)lines; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int sys_ram_log_sections(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_breadcrumb_section(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_backup_stamp(char *out, size_t outlen) { if (out && outlen) out[0] = 0; return -1; }
FUZZ_WEAK int sys_copy_file(const char *src, const char *dst) { (void)src; (void)dst; return -1; }
FUZZ_WEAK int md5_buffer_hex(const unsigned char *data, size_t len, char *out, size_t outlen) {
    (void)data; (void)len; if (out && outlen) out[0] = 0; return -1;
}
FUZZ_WEAK int md5_file_hex(const char *path, char *out, size_t outlen) {
    (void)path; if (out && outlen) out[0] = 0; return -1;
}
