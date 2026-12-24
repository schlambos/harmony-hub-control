#include "ble.c"

int fuzz_switch2_parse_mac(const char *text, unsigned char out[6]) {
    return switch2_parse_mac(text, out);
}

int fuzz_switch2_parse_pid(const char *text, unsigned char out[2]) {
    return switch2_parse_pid(text, out);
}
