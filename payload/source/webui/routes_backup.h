#ifndef WEBUI_ROUTES_BACKUP_H
#define WEBUI_ROUTES_BACKUP_H

#include "config_paths.h"

void send_bundle_download(int fd);
void render_config_ready_json(int fd);
void handle_api_import(int fd, const struct request *req);
void handle_import(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_BACKUP_H */
