#include "routes_bt.c"
#include "fuzz_wrappers.h"

int fuzz_bt_hex_payload_from_input(const char *s, char *out, size_t outlen) {
    return bt_hex_payload_from_input(s, out, outlen);
}

int fuzz_bt_keyboard_report_hex(const char *input, char *press, size_t presslen,
                                char *release, size_t releaselen, char *err, size_t errlen) {
    return bt_keyboard_report_hex(input, press, presslen, release, releaselen, err, errlen);
}

void fuzz_bt_transliterate_utf8(const char *in, char *out, size_t outlen) {
    bt_transliterate_utf8(in, out, outlen);
}

int fuzz_bt_harmony_resolve_name(const char *raw, char *out, size_t outlen) {
    char used[3][52] = {"PowerToggle", "VolumeUp", "Home"};
    return bt_harmony_resolve_name(raw, used, 3, out, outlen);
}
