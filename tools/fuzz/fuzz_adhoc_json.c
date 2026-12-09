/* Fuzz target 4: ad-hoc JSON scanners, catalog/HA/favorites/bundle/import validators. */
#include "config_paths.h"
#include "json.h"
#include "routes_remotes.h"
#include "fuzz_wrappers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static const char *const IMPORT_TARGETS[] = {
        "bundle", "wifi", "cloud", "bluetooth", "restrictions",
        "devices", "functions", "protocols", "activities", "maps", "mqtt"
    };
    char *buf;
    char out[256], msg[256], fav_out[4096], pname[128];
    char *obj_copy = NULL;
    size_t obj_len = 0, i;
    const char *match;
    int pid = 0;

    buf = (char *)malloc(size + 1);
    if (!buf) return 0;
    if (size > 0) memcpy(buf, data, size);
    buf[size] = 0;

    (void)json_string(buf, "deviceId", out, sizeof(out));
    (void)json_int(buf, "code", -1);
    (void)json_bool(buf, "dryRun", 0);
    (void)json_top_member(buf, "files");
    (void)json_top_string(buf, "deviceId", out, sizeof(out));
    (void)json_top_bool(buf, "remove", 0);
    (void)json_top_int(buf, "version", 0);

    match = find_matching_json(buf, '{', '}');
    if (match) {
        (void)json_string_range(buf, match, "name", out, sizeof(out));
        (void)validate_json_balanced(buf, match);
        (void)fuzz_validate_protocol_object(buf, match, &pid, pname, sizeof(pname));
    } else {
        (void)json_string_range(buf, buf + size, "name", out, sizeof(out));
        (void)validate_json_balanced(buf, buf + size);
        (void)fuzz_validate_protocol_object(buf, buf + size, &pid, pname, sizeof(pname));
    }
    (void)find_matching_json(buf, '[', ']');

    if (json_object_value_copy(buf, "settings", &obj_copy, &obj_len) == 0) {
        free(obj_copy);
        obj_copy = NULL;
    }

    (void)validate_resource_json(buf, size, "Activities", msg, sizeof(msg));
    (void)validate_resource_json(buf, size, "ButtonMaps", msg, sizeof(msg));
    (void)fuzz_parse_catalog_import(buf, msg, sizeof(msg));
    (void)fuzz_parse_ha_states_array(buf, msg, sizeof(msg));
    (void)fuzz_device_screen_rows(buf, size);
    (void)favorites_commit_request(buf, "fuzz-req", 1234L, 2, fav_out, sizeof(fav_out), msg, sizeof(msg));
    (void)fuzz_bundle_walk(buf);

    for (i = 0; i < sizeof(IMPORT_TARGETS) / sizeof(IMPORT_TARGETS[0]); i++) {
        (void)fuzz_validate_import_payload(IMPORT_TARGETS[i], buf, msg, sizeof(msg));
    }

    free(buf);
    return 0;
}
