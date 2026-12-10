/*
 * 5 GHz USB Wi-Fi userspace (docs/USB_5GHZ_WIFI.md), no hub, no radio:
 *  - save_wifi country=: omitted (byte-identical stock output) when unset or
 *    invalid, written from usb_wifi_dongle.conf COUNTRY= or the form field
 *    when it is exactly two uppercase letters;
 *  - hub_client_id pins to the BUILT-IN radio (ath9, then the saved MAC,
 *    then ath0), never the promoted dongle on ath0;
 *  - GET/POST /api/usb-wifi: supported only on a 6.x kernel; a POST on the
 *    stock kernel is refused and never writes usb_wifi_dongle.conf.
 * Every file it touches lives in TEST_DIR.
 */
#include <sys/stat.h>
#include <unistd.h>
/* save_wifi syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
#ifndef TEST_DIR
#define TEST_DIR "/tmp/codex-wifi5g-test"
#endif
#define WPA_CONFIG TEST_DIR "/wpa_supplicant.conf"
#define WIFI_SAE_MARKER TEST_DIR "/codex-wpa3-capable"
#define WIFI_OSRELEASE_FILE TEST_DIR "/osrelease"
#define USB_WIFI_DONGLE_CONF TEST_DIR "/usb_wifi_dongle.conf"
#define BUILTIN_WIFI_MAC_FILE TEST_DIR "/builtin_wifi_mac"
#define BUILTIN_ATH9_ADDRESS_FILE TEST_DIR "/ath9_address"
#define HUB_CLIENT_ID_FILE TEST_DIR "/ath0_address"
#define USB_WIFI_NET_DIR TEST_DIR "/netsys"
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void check(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static int slurp(const char *path, char *out, size_t outlen) {
    FILE *f = fopen(path, "r");
    size_t n;
    if (!f) { out[0] = 0; return -1; }
    n = fread(out, 1, outlen - 1, f);
    fclose(f);
    out[n] = 0;
    return (int)n;
}

static struct wifi_config mkcfg(const char *ssid, const char *psk) {
    struct wifi_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.ssid, sizeof(cfg.ssid), "%s", ssid);
    snprintf(cfg.psk, sizeof(cfg.psk), "%s", psk);
    cfg.security = WIFI_SEC_WPA2;
    return cfg;
}

static const char *LEGACY_WPA2 =
    "ctrl_interface=/var/run/wpa_supplicant\n"
    "ap_scan=1\n"
    "\n"
    "network={\n"
    "\tssid=\"TestNet\"\n"
    "\tkey_mgmt=WPA-PSK\n"
    "\tpsk=\"passphrase-1\"\n"
    "}\n";

/* Render a GET/POST usb-wifi handler into a temp file and read it back. */
static void render_usb_wifi(int post, const char *body, char *out, size_t outlen) {
    char path[512];
    int fd;
    struct request req;
    snprintf(path, sizeof(path), "%s/render.out", TEST_DIR);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) { perror(path); exit(2); }
    memset(&req, 0, sizeof(req));
    req.body = (char *)body;
    if (post) render_usb_wifi_set_json(fd, &req);
    else render_usb_wifi_json(fd);
    close(fd);
    slurp(path, out, outlen);
}

int main(void) {
    char buf[8192], out[8192];
    struct wifi_config cfg, loaded;

    put(WIFI_OSRELEASE_FILE, "2.6.31-g89d565c\n");
    unlink(WIFI_SAE_MARKER);
    unlink(USB_WIFI_DONGLE_CONF);

    /* --- country= validation helper --- */
    check("country DE valid", wifi_country_valid("DE"), NULL);
    check("country de invalid", !wifi_country_valid("de"), NULL);
    check("country D1 invalid", !wifi_country_valid("D1"), NULL);
    check("country DEU invalid", !wifi_country_valid("DEU"), NULL);
    check("country empty invalid", !wifi_country_valid(""), NULL);

    /* --- save_wifi: no country configured -> legacy bytes, unchanged --- */
    cfg = mkcfg("TestNet", "passphrase-1");
    check("save without country succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(WPA_CONFIG, buf, sizeof(buf));
    check("no country: legacy bytes", strcmp(buf, LEGACY_WPA2) == 0, buf);

    /* Invalid conf countries are omitted the same way. */
    for (int i = 0; i < 3; i++) {
        static const char *bad[] = { "de", "D1", "DEU" };
        char conf[64];
        snprintf(conf, sizeof(conf), "ENABLED=1\nCOUNTRY=%s\n", bad[i]);
        put(USB_WIFI_DONGLE_CONF, conf);
        cfg = mkcfg("TestNet", "passphrase-1");
        check("save with invalid conf country succeeds", save_wifi(&cfg) == 0, NULL);
        slurp(WPA_CONFIG, buf, sizeof(buf));
        check("invalid country omitted, legacy bytes", strcmp(buf, LEGACY_WPA2) == 0, buf);
    }

    /* Valid conf country is written as a global, and loads back. */
    put(USB_WIFI_DONGLE_CONF, "ENABLED=1\nCOUNTRY=DE\n");
    cfg = mkcfg("TestNet", "passphrase-1");
    check("save with conf country succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(WPA_CONFIG, buf, sizeof(buf));
    check("country=DE written after ap_scan",
          strstr(buf, "ap_scan=1\ncountry=DE\n") != NULL, buf);
    load_wifi(&loaded);
    check("country round-trips through load_wifi", strcmp(loaded.country, "DE") == 0, loaded.country);

    /* The form's explicit country wins over the conf. */
    cfg = mkcfg("TestNet", "passphrase-1");
    snprintf(cfg.country, sizeof(cfg.country), "FR");
    check("save with form country succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(WPA_CONFIG, buf, sizeof(buf));
    check("form country FR wins", strstr(buf, "country=FR\n") != NULL &&
          strstr(buf, "country=DE") == NULL, buf);
    unlink(USB_WIFI_DONGLE_CONF);

    /* --- hub_client_id: built-in pinning (ath9 > saved > ath0) --- */
    put(HUB_CLIENT_ID_FILE, "00:04:20:dd:ee:02\n");       /* dongle on ath0 */
    put(BUILTIN_ATH9_ADDRESS_FILE, "00:04:20:aa:bb:01\n"); /* built-in standby */
    put(BUILTIN_WIFI_MAC_FILE, "00:04:20:aa:bb:01\n");
    check("client id is ath9 (built-in), not the dongle on ath0",
          hub_client_id(out, sizeof(out)) && strcmp(out, "00:04:20:aa:bb:01") == 0, out);
    unlink(BUILTIN_ATH9_ADDRESS_FILE);
    check("client id falls back to the saved built-in MAC",
          hub_client_id(out, sizeof(out)) && strcmp(out, "00:04:20:aa:bb:01") == 0, out);
    unlink(BUILTIN_WIFI_MAC_FILE);
    check("client id falls back to ath0 when no dongle was promoted",
          hub_client_id(out, sizeof(out)) && strcmp(out, "00:04:20:dd:ee:02") == 0, out);
    unlink(HUB_CLIENT_ID_FILE);

    /* --- /api/usb-wifi gating: stock refuses, never writes the conf --- */
    put(WIFI_OSRELEASE_FILE, "2.6.31-g89d565c\n");
    render_usb_wifi(0, NULL, out, sizeof(out));
    check("stock: GET reports supported:false", strstr(out, "\"supported\":false") != NULL, out);
    check("stock: GET reports the built-in radio", strstr(out, "\"radio\":\"builtin\"") != NULL, out);
    render_usb_wifi(1, "{\"enabled\":true}", out, sizeof(out));
    check("stock: POST refused (newer hub kernel)", strstr(out, "newer hub kernel") != NULL, out);
    check("stock: POST never writes usb_wifi_dongle.conf",
          access(USB_WIFI_DONGLE_CONF, F_OK) != 0, USB_WIFI_DONGLE_CONF);

    /* --- /api/usb-wifi on 6.18: toggle writes ENABLED, keeps COUNTRY --- */
    put(WIFI_OSRELEASE_FILE, "6.18.65-harmony\n");
    put(USB_WIFI_DONGLE_CONF, "ENABLED=0\nCOUNTRY=DE\n");
    render_usb_wifi(1, "{\"enabled\":true}", out, sizeof(out));
    check("6.18: POST on answers enabled:true", strstr(out, "\"enabled\":true") != NULL, out);
    slurp(USB_WIFI_DONGLE_CONF, buf, sizeof(buf));
    check("6.18: conf keeps COUNTRY and sets ENABLED=1",
          strstr(buf, "ENABLED=1") != NULL && strstr(buf, "COUNTRY=DE") != NULL, buf);
    render_usb_wifi(1, "{\"enabled\":false}", out, sizeof(out));
    slurp(USB_WIFI_DONGLE_CONF, buf, sizeof(buf));
    check("6.18: POST off writes ENABLED=0", strstr(buf, "ENABLED=0") != NULL, buf);
    render_usb_wifi(1, "{}", out, sizeof(out));
    check("6.18: POST without enabled is refused", strstr(out, "Send {") != NULL, out);
    unlink(USB_WIFI_DONGLE_CONF);

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
