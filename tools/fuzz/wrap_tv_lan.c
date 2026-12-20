#include "routes_tv_lan.c"
#include "fuzz_wrappers.h"

int fuzz_parse_ha_states_array(const char *raw, char *msg, size_t msglen) {
    const char *arr = NULL;
    size_t arr_len = 0;
    int count = 0;
    return parse_ha_states_array(raw, &arr, &arr_len, &count, msg, msglen);
}

int fuzz_switch2_parse_mac(const char *text, unsigned char out[6]) {
    return switch2_parse_mac(text, out);
}

int fuzz_switch2_parse_pid(const char *text, unsigned char out[2]) {
    return switch2_parse_pid(text, out);
}
