#ifndef WEBUI_JSON_H
#define WEBUI_JSON_H

#include "config_paths.h"
#include "io.h"

char *json_escape_alloc(const char *s);
int json_string(const char *json, const char *key, char *out, size_t outlen);
int json_int(const char *json, const char *key, int def);
const char *json_top_member(const char *json, const char *key);
int json_top_string(const char *json, const char *key, char *out, size_t outlen);
int json_top_bool(const char *json, const char *key, int def);
int json_top_int(const char *json, const char *key, int def);
int json_bool(const char *json, const char *key, int def);
const char *find_matching_json(const char *open, char opener, char closer);
const char *find_key_range(const char *start, const char *end, const char *key);
int json_string_range(const char *start, const char *end, const char *key, char *out, size_t outlen);
long json_long_range(const char *start, const char *end, const char *key, long def);
int json_bool_range(const char *start, const char *end, const char *key, int def);
int json_has_nonnull_value(const char *start, const char *end, const char *key);
void json_write_string(FILE *f, const char *s);
int sbuf_append_json_escaped(struct sbuf *sb, const char *s);
void json_write_string_strict(FILE *f, const char *s, size_t n);
int json_object_value_span(
    const char *json,
    const char *key,
    const char **start_out,
    size_t *len_out
);
int json_object_value_copy(
    const char *json,
    const char *key,
    char **out,
    size_t *outlen
);
int validate_resource_json(
    const char *raw,
    size_t len,
    const char *array_key,
    char *msg,
    size_t msglen
);
const char *find_top_level_key(const char *obj, const char *end, const char *key);
int json_parse_strict_long(const char *v, const char *end, long *out);
int json_parse_string_val(const char *v, const char *end, char *out, size_t outlen);
int validate_json_balanced(const char *start, const char *end);
int json_array_has_object(const char *arr, const char *arr_end);
int json_plain_string_in(const char *start, const char *end, const char *key,
        const char **v, const char **v_end);
const char *json_string_close(const char *p);

#endif /* WEBUI_JSON_H */
