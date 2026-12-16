#ifndef WEBUI_SEMJSON_H
#define WEBUI_SEMJSON_H

#include "config_paths.h"

#ifndef SEMANTIC_JSON_MAX_NODES
#define SEMANTIC_JSON_MAX_NODES 131072
#endif
#ifndef SEMANTIC_JSON_MAX_DEPTH
#define SEMANTIC_JSON_MAX_DEPTH 128
#endif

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

struct semantic_json_hash {
    uint64_t h1;
    uint64_t h2;
};

int semantic_json_hash_mem(
    const char *text,
    size_t len,
    struct semantic_json_hash *out
);
int semantic_json_hash_file(
    const char *path,
    size_t maxlen,
    struct semantic_json_hash *out
);
int semantic_json_hash_equal(
    const struct semantic_json_hash *a,
    const struct semantic_json_hash *b
);
int json_text_matches(
    const char *actual,
    size_t actual_len,
    const char *expected,
    size_t expected_len
);
int semantic_json_parse(
    struct semantic_json_doc *doc,
    const char *text,
    size_t len
);
int json_semantically_matches(
    const char *actual,
    size_t actual_len,
    const char *expected,
    size_t expected_len
);
int written_resource_matches(const char *path, const char *expected, size_t expected_len);

#endif /* WEBUI_SEMJSON_H */
