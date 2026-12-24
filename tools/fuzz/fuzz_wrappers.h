#ifndef WEBUI_FUZZ_WRAPPERS_H
#define WEBUI_FUZZ_WRAPPERS_H

#include <stddef.h>
#include <stdint.h>

/* routes_activities.c */
int fuzz_parse_restrictions(const char *data, size_t len, int strict, char *err, size_t errlen);
int fuzz_device_screen_rows(const char *body, size_t len);

/* routes_catalog.c */
int fuzz_validate_protocol_object(const char *obj, const char *end, int *id_out, char *name_out, size_t name_len);
int fuzz_parse_catalog_import(const char *body, char *msg, size_t msglen);

/* routes_tv_lan.c */
int fuzz_parse_ha_states_array(const char *raw, char *msg, size_t msglen);

/* ble.c */
int fuzz_switch2_parse_mac(const char *text, unsigned char out[6]);
int fuzz_switch2_parse_pid(const char *text, unsigned char out[2]);

/* routes_backup.c */
int fuzz_validate_import_payload(const char *target, const char *payload, char *msg, size_t msglen);
int fuzz_bundle_walk(const char *bundle);

/* routes_remotes.c */
int fuzz_remote_image_name_ok(const char *name);
int fuzz_png_dimensions(const unsigned char *d, size_t len, unsigned long *w, unsigned long *h);

/* routes_ir.c */
int fuzz_safe_remotecentral_path(const char *path);
void fuzz_normalize_remotecentral_path(char *path);
int fuzz_hold_id_valid(const char *id);
int fuzz_hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen);
int fuzz_split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen);
int fuzz_hold_ws_drain(const uint8_t *data, size_t size);

/* routes_pairing.c */
int fuzz_pairing_marker_path(char *path, size_t len, const char *device_id);
int fuzz_pairing_host_allowed(const char *host);
int fuzz_register_fill(const char *tpl, const char *ip, const char *cid,
                       const char *cname, const char *auth, char *out, size_t len);
int fuzz_register_url_parts(const char *url_tpl, int *port, char *path, size_t path_len);
int fuzz_register_headers(const char *tpl, const char *ip, const char *cid,
                          const char *cname, const char *auth, char *out, size_t len);
int fuzz_ssdp_answer_match(char *buf, const char *search, const char *udn);

/* sysconfig.c */
void fuzz_parse_wpa_quoted(const char *raw, const char *key, char *out, size_t outlen);

/* routes_bt.c */
int fuzz_bt_hex_payload_from_input(const char *s, char *out, size_t outlen);
int fuzz_bt_keyboard_report_hex(const char *input, char *press, size_t presslen,
                                char *release, size_t releaselen, char *err, size_t errlen);
void fuzz_bt_transliterate_utf8(const char *in, char *out, size_t outlen);
int fuzz_bt_harmony_resolve_name(const char *raw, char *out, size_t outlen);

#endif /* WEBUI_FUZZ_WRAPPERS_H */
