#include "routes_backup.c"
#include "fuzz_wrappers.h"

int fuzz_validate_import_payload(const char *target, const char *payload, char *msg, size_t msglen) {
    return validate_import_payload(target, payload, msg, msglen);
}

int fuzz_bundle_walk(const char *bundle) {
    const char *root = bundle_members_root(bundle);
    const char *cur = root;
    struct bspan key, val;
    int count = 0;
    while (cur && bundle_next(&cur, &key, &val) && count < 64) {
        size_t decoded_len = 0;
        char *decoded = bundle_decode(&val, &decoded_len);
        if (decoded) {
            size_t b64_len = 0;
            unsigned char *raw = bundle_decode_base64(decoded, decoded_len, &b64_len);
            free(raw);
            free(decoded);
        }
        count++;
    }
    return count;
}
