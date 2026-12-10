#include "routes_pairing.c"
#include "fuzz_wrappers.h"

int fuzz_pairing_marker_path(char *path, size_t len, const char *device_id) {
    return pairing_marker_path(path, len, device_id);
}

int fuzz_pairing_host_allowed(const char *host) {
    return pairing_host_allowed(host);
}

int fuzz_register_fill(const char *tpl, const char *ip, const char *cid,
                       const char *cname, const char *auth, char *out, size_t len) {
    struct register_values v;
    v.ip = ip;
    v.client_id = cid;
    v.client_name = cname;
    v.authorization = auth;
    return register_fill(tpl, &v, out, len);
}

int fuzz_register_url_parts(const char *url_tpl, int *port, char *path, size_t path_len) {
    return register_url_parts(url_tpl, port, path, path_len);
}

int fuzz_register_headers(const char *tpl, const char *ip, const char *cid,
                          const char *cname, const char *auth, char *out, size_t len) {
    struct register_values v;
    v.ip = ip;
    v.client_id = cid;
    v.client_name = cname;
    v.authorization = auth;
    return register_headers(tpl, &v, out, len);
}

int fuzz_ssdp_answer_match(char *buf, const char *search, const char *udn) {
    return ssdp_answer_match(buf, search, udn);
}
