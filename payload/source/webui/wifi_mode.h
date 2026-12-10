#ifndef WEBUI_WIFI_MODE_H
#define WEBUI_WIFI_MODE_H

#include <string.h>

/* Wi-Fi security modes for the password-based network the hub joins.
 *
 * WPA2 is the legacy mode: existing stock configs and existing callers keep
 * writing exactly what they wrote before (key_mgmt=WPA-PSK). TRANSITION and
 * WPA3 need the SAE-capable supplicant from the Linux 6.18 module store (see
 * wifi_sae_supported in sysconfig.c / codex_portal.c); on a stock 2.6.31 hub
 * they are greyed out and refused. Open networks are the separate `open`
 * flag on struct wifi_config, as before. */
enum {
    WIFI_SEC_WPA2 = 0,
    WIFI_SEC_TRANSITION = 1,
    WIFI_SEC_WPA3 = 2
};

static int wifi_mode_eq_icase(const char *a, const char *b) {
    while (*a && *b) {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == *b;
}

/* The form/API value for a mode, or -1 for anything else. "wpa3-only" is
 * accepted as a synonym for "wpa3". */
static int wifi_security_from_name(const char *s) {
    if (!s || !*s) return -1;
    if (wifi_mode_eq_icase(s, "wpa2")) return WIFI_SEC_WPA2;
    if (wifi_mode_eq_icase(s, "transition")) return WIFI_SEC_TRANSITION;
    if (wifi_mode_eq_icase(s, "wpa3") || wifi_mode_eq_icase(s, "wpa3-only")) return WIFI_SEC_WPA3;
    return -1;
}

static const char *wifi_security_form_value(int security) {
    switch (security) {
        case WIFI_SEC_TRANSITION: return "transition";
        case WIFI_SEC_WPA3: return "wpa3";
        default: return "wpa2";
    }
}

static const char *wifi_security_label(int security) {
    switch (security) {
        case WIFI_SEC_TRANSITION: return "WPA2/WPA3 transition";
        case WIFI_SEC_WPA3: return "WPA3-only";
        default: return "WPA2";
    }
}

/* A regulatory country code: exactly two uppercase ASCII letters ("DE").
 * Anything else (lowercase, digits, longer) is not a country and must be
 * omitted, so existing stock configs stay byte-identical. */
static int wifi_country_valid(const char *s) {
    return s && s[0] >= 'A' && s[0] <= 'Z' && s[1] >= 'A' && s[1] <= 'Z' && s[2] == 0;
}

/* Value of the first `key=` line-ish occurrence in raw wpa_supplicant.conf
 * text: [start, end) spans the token run after '=' up to end of line.
 * Returns 1 when found. A match must start a key (preceded by start of text,
 * newline, or blank) so lookalikes inside values do not count. */
static int wifi_find_key_values(const char *raw, const char *key,
                                const char **start, const char **end) {
    size_t klen = strlen(key);
    const char *p = raw;
    while ((p = strstr(p, key)) != NULL) {
        if (p == raw || p[-1] == '\n' || p[-1] == '\r' || p[-1] == ' ' || p[-1] == '\t') {
            const char *q = p + klen;
            if (*q == '=') {
                q++;
                while (*q == ' ' || *q == '\t') q++;
                *start = q;
                while (*q && *q != '\n' && *q != '\r') q++;
                *end = q;
                return 1;
            }
        }
        p += klen;
    }
    return 0;
}

/* Does the key_mgmt value in raw contain exactly this AKM token? */
static int wifi_key_mgmt_has(const char *raw, const char *token) {
    const char *v, *e, *p;
    size_t tlen = strlen(token);
    if (!wifi_find_key_values(raw, "key_mgmt", &v, &e)) return 0;
    for (p = v; p < e; p++) {
        const char *t;
        while (p < e && (*p == ' ' || *p == '\t')) p++;
        t = p;
        while (p < e && *p != ' ' && *p != '\t') p++;
        if ((size_t)(p - t) == tlen && strncmp(t, token, tlen) == 0) return 1;
    }
    return 0;
}

/* Any PSK-family AKM token (WPA-PSK, WPA-PSK-SHA256, FT-PSK, ...)? */
static int wifi_key_mgmt_has_psk(const char *raw) {
    const char *v, *e, *p;
    if (!wifi_find_key_values(raw, "key_mgmt", &v, &e)) return 0;
    for (p = v; p + 3 <= e; p++) {
        if (strncmp(p, "PSK", 3) == 0) return 1;
    }
    return 0;
}

/* Mode of an existing config. key_mgmt=NONE is open (the caller handles it);
 * every other existing file without SAE stays WPA2, byte for byte. */
static int wifi_security_from_config(const char *raw) {
    if (wifi_key_mgmt_has(raw, "SAE")) {
        return wifi_key_mgmt_has_psk(raw) ? WIFI_SEC_TRANSITION : WIFI_SEC_WPA3;
    }
    return WIFI_SEC_WPA2;
}

static int wifi_is_hex64(const char *s) {
    size_t i;
    if (strlen(s) != 64) return 0;
    for (i = 0; i < 64; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return 0;
    }
    return 1;
}

/* An 8-63 byte printable-ASCII passphrase (shared by WPA2 and SAE). */
static int wifi_passphrase_ok(const char *s) {
    size_t n = strlen(s), i;
    if (n < 8 || n > 63) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7e) return 0;
    }
    return 1;
}

/* Password rule per mode. A raw 64-hex PSK is a WPA2-only credential: it is
 * not an SAE password, so transition and WPA3-only require a passphrase. */
static int wifi_password_ok_for_security(const char *s, int security) {
    if (security == WIFI_SEC_WPA2) return wifi_passphrase_ok(s) || wifi_is_hex64(s);
    return wifi_passphrase_ok(s);
}

/* SAE capability is feature-detected, never assumed from one signal alone:
 * the marker file only exists when the running initramfs (which ships in the
 * same image as the wolfSSL supplicant in the mtd5 store) copied and verified
 * that supplicant at boot, and the kernel must be the 6.18 line that boot
 * path belongs to. Stock 2.6.31 and pre-WPA3 6.18 images fail one or both. */
static int wifi_sae_supported_pure(const char *kernel_release, int marker_present) {
    long major = 0;
    const char *p = kernel_release;
    if (!marker_present || !p || *p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        major = major * 10 + (*p++ - '0');
        if (major > 1000) return 0;
    }
    return major >= 6;
}

#endif /* WEBUI_WIFI_MODE_H */
