#ifndef WEBUI_ROUTES_PAIRING_H
#define WEBUI_ROUTES_PAIRING_H

#include "config_paths.h"

void pairing_marker_set(const char *device_id, const char *reason, const char *command);
void pairing_marker_clear(const char *device_id, const char *command);
void render_pairing_json(int fd);
const char *device_pairing_kind(const char *device_id);
void render_pairing_start(int fd, const struct request *req);
void render_pairing_finish(int fd, const struct request *req);
void render_pairing_cancel(int fd, const struct request *req);
void render_pairing_find(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_PAIRING_H */
