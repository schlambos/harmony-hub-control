#include "routes_activities.c"
#include "fuzz_wrappers.h"

int fuzz_parse_restrictions(const char *data, size_t len, int strict, char *err, size_t errlen) {
    static struct restriction_entry entries[RESTRICTION_MAX_ACTIVITIES];
    memset(entries, 0, sizeof(entries));
    return parse_restrictions(data, len, entries, strict, err, errlen);
}

int fuzz_device_screen_rows(const char *body, size_t len) {
    struct semantic_json_doc doc;
    int root, ok;
    root = semantic_json_parse(&doc, body, len);
    ok = root >= 0 && rows_list_ok(&doc, rows_member(&doc, root, "rows"));
    free(doc.nodes);
    return ok;
}
