#include "config_paths.h"
#include "semjson.h"
#include "io.h"

int json_text_matches(
    const char *actual,
    size_t actual_len,
    const char *expected,
    size_t expected_len
) {
    size_t actual_pos = 0, expected_pos = 0;
    int in_string = 0, escaped = 0, matches = 1;
    if (!actual || !expected) return 0;
    while (actual_pos < actual_len || expected_pos < expected_len) {
        if (!in_string) {
            while (actual_pos < actual_len &&
                    isspace((unsigned char)actual[actual_pos])) {
                actual_pos++;
            }
            while (expected_pos < expected_len &&
                    isspace((unsigned char)expected[expected_pos])) {
                expected_pos++;
            }
        }
        if (actual_pos >= actual_len || expected_pos >= expected_len) {
            matches = actual_pos >= actual_len && expected_pos >= expected_len;
            break;
        }
        if (actual[actual_pos] != expected[expected_pos]) {
            matches = 0;
            break;
        }
        if (in_string) {
            if (escaped) {
                escaped = 0;
            } else if (actual[actual_pos] == '\\') {
                escaped = 1;
            } else if (actual[actual_pos] == '"') {
                in_string = 0;
            }
        } else if (actual[actual_pos] == '"') {
            in_string = 1;
        }
        actual_pos++;
        expected_pos++;
    }
    return matches;
}


static void semantic_json_skip_space(
    const struct semantic_json_doc *doc,
    size_t *pos
) {
    while (*pos < doc->len &&
            isspace((unsigned char)doc->text[*pos])) {
        (*pos)++;
    }
}

static int semantic_json_add_node(
    struct semantic_json_doc *doc,
    int type,
    size_t start,
    size_t end
) {
    struct semantic_json_node *grown;
    int capacity;
    int index;
    if (doc->node_count >= SEMANTIC_JSON_MAX_NODES) return -1;
    if (doc->node_count == doc->node_capacity) {
        capacity = doc->node_capacity ? doc->node_capacity * 2 : 1024;
        if (capacity > SEMANTIC_JSON_MAX_NODES) {
            capacity = SEMANTIC_JSON_MAX_NODES;
        }
        grown = (struct semantic_json_node *)realloc(
            doc->nodes, (size_t)capacity * sizeof(*grown));
        if (!grown) return -1;
        doc->nodes = grown;
        doc->node_capacity = capacity;
    }
    index = doc->node_count++;
    doc->nodes[index].type = type;
    doc->nodes[index].start = start;
    doc->nodes[index].end = end;
    doc->nodes[index].first_child = -1;
    doc->nodes[index].next_sibling = -1;
    return index;
}

static int semantic_json_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int semantic_json_parse_string(
    struct semantic_json_doc *doc,
    size_t *pos
) {
    size_t content_start, i;
    int index, j;
    char escaped;
    if (*pos >= doc->len || doc->text[*pos] != '"') return -1;
    content_start = ++(*pos);
    while (*pos < doc->len) {
        unsigned char c = (unsigned char)doc->text[*pos];
        if (c == '"') {
            index = semantic_json_add_node(
                doc, SEMANTIC_JSON_STRING, content_start, *pos);
            (*pos)++;
            return index;
        }
        if (c < 0x20) return -1;
        if (c != '\\') {
            (*pos)++;
            continue;
        }
        (*pos)++;
        if (*pos >= doc->len) return -1;
        escaped = doc->text[*pos];
        if (escaped == 'u') {
            if (doc->len - *pos < 5) return -1;
            for (j = 1; j <= 4; j++) {
                if (semantic_json_hex(doc->text[*pos + (size_t)j]) < 0) {
                    return -1;
                }
            }
            *pos += 5;
            continue;
        }
        i = (size_t)(unsigned char)escaped;
        if (!strchr("\"\\/bfnrt", (int)i)) return -1;
        (*pos)++;
    }
    return -1;
}

static int semantic_json_parse_value(
    struct semantic_json_doc *doc,
    size_t *pos,
    int depth
);

static int semantic_json_parse_array(
    struct semantic_json_doc *doc,
    size_t *pos,
    int depth
) {
    int array_index, child, previous = -1;
    if (depth > SEMANTIC_JSON_MAX_DEPTH ||
        *pos >= doc->len || doc->text[*pos] != '[') {
        return -1;
    }
    array_index = semantic_json_add_node(
        doc, SEMANTIC_JSON_ARRAY, *pos, *pos);
    if (array_index < 0) return -1;
    (*pos)++;
    semantic_json_skip_space(doc, pos);
    if (*pos < doc->len && doc->text[*pos] == ']') {
        doc->nodes[array_index].end = ++(*pos);
        return array_index;
    }
    while (*pos < doc->len) {
        child = semantic_json_parse_value(doc, pos, depth + 1);
        if (child < 0) return -1;
        if (previous < 0) {
            doc->nodes[array_index].first_child = child;
        } else {
            doc->nodes[previous].next_sibling = child;
        }
        previous = child;
        semantic_json_skip_space(doc, pos);
        if (*pos < doc->len && doc->text[*pos] == ']') {
            doc->nodes[array_index].end = ++(*pos);
            return array_index;
        }
        if (*pos >= doc->len || doc->text[*pos] != ',') return -1;
        (*pos)++;
        semantic_json_skip_space(doc, pos);
    }
    return -1;
}

static int semantic_json_parse_object(
    struct semantic_json_doc *doc,
    size_t *pos,
    int depth
) {
    int object_index, key, value, previous_value = -1;
    if (depth > SEMANTIC_JSON_MAX_DEPTH ||
        *pos >= doc->len || doc->text[*pos] != '{') {
        return -1;
    }
    object_index = semantic_json_add_node(
        doc, SEMANTIC_JSON_OBJECT, *pos, *pos);
    if (object_index < 0) return -1;
    (*pos)++;
    semantic_json_skip_space(doc, pos);
    if (*pos < doc->len && doc->text[*pos] == '}') {
        doc->nodes[object_index].end = ++(*pos);
        return object_index;
    }
    while (*pos < doc->len) {
        key = semantic_json_parse_string(doc, pos);
        if (key < 0) return -1;
        semantic_json_skip_space(doc, pos);
        if (*pos >= doc->len || doc->text[*pos] != ':') return -1;
        (*pos)++;
        semantic_json_skip_space(doc, pos);
        value = semantic_json_parse_value(doc, pos, depth + 1);
        if (value < 0) return -1;
        if (previous_value < 0) {
            doc->nodes[object_index].first_child = key;
        } else {
            doc->nodes[previous_value].next_sibling = key;
        }
        doc->nodes[key].next_sibling = value;
        previous_value = value;
        semantic_json_skip_space(doc, pos);
        if (*pos < doc->len && doc->text[*pos] == '}') {
            doc->nodes[object_index].end = ++(*pos);
            return object_index;
        }
        if (*pos >= doc->len || doc->text[*pos] != ',') return -1;
        (*pos)++;
        semantic_json_skip_space(doc, pos);
    }
    return -1;
}

static int semantic_json_parse_number(
    struct semantic_json_doc *doc,
    size_t *pos
) {
    size_t start = *pos;
    if (*pos < doc->len && doc->text[*pos] == '-') (*pos)++;
    if (*pos >= doc->len) return -1;
    if (doc->text[*pos] == '0') {
        (*pos)++;
    } else {
        if (doc->text[*pos] < '1' || doc->text[*pos] > '9') return -1;
        while (*pos < doc->len &&
                doc->text[*pos] >= '0' && doc->text[*pos] <= '9') {
            (*pos)++;
        }
    }
    if (*pos < doc->len && doc->text[*pos] == '.') {
        (*pos)++;
        if (*pos >= doc->len ||
            doc->text[*pos] < '0' || doc->text[*pos] > '9') {
            return -1;
        }
        while (*pos < doc->len &&
                doc->text[*pos] >= '0' && doc->text[*pos] <= '9') {
            (*pos)++;
        }
    }
    if (*pos < doc->len &&
            (doc->text[*pos] == 'e' || doc->text[*pos] == 'E')) {
        (*pos)++;
        if (*pos < doc->len &&
                (doc->text[*pos] == '+' || doc->text[*pos] == '-')) {
            (*pos)++;
        }
        if (*pos >= doc->len ||
            doc->text[*pos] < '0' || doc->text[*pos] > '9') {
            return -1;
        }
        while (*pos < doc->len &&
                doc->text[*pos] >= '0' && doc->text[*pos] <= '9') {
            (*pos)++;
        }
    }
    return semantic_json_add_node(
        doc, SEMANTIC_JSON_NUMBER, start, *pos);
}

static int semantic_json_parse_value(
    struct semantic_json_doc *doc,
    size_t *pos,
    int depth
) {
    size_t start;
    if (depth > SEMANTIC_JSON_MAX_DEPTH) return -1;
    semantic_json_skip_space(doc, pos);
    if (*pos >= doc->len) return -1;
    if (doc->text[*pos] == '"') {
        return semantic_json_parse_string(doc, pos);
    }
    if (doc->text[*pos] == '[') {
        return semantic_json_parse_array(doc, pos, depth);
    }
    if (doc->text[*pos] == '{') {
        return semantic_json_parse_object(doc, pos, depth);
    }
    start = *pos;
    if (doc->len - *pos >= 4 &&
            memcmp(doc->text + *pos, "null", 4) == 0) {
        *pos += 4;
        return semantic_json_add_node(
            doc, SEMANTIC_JSON_NULL, start, *pos);
    }
    if (doc->len - *pos >= 5 &&
            memcmp(doc->text + *pos, "false", 5) == 0) {
        *pos += 5;
        return semantic_json_add_node(
            doc, SEMANTIC_JSON_FALSE, start, *pos);
    }
    if (doc->len - *pos >= 4 &&
            memcmp(doc->text + *pos, "true", 4) == 0) {
        *pos += 4;
        return semantic_json_add_node(
            doc, SEMANTIC_JSON_TRUE, start, *pos);
    }
    return semantic_json_parse_number(doc, pos);
}

int semantic_json_parse(
    struct semantic_json_doc *doc,
    const char *text,
    size_t len
) {
    size_t pos = 0;
    int root;
    memset(doc, 0, sizeof(*doc));
    doc->text = text;
    doc->len = len;
    root = semantic_json_parse_value(doc, &pos, 0);
    semantic_json_skip_space(doc, &pos);
    if (root < 0 || pos != len) {
        free(doc->nodes);
        doc->nodes = NULL;
        doc->node_count = 0;
        doc->node_capacity = 0;
        return -1;
    }
    return root;
}

static int semantic_json_string_codepoint(
    const struct semantic_json_doc *doc,
    const struct semantic_json_node *node,
    size_t *pos,
    unsigned long *codepoint
) {
    unsigned char c;
    unsigned long value;
    int digits, hex;
    if (*pos >= node->end) return 0;
    c = (unsigned char)doc->text[(*pos)++];
    if (c == '\\') {
        if (*pos >= node->end) return -1;
        c = (unsigned char)doc->text[(*pos)++];
        switch (c) {
            case '"': *codepoint = '"'; return 1;
            case '\\': *codepoint = '\\'; return 1;
            case '/': *codepoint = '/'; return 1;
            case 'b': *codepoint = '\b'; return 1;
            case 'f': *codepoint = '\f'; return 1;
            case 'n': *codepoint = '\n'; return 1;
            case 'r': *codepoint = '\r'; return 1;
            case 't': *codepoint = '\t'; return 1;
            case 'u':
                if (node->end - *pos < 4) return -1;
                value = 0;
                for (digits = 0; digits < 4; digits++) {
                    hex = semantic_json_hex(doc->text[(*pos)++]);
                    if (hex < 0) return -1;
                    value = (value << 4) | (unsigned long)hex;
                }
                if (value >= 0xd800 && value <= 0xdbff &&
                        node->end - *pos >= 6 &&
                        doc->text[*pos] == '\\' &&
                        doc->text[*pos + 1] == 'u') {
                    size_t low_pos = *pos + 2;
                    unsigned long low = 0;
                    for (digits = 0; digits < 4; digits++) {
                        hex = semantic_json_hex(
                            doc->text[low_pos + (size_t)digits]);
                        if (hex < 0) break;
                        low = (low << 4) | (unsigned long)hex;
                    }
                    if (digits == 4 && low >= 0xdc00 && low <= 0xdfff) {
                        *pos += 6;
                        value = 0x10000 +
                            ((value - 0xd800) << 10) + (low - 0xdc00);
                    }
                }
                *codepoint = value;
                return 1;
            default:
                return -1;
        }
    }
    if (c < 0x80) {
        *codepoint = c;
        return 1;
    }
    if ((c & 0xe0) == 0xc0) {
        digits = 1;
        value = c & 0x1f;
    } else if ((c & 0xf0) == 0xe0) {
        digits = 2;
        value = c & 0x0f;
    } else if ((c & 0xf8) == 0xf0) {
        digits = 3;
        value = c & 0x07;
    } else {
        return -1;
    }
    while (digits--) {
        if (*pos >= node->end) return -1;
        c = (unsigned char)doc->text[(*pos)++];
        if ((c & 0xc0) != 0x80) return -1;
        value = (value << 6) | (unsigned long)(c & 0x3f);
    }
    *codepoint = value;
    return 1;
}

static int semantic_json_strings_equal(
    const struct semantic_json_doc *left,
    int left_index,
    const struct semantic_json_doc *right,
    int right_index
) {
    const struct semantic_json_node *left_node = &left->nodes[left_index];
    const struct semantic_json_node *right_node = &right->nodes[right_index];
    size_t left_pos = left_node->start, right_pos = right_node->start;
    unsigned long left_codepoint, right_codepoint;
    int left_rc, right_rc;
    do {
        left_rc = semantic_json_string_codepoint(
            left, left_node, &left_pos, &left_codepoint);
        right_rc = semantic_json_string_codepoint(
            right, right_node, &right_pos, &right_codepoint);
        if (left_rc != right_rc) return 0;
        if (left_rc < 0) return 0;
        if (left_rc > 0 && left_codepoint != right_codepoint) return 0;
    } while (left_rc > 0);
    return 1;
}

static int semantic_json_numbers_equal(
    const struct semantic_json_doc *left,
    const struct semantic_json_node *left_node,
    const struct semantic_json_doc *right,
    const struct semantic_json_node *right_node
) {
    char left_number[128], right_number[128];
    char *left_end, *right_end;
    size_t left_len = left_node->end - left_node->start;
    size_t right_len = right_node->end - right_node->start;
    double left_value, right_value;
    if (left_len >= sizeof(left_number) ||
        right_len >= sizeof(right_number)) {
        return left_len == right_len &&
            memcmp(left->text + left_node->start,
                right->text + right_node->start, left_len) == 0;
    }
    memcpy(left_number, left->text + left_node->start, left_len);
    left_number[left_len] = 0;
    memcpy(right_number, right->text + right_node->start, right_len);
    right_number[right_len] = 0;
    errno = 0;
    left_value = strtod(left_number, &left_end);
    if (errno != 0 || left_end != left_number + left_len) return 0;
    errno = 0;
    right_value = strtod(right_number, &right_end);
    if (errno != 0 || right_end != right_number + right_len) return 0;
    return left_value == right_value;
}

static int semantic_json_nodes_equal(
    const struct semantic_json_doc *left,
    int left_index,
    const struct semantic_json_doc *right,
    int right_index,
    int depth
) {
    const struct semantic_json_node *left_node = &left->nodes[left_index];
    const struct semantic_json_node *right_node = &right->nodes[right_index];
    int left_child, right_child, right_key, left_pairs, right_pairs;
    int found;
    if (depth > SEMANTIC_JSON_MAX_DEPTH ||
        left_node->type != right_node->type) {
        return 0;
    }
    switch (left_node->type) {
        case SEMANTIC_JSON_NULL:
        case SEMANTIC_JSON_FALSE:
        case SEMANTIC_JSON_TRUE:
            return 1;
        case SEMANTIC_JSON_NUMBER:
            return semantic_json_numbers_equal(
                left, left_node, right, right_node);
        case SEMANTIC_JSON_STRING:
            return semantic_json_strings_equal(
                left, left_index, right, right_index);
        case SEMANTIC_JSON_ARRAY:
            left_child = left_node->first_child;
            right_child = right_node->first_child;
            while (left_child >= 0 && right_child >= 0) {
                if (!semantic_json_nodes_equal(
                        left, left_child, right, right_child, depth + 1)) {
                    return 0;
                }
                left_child = left->nodes[left_child].next_sibling;
                right_child = right->nodes[right_child].next_sibling;
            }
            return left_child < 0 && right_child < 0;
        case SEMANTIC_JSON_OBJECT:
            left_pairs = 0;
            left_child = left_node->first_child;
            while (left_child >= 0) {
                left_pairs++;
                left_child = left->nodes[
                    left->nodes[left_child].next_sibling].next_sibling;
            }
            right_pairs = 0;
            right_child = right_node->first_child;
            while (right_child >= 0) {
                right_pairs++;
                right_child = right->nodes[
                    right->nodes[right_child].next_sibling].next_sibling;
            }
            if (left_pairs != right_pairs) return 0;
            left_child = left_node->first_child;
            while (left_child >= 0) {
                int left_value = left->nodes[left_child].next_sibling;
                found = 0;
                right_key = right_node->first_child;
                while (right_key >= 0) {
                    int right_value = right->nodes[right_key].next_sibling;
                    if (semantic_json_strings_equal(
                            left, left_child, right, right_key) &&
                        semantic_json_nodes_equal(
                            left, left_value, right, right_value, depth + 1)) {
                        found = 1;
                        break;
                    }
                    right_key = right->nodes[right_value].next_sibling;
                }
                if (!found) return 0;
                left_child = left->nodes[left_value].next_sibling;
            }
            return 1;
        default:
            return 0;
    }
}

#define SJ_STREAM_THRESHOLD 65536

struct sj_reader {
    FILE *fp;
    const unsigned char *mem;
    size_t mem_len;
    size_t mem_pos;
    unsigned char buf[4096];
    size_t buf_pos;
    size_t buf_len;
    size_t total_read;
    size_t max_len;
    int io_err;
};

static uint64_t sj_mix64(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static void sj_hash_step(struct semantic_json_hash *h, uint64_t v) {
    h->h1 = sj_mix64(h->h1 ^ v);
    h->h2 = sj_mix64(h->h2 + v + UINT64_C(0x517cc1b727220a95));
}

static int sj_fill(struct sj_reader *r, size_t need) {
    if (!r->fp) return (r->mem_len - r->mem_pos) >= need;
    if ((r->buf_len - r->buf_pos) >= need) return 1;
    if (r->io_err) return 0;
    if (r->buf_pos > 0) {
        size_t rem = r->buf_len - r->buf_pos;
        if (rem > 0) memmove(r->buf, r->buf + r->buf_pos, rem);
        r->buf_len = rem;
        r->buf_pos = 0;
    }
    while (r->buf_len < need) {
        size_t room = sizeof(r->buf) - r->buf_len;
        size_t got = fread(r->buf + r->buf_len, 1, room, r->fp);
        if (ferror(r->fp)) {
            r->io_err = 1;
            return 0;
        }
        if (got == 0) break;
        if (got > r->max_len - r->total_read) {
            r->io_err = 1;
            return 0;
        }
        r->total_read += got;
        r->buf_len += got;
    }
    return (r->buf_len - r->buf_pos) >= need;
}

static int sj_peek(struct sj_reader *r, size_t off) {
    if (!r->fp) {
        if (off >= r->mem_len - r->mem_pos) return -1;
        return (int)r->mem[r->mem_pos + off];
    }
    if (!sj_fill(r, off + 1)) return -1;
    return (int)r->buf[r->buf_pos + off];
}

static void sj_consume(struct sj_reader *r, size_t count) {
    if (!r->fp) {
        r->mem_pos += count;
    } else {
        r->buf_pos += count;
    }
}

static int sj_getc(struct sj_reader *r) {
    int c = sj_peek(r, 0);
    if (c >= 0) sj_consume(r, 1);
    return c;
}

static void sj_skip_space(struct sj_reader *r) {
    for (;;) {
        int c = sj_peek(r, 0);
        if (c < 0 || !isspace((unsigned char)c)) break;
        sj_consume(r, 1);
    }
}

static int sj_hex4(struct sj_reader *r, size_t off, unsigned long *out) {
    unsigned long v = 0;
    int i;
    for (i = 0; i < 4; i++) {
        int c = sj_peek(r, off + (size_t)i);
        int d = c >= 0 ? semantic_json_hex((char)c) : -1;
        if (d < 0) return -1;
        v = (v << 4) | (unsigned long)d;
    }
    *out = v;
    return 0;
}

static int sj_hash_string(struct sj_reader *r, struct semantic_json_hash *out) {
    struct semantic_json_hash h;
    uint64_t count = 0;
    if (sj_getc(r) != '"') return -1;
    h.h1 = UINT64_C(0x41a3c5d7e9f1b203);
    h.h2 = UINT64_C(0x42b4d6e8fa02c314);
    for (;;) {
        int c = sj_getc(r);
        unsigned long cp;
        if (c < 0) return -1;
        if (c == '"') {
            sj_hash_step(&h, count);
            *out = h;
            return 0;
        }
        if ((unsigned char)c < 0x20) return -1;
        if (c == '\\') {
            int esc = sj_getc(r);
            if (esc < 0) return -1;
            switch (esc) {
                case '"': cp = '"'; break;
                case '\\': cp = '\\'; break;
                case '/': cp = '/'; break;
                case 'b': cp = '\b'; break;
                case 'f': cp = '\f'; break;
                case 'n': cp = '\n'; break;
                case 'r': cp = '\r'; break;
                case 't': cp = '\t'; break;
                case 'u':
                    if (sj_hex4(r, 0, &cp) != 0) return -1;
                    sj_consume(r, 4);
                    if (cp >= 0xd800 && cp <= 0xdbff &&
                            sj_peek(r, 0) == '\\' && sj_peek(r, 1) == 'u') {
                        unsigned long low = 0;
                        if (sj_hex4(r, 2, &low) == 0 && low >= 0xdc00 && low <= 0xdfff) {
                            sj_consume(r, 6);
                            cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
                        }
                    }
                    break;
                default:
                    return -1;
            }
        } else if (c < 0x80) {
            cp = (unsigned long)c;
        } else {
            int digits;
            if ((c & 0xe0) == 0xc0) {
                digits = 1;
                cp = (unsigned long)(c & 0x1f);
            } else if ((c & 0xf0) == 0xe0) {
                digits = 2;
                cp = (unsigned long)(c & 0x0f);
            } else if ((c & 0xf8) == 0xf0) {
                digits = 3;
                cp = (unsigned long)(c & 0x07);
            } else {
                return -1;
            }
            while (digits--) {
                int cont = sj_getc(r);
                if (cont < 0 || (cont & 0xc0) != 0x80) return -1;
                cp = (cp << 6) | (unsigned long)(cont & 0x3f);
            }
        }
        sj_hash_step(&h, (uint64_t)cp);
        count++;
    }
}

static int sj_hash_number(struct sj_reader *r, struct semantic_json_hash *out) {
    char buf[128];
    struct semantic_json_hash fallback;
    size_t len = 0;
    int overflow = 0, c;
    fallback.h1 = UINT64_C(0x51789abcdef01234);
    fallback.h2 = UINT64_C(0x5289abcdef012345);
    c = sj_peek(r, 0);
    if (c == '-') {
        sj_consume(r, 1);
        buf[len++] = '-';
        sj_hash_step(&fallback, (uint64_t)'-');
        c = sj_peek(r, 0);
    }
    if (c < 0) return -1;
    if (c == '0') {
        sj_consume(r, 1);
        buf[len++] = '0';
        sj_hash_step(&fallback, (uint64_t)'0');
    } else {
        if (c < '1' || c > '9') return -1;
        while ((c = sj_peek(r, 0)) >= '0' && c <= '9') {
            sj_consume(r, 1);
            if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
            else overflow = 1;
            sj_hash_step(&fallback, (uint64_t)c);
        }
    }
    if (sj_peek(r, 0) == '.') {
        sj_consume(r, 1);
        if (len + 1 < sizeof(buf)) buf[len++] = '.';
        else overflow = 1;
        sj_hash_step(&fallback, (uint64_t)'.');
        c = sj_peek(r, 0);
        if (c < '0' || c > '9') return -1;
        while ((c = sj_peek(r, 0)) >= '0' && c <= '9') {
            sj_consume(r, 1);
            if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
            else overflow = 1;
            sj_hash_step(&fallback, (uint64_t)c);
        }
    }
    c = sj_peek(r, 0);
    if (c == 'e' || c == 'E') {
        sj_consume(r, 1);
        if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
        else overflow = 1;
        sj_hash_step(&fallback, (uint64_t)c);
        c = sj_peek(r, 0);
        if (c == '+' || c == '-') {
            sj_consume(r, 1);
            if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
            else overflow = 1;
            sj_hash_step(&fallback, (uint64_t)c);
            c = sj_peek(r, 0);
        }
        if (c < '0' || c > '9') return -1;
        while ((c = sj_peek(r, 0)) >= '0' && c <= '9') {
            sj_consume(r, 1);
            if (len + 1 < sizeof(buf)) buf[len++] = (char)c;
            else overflow = 1;
            sj_hash_step(&fallback, (uint64_t)c);
        }
    }
    if (overflow) {
        sj_hash_step(&fallback, UINT64_C(0xdeadbeef));
        *out = fallback;
        return 0;
    }
    buf[len] = 0;
    {
        char *end = NULL;
        double val;
        uint64_t bits = 0;
        errno = 0;
        val = strtod(buf, &end);
        if (errno != 0 || end != buf + len) return -1;
        if (val == 0.0) val = 0.0;
        memcpy(&bits, &val, sizeof(bits));
        out->h1 = sj_mix64(bits ^ UINT64_C(0x5a5a5a5a5a5a5a5a));
        out->h2 = sj_mix64(bits + UINT64_C(0xa5a5a5a5a5a5a5a5));
        return 0;
    }
}

static int sj_hash_value(struct sj_reader *r, int depth, struct semantic_json_hash *out);

static int sj_hash_array(struct sj_reader *r, int depth, struct semantic_json_hash *out) {
    struct semantic_json_hash h;
    uint64_t count = 0;
    if (depth > SEMANTIC_JSON_MAX_DEPTH || sj_getc(r) != '[') return -1;
    h.h1 = UINT64_C(0x61c8864680b583eb);
    h.h2 = UINT64_C(0x62d9975791c694fc);
    sj_skip_space(r);
    if (sj_peek(r, 0) == ']') {
        sj_consume(r, 1);
        sj_hash_step(&h, 0);
        *out = h;
        return 0;
    }
    for (;;) {
        struct semantic_json_hash elem;
        int c;
        if (sj_hash_value(r, depth + 1, &elem) != 0) return -1;
        sj_hash_step(&h, elem.h1);
        sj_hash_step(&h, elem.h2);
        count++;
        sj_skip_space(r);
        c = sj_getc(r);
        if (c == ']') {
            sj_hash_step(&h, count);
            *out = h;
            return 0;
        }
        if (c != ',') return -1;
        sj_skip_space(r);
    }
}

static int sj_hash_object(struct sj_reader *r, int depth, struct semantic_json_hash *out) {
    uint64_t sum1 = 0, xor1 = 0, sum2 = 0, xor2 = 0, count = 0;
    if (depth > SEMANTIC_JSON_MAX_DEPTH || sj_getc(r) != '{') return -1;
    sj_skip_space(r);
    if (sj_peek(r, 0) == '}') {
        sj_consume(r, 1);
        out->h1 = sj_mix64(UINT64_C(0x7100000000000001));
        out->h2 = sj_mix64(UINT64_C(0x7200000000000002));
        return 0;
    }
    for (;;) {
        struct semantic_json_hash kh, vh;
        uint64_t p1, p2;
        int c;
        if (sj_hash_string(r, &kh) != 0) return -1;
        sj_skip_space(r);
        if (sj_getc(r) != ':') return -1;
        sj_skip_space(r);
        if (sj_hash_value(r, depth + 1, &vh) != 0) return -1;
        p1 = sj_mix64(kh.h1 ^ sj_mix64(vh.h1 + UINT64_C(0x9e3779b97f4a7c15)));
        p2 = sj_mix64(kh.h2 ^ sj_mix64(vh.h2 + UINT64_C(0xbf58476d1ce4e5b9)));
        sum1 += p1;
        xor1 ^= p1;
        sum2 += p2;
        xor2 ^= p2;
        count++;
        sj_skip_space(r);
        c = sj_getc(r);
        if (c == '}') {
            out->h1 = sj_mix64(sum1 ^ xor1 ^ count ^ UINT64_C(0x7100000000000001));
            out->h2 = sj_mix64(sum2 + xor2 + count + UINT64_C(0x7200000000000002));
            return 0;
        }
        if (c != ',') return -1;
        sj_skip_space(r);
    }
}

static int sj_match_literal(struct sj_reader *r, const char *lit, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        if (sj_peek(r, i) != (unsigned char)lit[i]) return -1;
    }
    sj_consume(r, n);
    return 0;
}

static int sj_hash_value(struct sj_reader *r, int depth, struct semantic_json_hash *out) {
    int c;
    if (depth > SEMANTIC_JSON_MAX_DEPTH) return -1;
    sj_skip_space(r);
    c = sj_peek(r, 0);
    if (c < 0) return -1;
    if (c == '"') return sj_hash_string(r, out);
    if (c == '[') return sj_hash_array(r, depth, out);
    if (c == '{') return sj_hash_object(r, depth, out);
    if (c == 'n') {
        if (sj_match_literal(r, "null", 4) != 0) return -1;
        out->h1 = sj_mix64(UINT64_C(0x1111111111111111));
        out->h2 = sj_mix64(UINT64_C(0x1212121212121212));
        return 0;
    }
    if (c == 'f') {
        if (sj_match_literal(r, "false", 5) != 0) return -1;
        out->h1 = sj_mix64(UINT64_C(0x2121212121212121));
        out->h2 = sj_mix64(UINT64_C(0x2222222222222222));
        return 0;
    }
    if (c == 't') {
        if (sj_match_literal(r, "true", 4) != 0) return -1;
        out->h1 = sj_mix64(UINT64_C(0x3131313131313131));
        out->h2 = sj_mix64(UINT64_C(0x3232323232323232));
        return 0;
    }
    return sj_hash_number(r, out);
}

static int sj_hash_reader(struct sj_reader *r, struct semantic_json_hash *out) {
    if (sj_hash_value(r, 0, out) != 0) return -1;
    sj_skip_space(r);
    if (sj_peek(r, 0) >= 0 || r->io_err) return -1;
    return 0;
}

int semantic_json_hash_mem(
    const char *text,
    size_t len,
    struct semantic_json_hash *out
) {
    struct sj_reader r;
    if (!text || !out) return -1;
    memset(&r, 0, sizeof(r));
    r.mem = (const unsigned char *)text;
    r.mem_len = len;
    return sj_hash_reader(&r, out);
}

int semantic_json_hash_file(
    const char *path,
    size_t maxlen,
    struct semantic_json_hash *out
) {
    struct sj_reader r;
    FILE *f;
    int rc;
    if (!path || !out) return -1;
    f = fopen(path, "rb");
    if (!f) return -1;
    memset(&r, 0, sizeof(r));
    r.fp = f;
    r.max_len = maxlen;
    rc = sj_hash_reader(&r, out);
    fclose(f);
    return rc;
}

int semantic_json_hash_equal(
    const struct semantic_json_hash *a,
    const struct semantic_json_hash *b
) {
    return a && b && a->h1 == b->h1 && a->h2 == b->h2;
}

int json_semantically_matches(
    const char *actual,
    size_t actual_len,
    const char *expected,
    size_t expected_len
) {
    struct semantic_json_doc actual_doc, expected_doc;
    int actual_root, expected_root, matches = 0;
    if (json_text_matches(actual, actual_len, expected, expected_len)) {
        return 1;
    }
    if (actual_len > SJ_STREAM_THRESHOLD || expected_len > SJ_STREAM_THRESHOLD) {
        struct semantic_json_hash ah, eh;
        if (semantic_json_hash_mem(actual, actual_len, &ah) != 0) return 0;
        if (semantic_json_hash_mem(expected, expected_len, &eh) != 0) return 0;
        return semantic_json_hash_equal(&ah, &eh);
    }
    actual_root = semantic_json_parse(
        &actual_doc, actual, actual_len);
    if (actual_root < 0) return 0;
    expected_root = semantic_json_parse(
        &expected_doc, expected, expected_len);
    if (expected_root >= 0) {
        matches = semantic_json_nodes_equal(
            &actual_doc, actual_root, &expected_doc, expected_root, 0);
        free(expected_doc.nodes);
    }
    free(actual_doc.nodes);
    return matches;
}

int written_resource_matches(const char *path, const char *expected, size_t expected_len) {
    struct stat st;
    if (!path || !expected) return 0;
    if (expected_len > SJ_STREAM_THRESHOLD ||
            (stat(path, &st) == 0 && st.st_size >= 0 &&
             (size_t)st.st_size > SJ_STREAM_THRESHOLD)) {
        struct semantic_json_hash ah, eh;
        if (semantic_json_hash_mem(expected, expected_len, &eh) != 0) return 0;
        if (semantic_json_hash_file(path, MAX_RESOURCE_FILE, &ah) != 0) return 0;
        return semantic_json_hash_equal(&ah, &eh);
    }
    {
        char *actual;
        size_t actual_len = 0;
        int matches;
        actual = read_file_alloc(path, MAX_RESOURCE_FILE, &actual_len);
        if (!actual) return 0;
        matches = json_semantically_matches(
            actual, actual_len, expected, expected_len);
        free(actual);
        return matches;
    }
}

