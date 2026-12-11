#ifndef WEBUI_ROUTES_BLE_H
#define WEBUI_ROUTES_BLE_H

#include "config_paths.h"

/* W7 USB BLE dongle (codex_ble on 127.0.0.1:8098, hci1 only). */
void render_ble_devices_json(int fd, const struct request *req);
void render_ble_proxy(int fd, const struct request *req, const char *method, const char *path);
int ble_daemon_bound(void);
void render_ble_enable_json(int fd);
void render_ble_enable_set_json(int fd, const struct request *req);
int ble_try_switch2_wake(const char *json_body);

#endif /* WEBUI_ROUTES_BLE_H */
