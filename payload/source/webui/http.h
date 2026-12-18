#ifndef WEBUI_HTTP_H
#define WEBUI_HTTP_H

#include "config_paths.h"

void html(FILE *f, const char *s);
int hexval(char c);
void url_decode(char *s);
void form_value(const char *body, const char *name, char *out, size_t outlen);
void query_value(const char *path, const char *name, char *out, size_t outlen);
int form_checked(const char *body, const char *name);
int content_length(const char *headers);
void send_text(int fd, const char *status, const char *body);
void send_all(int fd, const char *data, size_t len);
int http_get_body(const char *host, const char *path, char **body, size_t max_body, char *err, size_t errlen);
void send_file_download(int fd, const char *path, const char *filename, const char *ctype);
FILE *send_json_start(int fd, const char *status);
/* The Retry-After of this request's 503, when the route knows better than
   the default (a hub that is still starting says how long). One request per
   child, so it lasts for the one answer. 0 puts the default back. */
void http_set_retry_after(int seconds);
void peer_ip_string(int fd, char *out, size_t outlen);
int peer_is_loopback(int fd);
void send_embedded_asset(
    int fd,
    const struct request *req,
    const unsigned char *data,
    unsigned int len,
    const char *content_type
);
int path_is(const char *path, const char *route);
void free_request(struct request *req);
int import_lock_take(void);
int request_is_import_route(const struct request *req);
void request_header_copy(char *dst, size_t size, const char *v, const char *end);
int request_same_origin_json(const struct request *req);
int request_origin_matches_host(const struct request *req);
void send_origin_refused(int fd, const struct request *req);
void send_cross_site_refused(int fd);
int parse_http_request(
    char *buf,
    int n,
    struct request *req,
    int *header_len_out,
    int *content_length_out
);
int read_request(int fd, struct request *req);
void send_payload_too_large(int fd, const struct request *req);
void send_insufficient_memory(int fd, const struct request *req, const char *detail);

#endif /* WEBUI_HTTP_H */
