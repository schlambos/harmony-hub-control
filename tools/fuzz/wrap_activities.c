#include "routes_activities.c"
#include "fuzz_wrappers.h"

int fuzz_parse_restrictions(const char *data, size_t len, int strict, char *err, size_t errlen) {
    static struct restriction_entry entries[RESTRICTION_MAX_ACTIVITIES];
    memset(entries, 0, sizeof(entries));
    return parse_restrictions(data, len, entries, strict, err, errlen);
}
