#ifndef WEBUI_SYSCONFIG_H
#define WEBUI_SYSCONFIG_H

#include "config_paths.h"

#ifndef HOSTS_FILE
#define HOSTS_FILE "/etc/hosts"
#endif
#define TOUCH_PROBE_MARK "# codex: Harmony Touch sync probe"
#define TOUCH_PROBE_LINE "127.0.0.1\tping.myharmony.com\t" TOUCH_PROBE_MARK

/* Filter local service syslog lines for Settings -> System -> Logs.
 * connect.statedigest?get polls carry id "codex-..." and answer HTTP-style
 * 304 (Not Modified) whenever stateVersion has not changed; without excluding
 * them, 3 lines per poll drown out real codex/mqtt events in the 25-line tail. */
#define SYSTEM_SYSLOG_FILTER \
    "logread 2>/dev/null | grep -i 'codex\\|mqtt' 2>/dev/null | " \
    "grep -v -F 'cmd: connect.statedigest?get' 2>/dev/null"

/* The newest 25 lines of a log, with awk: BusyBox 1.13 has no tail and
   run_cmd() keeps only the head of long output. */
#define SYSTEM_LOG_TAIL \
    "awk '{l[NR%25]=$0} END {for (i = NR - 24; i <= NR; i++) if (i > 0) print l[i%25]}'"

/* Settings -> System -> Logs: the RAM logs (capped, one rotation each, gone at
 * the next reboot) followed by the one file that stays on flash, the
 * breadcrumb of boots and error-level lines from before the last reboot.
 * Every section is cut to its newest lines with awk: BusyBox has no tail and
 * run_cmd() keeps only the head of long output. */
#define SYSTEM_RAM_LOG_SECTIONS \
    "echo '--- startup log (newest lines) ---'; " \
    SYSTEM_LOG_TAIL " " INIT_LOG " 2>/dev/null; echo; " \
    "if [ -f " RECOVERY_LOG " ]; then echo '--- recovery log (newest lines) ---'; " \
    SYSTEM_LOG_TAIL " " RECOVERY_LOG "; echo; fi; " \
    "if [ -f " BTHID_KEYBOARD_LOG " ]; then echo '--- Bluetooth keyboard log (newest lines) ---'; " \
    SYSTEM_LOG_TAIL " " BTHID_KEYBOARD_LOG "; echo; fi; " \
    "if [ -f " IR_EVENT_LOG " ]; then echo '--- IR event log (newest lines) ---'; " \
    SYSTEM_LOG_TAIL " " IR_EVENT_LOG "; echo; fi; " \
    "echo '--- local service syslog (newest lines) ---'; " \
    SYSTEM_SYSLOG_FILTER " | " SYSTEM_LOG_TAIL

#define SYSTEM_BREADCRUMB_SECTION \
    "if [ -f " BREADCRUMB_LOG " ]; then " \
    SYSTEM_LOG_TAIL " " BREADCRUMB_LOG "; fi"

int cloud_value_enabled(const char *raw);
int cloud_value_known(const char *raw);
int load_cloud_blocker(void);
int touch_probe_hosts_text(const char *current, int enabled, char *out, size_t outlen);
void sync_touch_probe_hosts(int enabled);
int save_cloud_blocker(int enabled);
int safe_tz_value(const char *s, const char *extra, size_t max);
int save_timezone(const char *zone, const char *posix);
void send_timezone_download(int fd);
int normalize_ntp_servers(const char *in, char *out, size_t out_size);
int save_ntp_servers(const char *servers);
void send_ntp_download(int fd);
void send_cloud_download(int fd);
void send_bt_devices_download(int fd);
void load_mqtt(struct mqtt_config *cfg);
int save_mqtt(const struct mqtt_config *cfg);
void load_wifi(struct wifi_config *cfg);
void wifi_configured_country(char *out, size_t outlen);
int save_wifi(const struct wifi_config *cfg);
/* 1 when the running hub's supplicant can do SAE/WPA3: the 6.18 initramfs
 * writes WIFI_SAE_MARKER at boot only after verifying the mtd5 module store
 * (which carries the wolfSSL supplicant), and the kernel is the 6.x line.
 * Stock 2.6.31 and older 6.18 images without the marker report 0. */
int wifi_sae_supported(void);
#ifndef WIFI_SAE_MARKER
#define WIFI_SAE_MARKER "/ram/codex-wpa3-capable"
#endif
#ifndef WIFI_OSRELEASE_FILE
#define WIFI_OSRELEASE_FILE "/proc/sys/kernel/osrelease"
#endif
char *redact_wpa_psk(const char *raw);
char *redact_json_password(const char *raw);
char *wifi_payload_with_restored_psk(const char *payload);
char *mqtt_payload_with_restored_password(const char *payload);
void send_secret_download(int fd, const char *path, const char *filename,
                                 const char *ctype, int mqtt);
void trigger_mqtt_discover(void);
int tcp_established(const char *host, int port);
void handle_mqtt(int fd, const struct request *req);
void handle_wifi(int fd, const struct request *req);
void handle_system(int fd, const struct request *req);
void render_system_status_json(int fd);
void render_update_status_json(int fd);
void render_version_json(int fd);

#endif /* WEBUI_SYSCONFIG_H */
