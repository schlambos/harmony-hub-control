#include "config_paths.h"
#include "routes_network.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_remotes.h"
#include "wifi_mode.h"

/* -------------------------------------------------------------------------
 * USB Ethernet (docs/USB_ETHERNET.md): wired LAN over a self-powered OTG
 * micro-USB Ethernet adapter (Realtek r8152/r8153). Gated by
 * /data/codex/usb_eth.conf (ENABLED=0|1, default off); managed at runtime and
 * boot by /data/codex/usb_eth_service.sh and /data/codex/bin/codex_usbeth.
 * ------------------------------------------------------------------------- */
#define USB_ETH_CONF    "/data/codex/usb_eth.conf"
#define USB_ETH_LOCK    "/var/run/codex-usb-eth.lock"
#define USB_ETH_HELPER  "/data/codex/bin/codex_usbeth"
#define USB_ETH_SERVICE "/data/codex/usb_eth_service.sh"
#define USB_ETH_STATE   "/var/run/codex-usb-eth.state"
#define USB_ETH_NETSTATE "/var/run/codex-usb-eth-net.state"

struct usb_eth_state {
    char kernel[64];
    int kernel_compatible;
    int enabled;
    int gadget_loaded;
    int ehci_bound;
    int driver_loaded;
    char usb_device[32];
    char usb_product[64];
    char ifname[32];
    int carrier;
    char ipv4[32];
    int platform_registered;
    char helper_state[32];
    char service_state[32];
    char service_reason[48];
    char route_mode[16];
    /* Using the cable (usb_eth_service.sh status). */
    char lan_dev[16], wifi_ip[20], netmask[20], router[20], dns[128], ip_mode[8];
    int wifi_off, wifi_suspended, wifi_watchdog, gateway_lost;
    char wifi_off_blocked[16];
    int speed, full_duplex;
    char rx_bytes[24], tx_bytes[24];
};

static int usb_eth_conf_enabled(void) {
    char raw[64];
    if (read_text(USB_ETH_CONF, raw, sizeof(raw)) <= 0) return 0;
    if (strstr(raw, "ENABLED=1") != NULL) return 1;
    if (raw[0] == '1' && (raw[1] == '\0' || raw[1] == '\n' || raw[1] == '\r')) return 1;
    return 0;
}

/* A value with only safe characters kept (the service reads some from
 * sysfs and usbfs). */
static void usb_eth_sanitize(char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (!isalnum(c) && !strchr(" .:-_/()+,&", c)) *s = '?';
    }
}

/* `KEY=` from text (usb_eth.conf or a key=value listing), sanitized. */
static void usb_eth_value(const char *text, const char *key, char *out, size_t outlen) {
    config_line_value(text, key, out, outlen);
    usb_eth_sanitize(out);
}

/* Link speed and duplex from the driver (BusyBox has no ethtool); 0 when
 * the driver doesn't say. */
static void usb_eth_link(const char *iface, int *speed, int *full_duplex) {
    struct {
        unsigned int cmd, supported, advertising;
        unsigned short speed;
        unsigned char duplex, port, phy_address, transceiver, autoneg, mdio_support;
        unsigned int maxtxpkt, maxrxpkt;
        unsigned short speed_hi;
        unsigned char eth_tp_mdix, reserved2;
        unsigned int lp_advertising, reserved[2];
    } ecmd;
    struct ifreq ifr;
    int s;
    *speed = 0;
    *full_duplex = 0;
    if (!iface[0] || strlen(iface) >= sizeof(ifr.ifr_name)) return;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    memset(&ecmd, 0, sizeof(ecmd));
    memset(&ifr, 0, sizeof(ifr));
    ecmd.cmd = 1; /* ETHTOOL_GSET */
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", iface);
    ifr.ifr_data = (char *)&ecmd;
    if (ioctl(s, 0x8946 /* SIOCETHTOOL */, &ifr) == 0 && ecmd.speed != 0xffff && ecmd.speed != 0) {
        *speed = ecmd.speed | (ecmd.speed_hi << 16);
        *full_duplex = ecmd.duplex == 1;
    }
    close(s);
}

static void read_usb_eth_state(struct usb_eth_state *st) {
    char out[2048], *line, *save = NULL, path[96], num[24];
    const char *cmd;
    memset(st, 0, sizeof(*st));
    st->enabled = usb_eth_conf_enabled();
    if (access(USB_ETH_HELPER, X_OK) != 0) {
        snprintf(st->kernel, sizeof(st->kernel), "unknown");
        return;
    }
    /* The service's status is the helper's plus what the service knows
     * (how the cable is used); the helper's alone if the service is gone. */
    cmd = access(USB_ETH_SERVICE, X_OK) == 0 ? USB_ETH_SERVICE " status 2>/dev/null"
                                              : USB_ETH_HELPER " status 2>/dev/null";
    if (run_cmd(cmd, out, sizeof(out)) != 0 && !out[0]) {
        snprintf(st->kernel, sizeof(st->kernel), "unknown");
        return;
    }
    for (line = strtok_r(out, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "kernel") == 0) snprintf(st->kernel, sizeof(st->kernel), "%s", v);
        else if (strcmp(k, "kernel_compatible") == 0) st->kernel_compatible = atoi(v) != 0;
        else if (strcmp(k, "enabled") == 0) st->enabled = atoi(v) != 0;
        else if (strcmp(k, "gadget_loaded") == 0) st->gadget_loaded = atoi(v) != 0;
        else if (strcmp(k, "ehci_bound") == 0) st->ehci_bound = atoi(v) != 0;
        else if (strcmp(k, "driver_loaded") == 0) st->driver_loaded = atoi(v) != 0;
        else if (strcmp(k, "usb_device") == 0) snprintf(st->usb_device, sizeof(st->usb_device), "%s", v);
        else if (strcmp(k, "usb_product") == 0) snprintf(st->usb_product, sizeof(st->usb_product), "%s", v);
        else if (strcmp(k, "ifname") == 0) snprintf(st->ifname, sizeof(st->ifname), "%s", v);
        else if (strcmp(k, "carrier") == 0) st->carrier = atoi(v) != 0;
        else if (strcmp(k, "ipv4") == 0) snprintf(st->ipv4, sizeof(st->ipv4), "%s", v);
        else if (strcmp(k, "platform_registered") == 0) st->platform_registered = atoi(v) != 0;
        else if (strcmp(k, "state") == 0) snprintf(st->helper_state, sizeof(st->helper_state), "%s", v);
        else if (strcmp(k, "lan_dev") == 0) snprintf(st->lan_dev, sizeof(st->lan_dev), "%s", v);
        else if (strcmp(k, "wifi_ip") == 0) snprintf(st->wifi_ip, sizeof(st->wifi_ip), "%s", v);
        else if (strcmp(k, "netmask") == 0) snprintf(st->netmask, sizeof(st->netmask), "%s", v);
        else if (strcmp(k, "router") == 0) snprintf(st->router, sizeof(st->router), "%s", v);
        else if (strcmp(k, "dns") == 0) snprintf(st->dns, sizeof(st->dns), "%s", v);
        else if (strcmp(k, "ip_mode") == 0) snprintf(st->ip_mode, sizeof(st->ip_mode), "%s", v);
        else if (strcmp(k, "wifi_off") == 0) st->wifi_off = atoi(v) != 0;
        else if (strcmp(k, "wifi_suspended") == 0) st->wifi_suspended = atoi(v) != 0;
        else if (strcmp(k, "wifi_watchdog") == 0) st->wifi_watchdog = atoi(v) != 0;
        else if (strcmp(k, "gateway_lost") == 0) st->gateway_lost = atoi(v) != 0;
        else if (strcmp(k, "wifi_off_blocked") == 0) snprintf(st->wifi_off_blocked, sizeof(st->wifi_off_blocked), "%s", v);
    }
    usb_eth_sanitize(st->usb_product);
    usb_eth_sanitize(st->ifname);
    usb_eth_sanitize(st->lan_dev);
    usb_eth_sanitize(st->wifi_ip);
    usb_eth_sanitize(st->netmask);
    usb_eth_sanitize(st->router);
    usb_eth_sanitize(st->dns);
    /* The service worker owns startup progress and failure reasons; the
     * helper state is the instantaneous hardware view. The service state
     * wins for display when it exists. */
    char svc[512], *sline, *ssave = NULL;
    if (read_text(USB_ETH_STATE, svc, sizeof(svc)) > 0) {
        for (sline = strtok_r(svc, "\r\n", &ssave); sline; sline = strtok_r(NULL, "\r\n", &ssave)) {
            char *eq = strchr(sline, '=');
            if (!eq) continue;
            *eq = '\0';
            if (strcmp(sline, "state") == 0)
                snprintf(st->service_state, sizeof(st->service_state), "%s", eq + 1);
            else if (strcmp(sline, "reason") == 0)
                snprintf(st->service_reason, sizeof(st->service_reason), "%s", eq + 1);
        }
    }
    char net[512], *nline, *nsave = NULL;
    if (read_text(USB_ETH_NETSTATE, net, sizeof(net)) > 0) {
        for (nline = strtok_r(net, "\r\n", &nsave); nline; nline = strtok_r(NULL, "\r\n", &nsave)) {
            char *eq = strchr(nline, '=');
            if (!eq) continue;
            *eq = '\0';
            if (strcmp(nline, "route_mode") == 0)
                snprintf(st->route_mode, sizeof(st->route_mode), "%s", eq + 1);
        }
    }
    if (st->ifname[0] && strlen(st->ifname) < 32) {
        snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/rx_bytes", st->ifname);
        if (read_text(path, num, sizeof(num)) > 0) { num[strcspn(num, "\r\n")] = 0; snprintf(st->rx_bytes, sizeof(st->rx_bytes), "%s", num); }
        snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/tx_bytes", st->ifname);
        if (read_text(path, num, sizeof(num)) > 0) { num[strcspn(num, "\r\n")] = 0; snprintf(st->tx_bytes, sizeof(st->tx_bytes), "%s", num); }
        if (st->carrier) usb_eth_link(st->ifname, &st->speed, &st->full_duplex);
    }
}

/* Effective display state: service progress/failure when known, else the
 * helper's instantaneous classification. */
static const char *usb_eth_effective_state(const struct usb_eth_state *st) {
    return st->service_state[0] ? st->service_state : st->helper_state;
}

static void json_write_opt_string(FILE *f, const char *name, const char *value) {
    fprintf(f, ",\"%s\":", name);
    if (value && value[0]) json_write_string(f, value);
    else fputs("null", f);
}

/* A whole non-negative number as JSON, or null. */
static void json_write_opt_number(FILE *f, const char *name, const char *value) {
    const char *p = value;
    fprintf(f, ",\"%s\":", name);
    if (!p || !*p) { fputs("null", f); return; }
    for (; *p; p++) if (!isdigit((unsigned char)*p)) { fputs("null", f); return; }
    fputs(value, f);
}

/* An integer (maybe negative) as JSON, or null. */
static void json_write_opt_int(FILE *f, const char *name, const char *value) {
    const char *p = value;
    fprintf(f, ",\"%s\":", name);
    if (p && *p == '-') p++;
    if (!p || !*p) { fputs("null", f); return; }
    for (; *p; p++) if (!isdigit((unsigned char)*p)) { fputs("null", f); return; }
    fputs(value, f);
}

/* A plain dotted quad (no leading zeros, nothing else) as a host-order number. */
static int parse_ipv4_strict(const char *s, unsigned long *out) {
    unsigned long v = 0;
    int part, digits, i;
    for (i = 0; i < 4; i++) {
        part = 0;
        digits = 0;
        if (s[0] == '0' && isdigit((unsigned char)s[1])) return 0;
        while (isdigit((unsigned char)*s)) {
            part = part * 10 + (*s++ - '0');
            if (++digits > 3 || part > 255) return 0;
        }
        if (!digits) return 0;
        v = (v << 8) | (unsigned long)part;
        if (i < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = v & 0xffffffffUL;
    return 1;
}

/* Space-separated addresses as a JSON array of strings. Only whole dotted
 * quads: a list cut short must not show "192.168". */
static void json_write_address_list(FILE *f, const char *list) {
    char copy[128], *tok, *save = NULL;
    unsigned long ignored;
    int first = 1;
    snprintf(copy, sizeof(copy), "%s", list ? list : "");
    fputc('[', f);
    for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        if (!parse_ipv4_strict(tok, &ignored)) continue;
        if (!first) fputc(',', f);
        json_write_string(f, tok);
        first = 0;
    }
    fputc(']', f);
}

static void write_usb_eth_json(FILE *f, const struct usb_eth_state *st) {
    char conf[512], v[64];
    const char *state = usb_eth_effective_state(st);
    int operational = strcmp(state, "operational") == 0;
    fprintf(f,
        "{\"ok\":true,\"enabled\":%s,\"supported\":%s,\"kernel\":",
        st->enabled ? "true" : "false",
        st->kernel_compatible ? "true" : "false");
    json_write_string(f, st->kernel);
    fprintf(f, ",\"ehciBound\":%s,\"driverLoaded\":%s,\"gadgetLoaded\":%s,\"usbDevice\":",
        st->ehci_bound ? "true" : "false",
        st->driver_loaded ? "true" : "false",
        st->gadget_loaded ? "true" : "false");
    json_write_string(f, st->usb_device);
    fputs(",\"usbProduct\":", f);
    json_write_string(f, st->usb_product);
    fputs(",\"ifname\":", f);
    json_write_string(f, st->ifname);
    fprintf(f, ",\"carrier\":%s,\"ipv4\":", st->carrier ? "true" : "false");
    json_write_string(f, st->ipv4);
    fprintf(f, ",\"platformRegistered\":%s,\"operational\":%s,\"state\":",
        st->platform_registered ? "true" : "false", operational ? "true" : "false");
    json_write_string(f, state);
    fputs(",\"reason\":", f);
    json_write_string(f, st->service_reason);
    fputs(",\"routeMode\":", f);
    json_write_string(f, st->route_mode);
    /* Using the cable. */
    if (st->speed > 0) fprintf(f, ",\"speedMbps\":%d,\"fullDuplex\":%s", st->speed, st->full_duplex ? "true" : "false");
    else fputs(",\"speedMbps\":null,\"fullDuplex\":null", f);
    json_write_opt_string(f, "netmask", st->netmask);
    json_write_opt_string(f, "router", st->router);
    fputs(",\"dns\":", f);
    json_write_address_list(f, st->dns);
    /* The saved address settings, for the form (kept while on DHCP too). */
    if (read_text(USB_ETH_CONF, conf, sizeof(conf)) <= 0) conf[0] = 0;
    fputs(",\"ipMode\":", f);
    json_write_string(f, strcmp(st->ip_mode, "static") == 0 ? "static" : "dhcp");
    fputs(",\"staticConfig\":{\"address\":", f);
    usb_eth_value(conf, "IP_ADDRESS", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"netmask\":", f);
    usb_eth_value(conf, "IP_NETMASK", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"gateway\":", f);
    usb_eth_value(conf, "IP_GATEWAY", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"dns\":", f);
    usb_eth_value(conf, "IP_DNS", v, sizeof(v)); json_write_address_list(f, v);
    fputs("}", f);
    /* Working, but on another network than the gateway: an extra address. */
    fprintf(f, ",\"separateNetwork\":%s",
        operational && st->ifname[0] && st->lan_dev[0] && strcmp(st->lan_dev, st->ifname) != 0 ? "true" : "false");
    fprintf(f, ",\"gatewayUnreachable\":%s", st->gateway_lost ? "true" : "false");
    json_write_opt_string(f, "wifiIp", st->wifi_ip);
    fprintf(f, ",\"wifiOff\":%s,\"wifiSuspended\":%s,\"wifiNeedsRestart\":%s",
        st->wifi_off ? "true" : "false", st->wifi_suspended ? "true" : "false",
        st->wifi_off && !st->wifi_watchdog ? "true" : "false");
    /* Wi-Fi off wanted but impossible as things are: "noRouter" (cloud
     * blocker off and no default route through the cable). */
    fputs(",\"wifiOffBlocked\":", f);
    if (st->wifi_off && strcmp(st->wifi_off_blocked, "no_router") == 0) json_write_string(f, "noRouter");
    else fputs("null", f);
    json_write_opt_number(f, "rxBytes", st->rx_bytes);
    json_write_opt_number(f, "txBytes", st->tx_bytes);
    json_write_opt_string(f, "lanInterface", st->lan_dev);
    fputs("}\n", f);
}

void render_usb_eth_json(int fd) {
    struct usb_eth_state st;
    FILE *f;
    read_usb_eth_state(&st);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    write_usb_eth_json(f, &st);
    fclose(f);
}

/* -------------------------------------------------------------------------
 * External USB Wi-Fi (5 GHz) dongle (docs/USB_5GHZ_WIFI.md): opt-in via
 * /data/codex/usb_wifi_dongle.conf (ENABLED=0|1, optional COUNTRY=DE),
 * promoted to ath0 by usb_port_service.sh on Linux 6.18 only. On the stock
 * 2.6.31 kernel the toggle reports supported:false and a POST never writes
 * the conf: the feature is shown disabled, never hidden.
 * ------------------------------------------------------------------------- */
#ifndef USB_WIFI_LOCK /* tools/wifi5g-test points it into its temp dir */
#define USB_WIFI_LOCK "/var/run/codex-usb-wifi.lock"
#endif
#define USB_PORT_SERVICE "/data/codex/usb_port_service.sh"

struct usb_wifi_state {
    int supported;
    int enabled;
    char radio[16];   /* "usb" when a dongle holds ath0 (ath9 exists), else "builtin" */
    char driver[64];  /* /sys/class/net/ath0/device/driver basename, when exposed */
    char chip[64];
    char country[4];
};

/* Linux 6.x only: the dongle drivers, firmware and nl80211 stack exist only
 * in the 6.18 module set. Feature-detected from the running kernel release,
 * never assumed. */
static int usb_wifi_supported(void) {
    char release[128];
    const char *p;
    long major = 0;
    release[0] = 0;
    read_text(WIFI_OSRELEASE_FILE, release, sizeof(release));
    release[strcspn(release, "\r\n")] = 0;
    p = release;
    if (!*p || !isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) {
        major = major * 10 + (*p++ - '0');
        if (major > 1000) return 0;
    }
    return major >= 6;
}

static void read_usb_wifi_state(struct usb_wifi_state *st) {
    char conf[512], v[64], path[128], link[256];
    ssize_t n;
    memset(st, 0, sizeof(*st));
    st->supported = usb_wifi_supported();
    if (read_text(USB_WIFI_DONGLE_CONF, conf, sizeof(conf)) > 0) {
        config_line_value(conf, "ENABLED", v, sizeof(v));
        st->enabled = strcmp(v, "1") == 0;
        config_line_value(conf, "COUNTRY", v, sizeof(v));
        if (wifi_country_valid(v)) snprintf(st->country, sizeof(st->country), "%s", v);
    }
    snprintf(st->radio, sizeof(st->radio), "%s",
             access(USB_WIFI_NET_DIR "/ath9", F_OK) == 0 ? "usb" : "builtin");
    snprintf(path, sizeof(path), "%s/ath0/device/driver", USB_WIFI_NET_DIR);
    n = readlink(path, link, sizeof(link) - 1);
    if (n > 0) {
        const char *base;
        link[n] = 0;
        base = strrchr(link, '/');
        snprintf(st->driver, sizeof(st->driver), "%s", base ? base + 1 : link);
        usb_eth_sanitize(st->driver);
    }
    if (strcmp(st->driver, "mt76x0u") == 0) snprintf(st->chip, sizeof(st->chip), "MT7610U");
    else if (strcmp(st->driver, "mt76x2u") == 0) snprintf(st->chip, sizeof(st->chip), "MT7612U");
    else if (strcmp(st->driver, "rtw88_8822bu") == 0) snprintf(st->chip, sizeof(st->chip), "RTL8822BU");
    else snprintf(st->chip, sizeof(st->chip), "%s", st->driver);
}

static void write_usb_wifi_json(FILE *f, const struct usb_wifi_state *st) {
    fprintf(f, "{\"ok\":true,\"supported\":%s,\"enabled\":%s,\"radio\":",
        st->supported ? "true" : "false", st->enabled ? "true" : "false");
    json_write_string(f, st->radio);
    fputs(",\"driver\":", f);
    json_write_string(f, st->driver);
    fputs(",\"chip\":", f);
    json_write_string(f, st->chip);
    fputs(",\"country\":", f);
    json_write_string(f, st->country);
    fputs("}\n", f);
}

/* GET /api/usb-wifi: the dongle toggle, the active radio and its driver. */
void render_usb_wifi_json(int fd) {
    struct usb_wifi_state st;
    FILE *f;
    read_usb_wifi_state(&st);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    write_usb_wifi_json(f, &st);
    fclose(f);
}

/* POST /api/usb-wifi {"enabled": true|false}: writes ENABLED (keeping a
 * valid COUNTRY=) and, when switching on, kicks the port service; the
 * promotion itself is bounded and falls back to the built-in radio on any
 * failure. On a stock kernel: 409 and the conf is never written. */
void render_usb_wifi_set_json(int fd, const struct request *req) {
    struct usb_wifi_state st;
    char conf[640], country[4];
    int want, lock_fd;
    FILE *f;
    want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    if (want < 0 || (req->body && !json_top_member(req->body, "enabled"))) {
        send_multi_remote_error(fd, "400 Bad Request", "Send {\"enabled\": true|false}.", NULL, NULL);
        return;
    }
    read_usb_wifi_state(&st);
    if (!st.supported) {
        send_multi_remote_error(fd, "409 Conflict",
            "External USB Wi-Fi needs the newer hub kernel.", "supported", "false");
        return;
    }
    lock_fd = open(USB_WIFI_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict", "The hub is already changing this setting.", NULL, NULL);
        return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    snprintf(country, sizeof(country), "%s", st.country);
    if (country[0])
        snprintf(conf, sizeof(conf), "ENABLED=%d\nCOUNTRY=%s", want, country);
    else
        snprintf(conf, sizeof(conf), "ENABLED=%d", want);
    if (write_file_atomic(USB_WIFI_DONGLE_CONF, conf, strlen(conf)) != 0) {
        close(lock_fd);
        send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
        return;
    }
    if (want == 1 && access(USB_PORT_SERVICE, X_OK) == 0) {
        spawn_detached(USB_PORT_SERVICE " wifi >/dev/null 2>&1");
        spawn_detached(USB_PORT_SERVICE " wifi-watchdog >/dev/null 2>&1");
    }
    read_usb_wifi_state(&st);
    f = send_json_start(fd, "200 OK");
    if (f) {
        write_usb_wifi_json(f, &st);
        fclose(f);
    }
    close(lock_fd);
}

/* GET /api/network-overview: Wi-Fi, both interfaces, the routing table and
 * DNS, from `usb_eth_service.sh overview` (read-only). Loaded by the Wired
 * Ethernet page when shown and every few seconds while open, not on every
 * status poll: it runs wpa_cli, iwconfig, ifconfig and route. */

/* One line's value with control characters dropped (an SSID keeps every
 * printable character; json_write_string escapes it). */
static void overview_text(const char *line, char *out, size_t outlen) {
    size_t n = 0;
    for (; *line && *line != '\n' && n + 1 < outlen; line++) {
        unsigned char c = (unsigned char)*line;
        if (c >= 0x20 && c != 0x7f) out[n++] = (char)c;
    }
    out[n] = 0;
}

/* A "|"-separated overview line's value, with the usual safe characters. */
static void overview_fields(const char *line, const char *key, char *out, size_t outlen) {
    char *p;
    config_line_value(line, key, out, outlen);
    for (p = out; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && !strchr(" .:-_/|", c)) *p = '?';
    }
}

/* The cable's link, from /sys/class/net/<iface>/carrier as codex_usbeth reads
 * it. Unreadable (the kernel refuses it while the interface is down) is no
 * link. "up" is only the administrative flag: an unplugged cable leaves it set. */
static int overview_carrier(const char *iface) {
    char path[64], v[4] = "";
    const char *p;
    FILE *cf;
    if (!iface[0] || iface[0] == '.' || strlen(iface) > 15) return 0;
    for (p = iface; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') return 0;
    snprintf(path, sizeof(path), "/sys/class/net/%s/carrier", iface);
    cf = fopen(path, "r");
    if (!cf) return 0;
    if (!fgets(v, sizeof(v), cf)) v[0] = 0;
    fclose(cf);
    return v[0] == '1';
}

/* "iface=name|kind|ip|mask|mac|up|rx|tx|rxerr|txerr" as a JSON object body. */
static void write_overview_iface(FILE *f, const char *line) {
    char copy[256], *field[10], *p;
    int i = 0, speed = 0, duplex = 0;
    overview_fields(line, "iface", copy, sizeof(copy));
    for (p = copy; i < 10; i++) {
        field[i] = p;
        p = strchr(p, '|');
        if (!p) { i++; break; }
        *p++ = 0;
    }
    for (; i < 10; i++) field[i] = "";
    fputs("{\"interface\":", f);
    json_write_string(f, field[0]);
    json_write_opt_string(f, "ip", field[2]);
    json_write_opt_string(f, "netmask", field[3]);
    json_write_opt_string(f, "mac", field[4]);
    fprintf(f, ",\"up\":%s", strcmp(field[5], "1") == 0 ? "true" : "false");
    json_write_opt_number(f, "rxBytes", field[6]);
    json_write_opt_number(f, "txBytes", field[7]);
    json_write_opt_number(f, "rxErrors", field[8]);
    json_write_opt_number(f, "txErrors", field[9]);
    if (strcmp(field[1], "wired") == 0) {
        int carrier = strcmp(field[5], "1") == 0 && overview_carrier(field[0]);
        fprintf(f, ",\"carrier\":%s", carrier ? "true" : "false");
        /* Without a link the driver may still report the last speed. */
        if (carrier) usb_eth_link(field[0], &speed, &duplex);
        if (speed > 0) fprintf(f, ",\"speedMbps\":%d,\"fullDuplex\":%s", speed, duplex ? "true" : "false");
        else fputs(",\"speedMbps\":null,\"fullDuplex\":null", f);
    }
}

void render_network_overview_json(int fd) {
    enum { OVERVIEW_BYTES = 8192 };
    char *out = (char *)malloc(OVERVIEW_BYTES), v[160], ssid[160];
    const char *line, *wifi_line = NULL, *wired_line = NULL;
    static const char *wifi_text[][2] = {
        { "wifi_state", "state" }, { "wifi_bssid", "bssid" }, { "wifi_security", "security" },
        { "wifi_cipher", "cipher" }, { "wifi_standard", "standard" }, { "wifi_frequency", "frequencyGhz" },
        { "wifi_bit_rate", "bitRate" }, { "wifi_quality", "quality" },
    };
    static const char *wifi_int[][2] = {
        { "wifi_signal", "signalDbm" }, { "wifi_noise", "noiseDbm" }, { "wifi_tx_power", "txPowerDbm" },
    };
    size_t i;
    int first;
    FILE *f;
    if (!out) {
        send_multi_remote_error(fd, "500 Internal Server Error", "Out of memory.", NULL, NULL);
        return;
    }
    if (access(USB_ETH_SERVICE, X_OK) != 0) {
        free(out);
        f = send_json_start(fd, "200 OK");
        if (f) { fputs("{\"ok\":true,\"available\":false}\n", f); fclose(f); }
        return;
    }
    run_cmd(USB_ETH_SERVICE " overview 2>/dev/null", out, OVERVIEW_BYTES);
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, "iface=", 6) == 0) {
            if (strstr(line, "|wifi|") && !wifi_line) wifi_line = line;
            else if (strstr(line, "|wired|") && !wired_line) wired_line = line;
        }
    }
    f = send_json_start(fd, "200 OK");
    if (!f) { free(out); return; }
    fputs("{\"ok\":true,\"available\":true,\"wifi\":", f);
    if (wifi_line) {
        write_overview_iface(f, wifi_line);
        ssid[0] = 0;
        for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
            if (strncmp(line, "wifi_ssid=", 10) == 0) overview_text(line + 10, ssid, sizeof(ssid));
        json_write_opt_string(f, "ssid", ssid);
        for (i = 0; i < sizeof(wifi_text) / sizeof(wifi_text[0]); i++) {
            usb_eth_value(out, wifi_text[i][0], v, sizeof(v));
            json_write_opt_string(f, wifi_text[i][1], v);
        }
        for (i = 0; i < sizeof(wifi_int) / sizeof(wifi_int[0]); i++) {
            usb_eth_value(out, wifi_int[i][0], v, sizeof(v));
            json_write_opt_int(f, wifi_int[i][1], v);
        }
        usb_eth_value(out, "wifi_suspended", v, sizeof(v));
        fprintf(f, ",\"suspended\":%s", strcmp(v, "1") == 0 ? "true" : "false");
        usb_eth_value(out, "wifi_radio", v, sizeof(v));
        fputs(",\"radio\":", f);
        json_write_string(f, strcmp(v, "usb") == 0 ? "usb" : "builtin");
        usb_eth_value(out, "wifi_driver", v, sizeof(v));
        json_write_opt_string(f, "driver", v);
        usb_eth_value(out, "wifi_chip", v, sizeof(v));
        json_write_opt_string(f, "chip", v);
        fputs("}", f);
    } else {
        fputs("null", f);
    }
    fputs(",\"wired\":", f);
    if (wired_line) {
        write_overview_iface(f, wired_line);
        usb_eth_value(out, "wired_mode", v, sizeof(v));
        fputs(",\"mode\":", f);
        json_write_string(f, strcmp(v, "static") == 0 ? "static" : "dhcp");
        fputs("}", f);
    } else {
        fputs("null", f);
    }
    fputs(",\"routes\":[", f);
    first = 1;
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        char copy[160], *field[6], *p;
        int n = 0;
        if (strncmp(line, "route=", 6) != 0) continue;
        overview_fields(line, "route", copy, sizeof(copy));
        for (p = copy; n < 6; n++) {
            field[n] = p;
            p = strchr(p, '|');
            if (!p) { n++; break; }
            *p++ = 0;
        }
        if (n < 6) continue;
        fputs(first ? "{\"destination\":" : ",{\"destination\":", f);
        first = 0;
        json_write_string(f, field[0]);
        fputs(",\"gateway\":", f); json_write_string(f, field[1]);
        fputs(",\"netmask\":", f); json_write_string(f, field[2]);
        fputs(",\"flags\":", f); json_write_string(f, field[3]);
        json_write_opt_int(f, "metric", field[4]);
        fputs(",\"interface\":", f); json_write_string(f, field[5]);
        fputs("}", f);
    }
    fputs("],\"dns\":[", f);
    first = 1;
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, "dns=", 4) != 0) continue;
        overview_text(line + 4, v, sizeof(v));
        if (!v[0]) continue;
        if (!first) fputc(',', f);
        json_write_string(f, v);
        first = 0;
    }
    fputs("]", f);
    usb_eth_value(out, "lan_dev", v, sizeof(v));
    json_write_opt_string(f, "lanInterface", v);
    usb_eth_value(out, "gateway", v, sizeof(v));
    json_write_opt_string(f, "gateway", v);
    usb_eth_value(out, "cloud_blocker", v, sizeof(v));
    fprintf(f, ",\"cloudBlocker\":%s", strcmp(v, "1") == 0 ? "true" : "false");
    /* The USB Wi-Fi dongle toggle and the active radio, same words as
     * GET /api/usb-wifi (usb_eth_service.sh overview carries the lines). */
    usb_eth_value(out, "usb_wifi_enabled", v, sizeof(v));
    fprintf(f, ",\"usbWifi\":{\"enabled\":%s", strcmp(v, "1") == 0 ? "true" : "false");
    usb_eth_value(out, "usb_wifi_supported", v, sizeof(v));
    fprintf(f, ",\"supported\":%s", strcmp(v, "1") == 0 ? "true" : "false");
    usb_eth_value(out, "wifi_radio", v, sizeof(v));
    fputs(",\"radio\":", f);
    json_write_string(f, strcmp(v, "usb") == 0 ? "usb" : "builtin");
    usb_eth_value(out, "wifi_driver", v, sizeof(v));
    json_write_opt_string(f, "driver", v);
    usb_eth_value(out, "usb_wifi_country", v, sizeof(v));
    json_write_opt_string(f, "country", v);
    fputs("}}\n", f);
    fclose(f);
    free(out);
}

/* Checks static settings the way usb_eth_service.sh's static_settings does.
 * On a problem: the message and the field it's about. */
static int usb_eth_static_ok(const char *address, const char *netmask, const char *gateway,
        const char *dns1, const char *dns2, const char **error, const char **field) {
    unsigned long a, m, g, d, net, bcast, host;
    const char *dns[2];
    int i, bits = 0;
    if (!parse_ipv4_strict(address, &a)) { *error = "The address must be four numbers 0-255, like 192.168.1.20."; *field = "address"; return 0; }
    if (!parse_ipv4_strict(netmask, &m)) { *error = "The subnet mask must be four numbers 0-255, like 255.255.255.0."; *field = "netmask"; return 0; }
    host = ~m & 0xffffffffUL;
    if ((host & (host + 1)) != 0) { *error = "That isn't a valid subnet mask."; *field = "netmask"; return 0; }
    /* Bounded: for mask 0.0.0.0 host is all ones (host + 1 wraps on the
     * hub's 32-bit unsigned long), and a shift by 32 is undefined; MIPS
     * shifts by 0 instead, so an unbounded loop never ends. */
    for (; bits < 32 && (host >> bits); bits++) {}
    if (bits < 2 || bits > 24) { *error = "Use a subnet mask from 255.0.0.0 (/8) to 255.255.255.252 (/30)."; *field = "netmask"; return 0; }
    net = a & m;
    bcast = net | host;
    if ((a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) >= 224) { *error = "That address can't be used on a network."; *field = "address"; return 0; }
    if (a == net || a == bcast) { *error = "That's the subnet's network or broadcast address; pick another."; *field = "address"; return 0; }
    if (gateway[0]) {
        if (!parse_ipv4_strict(gateway, &g)) { *error = "The router address must be four numbers 0-255."; *field = "gateway"; return 0; }
        if ((g & m) != net || g == net || g == bcast) { *error = "The router must be on the same subnet as the address."; *field = "gateway"; return 0; }
        if (g == a) { *error = "The router can't have the hub's own address."; *field = "gateway"; return 0; }
    }
    dns[0] = dns1; dns[1] = dns2;
    for (i = 0; i < 2; i++) {
        if (!dns[i][0]) continue;
        if (!parse_ipv4_strict(dns[i], &d) || d == 0) { *error = "A DNS server must be four numbers 0-255."; *field = i ? "dns2" : "dns1"; return 0; }
    }
    return 1;
}

/* POST /api/usb-eth: any of "enabled" and "wifiOff" (top-level true/false)
 * and "ipMode" ("dhcp", or "static" with "address", "netmask", "gateway",
 * "dns1", "dns2"). The other settings in usb_eth.conf are kept; switching to
 * DHCP keeps the static values, for the form. The worker reads WIFI_OFF and
 * the address settings on its next pass; only "enabled" starts or stops it. */
void render_usb_eth_set_json(int fd, const struct request *req) {
    struct usb_eth_state st;
    char out[512], old[512], conf[512], ip_mode[16];
    char en[8], woff[8], mode[16], address[20], netmask[20], gateway[20], dns[48], dns1[20], dns2[20];
    const char *error = NULL, *field = NULL;
    int want, wifi_off, has_mode, lock_fd, i;
    FILE *f;
    want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    wifi_off = req->body ? json_top_bool(req->body, "wifiOff", -1) : -1;
    has_mode = req->body ? json_top_string(req->body, "ipMode", ip_mode, sizeof(ip_mode)) : 0;
    if ((want < 0 && wifi_off < 0 && has_mode == 0) ||
        (want < 0 && req->body && json_top_member(req->body, "enabled")) ||
        (wifi_off < 0 && req->body && json_top_member(req->body, "wifiOff")) ||
        has_mode < 0 || (has_mode && strcmp(ip_mode, "dhcp") != 0 && strcmp(ip_mode, "static") != 0)) {
        send_multi_remote_error(fd, "400 Bad Request",
            "Send {\"enabled\": true|false}, {\"wifiOff\": true|false} and/or {\"ipMode\": \"dhcp\"|\"static\", ...}.", NULL, NULL);
        return;
    }
    if (has_mode && strcmp(ip_mode, "static") == 0) {
        static const char *keys[] = { "address", "netmask", "gateway", "dns1", "dns2" };
        char *vals[] = { address, netmask, gateway, dns1, dns2 };
        for (i = 0; i < 5; i++) {
            if (json_top_string(req->body, keys[i], vals[i], sizeof(address)) < 0) {
                send_multi_remote_error(fd, "400 Bad Request", "Address fields must be plain strings.", "field", keys[i]);
                return;
            }
        }
        if (!usb_eth_static_ok(address, netmask, gateway, dns1, dns2, &error, &field)) {
            send_multi_remote_error(fd, "400 Bad Request", error, "field", field);
            return;
        }
    }
    /* Close-on-exec, like the client socket below: the service's worker,
     * started from here, lives on, and must hold neither (an inherited lock
     * refuses every later change; an inherited socket never ends the reply). */
    lock_fd = open(USB_ETH_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict", "The hub is already changing this setting.", NULL, NULL);
        return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    read_usb_eth_state(&st);
    if (want == 1 && !st.kernel_compatible) {
        close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict",
            "This hub's kernel is not the build USB Ethernet was made for (2.6.31-g89d565c).",
            "kernel", st.kernel);
        return;
    }
    /* The whole file, from what's there and what changes. */
    if (read_text(USB_ETH_CONF, old, sizeof(old)) <= 0) old[0] = 0;
    snprintf(en, sizeof(en), "%d", want >= 0 ? want : usb_eth_conf_enabled());
    usb_eth_value(old, "WIFI_OFF", woff, sizeof(woff));
    if (wifi_off >= 0) snprintf(woff, sizeof(woff), "%d", wifi_off);
    if (strcmp(woff, "1") != 0) snprintf(woff, sizeof(woff), "0");
    usb_eth_value(old, "IP_MODE", mode, sizeof(mode));
    if (strcmp(mode, "static") != 0) snprintf(mode, sizeof(mode), "dhcp");
    if (has_mode && strcmp(ip_mode, "static") == 0) {
        snprintf(mode, sizeof(mode), "static");
        snprintf(dns, sizeof(dns), "%s%s%s", dns1, (dns1[0] && dns2[0]) ? " " : "", dns2);
    } else {
        if (has_mode) snprintf(mode, sizeof(mode), "dhcp");
        usb_eth_value(old, "IP_ADDRESS", address, sizeof(address));
        usb_eth_value(old, "IP_NETMASK", netmask, sizeof(netmask));
        usb_eth_value(old, "IP_GATEWAY", gateway, sizeof(gateway));
        usb_eth_value(old, "IP_DNS", dns, sizeof(dns));
    }
    snprintf(conf, sizeof(conf), "ENABLED=%s\nWIFI_OFF=%s\nIP_MODE=%s\nIP_ADDRESS=%s\nIP_NETMASK=%s\nIP_GATEWAY=%s\nIP_DNS=%s",
        en, woff, mode, address, netmask, gateway, dns);
    if (write_file_atomic(USB_ETH_CONF, conf, strlen(conf)) != 0) {
        close(lock_fd);
        send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
        return;
    }
    if (want == 1 && access(USB_ETH_SERVICE, X_OK) == 0)
        run_cmd(USB_ETH_SERVICE " start --force >/dev/null 2>&1", out, sizeof(out));
    read_usb_eth_state(&st);
    f = send_json_start(fd, "200 OK");
    if (f) {
        write_usb_eth_json(f, &st);
        fclose(f);
    }
    close(lock_fd);
    /* After the reply: stopping removes the wired address, and a browser
     * connected through it (with Wi-Fi off) would otherwise never get the
     * answer. */
    if (want == 0 && access(USB_ETH_SERVICE, X_OK) == 0)
        (void)spawn_detached("sleep 2; " USB_ETH_SERVICE " stop-if-disabled");
}


/* -------------------------------------------------------------------------
 * Matter USB pack safe eject (BUILD_MATTER_1_KERNEL_USB_PLUMBING_PROMPT).
 * API only: the UI arrives in step 3. The helper stops the step-2 hook,
 * unmounts the verified pack, swaps off only the USB swap partition (zram
 * stays up) and unmounts the drive.
 * ------------------------------------------------------------------------- */
#define MATTER_USB_HELPER "/data/codex/matter_usb.sh"

/* GET /api/matter: the step-1 plumbing state, for the step-3 UI. */
void render_matter_status_json(int fd) {
    char out[768];
    FILE *f;
    int rc;
    if (access(MATTER_USB_HELPER, X_OK) != 0) {
        send_multi_remote_error(fd, "409 Conflict",
            "Matter needs the newer hub kernel.", "supported", "false");
        return;
    }
    rc = run_cmd_timed(MATTER_USB_HELPER " status 2>/dev/null", out, sizeof(out), 5000);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    if (rc == 0 && strstr(out, "\"ok\":true") != NULL) {
        fputs(out, f);
        if (!out[0] || out[strlen(out) - 1] != '\n') fputc('\n', f);
    } else {
        fputs("{\"ok\":true,\"supported\":true,\"status_unavailable\":true}\n", f);
    }
    fclose(f);
}

/* POST /api/matter/eject: stop the hook, unmount the pack, swap off, unmount.
 * The reply is sent before the helper's final unmount so a browser that is
 * connected over the USB Ethernet path (which goes away) still gets it. */
void render_matter_eject_json(int fd) {
    char out[512];
    int rc;
    if (access(MATTER_USB_HELPER, X_OK) != 0) {
        send_multi_remote_error(fd, "409 Conflict",
            "Matter needs the newer hub kernel.", "supported", "false");
        return;
    }
    rc = run_cmd_timed(MATTER_USB_HELPER " eject 2>/dev/null", out, sizeof(out), 30000);
    if (rc == 0 && strstr(out, "\"ok\":true") != NULL) {
        FILE *f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs(out, f);
        if (!out[0] || out[strlen(out) - 1] != '\n') fputc('\n', f);
        fclose(f);
        return;
    }
    send_multi_remote_error(fd, "409 Conflict",
        "The USB pack could not be ejected cleanly.", "detail", out[0] ? out : "helper failed");
}
