#ifndef WEBUI_ASSETS_H
#define WEBUI_ASSETS_H

#include "config_paths.h"

void render_harmony_shell(int fd, const struct request *req);
void send_harmony_shell_css(int fd, const struct request *req);
void send_harmony_shell_js(int fd, const struct request *req);
void send_activity_ui_css(int fd, const struct request *req);
void send_activity_ui_js(int fd, const struct request *req);
void write_remote_skin_jpg_b64(FILE *f);

#endif /* WEBUI_ASSETS_H */
