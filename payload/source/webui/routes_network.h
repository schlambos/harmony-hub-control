#ifndef WEBUI_ROUTES_NETWORK_H
#define WEBUI_ROUTES_NETWORK_H

#include "config_paths.h"

void render_usb_eth_json(int fd);
void render_network_overview_json(int fd);
void render_usb_eth_set_json(int fd, const struct request *req);
void render_usb_wifi_json(int fd);
void render_usb_wifi_set_json(int fd, const struct request *req);
void render_matter_eject_json(int fd);
void render_matter_status_json(int fd);

#endif /* WEBUI_ROUTES_NETWORK_H */
