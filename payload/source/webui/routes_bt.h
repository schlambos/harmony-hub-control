#ifndef WEBUI_ROUTES_BT_H
#define WEBUI_ROUTES_BT_H

#include "config_paths.h"

int load_bt_inventory(struct bt_inventory *inv);
int safe_bt_addr(const char *s);
int extract_bt_addr_from_text(const char *text, char *out, size_t outlen);
int bt_connection_active(const char *wanted, char *raw, size_t rawlen);
int bt_connection_authenticated(const char *wanted, char *raw, size_t rawlen);
int wait_for_bt_connection(const char *bdaddr, int timeout_seconds, char *raw, size_t rawlen);
void ensure_bt_hid_control_runtime(void);
int bt_keyboard_configured(void);
void start_bthid_keyboard_runtime(void);
void ensure_bt_keyboard_runtime(void);
int load_bt_link_key(const char *bdaddr);
int bt_link_key_present(const char *address);
int repair_engine_bt_pairing_records(void);
void stop_bt_pair_agent(void);
int bt_type_allowed(const char *type);
void read_bthid_profile(char *type, size_t typelen);
void save_bthid_target(const char *type, const char *bdaddr);
void save_bthid_profile(const char *type);
int bt_native_code(const char *reply);
int bt_native_reply_ok(const char *reply);
void render_bluetooth_text_json(int fd, const struct request *req);
void render_bluetooth_text_status_json(int fd);
void render_bluetooth_call_json(int fd, const struct request *req);
void handle_bt_device(int fd, const struct request *req);
void handle_bt_delete_device(int fd, const struct request *req);
void handle_bt_command(int fd, const struct request *req);
void handle_bt_delete_command(int fd, const struct request *req);
void handle_bt_send_command(int fd, const struct request *req);
void render_bt_saved_command_json(int fd, const struct request *req);
void render_bt_harmony_device_json(int fd, const struct request *req);
void render_bt_webhook_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_BT_H */
