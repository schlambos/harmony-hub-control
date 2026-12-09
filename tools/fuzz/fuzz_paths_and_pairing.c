/* Fuzz target 5: path validators, pairing templates/SSDP/host allowlist, secret redaction. */
#include "config_paths.h"
#include "io.h"
#include "sysconfig.h"
#include "fuzz_wrappers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *buf, *copy, *redacted;
    char out[512], path[256], hosts_out[2048];
    int port = 0;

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

    (void)fuzz_remote_image_name_ok(buf);
    (void)fuzz_safe_remotecentral_path(buf);
    fuzz_normalize_remotecentral_path(copy);
    (void)fuzz_safe_remotecentral_path(copy);

    (void)safe_run_id(buf);
    (void)fuzz_hold_id_valid(buf);
    (void)fuzz_pairing_marker_path(path, sizeof(path), buf);
    (void)fuzz_pairing_host_allowed(buf);

    (void)fuzz_register_fill(buf, "192.168.1.50", "aa:bb:cc:dd:ee:ff",
                             "HarmonyHub", "Basic dGVzdDp0ZXN0", out, sizeof(out));
    (void)fuzz_register_url_parts(buf, &port, path, sizeof(path));
    (void)fuzz_register_headers(buf, "192.168.1.50", "aa:bb:cc:dd:ee:ff",
                                "HarmonyHub", "Basic dGVzdDp0ZXN0", out, sizeof(out));

    if (size > 0) memcpy(copy, data, size);
    copy[size] = 0;
    (void)fuzz_ssdp_answer_match(copy, "urn:schemas-upnp-org:device:MediaRenderer:1", "uuid:1234-5678");

    redacted = redact_wpa_psk(buf);
    free(redacted);
    redacted = redact_json_password(buf);
    free(redacted);

    (void)touch_probe_hosts_text(buf, 1, hosts_out, sizeof(hosts_out));
    (void)touch_probe_hosts_text(buf, 0, hosts_out, sizeof(hosts_out));
    fuzz_parse_wpa_quoted(buf, "ssid", out, sizeof(out));
    fuzz_parse_wpa_quoted(buf, "psk", out, sizeof(out));

    free(copy);
    free(buf);
    return 0;
}
