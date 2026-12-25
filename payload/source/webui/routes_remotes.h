#ifndef WEBUI_ROUTES_REMOTES_H
#define WEBUI_ROUTES_REMOTES_H

#include "config_paths.h"

void render_led_json(int fd, const struct request *req);
int hub_night_mode_supported(void);
void render_night_mode_json(int fd);
void render_night_mode_set_json(int fd, const struct request *req);
void render_remotes_json(int fd);
void render_remote_model_set_json(int fd, const struct request *req);
void render_remote_pair_json(int fd, const struct request *req);
void render_multi_remote_json(int fd);
/* For the setup diagnostics: 0 with hal's rf.info reply in out, -1 when the
   radio didn't answer, -2 while a pairing window is open. */
int remotes_snapshot(char *out, size_t outlen);
void remotes_multi_remote_state(int *enabled, int *active);
void send_multi_remote_error(int fd, const char *status, const char *error, const char *field, const char *value);
void render_multi_remote_set_json(int fd, const struct request *req);
void render_remote_unpair_json(int fd, const struct request *req);
void render_remote_background_json(int fd);
void render_remote_image(int fd, const struct request *req, int cacheable);
void render_remote_background_image(int fd, const struct request *req);
int stage_png_text(
    const char *text,
    unsigned long want_w,
    unsigned long want_h,
    const char *path,
    const char *what,
    char *msg,
    size_t msg_len
);
void render_remote_background_set_json(int fd, const struct request *req);
void render_remote_images_json(int fd, const struct request *req);
void render_remote_images_set_json(int fd, const struct request *req);
void render_activity_icon_set_json(int fd, const struct request *req);
int favorites_device_ok(const char *id);
int favorites_commit_request(const char *body, const char *request_id,
        long pid, int logo_count,
        char *out, size_t outlen, char *msg, size_t msg_len);
void render_favorites_json(int fd, const struct request *req);
void render_favorites_set_json(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_REMOTES_H */
