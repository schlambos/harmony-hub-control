/*
 * #550 / #288: the Bluetooth step in front of a key press. A key from the
 * app or the web UI goes through POST /api/ir-send (send_ir_command_action_ex),
 * which used to connect any Bluetooth (Transport 32) device itself before it
 * handed the key to the engine: dropping a link the engine owns and
 * connecting it as the hub's saved profile. The physical remote never does
 * that. Includes the real source; the stub hcitool, hciconfig, hal and engine
 * are in run.sh, and every call they get is logged to calls.log / hbus.log.
 * Written against behaviour only, so it builds on both sides of the fix.
 */
#include <unistd.h>
/* write_file_atomic syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void put(const char *name, const char *text) {
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    f = fopen(path, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", path);
        exit(1);
    }
    fputs(text, f);
    fclose(f);
}

static void drop(const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    unlink(path);
}

static const char *get(const char *name) {
    static char buf[16384];
    char path[512];
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    buf[0] = 0;
    f = fopen(path, "r");
    if (!f) return buf;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static void check(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s\n  %s\n", name, detail ? detail : "");
        failures++;
    }
}

/* One scenario's evidence, shown with any failure. */
static char evidence[2048];

static void check_has(const char *name, const char *hay, const char *needle) {
    check(name, strstr(hay, needle) != NULL, evidence);
}

static void check_lacks(const char *name, const char *hay, const char *needle) {
    check(name, strstr(hay, needle) == NULL, evidence);
}

#define FIRE_TV "AA:BB:CC:DD:EE:01"
#define KEYBOARD "AA:BB:CC:DD:EE:02"

/* The Bluetooth page's saved devices (BT_DEVICE_STORE), as routes_bt.c writes
   them: the keyboard box saved as the given type, with one saved command. */
#define STORE(type) "{\"version\":1,\"devices\":[" \
    "{\"id\":\"bt_1730000000_42\",\"name\":\"Keyboard box\",\"type\":\"" type "\",\"bdaddr\":\"" KEYBOARD "\"," \
    "\"commands\":[{\"id\":\"a1\",\"name\":\"Home\",\"delayMs\":35,\"script\":\"tvhome\"}]}]}\n"

static void write_device_list(void) {
    put("DeviceList.json",
        "{\"DevicesWithFeatures\":["
        "{\"Device\":{\"Id-\":201,\"Name\":\"Fire TV\",\"Transport\":32,\"BTAddress\":\"" FIRE_TV "\"},\"Commands\":[]},"
        "{\"Device\":{\"Id-\":202,\"Name\":\"Keyboard box\",\"Transport\":32,\"BTAddress\":\"" KEYBOARD "\"},\"Commands\":[]},"
        "{\"Device\":{\"Id-\":203,\"Name\":\"Zero address\",\"Transport\":32,\"BTAddress\":\"00:00:00:00:00:00\"},\"Commands\":[]},"
        "{\"Device\":{\"Id-\":204,\"Name\":\"No address\",\"Transport\":32},\"Commands\":[]},"
        "{\"Device\":{\"Id-\":401,\"Name\":\"Amp\",\"Transport\":1},\"Commands\":[]}"
        "]}");
}

enum link_state { LINK_NONE, LINK_UNAUTH, LINK_AUTH };

struct scenario {
    enum link_state link;
    const char *link_addr;       /* whose link the radio shows */
    const char *target;          /* BT_TARGET_FILE text, NULL for no file */
    const char *store;           /* BT_DEVICE_STORE text, NULL for no file */
    const char *profile;         /* BT_PROFILE_FILE text, NULL for no file */
    int engine_505;              /* the engine answers 505 */
    int hal_refuses;             /* hal answers 500 to everything */
};

/* Sends DirectionDown to the device and leaves the evidence in `evidence`.
   Returns what send_ir_command_action_ex returned; the engine's answer (or
   the reason nothing was sent) is in out. */
static int press(const char *device_id, const struct scenario *s, char *out, size_t outlen) {
    char con[256];
    int rc;
    drop("calls.log");
    drop("hbus.log");
    drop("ir-events.log");
    con[0] = 0;
    if (s->link == LINK_UNAUTH) {
        snprintf(con, sizeof(con), "\t< ACL %s handle 11 state 1 lm MASTER\n", s->link_addr);
    } else if (s->link == LINK_AUTH) {
        snprintf(con, sizeof(con), "\t< ACL %s handle 11 state 1 lm MASTER AUTH ENCRYPT\n", s->link_addr);
    }
    put("con", con);
    if (s->target) put("bthid_target", s->target); else drop("bthid_target");
    if (s->store) put("bt-devices.json", s->store); else drop("bt-devices.json");
    if (s->profile) put("bthid_profile", s->profile); else drop("bthid_profile");
    if (s->engine_505) put("engine-505", ""); else drop("engine-505");
    if (s->hal_refuses) put("hal-refuses", ""); else drop("hal-refuses");
    out[0] = 0;
    rc = send_ir_command_action_ex(device_id, "DirectionDown", "test", "", out, outlen);
    snprintf(evidence, sizeof(evidence), "device %s, result %d\n  calls: %s\n  engine: %s\n  answer: %s",
        device_id, rc, get("calls.log"), get("hbus.log"), out);
    return rc;
}

/* The key reached the engine: its holdaction for this device and command. */
static int engine_got_the_key(const char *device_id) {
    char want[160];
    snprintf(want, sizeof(want), "\\\"deviceId\\\":\\\"%s\\\",\\\"command\\\":\\\"DirectionDown\\\"", device_id);
    return strstr(get("hbus.log"), "harmony.engine?holdaction") != NULL && strstr(get("hbus.log"), want) != NULL;
}

int main(void) {
    char out[4096];
    struct scenario s;
    int rc;
    const char *calls;

    write_device_list();

    /* -- a Bluetooth device the engine owns (no Melodious keyboard pairing) -- */
    memset(&s, 0, sizeof(s));
    s.link = LINK_NONE;
    s.link_addr = FIRE_TV;
    rc = press("201", &s, out, sizeof(out));
    calls = get("calls.log");
    check_lacks("engine-owned, link down: no hcitool dc", calls, "hcitool dc");
    check_lacks("engine-owned, link down: no bthid.connect (not as btkeyboard, not at all)", calls, "bthid.connect");
    check_lacks("engine-owned, link down: no link key reload", calls, "putkey");
    check("engine-owned, link down: the key still goes to the engine", engine_got_the_key("201") && rc == SEND_OK, evidence);

    s.link = LINK_UNAUTH;
    rc = press("201", &s, out, sizeof(out));
    calls = get("calls.log");
    check_lacks("engine-owned, link up but not authenticated: no hcitool dc", calls, "hcitool dc");
    check_lacks("engine-owned, link up but not authenticated: no bthid.connect", calls, "bthid.connect");
    check("engine-owned, link up but not authenticated: the key still goes to the engine",
        engine_got_the_key("201") && rc == SEND_OK, evidence);

    s.link = LINK_AUTH;
    rc = press("201", &s, out, sizeof(out));
    calls = get("calls.log");
    check_lacks("engine-owned, link up and authenticated: no hcitool dc", calls, "hcitool dc");
    check_lacks("engine-owned, link up and authenticated: no bthid.connect", calls, "bthid.connect");
    check("engine-owned, link up and authenticated: the key goes to the engine",
        engine_got_the_key("201") && rc == SEND_OK, evidence);

    /* The hub's saved profile and target belong to something else: not this
       device's, so never used for it. */
    s.link = LINK_UNAUTH;
    s.target = "type=btkeyboard\nbdaddr=" KEYBOARD "\n";
    s.profile = "type=fire\n";
    rc = press("201", &s, out, sizeof(out));
    calls = get("calls.log");
    check_lacks("another device's saved target: no hcitool dc", calls, "hcitool dc");
    check_lacks("another device's saved target: no bthid.connect", calls, "bthid.connect");
    check("another device's saved target: the key goes to the engine", engine_got_the_key("201") && rc == SEND_OK, evidence);

    /* A saved target that isn't a usable pairing (bad type, bad address) is
       no pairing: the device stays the engine's. */
    s.target = "type=nonsense\nbdaddr=" FIRE_TV "\n";
    s.profile = NULL;
    s.link = LINK_NONE;
    press("201", &s, out, sizeof(out));
    check_lacks("a saved target with an unknown type is not a pairing", get("calls.log"), "bthid.connect");
    s.target = "type=btkeyboard\nbdaddr=not-an-address\n";
    press("201", &s, out, sizeof(out));
    check_lacks("a saved target with no address is not a pairing", get("calls.log"), "bthid.connect");

    /* A press that can't be sent says why: the engine's own words come back. */
    memset(&s, 0, sizeof(s));
    s.link = LINK_NONE;
    s.link_addr = FIRE_TV;
    s.engine_505 = 1;
    rc = press("201", &s, out, sizeof(out));
    check("engine-owned, engine says it can't reach the device: not sent, no Bluetooth call of ours",
        rc != SEND_OK && strstr(get("calls.log"), "bthid.connect") == NULL && strstr(get("calls.log"), "hcitool dc") == NULL, evidence);
    check_has("...and the answer carries the engine's reason", out, "Bluetooth device not reachable");

    /* -- a Melodious keyboard pairing whose saved target is this device ----- */
    memset(&s, 0, sizeof(s));
    s.link = LINK_NONE;
    s.link_addr = KEYBOARD;
    s.target = "type=btkeyboard\nbdaddr=" KEYBOARD "\n";
    s.store = STORE("btkeyboard");
    s.profile = "type=btkeyboard\n";
    rc = press("202", &s, out, sizeof(out));
    calls = get("calls.log");
    check_has("keyboard pairing, link down: connects as the pairing's type", calls,
        "hal bthid.connect {\"type\":\"btkeyboard\",\"bdaddr\":\"" KEYBOARD "\"}");
    check_lacks("keyboard pairing, link down: nothing to drop", calls, "hcitool dc");
    check("keyboard pairing, link down: then the key goes to the engine", engine_got_the_key("202") && rc == SEND_OK, evidence);
    check_has("keyboard pairing, link down: the connect is noted", get("ir-events.log"), "bt_preconnect");

    s.link = LINK_UNAUTH;
    rc = press("202", &s, out, sizeof(out));
    calls = get("calls.log");
    check_has("keyboard pairing, stale link: dropped", calls, "hcitool dc " KEYBOARD);
    check_has("keyboard pairing, stale link: connected as btkeyboard", calls,
        "hal bthid.connect {\"type\":\"btkeyboard\",\"bdaddr\":\"" KEYBOARD "\"}");
    check("keyboard pairing, stale link: the key goes to the engine", engine_got_the_key("202") && rc == SEND_OK, evidence);

    s.link = LINK_AUTH;
    rc = press("202", &s, out, sizeof(out));
    calls = get("calls.log");
    check_lacks("keyboard pairing, link up and authenticated: left alone", calls, "bthid.connect");
    check_lacks("keyboard pairing, link up and authenticated: not dropped", calls, "hcitool dc");
    check("keyboard pairing, link up and authenticated: the key goes to the engine", engine_got_the_key("202") && rc == SEND_OK, evidence);

    /* The pairing's own profile, not whatever the hub saved last. The target
       file's address may be in lower case. */
    s.link = LINK_NONE;
    s.target = "type=fire\nbdaddr=aa:bb:cc:dd:ee:02\n";
    s.store = STORE("fire");
    s.profile = "type=btkeyboard\n";
    rc = press("202", &s, out, sizeof(out));
    check_has("keyboard pairing of another type: connects as that type, not the saved profile", get("calls.log"),
        "hal bthid.connect {\"type\":\"fire\",\"bdaddr\":\"" KEYBOARD "\"}");

    /* The connect fails: nothing is sent, and the answer says so. */
    s.target = "type=btkeyboard\nbdaddr=" KEYBOARD "\n";
    s.store = STORE("btkeyboard");
    s.hal_refuses = 1;
    rc = press("202", &s, out, sizeof(out));
    check("keyboard pairing, hal refuses: not sent", rc == SEND_BT_FAILED && !engine_got_the_key("202"), evidence);
    check_has("keyboard pairing, hal refuses: the answer names the device and address", out,
        "Could not connect Bluetooth device 202 at " KEYBOARD);

    /* -- a stale saved target: a stock device the old code once connected ---
       Every build before this fix saved the target after any connect that
       worked, so on such a hub the file names the stock Fire TV as
       btkeyboard. It is no Melodious keyboard pairing: the Bluetooth page
       never saved that device. Whatever the link looks like, the press goes
       straight to the engine, and the file is left exactly as it was. */
    {
        static const enum link_state links[] = { LINK_NONE, LINK_UNAUTH, LINK_AUTH };
        static const char *const stale = "type=btkeyboard\nbdaddr=" FIRE_TV "\n";
        size_t i;
        for (i = 0; i < sizeof(links) / sizeof(links[0]); i++) {
            memset(&s, 0, sizeof(s));
            s.link = links[i];
            s.link_addr = FIRE_TV;
            s.target = stale;
            s.profile = "type=btkeyboard\n";
            /* No saved device at all, then only some other one. */
            s.store = i == 1 ? STORE("btkeyboard") : NULL;
            rc = press("201", &s, out, sizeof(out));
            calls = get("calls.log");
            check_lacks("stale target naming a stock device: no hcitool dc", calls, "hcitool dc");
            check_lacks("stale target naming a stock device: no bthid.connect", calls, "bthid.connect");
            check_lacks("stale target naming a stock device: no link key reload", calls, "putkey");
            check("stale target naming a stock device: the key goes to the engine",
                engine_got_the_key("201") && rc == SEND_OK, evidence);
            check("stale target naming a stock device: the file is not deleted or rewritten",
                strcmp(get("bthid_target"), stale) == 0, evidence);
        }
        /* The reconnect after a cancelled pairing (routes_pairing.c) follows
           the same rule: nothing for the stock device, a connect for the
           keyboard pairing. */
        s.link = LINK_UNAUTH;
        s.store = NULL;
        press("401", &s, out, sizeof(out));
        drop("calls.log");
        rc = ensure_ir_bluetooth_connection("201", out, sizeof(out));
        snprintf(evidence, sizeof(evidence), "cancelled pairing, device 201, result %d\n  calls: %s", rc, get("calls.log"));
        check("cancelled pairing, stale target naming a stock device: the hub connects nothing",
            rc == 0 && strstr(get("calls.log"), "bthid.connect") == NULL && strstr(get("calls.log"), "hcitool dc") == NULL, evidence);
        check("cancelled pairing, stale target naming a stock device: the file is untouched",
            strcmp(get("bthid_target"), stale) == 0, evidence);
        s.link = LINK_NONE;
        s.link_addr = KEYBOARD;
        s.target = "type=btkeyboard\nbdaddr=" KEYBOARD "\n";
        s.store = STORE("btkeyboard");
        press("401", &s, out, sizeof(out));
        drop("calls.log");
        rc = ensure_ir_bluetooth_connection("202", out, sizeof(out));
        snprintf(evidence, sizeof(evidence), "cancelled pairing, device 202, result %d\n  calls: %s", rc, get("calls.log"));
        check("cancelled pairing, keyboard pairing: connected as its saved type", rc == 1 &&
            strstr(get("calls.log"), "hal bthid.connect {\"type\":\"btkeyboard\",\"bdaddr\":\"" KEYBOARD "\"}") != NULL, evidence);
    }

    /* The saved device is the proof, and its type is the profile. A target
       whose type differs (the old code wrote the hub's saved profile there)
       doesn't change it, and a saved device at this address that the hub is
       not pointed at is not connected. */
    memset(&s, 0, sizeof(s));
    s.link = LINK_NONE;
    s.link_addr = KEYBOARD;
    s.target = "type=btkeyboard\nbdaddr=" KEYBOARD "\n";
    s.store = STORE("fire");
    press("202", &s, out, sizeof(out));
    check_has("saved device of another type than the target says: connects as the saved device's type", get("calls.log"),
        "hal bthid.connect {\"type\":\"fire\",\"bdaddr\":\"" KEYBOARD "\"}");
    s.store = STORE("nonsense");
    rc = press("202", &s, out, sizeof(out));
    check("saved device with an unknown type is no pairing: straight to the engine",
        strstr(get("calls.log"), "bthid.connect") == NULL && engine_got_the_key("202") && rc == SEND_OK, evidence);
    s.store = STORE("btkeyboard");
    s.target = NULL;
    rc = press("202", &s, out, sizeof(out));
    check("saved device the hub is not pointed at (no saved target): straight to the engine",
        strstr(get("calls.log"), "bthid.connect") == NULL && engine_got_the_key("202") && rc == SEND_OK, evidence);

    /* -- a device with no valid address -------------------------------------- */
    memset(&s, 0, sizeof(s));
    s.link = LINK_NONE;
    s.link_addr = KEYBOARD;
    rc = press("203", &s, out, sizeof(out));
    check("an all-zero address: the same clear error, nothing sent",
        rc == SEND_BT_FAILED && !engine_got_the_key("203") && strcmp(out, "Bluetooth device 203 has no valid target address.") == 0, evidence);
    check_lacks("an all-zero address: no Bluetooth call", get("calls.log"), "bthid.connect");
    rc = press("204", &s, out, sizeof(out));
    check("no address at all: the same clear error, nothing sent",
        rc == SEND_BT_FAILED && !engine_got_the_key("204") && strcmp(out, "Bluetooth device 204 has no valid target address.") == 0, evidence);

    /* -- everything else is untouched ---------------------------------------- */
    rc = press("401", &s, out, sizeof(out));
    check("an IR device: straight to the engine", engine_got_the_key("401") && rc == SEND_OK &&
        strstr(get("calls.log"), "hcitool") == NULL, evidence);

    if (failures) {
        printf("FAIL bt-preconnect (%d of %d)\n", failures, checks);
        return 1;
    }
    printf("PASS bt-preconnect (%d checks)\n", checks);
    return 0;
}
