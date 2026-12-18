#include "config_paths.h"
#include "json.h"
#include "io.h"

char *json_escape_alloc(const char *s) {
    size_t need = 3;
    const char *p;
    char *out, *w;
    for (p = s; *p; p++) {
        if (*p == '"' || *p == '\\' || *p == '\n' || *p == '\r' || *p == '\t') need += 2;
        else need++;
    }
    out = (char *)malloc(need);
    if (!out) return NULL;
    w = out;
    *w++ = '"';
    for (p = s; *p; p++) {
        if (*p == '"' || *p == '\\') {
            *w++ = '\\';
            *w++ = *p;
        } else if (*p == '\n') {
            *w++ = '\\'; *w++ = 'n';
        } else if (*p == '\r') {
            *w++ = '\\'; *w++ = 'r';
        } else if (*p == '\t') {
            *w++ = '\\'; *w++ = 't';
        } else {
            *w++ = *p;
        }
    }
    *w++ = '"';
    *w = 0;
    return out;
}

int json_string(const char *json, const char *key, char *out, size_t outlen) {
    char needle[64];
    const char *p;
    char *w = out;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) {
        out[0] = 0;
        return 0;
    }
    p = strchr(p + strlen(needle), ':');
    if (!p) {
        out[0] = 0;
        return 0;
    }
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '"') {
        out[0] = 0;
        return 0;
    }
    p++;
    while (*p && *p != '"' && (size_t)(w - out) + 1 < outlen) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') *w++ = '\n';
            else if (*p == 't') *w++ = '\t';
            else *w++ = *p;
        } else {
            *w++ = *p;
        }
        p++;
    }
    *w = 0;
    return 1;
}

int json_int(const char *json, const char *key, int def) {
    char needle[64];
    const char *p;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return def;
    p = strchr(p + strlen(needle), ':');
    if (!p) return def;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    return atoi(p);
}

/* The value of a top-level member of a JSON object, or NULL: walks the text
 * with string and nesting awareness, so a key of the same name inside a nested
 * object or array, or inside a string, never matches. */
const char *json_top_member(const char *json, const char *key) {
    const char *p = json;
    size_t klen = strlen(key);
    int depth = 0;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '{') return NULL;
    for (; *p; p++) {
        if (*p == '"') {
            const char *start = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            if (!*p) return NULL;
            if (depth == 1 && (size_t)(p - start) == klen && strncmp(start, key, klen) == 0) {
                const char *q = p + 1;
                while (*q && isspace((unsigned char)*q)) q++;
                if (*q == ':') {
                    q++;
                    while (*q && isspace((unsigned char)*q)) q++;
                    return q;
                }
            }
        } else if (*p == '{' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ']') {
            if (--depth == 0) return NULL;
        }
    }
    return NULL;
}

/* A top-level member's value as a plain JSON string (no escapes): 1, with
 * it in out; 0 if the member is missing; -1 if it isn't a plain string or
 * doesn't fit. */
int json_top_string(const char *json, const char *key, char *out, size_t outlen) {
    const char *v = json_top_member(json, key);
    size_t n = 0;
    if (outlen) out[0] = 0;
    if (!v) return 0;
    if (*v != '"') return -1;
    for (v++; *v && *v != '"'; v++) {
        if (*v == '\\' || n + 1 >= outlen) {
            /* Always terminated, even on failure: callers pass stack
               buffers that may hold no NUL at all (B1). */
            if (outlen) out[n] = 0;
            return -1;
        }
        out[n++] = *v;
    }
    if (*v != '"') {
        if (outlen) out[n] = 0;
        return -1;
    }
    out[n] = 0;
    return 1;
}

/* A top-level boolean member: 1, 0, or def when missing or not true/false. */
int json_top_bool(const char *json, const char *key, int def) {
    const char *v = json_top_member(json, key);
    const char *end;
    if (!v) return def;
    if (strncmp(v, "true", 4) == 0) end = v + 4;
    else if (strncmp(v, "false", 5) == 0) end = v + 5;
    else return def;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != ',' && *end != '}') return def;
    return *v == 't';
}

/* A top-level plain-integer member: def when missing, or when it has a
 * fraction, an exponent or anything else after the digits. (json_int() uses
 * atoi() and matches the key anywhere, so 1e1 or 1.5 read as 1, and a nested
 * "slot" could win.) */
int json_top_int(const char *json, const char *key, int def) {
    const char *p = json_top_member(json, key);
    char *end;
    long v;
    if (!p) return def;
    if (*p != '-' && !isdigit((unsigned char)*p)) return def;
    errno = 0;
    v = strtol(p, &end, 10);
    if (end == p || errno != 0 || v < INT_MIN || v > INT_MAX) return def;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end != ',' && *end != '}') return def;
    return (int)v;
}

int json_bool(const char *json, const char *key, int def) {
    char needle[64];
    const char *p;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    p = strstr(json, needle);
    if (!p) return def;
    p = strchr(p + strlen(needle), ':');
    if (!p) return def;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "true", 4) == 0) return 1;
    if (strncmp(p, "false", 5) == 0) return 0;
    return def;
}

const char *find_matching_json(const char *open, char opener, char closer) {
    int depth = 0, in_string = 0, esc = 0;
    const char *p;
    for (p = open; *p; p++) {
        if (in_string) {
            if (esc) esc = 0;
            else if (*p == '\\') esc = 1;
            else if (*p == '"') in_string = 0;
        } else {
            if (*p == '"') in_string = 1;
            else if (*p == opener) depth++;
            else if (*p == closer) {
                depth--;
                if (depth == 0) return p;
            }
        }
    }
    return NULL;
}

const char *find_key_range(const char *start, const char *end, const char *key) {
    char needle[96];
    const char *p = start;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    while (p && (!end || p < end)) {
        p = strstr(p, needle);
        if (!p || (end && p >= end)) return NULL;
        return p;
    }
    return NULL;
}

int json_string_range(const char *start, const char *end, const char *key, char *out, size_t outlen) {
    const char *p = find_key_range(start, end, key);
    char *w = out;
    if (!outlen) return 0;
    out[0] = 0;
    if (!p) return 0;
    p = strchr(p + strlen(key) + 2, ':');
    if (!p || (end && p >= end)) return 0;
    p++;
    while (*p && (!end || p < end) && isspace((unsigned char)*p)) p++;
    if (*p != '"') return 0;
    p++;
    while (*p && (!end || p < end) && *p != '"' && (size_t)(w - out) + 1 < outlen) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n') *w++ = '\n';
            else if (*p == 't') *w++ = '\t';
            else if (*p == 'r') *w++ = '\r';
            else *w++ = *p;
        } else {
            *w++ = *p;
        }
        p++;
    }
    *w = 0;
    return out[0] != 0;
}

long json_long_range(const char *start, const char *end, const char *key, long def) {
    const char *p = find_key_range(start, end, key);
    if (!p) return def;
    p = strchr(p + strlen(key) + 2, ':');
    if (!p || (end && p >= end)) return def;
    p++;
    while (*p && (!end || p < end) && isspace((unsigned char)*p)) p++;
    return strtol(p, NULL, 10);
}

int json_bool_range(const char *start, const char *end, const char *key, int def) {
    const char *p = find_key_range(start, end, key);
    if (!p) return def;
    p = strchr(p + strlen(key) + 2, ':');
    if (!p || (end && p >= end)) return def;
    p++;
    while (*p && (!end || p < end) && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "true", 4) == 0) return 1;
    if (strncmp(p, "false", 5) == 0) return 0;
    return def;
}

int json_has_nonnull_value(const char *start, const char *end, const char *key) {
    const char *p = find_key_range(start, end, key);
    if (!p) return 0;
    p = strchr(p + strlen(key) + 2, ':');
    if (!p || (end && p >= end)) return 0;
    p++;
    while (*p && (!end || p < end) && isspace((unsigned char)*p)) p++;
    return strncmp(p, "null", 4) != 0;
}

void json_write_string(FILE *f, const char *s) {
    fputc('"', f);
    while (*s) {
        if (*s == '"' || *s == '\\') {
            fputc('\\', f);
            fputc(*s, f);
        } else if (*s == '\n') {
            fputs("\\n", f);
        } else if (*s == '\r') {
            fputs("\\r", f);
        } else if (*s == '\t') {
            fputs("\\t", f);
        } else {
            fputc(*s, f);
        }
        s++;
    }
    fputc('"', f);
}

int sbuf_append_json_escaped(struct sbuf *sb, const char *s) {
    while (*s) {
        const char *esc = NULL;
        if (*s == '"' || *s == '\\') {
            if (sbuf_append(sb, "\\", 1) != 0) return -1;
            if (sbuf_append(sb, s, 1) != 0) return -1;
        } else if (*s == '\n') esc = "\\n";
        else if (*s == '\r') esc = "\\r";
        else if (*s == '\t') esc = "\\t";
        else if (sbuf_append(sb, s, 1) != 0) return -1;
        if (esc && sbuf_append(sb, esc, 2) != 0) return -1;
        s++;
    }
    return 0;
}

void json_write_string_strict(FILE *f, const char *s, size_t n) {
    size_t i;
    fputc('"', f);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') {
            fputc('\\', f);
            fputc(c, f);
        } else if (c == '\n') {
            fputs("\\n", f);
        } else if (c == '\r') {
            fputs("\\r", f);
        } else if (c == '\t') {
            fputs("\\t", f);
        } else if (c < 0x20) {
            fprintf(f, "\\u%04x", c);
        } else {
            fputc(c, f);
        }
    }
    fputc('"', f);
}

static const char *find_matching_json_bounded(
    const char *open,
    const char *limit,
    char opener,
    char closer
) {
    int depth = 0, in_string = 0, esc = 0;
    const char *p;
    for (p = open; p < limit; p++) {
        if (in_string) {
            if (esc) esc = 0;
            else if (*p == '\\') esc = 1;
            else if (*p == '"') in_string = 0;
        } else {
            if (*p == '"') in_string = 1;
            else if (*p == opener) depth++;
            else if (*p == closer) {
                depth--;
                if (depth == 0) return p;
            }
        }
    }
    return NULL;
}

int json_object_value_span(
    const char *json,
    const char *key,
    const char **start_out,
    size_t *len_out
) {
    const char *start, *end;
    if (start_out) *start_out = NULL;
    if (len_out) *len_out = 0;
    if (!json || !key || !start_out) return -1;
    start = json_top_member(json, key);
    if (!start || *start != '{') return -1;
    end = find_matching_json(start, '{', '}');
    if (!end) return -1;
    *start_out = start;
    if (len_out) *len_out = (size_t)(end - start) + 1;
    return 0;
}

/* The extra files under /data/resources a full backup carries, by exact
   name: the remote's settings, favourites and content, the capability list,
   the resource index and the remote's custom background images. */
int json_object_value_copy(
    const char *json,
    const char *key,
    char **out,
    size_t *outlen
) {
    const char *start = NULL;
    size_t len = 0;
    char *copy;
    if (out) *out = NULL;
    if (outlen) *outlen = 0;
    if (!json || !key || !out) return -1;
    if (json_object_value_span(json, key, &start, &len) != 0) return -1;
    copy = (char *)malloc(len + 1);
    if (!copy) return -1;
    memcpy(copy, start, len);
    copy[len] = 0;
    *out = copy;
    if (outlen) *outlen = len;
    return 0;
}

int validate_resource_json(
    const char *raw,
    size_t len,
    const char *array_key,
    char *msg,
    size_t msglen
) {
    const char *limit, *start, *end, *array, *array_end, *trail;
    if (!raw || !len || len > MAX_RESOURCE_FILE) {
        snprintf(msg, msglen, "%s is empty or too large.", array_key);
        return -1;
    }
    limit = raw + len;
    start = raw;
    while (start < limit && isspace((unsigned char)*start)) start++;
    if (start >= limit || *start != '{') {
        snprintf(msg, msglen, "%s resource must be a JSON object.", array_key);
        return -1;
    }
    end = find_matching_json_bounded(start, limit, '{', '}');
    if (!end) {
        snprintf(msg, msglen, "%s resource contains unbalanced JSON.", array_key);
        return -1;
    }
    for (trail = end + 1; trail < limit; trail++) {
        if (!isspace((unsigned char)*trail)) {
            snprintf(msg, msglen, "%s resource has trailing data.", array_key);
            return -1;
        }
    }
    array = find_top_level_key(start, end, array_key);
    if (!array) {
        snprintf(msg, msglen, "%s resource is missing its %s array.", array_key, array_key);
        return -1;
    }
    if (*array != '[') {
        snprintf(msg, msglen, "%s must be an array.", array_key);
        return -1;
    }
    array_end = find_matching_json_bounded(array, end, '[', ']');
    if (!array_end || array_end > end) {
        snprintf(msg, msglen, "%s array contains unbalanced JSON.", array_key);
        return -1;
    }
    return 0;
}

const char *find_top_level_key(const char *obj, const char *end, const char *key) {
    const char *q;
    size_t key_len;
    int depth = 0;
    if (!obj || !end || end <= obj || *obj != '{' || !key || !key[0]) return NULL;
    key_len = strlen(key);
    for (q = obj; q <= end; q++) {
        if (*q == '"') {
            const char *s = q + 1;
            const char *kstart = s;
            int esc = 0;
            while (s < end) {
                if (esc) esc = 0;
                else if (*s == '\\') esc = 1;
                else if (*s == '"') break;
                s++;
            }
            if (s >= end || *s != '"') return NULL;
            if (depth == 1 && (size_t)(s - kstart) == key_len &&
                memcmp(kstart, key, key_len) == 0) {
                const char *v = s + 1;
                while (v < end && isspace((unsigned char)*v)) v++;
                if (v < end && *v == ':') {
                    v++;
                    while (v < end && isspace((unsigned char)*v)) v++;
                    return v < end ? v : NULL;
                }
            }
            q = s;
        } else if (*q == '{' || *q == '[') {
            depth++;
        } else if (*q == '}' || *q == ']') {
            depth--;
        }
    }
    return NULL;
}

int json_parse_strict_long(const char *v, const char *end, long *out) {
    const char *p = v;
    char *num_end = NULL;
    long val;
    if (!p || !end || p >= end) return 0;
    if (*p == '-') {
        if (p + 1 >= end || !isdigit((unsigned char)p[1])) return 0;
    } else if (!isdigit((unsigned char)*p)) {
        return 0;
    }
    errno = 0;
    val = strtol(p, &num_end, 10);
    if (errno != 0 || !num_end || num_end == p || num_end > end) return 0;
    if (num_end < end && *num_end != ',' && *num_end != '}' && *num_end != ']' &&
        !isspace((unsigned char)*num_end)) {
        return 0;
    }
    if (out) *out = val;
    return 1;
}

int json_parse_string_val(const char *v, const char *end, char *out, size_t outlen) {
    const char *p = v;
    char *w = out;
    if (!v || !end || v >= end || *v != '"' || !out || !outlen) return 0;
    out[0] = 0;
    p++;
    while (p < end && *p != '"') {
        char ch;
        if (*p == '\\') {
            p++;
            if (p >= end) return 0;
            if (*p == 'n') ch = '\n';
            else if (*p == 't') ch = '\t';
            else if (*p == 'r') ch = '\r';
            else if (*p == '"' || *p == '\\' || *p == '/') ch = *p;
            else return 0;
        } else {
            if ((unsigned char)*p < 0x20 || (unsigned char)*p == 0x7f) return 0;
            ch = *p;
        }
        if ((size_t)(w - out) + 1 >= outlen) return 0;
        *w++ = ch;
        p++;
    }
    if (p >= end || *p != '"') return 0;
    *w = 0;
    return 1;
}

int validate_json_balanced(const char *start, const char *end) {
    char stack[32];
    int depth = 0, in_string = 0;
    const char *p;
    if (!start || !end || end <= start || *start != '{' || *end != '}') return 0;
    if ((size_t)(end - start + 1) > MAX_CATALOG_PROTOCOL_BYTES) return 0;
    for (p = start; p <= end; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == 0x7f) return 0;
        if (in_string) {
            if (c < 0x20) return 0;
            if (c == '\\') {
                p++;
                if (p > end) return 0;
                if (*p == '"' || *p == '\\' || *p == '/' || *p == 'b' ||
                    *p == 'f' || *p == 'n' || *p == 'r' || *p == 't') {
                    continue;
                }
                if (*p == 'u') {
                    if (p + 4 > end) return 0;
                    for (int h = 1; h <= 4; h++) {
                        if (!isxdigit((unsigned char)p[h])) return 0;
                    }
                    p += 4;
                    continue;
                }
                return 0;
            }
            if (c == '"') in_string = 0;
            continue;
        }
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return 0;
        if (c == '"') {
            in_string = 1;
        } else if (c == '{' || c == '[') {
            if (depth >= (int)sizeof(stack)) return 0;
            stack[depth++] = (char)c;
        } else if (c == '}' || c == ']') {
            char expected = (c == '}') ? '{' : '[';
            if (depth <= 0 || stack[depth - 1] != expected) return 0;
            depth--;
            if (depth == 0 && p != end) return 0;
        }
    }
    return !in_string && depth == 0;
}

int json_array_has_object(const char *arr, const char *arr_end) {
    const char *p;
    if (!arr || !arr_end || arr >= arr_end || *arr != '[' || *arr_end != ']') return 0;
    p = arr + 1;
    while (p < arr_end && isspace((unsigned char)*p)) p++;
    return p < arr_end && *p == '{';
}

/* Validate a candidate Harmony IrProtocol object before accepting it for
 * append-only insertion into ProtocolList.json. */
/* The extent of the JSON string value of key inside [start, end): 1 with
   *v (after the opening quote) and *v_end (the closing quote); 0 otherwise.
   Only plain strings (no escapes) count: names and base64 never need any. */
int json_plain_string_in(const char *start, const char *end, const char *key,
        const char **v, const char **v_end) {
    const char *p = find_key_range(start, end, key);
    if (!p) return 0;
    p = strchr(p + strlen(key) + 2, ':');
    if (!p || p >= end) return 0;
    for (p++; p < end && isspace((unsigned char)*p); p++) {}
    if (p >= end || *p != '"') return 0;
    *v = ++p;
    for (; p < end && *p != '"'; p++) {
        if (*p == '\\') return 0;
    }
    if (p >= end) return 0;
    *v_end = p;
    return 1;
}

/* The closing quote of the JSON string that opens at p, or NULL. */
const char *json_string_close(const char *p) {
    if (!p || *p != '"') return NULL;
    for (p++; *p && *p != '"'; p++) {
        if (*p == '\\') {
            if (!p[1]) return NULL;
            p++;
        }
    }
    return *p == '"' ? p : NULL;
}

