/*
 * WPA3/PMF Wi-Fi config writer (REVIEW_WPA3_PMF.md Option A, prompt
 * BUILD_WPA3_PMF_PROMPT.md), with no hub, no radio and no network.
 * Drives the real save_wifi/load_wifi/redact/restore from sysconfig.c
 * under both kernel states: stock 2.6.31 (no marker, old release) must
 * keep writing plain WPA2 and refuse SAE profiles without touching the
 * active file; the 6.18 state (marker present, 6.x release) writes
 * transition by opt-in and WPA3-only, with legacy WPA2 output unchanged.
 * Every file it touches lives in TEST_DIR.
 */
#include <sys/stat.h>
#include <unistd.h>
/* save_wifi syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
#ifndef TEST_DIR
#define TEST_DIR "/tmp/codex-wifi3-test"
#endif
#define WPA_CONFIG TEST_DIR "/wpa_supplicant.conf"
#define WIFI_SAE_MARKER TEST_DIR "/codex-wpa3-capable"
#define WIFI_OSRELEASE_FILE TEST_DIR "/osrelease"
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

static int slurp(char *out, size_t outlen) {
    FILE *f = fopen(WPA_CONFIG, "r");
    size_t n;
    if (!f) { out[0] = 0; return -1; }
    n = fread(out, 1, outlen - 1, f);
    fclose(f);
    out[n] = 0;
    return (int)n;
}

static void set_kernel(const char *release, int marker) {
    put(WIFI_OSRELEASE_FILE, release);
    if (marker) put(WIFI_SAE_MARKER, "1\n");
    else unlink(WIFI_SAE_MARKER);
}

static struct wifi_config mkcfg(const char *ssid, const char *psk, int security, int open) {
    struct wifi_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.ssid, sizeof(cfg.ssid), "%s", ssid);
    snprintf(cfg.psk, sizeof(cfg.psk), "%s", psk);
    cfg.security = security;
    cfg.open = open;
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

static const char *STOCK_CONFIG =
    "ctrl_interface=/var/run/wpa_supplicant\n"
    "ap_scan=1\n"
    "update_config=1\n"
    "\n"
    "network={\n"
    "\tssid=\"StockNet\"\n"
    "\tkey_mgmt=WPA-PSK\n"
    "\tpsk=\"stock-pass-9\"\n"
    "}\n";

int main(void) {
    char buf[8192], before[8192];
    struct wifi_config cfg, loaded;
    char *redacted, *restored;

    /* --- Capability detection: both signals, neither alone suffices. --- */
    set_kernel("2.6.31-g89d565c\n", 0);
    check("stock kernel, no marker: SAE unsupported", !wifi_sae_supported(), NULL);
    set_kernel("2.6.31-g89d565c\n", 1);
    check("stock kernel with stray marker: SAE unsupported", !wifi_sae_supported(), NULL);
    set_kernel("6.18.65-harmony-k6s2\n", 0);
    check("6.18 kernel without marker (pre-WPA3 image): SAE unsupported", !wifi_sae_supported(), NULL);
    set_kernel("6.18.65-harmony-k6s2\n", 1);
    check("6.18 kernel + marker: SAE supported", wifi_sae_supported(), NULL);
    set_kernel("", 1);
    check("empty kernel release + marker: SAE unsupported", !wifi_sae_supported(), NULL);

    /* --- Mode helpers. --- */
    check("hex64 is a WPA2 password", wifi_password_ok_for_security(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", WIFI_SEC_WPA2), NULL);
    check("hex64 is not a transition password", !wifi_password_ok_for_security(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", WIFI_SEC_TRANSITION), NULL);
    check("hex64 is not a WPA3 password", !wifi_password_ok_for_security(
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", WIFI_SEC_WPA3), NULL);
    check("passphrase is a WPA3 password", wifi_password_ok_for_security("passphrase-1", WIFI_SEC_WPA3), NULL);
    check("short passphrase rejected for WPA3", !wifi_password_ok_for_security("short", WIFI_SEC_WPA3), NULL);
    check("from_name transition", wifi_security_from_name("transition") == WIFI_SEC_TRANSITION, NULL);
    check("from_name wpa3-only synonym", wifi_security_from_name("wpa3-only") == WIFI_SEC_WPA3, NULL);
    check("from_name unknown", wifi_security_from_name("wep") < 0, NULL);
    check("stock config derives WPA2", wifi_security_from_config(STOCK_CONFIG) == WIFI_SEC_WPA2, NULL);
    check("transition config derives transition", wifi_security_from_config(
        "network={\nkey_mgmt=WPA-PSK SAE\n}\n") == WIFI_SEC_TRANSITION, NULL);
    check("SAE config derives WPA3", wifi_security_from_config(
        "network={\nkey_mgmt=SAE\n}\n") == WIFI_SEC_WPA3, NULL);

    /* --- Stock kernel: WPA2/open unchanged, SAE refused, file intact. --- */
    set_kernel("2.6.31-g89d565c\n", 0);
    unlink(WPA_CONFIG);
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_WPA2, 0);
    check("stock: WPA2 save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("stock: WPA2 bytes are the legacy bytes", strcmp(buf, LEGACY_WPA2) == 0, buf);
    strcpy(before, buf);
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_TRANSITION, 0);
    check("stock: transition save refused", save_wifi(&cfg) != 0, NULL);
    slurp(buf, sizeof(buf));
    check("stock: refused transition leaves file untouched", strcmp(buf, before) == 0, buf);
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_WPA3, 0);
    check("stock: WPA3 save refused", save_wifi(&cfg) != 0, NULL);
    slurp(buf, sizeof(buf));
    check("stock: refused WPA3 leaves file untouched", strcmp(buf, before) == 0, buf);
    cfg = mkcfg("TestNet", "", WIFI_SEC_WPA2, 1);
    check("stock: open save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("stock: open writes key_mgmt=NONE and no credential",
          strstr(buf, "key_mgmt=NONE") != NULL && strstr(buf, "psk=") == NULL &&
          strstr(buf, "sae_password=") == NULL, buf);
    check("stock: open file mode is 0600",
          ({ struct stat st; stat(WPA_CONFIG, &st) == 0 && (st.st_mode & 0777) == 0600; }), NULL);

    /* A stock config loads as WPA2 and load never rewrites the file. */
    put(WPA_CONFIG, STOCK_CONFIG);
    load_wifi(&loaded);
    check("stock config loads SSID/PSK as WPA2",
          strcmp(loaded.ssid, "StockNet") == 0 && strcmp(loaded.psk, "stock-pass-9") == 0 &&
          loaded.security == WIFI_SEC_WPA2 && !loaded.open, NULL);
    slurp(buf, sizeof(buf));
    check("loading a stock config leaves its bytes unchanged", strcmp(buf, STOCK_CONFIG) == 0, buf);

    /* --- 6.18 kernel: legacy WPA2 bytes, transition, WPA3-only. --- */
    set_kernel("6.18.65-harmony-k6s2\n", 1);
    unlink(WPA_CONFIG);
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_WPA2, 0);
    check("6.18: explicit WPA2 save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("6.18: explicit WPA2 bytes still the legacy bytes", strcmp(buf, LEGACY_WPA2) == 0, buf);

    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_TRANSITION, 0);
    check("6.18: transition save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("6.18: transition globals", strstr(buf, "sae_pwe=2\n") != NULL &&
          strstr(buf, "sae_check_mfp=1\n") != NULL, buf);
    check("6.18: transition network block", strstr(buf, "\tproto=RSN\n") != NULL &&
          strstr(buf, "\tkey_mgmt=WPA-PSK SAE\n") != NULL &&
          strstr(buf, "\tieee80211w=1\n") != NULL &&
          strstr(buf, "\tpsk=\"passphrase-1\"\n") != NULL &&
          strstr(buf, "sae_password=") == NULL, buf);
    load_wifi(&loaded);
    check("6.18: transition round-trips", loaded.security == WIFI_SEC_TRANSITION &&
          strcmp(loaded.ssid, "TestNet") == 0 && strcmp(loaded.psk, "passphrase-1") == 0, NULL);

    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_WPA3, 0);
    check("6.18: WPA3-only save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("6.18: WPA3 globals (sae_pwe only)", strstr(buf, "sae_pwe=2\n") != NULL &&
          strstr(buf, "sae_check_mfp=") == NULL, buf);
    check("6.18: WPA3 network block", strstr(buf, "\tproto=RSN\n") != NULL &&
          strstr(buf, "\tkey_mgmt=SAE\n") != NULL &&
          strstr(buf, "\tieee80211w=2\n") != NULL &&
          strstr(buf, "\tsae_password=\"passphrase-1\"\n") != NULL &&
          strstr(buf, "\tpsk=") == NULL, buf);
    load_wifi(&loaded);
    check("6.18: WPA3 round-trips credential from sae_password", loaded.security == WIFI_SEC_WPA3 &&
          strcmp(loaded.psk, "passphrase-1") == 0, NULL);

    /* Hidden network keeps scan_ssid in transition mode too. */
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_TRANSITION, 0);
    cfg.hidden = 1;
    check("6.18: hidden transition save succeeds", save_wifi(&cfg) == 0, NULL);
    slurp(buf, sizeof(buf));
    check("6.18: hidden transition carries scan_ssid=1", strstr(buf, "\tscan_ssid=1\n") != NULL, buf);
    load_wifi(&loaded);
    check("6.18: hidden transition loads hidden", loaded.hidden == 1, NULL);

    /* --- Secret handling: sae_password redacts and restores like psk. --- */
    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_WPA3, 0);
    save_wifi(&cfg);
    slurp(buf, sizeof(buf));
    redacted = redact_wpa_psk(buf);
    check("WPA3 export redacts sae_password under its own key", redacted &&
          strstr(redacted, "sae_password=\"__REDACTED__\"") != NULL &&
          strstr(redacted, "passphrase-1") == NULL, redacted ? redacted : "(null)");
    restored = redacted ? wifi_payload_with_restored_psk(redacted) : NULL;
    check("redacted WPA3 restore splices the on-hub secret back",
          restored && strstr(restored, "sae_password=\"passphrase-1\"") != NULL,
          restored ? restored : "(null)");
    free(redacted);
    free(restored);

    cfg = mkcfg("TestNet", "passphrase-1", WIFI_SEC_TRANSITION, 0);
    save_wifi(&cfg);
    slurp(buf, sizeof(buf));
    redacted = redact_wpa_psk(buf);
    check("transition export redacts psk and keeps sae_pwe", redacted &&
          strstr(redacted, "psk=\"__REDACTED__\"") != NULL &&
          strstr(redacted, "passphrase-1") == NULL &&
          strstr(redacted, "sae_pwe=2") != NULL, redacted ? redacted : "(null)");
    free(redacted);

    printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
