#ifndef WEBUI_ROUTES_HTTP_DEVICES_H
#define WEBUI_ROUTES_HTTP_DEVICES_H

#include "config_paths.h"

const char *http_devices_validate(const char *text);
void render_http_devices(int fd, const struct request *req);
void render_http_test(int fd, const struct request *req);
void render_http_command(int fd, const struct request *req);

#endif
