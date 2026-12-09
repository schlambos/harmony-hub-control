#ifndef WEBUI_AUTH_H
#define WEBUI_AUTH_H

#include "config_paths.h"

int safe_auth_field(const char *s, int allow_colon);
void load_webui_auth(struct webui_auth_config *cfg);
int save_webui_auth(const struct webui_auth_config *cfg);
int webui_auth_is_enabled(void);
int base64_decode_text(const char *in, char *out, size_t outlen);
void base64_encode_text(const char *in, char *out, size_t outlen);
int webui_auth_ok(const struct request *req);
void send_auth_required(int fd);

#endif /* WEBUI_AUTH_H */
