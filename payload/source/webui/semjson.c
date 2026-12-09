static int json_text_matches(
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

#define SEMANTIC_JSON_MAX_NODES 131072
#define SEMANTIC_JSON_MAX_DEPTH 128

enum semantic_json_type {
    SEMANTIC_JSON_NULL,
    SEMANTIC_JSON_FALSE,
    SEMANTIC_JSON_TRUE,
    SEMANTIC_JSON_NUMBER,
    SEMANTIC_JSON_STRING,
    SEMANTIC_JSON_ARRAY,
    SEMANTIC_JSON_OBJECT
};

struct semantic_json_node {
    int type;
    size_t start;
    size_t end;
    int first_child;
    int next_sibling;
};

struct semantic_json_doc {
    const char *text;
    size_t len;
    struct semantic_json_node *nodes;
    int node_count;
    int node_capacity;
};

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

static int semantic_json_parse(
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

static int json_semantically_matches(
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

static int written_resource_matches(const char *path, const char *expected, size_t expected_len) {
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

