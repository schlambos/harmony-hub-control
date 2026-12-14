#ifndef WEBUI_ROUTES_BACKUP_H
#define WEBUI_ROUTES_BACKUP_H

#include "config_paths.h"

void send_bundle_download(int fd);
void render_config_ready_json(int fd);
int hub_writer_unavailable(
    int *is_starting,
    int *retry_after_s,
    char *reason_out,
    size_t reason_len,
    char *msg,
    size_t msg_len
);
void handle_api_import(int fd, const struct request *req);
void handle_import(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_BACKUP_H */
