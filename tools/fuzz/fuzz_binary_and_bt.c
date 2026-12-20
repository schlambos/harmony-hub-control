/* Fuzz target 6: binary framing (PNG IHDR, HAL IR timings, WebSocket frames) & BT/Switch2 parsers. */
#include "config_paths.h"
#include "routes_remotes.h"
#include "fuzz_wrappers.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    char *buf;
    unsigned long w = 0, h = 0;
    unsigned char mac[6], pid[2];
    char raw_out[8192], json_out[512], hex_out[512];
    char press[128], release[128], err[256], trans[256], resolved[64], msg[256];

    (void)fuzz_png_dimensions(data, size, &w, &h);
    (void)fuzz_hal_timings_to_raw(data, size, raw_out, sizeof(raw_out));

    if (size > 0 && size <= 2048) {
        (void)fuzz_hold_ws_drain(data, size);
    }

    buf = (char *)malloc(size + 1);
    if (!buf) return 0;
    if (size > 0) memcpy(buf, data, size);
    buf[size] = 0;

    /* /dev/null/fuzz-disabled guarantees ENOTDIR before any file write while
       exercising data: prefix stripping, base64 decoding, and PNG validation. */
    (void)stage_png_text(buf, 0, 0, "/dev/null/fuzz-disabled", "icon", msg, sizeof(msg));
    (void)stage_png_text(buf, 240, 320, "/dev/null/fuzz-disabled", "background", msg, sizeof(msg));

    (void)fuzz_split_bin_hex_reply(buf, json_out, sizeof(json_out), hex_out, sizeof(hex_out));
    (void)fuzz_bt_hex_payload_from_input(buf, hex_out, sizeof(hex_out));
    (void)fuzz_bt_keyboard_report_hex(buf, press, sizeof(press), release, sizeof(release), err, sizeof(err));
    fuzz_bt_transliterate_utf8(buf, trans, sizeof(trans));
    (void)fuzz_bt_harmony_resolve_name(buf, resolved, sizeof(resolved));
    (void)fuzz_switch2_parse_mac(buf, mac);
    (void)fuzz_switch2_parse_pid(buf, pid);

    free(buf);
    return 0;
}
