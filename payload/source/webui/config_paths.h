#ifndef WEBUI_CONFIG_PATHS_H
#define WEBUI_CONFIG_PATHS_H

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef MQTT_CONFIG
#define MQTT_CONFIG "/data/codexmqtt/config.json"
#endif
#ifndef WPA_CONFIG
#define WPA_CONFIG "/etc/wpa_supplicant.conf"
#endif
/* Placeholder served in place of the Wi-Fi / MQTT password in export
   responses while web UI sign-in is off. Restoring a file that contains it
   keeps the secret already stored on the hub. */
#define REDACTED_SECRET "__REDACTED__"
#ifndef HUB_ID_FILE
#define HUB_ID_FILE "/data/codex/hub_id"
#endif
#ifndef CLOUD_BLOCKER_CONFIG
#define CLOUD_BLOCKER_CONFIG "/data/codex/cloud_blocker.conf"
#endif
#ifndef TIMEZONE_CONFIG
#define TIMEZONE_CONFIG "/data/codex/timezone.conf"
#endif
/* Custom NTP servers the clock sync in netservicestarter.lua asks instead of
   the default public ones: one host or IPv4 address per line. */
/* External USB Wi-Fi dongle (docs/USB_5GHZ_WIFI.md): the opt-in conf the
 * port service and these routes share, and the built-in radio's saved MAC
 * (written once by usb_port_service.sh when a dongle is promoted, so the
 * hub's identity survives radio swaps). */
/* Running kernel release (the 6.18 gate for kernel-only features);
 * sysconfig.h's SAE check uses the same file. */
#ifndef WIFI_OSRELEASE_FILE
#define WIFI_OSRELEASE_FILE "/proc/sys/kernel/osrelease"
#endif
#ifndef USB_WIFI_DONGLE_CONF
#define USB_WIFI_DONGLE_CONF "/data/codex/usb_wifi_dongle.conf"
#endif
#ifndef BUILTIN_WIFI_MAC_FILE
#define BUILTIN_WIFI_MAC_FILE "/data/codex/builtin_wifi_mac"
#endif
#ifndef BUILTIN_ATH9_ADDRESS_FILE
#define BUILTIN_ATH9_ADDRESS_FILE "/sys/class/net/ath9/address"
#endif
#ifndef USB_WIFI_NET_DIR
#define USB_WIFI_NET_DIR "/sys/class/net"
#endif
#ifndef NTP_SERVERS_CONFIG
#define NTP_SERVERS_CONFIG "/data/codex/ntp_servers.conf"
#endif
#define NTP_SERVERS_MAX 3
#define NTP_HOST_MAX 253
/* Activity time restrictions, read by netservicestarter.lua (see
   restriction_entry for the shape). */
/* Night mode for the hub's front light (#279). Both files are the Linux 6.18 kernel's
 * harmony_pimento driver; the stock 2.6.31 kernel has neither, and the apps are told so
 * through GET /api/version (no "night-mode" feature). NIGHT_MODE_CONF is the saved setting,
 * applied at boot by /init. tools/night-mode-test points all three at a temporary directory. */
#ifndef NIGHT_MODE_SYSFS
#define NIGHT_MODE_SYSFS "/sys/class/input/input0/night_mode"
#endif
#ifndef LED_FIND_SYSFS
#define LED_FIND_SYSFS "/sys/class/input/input0/led_find"
#endif
#ifndef NIGHT_MODE_CONF
#define NIGHT_MODE_CONF "/data/codex/night_mode.conf"
#endif
#ifndef ACTIVITY_RESTRICTIONS
#define ACTIVITY_RESTRICTIONS "/data/codex/activity-restrictions.json"
#endif
#ifndef ACTIVITY_RESTRICTIONS_LOCK
#define ACTIVITY_RESTRICTIONS_LOCK "/var/run/codex-activity-restrictions.lock"
#endif
#ifndef SWITCH2_HCITOOL_PATH
#define SWITCH2_HCITOOL_PATH "/usr/bin/hcitool"
#endif
#ifndef SWITCH2_LOCK_FILE
#define SWITCH2_LOCK_FILE "/var/run/codex-switch2-wake.lock"
#endif
#ifndef SWITCH2_BURST_MS
#define SWITCH2_BURST_MS 2000
#endif
#ifndef WEBUI_AUTH_CONFIG /* tools/bt_harmony_webui_harness.c points it elsewhere */
#define WEBUI_AUTH_CONFIG "/data/codex/webui_auth.conf"
#endif
#ifndef DEVICE_LIST /* tools/pairing-status-test points it at a fixture */
#define DEVICE_LIST "/data/resources/DeviceList.json"
#endif
#ifndef FUNCTION_LIST
#define FUNCTION_LIST "/data/resources/FunctionList.json"
#endif
#ifndef PROTOCOL_LIST
#define PROTOCOL_LIST "/data/resources/ProtocolList.json"
#endif
#ifndef ACTIVITY_LIST
#define ACTIVITY_LIST "/data/resources/ActivityList.json"
#endif
#ifndef MAP_LIST
#define MAP_LIST "/data/resources/MapList.json"
#endif
#ifndef AUTOMATION_CONFIG
#define AUTOMATION_CONFIG "/data/resources/AutomationConfig.json"
#endif
#ifndef OFFLINE_EGRESS_GUARD
#define OFFLINE_EGRESS_GUARD "/data/codex/offline_egress_guard.sh"
#endif
#ifndef RESOURCE_RELOAD_FLAG
#define RESOURCE_RELOAD_FLAG "/data/codex/reload_resources"
#endif
#define PAIRED_DEVICE_MAP_FLAG "/var/volatile/codex-repair-paired-device-maps"
#ifndef RESOURCE_BACKUP_DIR
#define RESOURCE_BACKUP_DIR "/data/codex/resource-backups"
#endif
/* The writer plugin's heartbeat: its worker rewrites this RAM file about
   every 2 s, stamped with the boot uptime it was written at
   (payload/activity/codexactivity.lua, configReady.publish). */
#ifndef CONFIG_READY_FILE
#define CONFIG_READY_FILE "/var/volatile/codex-config-ready.json"
#endif
#ifndef CONFIG_READY_UPTIME_FILE
#define CONFIG_READY_UPTIME_FILE "/proc/uptime"
#endif
#ifndef ACTIVITY_REQUEST_FILE
#define ACTIVITY_REQUEST_FILE "/var/volatile/codex-activity-request.json"
#endif
#ifndef ACTIVITY_RESPONSE_FILE
#define ACTIVITY_RESPONSE_FILE "/var/volatile/codex-activity-response.json"
#endif
#ifndef ACTIVITY_LOCK_FILE
#define ACTIVITY_LOCK_FILE "/var/volatile/codex-activity.lock"
#endif
#ifndef ACTIVITY_STAGE_ACTIVITIES
#define ACTIVITY_STAGE_ACTIVITIES "/var/volatile/codex-activity-stage-ActivityList.json"
#endif
#ifndef ACTIVITY_STAGE_MAPS
#define ACTIVITY_STAGE_MAPS "/var/volatile/codex-activity-stage-MapList.json"
#endif
#ifndef ACTIVITY_STAGE_FUNCTIONS
#define ACTIVITY_STAGE_FUNCTIONS "/var/volatile/codex-activity-stage-FunctionList.json"
#endif
#ifndef PROC_MEMINFO_PATH
#define PROC_MEMINFO_PATH "/proc/meminfo"
#endif
#ifndef HA_STATE_FILE
#define HA_STATE_FILE "/var/volatile/codex-ha-state.json"
#endif
#ifndef HA_STATE_LOCK_FILE
#define HA_STATE_LOCK_FILE "/var/volatile/codex-ha-state.lock"
#endif
/* Melodious's own logs live in RAM, capped, with one rotation each: a log on
 * flash costs mtd4 (every /cache write on 6.18) or mtd5, and an uncapped one
 * eventually fills the partition the hub boots from. The one file kept on
 * flash is BREADCRUMB_LOG, so the evidence of why a hub rebooted survives. */
#ifndef INIT_LOG
#define INIT_LOG "/var/volatile/codex-init.log"
#endif
#define INIT_LOG_MAX_BYTES 32768
#ifndef RECOVERY_LOG
#define RECOVERY_LOG "/var/volatile/codex-recovery.log"
#endif
#define RECOVERY_LOG_MAX_BYTES 32768
#ifndef BTHID_KEYBOARD_LOG
#define BTHID_KEYBOARD_LOG "/var/volatile/codex-bthid-keyboard.log"
#endif
#define BTHID_KEYBOARD_LOG_MAX_BYTES 32768
#ifndef IR_EVENT_LOG
#define IR_EVENT_LOG "/var/volatile/codex-ir-events.log"
#endif
#define IR_EVENT_MAX_BYTES 65536
/* The flash breadcrumb: one line per boot plus every error-level Melodious
 * line, appended in batches by codex_breadcrumb.sh and trimmed to the newest
 * 32 KB. Never written per IR send or per poll. */
#ifndef BREADCRUMB_LOG
#define BREADCRUMB_LOG "/data/codex/last-boot.log"
#endif
#define BREADCRUMB_LOG_MAX_BYTES 32768
/* codex_breadcrumb.sh's boot line needs the Melodious version, which is
 * compiled in here and readable nowhere else on the hub. RAM, so publishing it
 * costs no flash. */
#define MELODIOUS_VERSION_FILE "/var/volatile/codex-melodious-version"
/* Remote setup diagnostics: a capture of the remote's setup traffic taken
 * from the hub's syslog ring, in RAM, redacted, capped at REMOTE_DIAG_MAX_BYTES
 * and stopped after REMOTE_DIAG_MAX_SECONDS. The lock is held by the capture
 * process for as long as it runs, which is how one instance at a time is
 * kept. REMOTE_DIAG_LOGREAD is a command found on PATH on the hub; the tests
 * point it at a stand-in. */
#ifndef REMOTE_DIAG_LOG
#define REMOTE_DIAG_LOG "/var/volatile/codex-remote-diag.log"
#endif
#ifndef REMOTE_DIAG_STATE
#define REMOTE_DIAG_STATE "/var/volatile/codex-remote-diag.state"
#endif
#ifndef REMOTE_DIAG_LOCK
#define REMOTE_DIAG_LOCK "/var/run/codex-remote-diag.lock"
#endif
#ifndef REMOTE_DIAG_PID
#define REMOTE_DIAG_PID "/var/run/codex-remote-diag.pid"
#endif
#ifndef REMOTE_DIAG_MAX_BYTES
#define REMOTE_DIAG_MAX_BYTES 65536
#endif
#ifndef REMOTE_DIAG_MAX_SECONDS
#define REMOTE_DIAG_MAX_SECONDS 300
#endif
#ifndef REMOTE_DIAG_LOGREAD
#define REMOTE_DIAG_LOGREAD "logread"
#endif
/* After the remote ends its sync the capture keeps going this long, for the
 * lines that follow, and then ends by itself: the check has its answer. */
#ifndef REMOTE_DIAG_DONE_GRACE_MS
#define REMOTE_DIAG_DONE_GRACE_MS 3000
#endif
#define IR_CANCEL_PREFIX "/tmp/codex_ir_cancel_"
#ifndef BT_TEXT_FIFO
#define BT_TEXT_FIFO "/tmp/bthid_input"
#endif
#ifndef BT_TEXT_STATUS
#define BT_TEXT_STATUS "/tmp/bthid_status"
#endif
#ifndef BT_TARGET_FILE
#define BT_TARGET_FILE "/data/codex/bthid_target"
#endif
#ifndef BT_PROFILE_FILE
#define BT_PROFILE_FILE "/data/codex/bthid_profile"
#endif
#ifndef BT_DEVICE_STORE
#define BT_DEVICE_STORE "/data/codex/bt-devices.json"
#endif
#ifndef RESOURCES_DIR
#define RESOURCES_DIR "/data/resources"
#endif
#ifndef ACCOUNT_PREFERENCES_FILE
#define ACCOUNT_PREFERENCES_FILE "/data/luaworks/provision/preferences"
#endif
#ifndef ACCOUNT_STATEDIGEST_FILE
#define ACCOUNT_STATEDIGEST_FILE "/data/luaworks/tasks/harmonywebservices/core/statedigest"
#endif
#ifndef ACCOUNT_POLICYMGR_FILE
#define ACCOUNT_POLICYMGR_FILE "/data/luaworks/tasks/connectserver/core/policymgr.json"
#endif
#ifndef BACKUP_TWO_SCREEN_CONF
#define BACKUP_TWO_SCREEN_CONF "/data/codex/two_screen.conf"
#endif
#ifndef BACKUP_MULTI_REMOTE_CONF
#define BACKUP_MULTI_REMOTE_CONF "/data/codex/multi_remote.conf"
#endif
#ifndef BT_WEBHOOK_LOCK_FILE
#define BT_WEBHOOK_LOCK_FILE "/var/run/codex-bt-webhook.lock"
#endif
#ifndef BTHID_KEYBOARD_BIN
#define BTHID_KEYBOARD_BIN "/data/codex/bin/codex_bthid_keyboard"
#endif
#define BT_PAIR_AGENT_PID "/var/run/codex-bt-pair-agent.pid"
#define BT_HID_CONTROL_PID "/var/run/codex-bt-hid-control.pid"
/* The agents log to RAM: a launch redirect into a full /cache (jffs2) fails
 * before the agent ever runs, which left Bluetooth HID control down. */
#define BT_PAIR_AGENT_LOG "/var/volatile/codex-bt-pair-agent.log"
#define BT_HID_CONTROL_LOG "/var/volatile/codex-bt-hid-control.log"
/* What the app path asked for and what the radio did about it (#288). In RAM
 * for the same reason, and small enough that a fill cannot lose the lines
 * that matter. */
#ifndef BT_ROUTE_LOG
#define BT_ROUTE_LOG "/var/volatile/codex-bt-route.log"
#endif
#define BT_ROUTE_LOG_MAX_BYTES 32768
/* When an in-process hal/engine call could not even be sent and the old helper
   exec took over, the fallback is noted once a minute at most.  The stamp
   lives in RAM: nothing about a hub call is ever written to flash. */
#ifndef HUB_FALLBACK_STAMP
#define HUB_FALLBACK_STAMP "/var/volatile/codex-hub-fallback.stamp"
#endif
#define HUB_FALLBACK_NOTICE_SECONDS 60
/* One byte per request child that could not use codex_hubd and fell back to
   Phase A's in-process client, so the file's size is the count.  RAM only,
   and capped: it is diagnostics, never state. */
#ifndef HUB_BROKER_FALLBACK_COUNT
#define HUB_BROKER_FALLBACK_COUNT "/var/volatile/codex-hub-broker-fallbacks"
#endif
#define HUB_BROKER_FALLBACK_MAX 65536
#ifndef HUB_BROKER_FALLBACK_STAMP
#define HUB_BROKER_FALLBACK_STAMP "/var/volatile/codex-hub-broker.stamp"
#endif
#ifndef HUBD_SOCKET_PATH
#define HUBD_SOCKET_PATH "/var/volatile/codex-hubd.sock"
#endif
#define CODEX_BIN_DIR "/data/codex/bin"
#define BT_PAIR_AGENT_BIN CODEX_BIN_DIR "/codex_bt_pair_agent"
#ifndef CODEX_HAL_LTCP_BIN
#define CODEX_HAL_LTCP_BIN CODEX_BIN_DIR "/codex_hal_ltcp"
#endif
#ifndef CODEX_HBUS_BIN
#define CODEX_HBUS_BIN CODEX_BIN_DIR "/codex_hbus"
#endif
#define MAX_REQUEST_BODY (1024 * 1024)
#define MAX_ACTIVITY_SAVE_BODY (2 * 1024 * 1024)
/* The request line and headers must fit in this: the body is read straight
   into its own buffer after them, so no request holds a second full-size
   staging copy of its body. */
#define MAX_REQUEST_HEADER 16384
/* POST /api/import takes the backup as a raw JSON body, so it needs no room for
   URL-encoding (which grew Hub 1's 615,602-byte bundle to 97.8% of the 1 MiB
   form limit) and a bundle that also carries the remote backgrounds and
   account files is bigger. 2 MiB is the largest file the hub reads or keeps
   (MAX_RESOURCE_FILE) and well under the 5 MiB data partition. Only one
   import runs at a time (IMPORT_LOCK_FILE) and its members are decoded one at
   a time, so an import child holds about this body plus its largest member:
   at most ~4 MiB, against 11.1 MiB for the form path's nine buffers. */
#define MAX_IMPORT_BODY (2 * 1024 * 1024)
#ifndef IMPORT_LOCK_FILE
#define IMPORT_LOCK_FILE "/var/run/codex-import.lock"
#endif
#define IMPORT_LOCK_BUSY (-1)
#define IMPORT_LOCK_UNAVAILABLE (-2)
/* Concurrent request children (B6). Each child can hold the 1 MiB request
   buffer plus a body copy and handler allocations (~2-3 MiB worst case),
   so 8 caps the worst heap spike near 16-24 MiB on a 32 MiB hub while
   staying well above what the web app, desktop, Android and Home
   Assistant open at once. Over the cap the server answers 503. */
#define MAX_WEBUI_CHILDREN 8
/* Of those children the last two are reserved for health and status reads
   (the hub's own page, /api/version, /api/config-ready, /api/system-status,
   /api/state): a non-health request that finds the general cap taken is
   answered 503 at once, so one slow save or reload cannot take the server
   that answers "is the hub alive" down with it. */
#define WEBUI_GENERAL_CHILDREN 6
/* A client that sends nothing, or stops reading, holds its child for at most
   this long on the way in or out, and REQUEST_READ_DEADLINE_S for the whole
   request (a client trickling a byte at a time included). handle_client
   re-arms the deadline per route once the request is read. */
#define CLIENT_RECV_TIMEOUT_S 15
#define CLIENT_SEND_TIMEOUT_S 30
#define REQUEST_READ_DEADLINE_S 20
#define REQUEST_DEADLINE_S 240
#define REQUEST_LONG_DEADLINE_S 900
/* Every 503 carries this Retry-After, so a polling client backs off instead
   of hammering a hub that has just said it is busy. */
#define WEBUI_RETRY_AFTER_S "5"
#define MAX_RESOURCE_FILE (2 * 1024 * 1024)
#define MAX_DEVICE_SETTINGS 16384
#define MAX_HA_DEVICE_SET (256 * 1024)
#define MAX_HA_DEVICE_REPLY 32768
#define MAX_HA_STATE_BODY 65536
#define MAX_HA_STATES 64
#define MAX_HA_AUTOMATION_ENTITIES 128
#define HA_STATE_STALE_SECONDS 90
#define HA_STATE_RATE_LIMIT_MS 1000
#define MAX_IR_DEVICES 32
#define MAX_IR_COMMANDS 160
#define MAX_IR_STORED_COMMANDS 2048
#define MAX_IR_BATCH_COMMANDS 1024
#define MAX_BT_SEQUENCE_BODY 32768
#define MAX_BT_DEVICES 12
#define MAX_BT_COMMANDS 32
#define MAX_BT_SCRIPT_LEN 2048

/* The Melodious release this hub software belongs to. Bump it in the release
 * commit; GET /api/version reports it so the apps know which hub they talk to. */
#define MELODIOUS_VERSION "2.6.0-rc5"
/* Version of this hub's HTTP API as the apps see it: 1 = /api/version exists.
 * Raise it when a route the apps rely on changes shape. */
#define MELODIOUS_API_LEVEL 1

#define MAX_CATALOG_PROTOCOLS 32
#define MAX_CATALOG_PROTOCOL_BYTES 65536

struct request {
    char method[8];
    char path[256];
    char auth[512];
    /* Content-Type's media type, Origin and Host, for request_same_origin_json(). */
    char content_type[64];
    char origin[256];
    char host[256];
    int has_origin;
    /* Accept-Encoding listed gzip: send_embedded_asset serves the gzip-9
       assets only to a request that asks for them. */
    int accepts_gzip;
    int body_truncated;
    int low_memory;
    /* POST /api/import: set when another restore holds the import lock, in
       which case the body was not read. import_lock_fd is the held lock. */
    int import_busy;
    int import_locked;
    int import_lock_fd;
    char *body;
    size_t body_len;
};

struct mqtt_config {
    int enabled;
    int ha_discovery;
    int port;
    int poll_seconds;
    int keep_alive;
    char host[128];
    char username[128];
    char password[256];
    char base_topic[128];
    char discovery_prefix[128];
    char client_id[128];
    char name[128];
};

struct wifi_config {
    int hidden;
    int open;
    /* WIFI_SEC_* (wifi_mode.h): WPA2 for every legacy config/caller,
     * TRANSITION/WPA3 only when the SAE supplicant is feature-detected. */
    int security;
    /* Regulatory country for wpa_supplicant (two uppercase ASCII letters,
     * "" when unset): from the Wi-Fi form or usb_wifi_dongle.conf COUNTRY=. */
    char country[4];
    char ssid[256];
    /* The network credential: stored as psk= for WPA2/transition and as
     * sae_password= for WPA3-only (load_wifi maps both back into this field,
     * so keep-password and redacted-restore work unchanged in every mode). */
    char psk[256];
};

struct webui_auth_config {
    int enabled;
    char username[64];
    char password[128];
};

struct ir_command {
    char id[32];
    char name[128];
    char keycode[256];
    char raw[2048];
    int protocol_id;
    int learned;
    int has_raw;
};

struct ir_device {
    char id[32];
    char name[128];
    char manufacturer[128];
    char model[128];
    char type[80];
    int control_port;
    int transport;
    int command_count;
    int command_cap;
    /* Grown on the heap to the real command count (at most MAX_IR_COMMANDS).
     * A fixed MAX_IR_COMMANDS array made struct ir_inventory ~12 MB, which a
     * request child could not allocate and zero on a 32 MB hub. */
    struct ir_command *commands;
};

struct ir_inventory {
    int device_count;
    long max_device_id;
    long max_command_id;
    struct ir_device devices[MAX_IR_DEVICES];
};

struct bt_saved_command {
    char id[32];
    char name[128];
    /* Original name token for scripts created before stable IDs existed. */
    char legacy_name[128];
    char script[MAX_BT_SCRIPT_LEN];
    int delay_ms;
    /* Deleted locally but still executable while Harmony retains a reference. */
    int retained;
};

struct bt_saved_device {
    char id[40];
    char name[128];
    char type[40];
    char bdaddr[32];
    int harmony;    /* published as a Harmony device (CommitBtDevices) */
    int press_ms;   /* HID key press duration, 5-500 ms (default 5) */
    int command_count;
    struct bt_saved_command commands[MAX_BT_COMMANDS];
};

struct bt_inventory {
    int device_count;
    struct bt_saved_device devices[MAX_BT_DEVICES];
};

#define BT_HARMONY_REPLY 16384


#endif /* WEBUI_CONFIG_PATHS_H */
