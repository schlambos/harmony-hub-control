/*
 * Learned-IR capture and store (ha-melodious#30): the ir.cap status envelope
 * must never be stored as a Raw command, and hal's binary timing array must
 * decode to Harmony F...P/S... timing text. Includes the real source; run.sh
 * points DeviceList into a temporary directory. Nothing touches a hub.
 */
/* Keep codex_webui's own main out; the pairing markers stay off the host. */
#define PAIRING_MARKER_DIR "/nonexistent-codex-ir-capture-test/markers"
#define main codex_webui_main
#include "../../payload/source/codex_webui.c"
#undef main

static int failures, checks;

static void expect_true(const char *name, int got) {
    checks++;
    if (!got) {
        printf("FAIL %s: want true, got false\n", name);
        failures++;
    }
}

static void expect_false(const char *name, int got) {
    checks++;
    if (got) {
        printf("FAIL %s: want false, got true\n", name);
        failures++;
    }
}

static void expect_str(const char *name, const char *got, const char *want) {
    checks++;
    if (strcmp(got, want) != 0) {
        printf("FAIL %s\n  want %s\n  got  %s\n", name, want, got);
        failures++;
    }
}

/* The exact Raw value the issue report shows after learning: a status JSON
 * with an id, not timing data. */
#define ISSUE_REPLY "{\"cmd\":\"ir.cap\",\"code\":200,\"id\":\"codex-1796457197-763667-3157\"}"

static void test_status_envelope_is_not_raw(void) {
    expect_false("status envelope is Harmony Raw", is_harmony_raw(ISSUE_REPLY));
    expect_true("status envelope reads empty", capture_reply_is_empty(ISSUE_REPLY));
    expect_true("empty data envelope reads empty", capture_reply_is_empty("{\"data\":{}}"));
    expect_true("no-payload text reads empty", capture_reply_is_empty("IR capture returned no payload."));
    expect_false("real timing text is not empty",
        capture_reply_is_empty("F9460P90SA0P2B8S2B8"));
}

static void test_harmony_raw_gate(void) {
    expect_true("timing text passes", is_harmony_raw("F9460P21ESAA"));
    expect_true("multi-pair passes", is_harmony_raw("F9460P90SA0P2B8S2B8"));
    expect_false("empty fails", is_harmony_raw(""));
    expect_false("status JSON fails", is_harmony_raw(ISSUE_REPLY));
    expect_false("plain words fail", is_harmony_raw("hello"));
    expect_false("keycode fails", is_harmony_raw("G:Toshiba 32 Bit:(0x20DF3AC5)(Repeat)():3"));
}

static void test_analyze_marks_status_empty(void) {
    char mode[16], keycode[512], nec[64], summary[160];
    int protocol_id = 2;
    analyze_capture_storage(ISSUE_REPLY, "", "", "2", mode, sizeof(mode),
        keycode, sizeof(keycode), nec, sizeof(nec), &protocol_id, summary, sizeof(summary));
    expect_str("status envelope analyzes to no mode", mode, "");
}

static void test_hal_decoder(void) {
    /* Header: pulse 0x14=20us, mark 0x384=900us, 23 pulses;
     * then space 0x1C2=450us, mark 0x384, closing space 0x1C2. */
    unsigned char cap[] = {
        0x00, 0x14, 0x03, 0x84, 0x00, 0x17,
        0x01, 0xC2, 0x03, 0x84, 0x01, 0xC2
    };
    char out[4096];
    int rc = hal_timings_to_raw(cap, sizeof(cap), out, sizeof(out));
    checks++;
    if (rc != 0) {
        printf("FAIL hal decoder rc=%d\n", rc);
        failures++;
        return;
    }
    /* (900-20)/22 = 40us -> 1000000/40 = 25000 = 0x61A8. */
    expect_str("hal decoder timing text", out, "F61A8P384S1C2P384S1C2");

    /* A long gap split by update_symbol: 70000us = 0x11170 ->
     * [0x8000,0x0000, 0x8000,0x0000, 0x1170], then a mark and closing gap. */
    {
        unsigned char split[] = {
            0x00, 0x14, 0x03, 0x84, 0x00, 0x17,
            0x80, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x11, 0x70,
            0x03, 0x84, 0x01, 0xC2
        };
        rc = hal_timings_to_raw(split, sizeof(split), out, sizeof(out));
        checks++;
        if (rc != 0) {
            printf("FAIL hal split decoder rc=%d\n", rc);
            failures++;
            return;
        }
        expect_str("hal split gap decodes", out, "F61A8P384S11170P384S1C2");
    }
    expect_true("odd tail rejected",
        hal_timings_to_raw(cap, sizeof(cap) - 2, out, sizeof(out)) != 0);
}

static void test_bin_hex_split(void) {
    char json[512], hex[64];
    int rc = split_bin_hex_reply("{\"code\":200}\nBINHEX:0A00FF\n", json, sizeof(json), hex, sizeof(hex));
    checks++;
    if (rc != 1) {
        printf("FAIL bin-hex split rc=%d\n", rc);
        failures++;
        return;
    }
    expect_str("bin-hex json head", json, "{\"code\":200}");
    expect_str("bin-hex payload", hex, "0A00FF");
    rc = split_bin_hex_reply("{\"code\":200}\n", json, sizeof(json), hex, sizeof(hex));
    checks++;
    if (rc != 0) {
        printf("FAIL plain json split rc=%d\n", rc);
        failures++;
    }
}

static void write_device_list(void) {
    FILE *f = fopen(DEVICE_LIST, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", DEVICE_LIST);
        exit(1);
    }
    fputs("{\"DevicesWithFeatures\":[{\"Device\":{\"Id-\":7001,\"Name\":\"Test\"},\"Commands\":[]}]}", f);
    fclose(f);
}

static void test_store_refuses_status_envelope(void) {
    char msg[512];
    int rc;
    write_device_list();
    rc = add_ir_command("7001", "Learned", "auto", "2", "", "", ISSUE_REPLY, msg, sizeof(msg));
    checks++;
    if (rc == 0) {
        printf("FAIL store accepted the status envelope as a command\n");
        failures++;
    }
    expect_true("refusal says no signal", strstr(msg, "No IR signal") != NULL);
}

static void test_store_accepts_timing_text(void) {
    char msg[512];
    int rc;
    char *raw;
    size_t len = 0;
    write_device_list();
    rc = add_ir_command("7001", "Learned", "auto", "2", "", "", "F61A8P384S1C2P384S1C2",
        msg, sizeof(msg));
    checks++;
    if (rc != 0) {
        printf("FAIL store refused timing text: %s\n", msg);
        failures++;
        return;
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    checks++;
    if (!raw || !strstr(raw, "F61A8P384S1C2P384S1C2")) {
        printf("FAIL stored command lacks the timing text: %s\n", raw ? raw : "(unreadable)");
        failures++;
    }
    free(raw);
}

int main(void) {
    test_harmony_raw_gate();
    test_status_envelope_is_not_raw();
    test_analyze_marks_status_empty();
    test_hal_decoder();
    test_bin_hex_split();
    test_store_refuses_status_envelope();
    test_store_accepts_timing_text();
    if (failures) {
        printf("ir-capture: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    printf("ir-capture: all %d checks passed\n", checks);
    return 0;
}
