/* Fuzz target 2: URL decoding, form/query extraction, path matching, NTP & TZ validators. */
#include "config_paths.h"
#include "http.h"
#include "sysconfig.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *buf, *copy;
    char val[512], ntp_out[1024], dyn_key[32];
    size_t key_len = 0;

    buf = (char *)malloc(size + 1);
    copy = (char *)malloc(size + 1);
    if (!buf || !copy) {
        free(buf);
        free(copy);
        return 0;
    }
    if (size > 0) {
        memcpy(buf, data, size);
        memcpy(copy, data, size);
    }
    buf[size] = 0;
    copy[size] = 0;

    url_decode(copy);

    form_value(buf, "payload", val, sizeof(val));
    form_value(buf, "bundle", val, sizeof(val));
    form_value(buf, "ssid", val, sizeof(val));
    form_value(buf, "action", val, sizeof(val));
    (void)form_checked(buf, "apply");
    (void)form_checked(buf, "confirm");

    query_value(buf, "deviceId", val, sizeof(val));
    query_value(buf, "name", val, sizeof(val));
    query_value(buf, "target", val, sizeof(val));

    if (size > 0) {
        key_len = size < sizeof(dyn_key) - 1 ? size : sizeof(dyn_key) - 1;
        memcpy(dyn_key, buf, key_len);
        dyn_key[key_len] = 0;
        form_value(buf, dyn_key, val, sizeof(val));
        query_value(buf, dyn_key, val, sizeof(val));
        (void)path_is(buf, dyn_key);
    }
    (void)path_is(buf, "/api/import");
    (void)path_is(buf, "/api/activity-save");
    (void)path_is(buf, "/export/bundle");

    (void)normalize_ntp_servers(buf, ntp_out, sizeof(ntp_out));
    (void)safe_tz_value(buf, "_+-/", 64);
    (void)safe_tz_value(buf, "<>+-,.:/", 80);

    free(copy);
    free(buf);
    return 0;
}
