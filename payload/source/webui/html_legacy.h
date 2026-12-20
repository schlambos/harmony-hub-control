#ifndef WEBUI_HTML_LEGACY_H
#define WEBUI_HTML_LEGACY_H

#include "config_paths.h"

void render_page(int fd, const char *message);
void render_message(int fd, const char *status, const char *message);

#endif /* WEBUI_HTML_LEGACY_H */
