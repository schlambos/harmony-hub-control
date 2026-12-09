#include "sysconfig.c"
#include "fuzz_wrappers.h"

void fuzz_parse_wpa_quoted(const char *raw, const char *key, char *out, size_t outlen) {
    parse_wpa_quoted(raw, key, out, outlen);
}
