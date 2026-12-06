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

/* Mirror of hal's capture encoder, so the decoder is tested against the
 * layout hal really emits. hal's edge sampler (0x423250) counts 1500 ns
 * samples: M[k] is a mark's length, S[k] = M[k] + the gap after it (it adds
 * the gap run to the mark's total), and df4 is the bare trailing silence.
 * ir_read (0x423fa4) scales each by 1500/1000 to microseconds and writes
 * [pulse_w, M0, pulses] then S0 M1 S1 ... Mn tail through update_symbol
 * (0x423108): above 0x8000, 0x8000 chunks each followed by a flag word
 * (0 for spaces, 0x8000 for marks), then the remainder. Big-endian, as the
 * MIPS hub stores u16s. */
#define HAL_NS_PER_SAMPLE 1500L

static void hal_put(unsigned char *buf, size_t *n, unsigned v) {
    buf[(*n)++] = (unsigned char)(v >> 8);
    buf[(*n)++] = (unsigned char)v;
}

static void hal_update_symbol(unsigned char *buf, size_t *n, long samples, unsigned flag) {
    long v = (HAL_NS_PER_SAMPLE * samples) / 1000;
    if (v > 0x8000) {
        long left = v;
        unsigned long k;
        do {
            left -= 0x8000;
            hal_put(buf, n, 0x8000);
            hal_put(buf, n, flag);
        } while (left > 0x8000);
        k = (unsigned long)(v - 0x8001) >> 15;
        v = v - 0x8000 - (long)k * 0x8000;
    }
    hal_put(buf, n, (unsigned)v);
}

/* marks[0..nmarks-1] and gaps[0..nmarks-2] in samples, then the tail. */
static size_t hal_encode(unsigned char *buf, long pulse_w, long pulses,
                         const long *marks, const long *gaps, int nmarks, long tail) {
    size_t n = 0;
    int k;
    hal_put(buf, &n, (unsigned)((HAL_NS_PER_SAMPLE * pulse_w) / 1000));
    hal_put(buf, &n, (unsigned)((HAL_NS_PER_SAMPLE * marks[0]) / 1000));
    hal_put(buf, &n, (unsigned)pulses);
    for (k = 0; k + 1 < nmarks; k++) {
        hal_update_symbol(buf, &n, marks[k] + gaps[k], 0);
        hal_update_symbol(buf, &n, marks[k + 1], 0x8000);
    }
    hal_update_symbol(buf, &n, tail, 0);
    return n;
}

static void test_hal_decoder(void) {
    unsigned char cap[256];
    char out[4096];
    size_t n;
    int rc;

    /* An NEC-style frame in 1.5 us samples: 9000 us lead mark (6000
     * samples, 342 pulses of a 38 kHz carrier, first pulse 9 us), 4500 us
     * space, 561 us mark, 1689 us space, 561 us mark, 45000 us tail. hal
     * writes the spaces as 13500 and 2250 (mark included) and splits the
     * tail as [0x8000,0x0000, 0x2FC8]. Carrier: 341 periods over
     * 9000-9 us = 37927 Hz = 0x9427. */
    {
        static const long marks[] = { 6000, 374, 374 };
        static const long gaps[] = { 3000, 1126 };
        n = hal_encode(cap, 6, 342, marks, gaps, 3, 30000);
        rc = hal_timings_to_raw(cap, n, out, sizeof(out));
        checks++;
        if (rc != 0) {
            printf("FAIL hal decoder rc=%d\n", rc);
            failures++;
        } else {
            expect_str("hal NEC-style frame decodes", out,
                "F9427P2328S1194P231S699P231SAFC8");
        }
    }

    /* A long mark and a long space, both split by update_symbol: mark1
     * 40002 us (0x8000,0x8000 then 0x1C42), space1 70002 us, carried as
     * S1 = 110004 us (three 0x8000,0x0000 chunks then 0x2DB4). */
    {
        static const long marks[] = { 600, 26668, 400 };
        static const long gaps[] = { 300, 46668 };
        n = hal_encode(cap, 14, 23, marks, gaps, 3, 3000);
        rc = hal_timings_to_raw(cap, n, out, sizeof(out));
        checks++;
        if (rc != 0) {
            printf("FAIL hal split decoder rc=%d\n", rc);
            failures++;
        } else {
            /* (900-21) us over 22 periods = 25028 Hz = 0x61C4. */
            expect_str("hal split mark and gap decode", out,
                "F61C4P384S1C2P9C42S11172P258S1194");
        }
    }

    /* A space that is not longer than its mark cannot come from hal. */
    {
        unsigned char bad[] = {
            0x00, 0x14, 0x03, 0x84, 0x00, 0x17,
            0x01, 0xC2, 0x03, 0x84, 0x01, 0xC2
        };
        expect_true("space shorter than its mark rejected",
            hal_timings_to_raw(bad, sizeof(bad), out, sizeof(out)) != 0);
        expect_true("even duration count rejected",
            hal_timings_to_raw(bad, sizeof(bad) - 2, out, sizeof(out)) != 0);
    }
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
