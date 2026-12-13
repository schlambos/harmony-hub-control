#ifndef WEBUI_ROUTES_WII_H
#define WEBUI_ROUTES_WII_H

#include "config_paths.h"

void render_wii_cmd_json(int fd, const struct request *req);
void render_wii_discover_json(int fd, const struct request *req);
void render_wii_pair_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_WII_H */
