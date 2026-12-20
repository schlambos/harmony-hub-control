/* Fuzz target 3: semantic JSON parser, semantic equality, and activity restrictions parser. */
#include "config_paths.h"
#include "semjson.h"
#include "fuzz_wrappers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    struct semantic_json_doc doc;
    char err[192];
    size_t mid = size / 2;
    const char *text = (const char *)data;

    memset(&doc, 0, sizeof(doc));
    if (semantic_json_parse(&doc, text, size) >= 0) {
        free(doc.nodes);
    }

    (void)json_text_matches(text, mid, text + mid, size - mid);
    (void)json_semantically_matches(text, mid, text + mid, size - mid);
    (void)json_semantically_matches(text, size, text, size);
    {
        struct semantic_json_hash h1, h2;
        (void)semantic_json_hash_mem(text, mid, &h1);
        (void)semantic_json_hash_mem(text + mid, size - mid, &h2);
    }

    err[0] = 0;
    (void)fuzz_parse_restrictions(text, size, 0, err, sizeof(err));
    err[0] = 0;
    (void)fuzz_parse_restrictions(text, size, 1, err, sizeof(err));
    return 0;
}
