#ifndef WEBUI_ROUTES_TV_LAN_H
#define WEBUI_ROUTES_TV_LAN_H

#include "config_paths.h"

void render_device_set_json(int fd, const struct request *req, const char *op, const char *label);
void render_ha_devices_json(int fd, const struct request *req);
void render_androidtv_devices_json(int fd, const struct request *req);
void render_xbox_devices_json(int fd, const struct request *req);
void render_xbox_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_switch2_devices_json(int fd, const struct request *req);
void render_webos_devices_json(int fd, const struct request *req);
void render_roku_devices_json(int fd, const struct request *req);
void render_firetv_devices_json(int fd, const struct request *req);
void render_denon_devices_json(int fd, const struct request *req);
void render_heos_devices_json(int fd, const struct request *req);
void render_denon_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_firetv_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_sonos_devices_json(int fd, const struct request *req);
void render_sonos_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_sony_devices_json(int fd, const struct request *req);
void render_sony_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_enigma2_devices_json(int fd, const struct request *req);
void render_enigma2_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_home_control_devices_json(int fd);
void render_home_control_remove_json(int fd, const struct request *req);
void render_home_control_restore_json(int fd, const struct request *req);
void render_switch2_cmd_json(int fd, const struct request *req);
void render_wol_devices_json(int fd, const struct request *req);
void render_wol_cmd_json(int fd, const struct request *req);
void render_androidtv_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_androidtv_inputs_get(int fd, const struct request *req);
void render_androidtv_inputs_set(int fd, const struct request *req);
void render_androidtv_presets(int fd);
void render_webos_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_roku_proxy(int fd, const struct request *req, const char *method, const char *path);
void render_samsung_proxy(int fd, const struct request *req, const char *method, const char *path);
void read_ha_state_snapshot(
    long *out_version,
    int *out_stale,
    char **out_states,
    size_t *out_states_len
);
void render_ha_state_post_json(int fd, const struct request *req);
void render_ha_state_get_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_TV_LAN_H */
