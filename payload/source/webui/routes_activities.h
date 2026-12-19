#ifndef WEBUI_ROUTES_ACTIVITIES_H
#define WEBUI_ROUTES_ACTIVITIES_H

#include "config_paths.h"

void render_device_settings_json(int fd, const struct request *req);
void render_device_state_json(int fd, const struct request *req);
void render_device_state_get_json(int fd);
void render_device_screen_json(int fd, const struct request *req);
void render_activity_config_json(int fd);
void render_activity_state_json(int fd);
void render_activity_run_json(int fd, const struct request *req);
void render_activity_sync_json(int fd);
void render_activity_save_json(int fd, struct request *req);
char *restrictions_backup_text(void);
void send_restrictions_download(int fd);
int import_restrictions(const char *payload, int save, char *msg, size_t msglen);
void render_activity_restrictions_json(int fd);
void render_activity_restrictions_set_json(int fd, const struct request *req);
void render_state_json(int fd, const struct request *req);
void render_sleep_timer_json(int fd);
void render_sleep_timer_set_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_ACTIVITIES_H */
