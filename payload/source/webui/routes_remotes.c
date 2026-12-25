#include "config_paths.h"
#include "routes_remotes.h"
#include "auth.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_ir.h"

static int multi_remote_off_pending(void);
static int multi_remote_active(void);
static int rf_equad_of(const char *info, const char *rfid);

/* Night mode for the hub light (#279). With the Linux 6.18 kernel's harmony_pimento driver,
 * night_mode makes the light show only red errors, the pairing blink and factory mode (the
 * driver header has the table of what the stock software writes); everything else, the green
 * idle state and the IR-fire flash included, stays dark. led_find is its bypass: "Find my hub"
 * shows a pattern for 10 s whatever night mode says, then the light returns to the state the
 * stock software left it in. The stock 2.6.31 kernel has neither file; the apps learn that
 * from GET /api/version (the "night-mode" feature is absent) and from "supported":false here. */
#define LED_FIND_PATTERN "3\n" /* red slow blink: what the old pairing_start showed */

int hub_night_mode_supported(void) {
    return access(NIGHT_MODE_SYSFS, W_OK) == 0;
}

static int hub_find_supported(void) {
    return access(LED_FIND_SYSFS, W_OK) == 0;
}

/* One value to a driver file; the driver refuses what it can't take, and a
 * short or failed write shows up at fclose. */
static int write_driver_file(const char *path, const char *value) {
    FILE *f = fopen(path, "w");
    int ok;
    if (!f) return -1;
    ok = fputs(value, f) >= 0;
    return (fclose(f) == 0 && ok) ? 0 : -1;
}

static int night_mode_current(void) {
    char v[8];
    if (!hub_night_mode_supported() || read_text(NIGHT_MODE_SYSFS, v, sizeof(v)) <= 0) return 0;
    return v[0] == '1';
}

/* GET /api/night-mode: { ok, supported, enabled, findSupported }. */
void render_night_mode_json(int fd) {
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"supported\":%s,\"enabled\":%s,\"findSupported\":%s}\n",
        hub_night_mode_supported() ? "true" : "false",
        night_mode_current() ? "true" : "false",
        hub_find_supported() ? "true" : "false");
    fclose(f);
}

/* POST /api/night-mode {"enabled": true|false}. The saved setting (one line, 1
 * or 0; write_file_atomic adds the newline) is written only when it changes (the data partition is flash); /init re-applies it at
 * boot. A hub without the driver's file refuses with 409. */
void render_night_mode_set_json(int fd, const struct request *req) {
    char old[8];
    int want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    int saved_on, changed;
    if (want < 0 || (req->body && !json_top_member(req->body, "enabled"))) {
        send_multi_remote_error(fd, "400 Bad Request", "Send {\"enabled\": true|false}.", NULL, NULL);
        return;
    }
    if (!hub_night_mode_supported()) {
        send_multi_remote_error(fd, "409 Conflict", "Night mode needs the newer hub kernel.", "supported", "false");
        return;
    }
    saved_on = read_text(NIGHT_MODE_CONF, old, sizeof(old)) > 0 && old[0] == '1';
    changed = saved_on != want;
    if (changed && write_file_atomic(NIGHT_MODE_CONF, want ? "1" : "0", 1) != 0) {
        send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
        return;
    }
    if (write_driver_file(NIGHT_MODE_SYSFS, want ? "1\n" : "0\n") != 0) {
        /* keep the saved setting equal to what the light does */
        if (changed) write_file_atomic(NIGHT_MODE_CONF, saved_on ? "1" : "0", 1);
        send_multi_remote_error(fd, "500 Internal Server Error", "The hub's light driver didn't take the change.", NULL, NULL);
        return;
    }
    render_night_mode_json(fd);
}

/* Direct front-LED control.  The hub's hardware daemon drives the front LED
 * through sys.led {action:"<state>"}; the valid states are the exact names the
 * stock engine uses (confirmed against the hardware daemon).  We validate
 * against that set so only states the daemon accepts ever reach it.
 * "find" is Melodious's own: "Find my hub". With the 6.18 driver it goes to
 * led_find, which night mode does not filter and which gives the light back
 * after 10 s; without it, it is pairing_start as before. */
static int led_action_is_valid(const char *action) {
    static const char *const valid[] = {
        "config_success", "config_failure",
        "pairing_start", "pairing_stop",
        "sync_start", "sync_stop",
        "fire_command",
        "fw_download_start", "fw_download_stop",
        "extender_mode", "non_extender_mode",
        NULL
    };
    int i;
    if (!action || !action[0]) return 0;
    for (i = 0; valid[i]; i++) {
        if (strcmp(action, valid[i]) == 0) return 1;
    }
    return 0;
}

void render_led_json(int fd, const struct request *req) {
    char action[64], asked[64], params[128], reply[1024];
    int rc, code;
    FILE *f;
    form_value(req->body, "action", action, sizeof(action));
    snprintf(asked, sizeof(asked), "%s", action);
    if (strcmp(action, "find") == 0) {
        if (hub_find_supported()) {
            if (write_driver_file(LED_FIND_SYSFS, LED_FIND_PATTERN) != 0) {
                send_multi_remote_error(fd, "500 Internal Server Error", "The hub's light driver didn't take the change.", NULL, NULL);
                return;
            }
            f = send_json_start(fd, "200 OK");
            if (!f) return;
            fputs("{\"ok\":true,\"action\":\"find\",\"bypass\":true,\"code\":200}\n", f);
            fclose(f);
            return;
        }
        snprintf(action, sizeof(action), "pairing_start");
    } else if (!led_action_is_valid(action)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid LED action\"}\n", f);
        fclose(f);
        return;
    }
    snprintf(params, sizeof(params), "{\"action\":\"%s\"}", action);
    rc = run_hal_json("sys.led", params, 4, reply, sizeof(reply));
    code = json_int(reply, "code", -1);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":", f); fputs((rc == 0 && code == 200) ? "true" : "false", f);
    fputs(",\"action\":", f); json_write_string(f, asked);
    fputs(",\"bypass\":false", f);
    fprintf(f, ",\"code\":%d", code);
    fputs(",\"reply\":", f); json_write_string(f, reply[0] ? reply : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Harmony RF remotes (Smart Control, Touch, Companion, Smart Keyboard). hal
 * pairs them on the hub with no cloud: rf.info lists the radio's 6 pairing
 * slots, rf.pairing opens its pairing window and rf.unpair frees a slot.
 * After a pair stock hal unpairs any older remote of the same kind (it keeps
 * one per EquadID); with multi-remote on (docs/MULTI_REMOTE.md) rcS.local has
 * bind-mounted a hal that keeps that rule only for remotes with a screen and
 * the keyboard.
 * Either way the pair reply carries the slot table from before and after the
 * window for the page to compare. While a window is open nothing here reads
 * rf.info: hal reads the same slot registers to decide what to unpair, and
 * two readers can take each other's answers. The lock is inherited by
 * codex_hal_ltcp, so it holds until the window closes even if this child dies
 * first. */
#ifndef RF_PAIR_LOCK
#define RF_PAIR_LOCK "/var/run/codex-rf-pair.lock"
#endif
#define RF_PAIR_DEFAULT_SECONDS 60
#define RF_PAIR_MIN_SECONDS 10
#define RF_PAIR_MAX_SECONDS 120

/* fd holding the lock, -1 while a window is open, -2 when the lock can't be made. */
static int rf_pair_lock(void) {
    int fd = open(RF_PAIR_LOCK, O_RDWR | O_CREAT, 0600);
    if (fd < 0) return -2;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_rf_pair_lock_error(int fd, int lock) {
    FILE *f = send_json_start(fd, lock == -1 ? "409 Conflict" : "500 Internal Server Error");
    if (!f) return;
    fputs(lock == -1
        ? "{\"ok\":false,\"pairing\":true,\"error\":\"A pairing window is already open on the hub.\"}\n"
        : "{\"ok\":false,\"error\":\"The hub couldn't create its pairing lock.\"}\n", f);
    fclose(f);
}

static int read_rf_info(char *out, size_t outlen) {
    int rc = run_hal_json("rf.info", "{}", 8, out, outlen);
    return rc == 0 && json_int(out, "code", -1) == 200 ? 0 : -1;
}

#ifndef REMOTES_CACHE_FILE
#define REMOTES_CACHE_FILE "/var/volatile/codex-remotes-cache.txt"
#endif
/* The paired-remotes list changes only when a remote is paired or unpaired.
   A slow hal (a radio restart, the engine's boot-time hal calls queueing
   ahead of this one) used to make the first /api/remotes read after a boot
   answer 502 anyway. The last good answer is kept in RAM for this one
   read-only route and served, marked cached, while hal is unreachable;
   pairing writes never come from it. */
#define REMOTES_CACHE_MAX_AGE_S 300

static void remember_rf_info(const char *reply) {
    char text[4400];
    int n = snprintf(text, sizeof(text), "%ld\n%s", (long)time(NULL), reply);
    if (n > 0 && (size_t)n < sizeof(text)) write_file_atomic(REMOTES_CACHE_FILE, text, (size_t)n);
}

/* 1 with the last good reply in out, when it is at most the max age old. */
static int cached_rf_info(char *out, size_t outlen) {
    size_t len = 0;
    char *text = read_file_alloc(REMOTES_CACHE_FILE, outlen + 64, &len);
    char *nl;
    long stamp, age;
    if (!text) return 0;
    nl = strchr(text, '\n');
    if (!nl) {
        free(text);
        return 0;
    }
    stamp = atol(text);
    age = (long)time(NULL) - stamp;
    if (stamp <= 0 || age < 0 || age > REMOTES_CACHE_MAX_AGE_S ||
        json_int(nl + 1, "code", -1) != 200) {
        free(text);
        return 0;
    }
    snprintf(out, outlen, "%s", nl + 1);
    free(text);
    return 1;
}

#define RF_SLOTS 6

/* The model picked in Settings, Remotes for a paired remote with a screen,
 * for when the skin its radio record holds is missing or wrong: one
 * "<RFID>=<SkinId>" line each, newest first, at most one per radio slot. The
 * RFID is the remote's own radio serial, so another remote in the same slot
 * never gets it. rf.info's reply is not changed by any of this. */
#ifndef REMOTE_MODELS_CONF
#define REMOTE_MODELS_CONF "/data/codex/remote_models.conf"
#endif

struct remote_model { char rfid[11]; int skin; };

/* SCREEN_SKIN_IDS in views/remotes-model.js. */
static int screen_skin_known(int skin) {
    return skin == 99 || skin == 100 || skin == 102 || skin == 105 ||
        skin == 108 || skin == 111 || skin == 112;
}

static int read_remote_models(struct remote_model *list) {
    char raw[RF_SLOTS * 16 + 1], *line;
    int n = 0;
    read_text(REMOTE_MODELS_CONF, raw, sizeof(raw));
    for (line = strtok(raw, "\n"); line && n < RF_SLOTS; line = strtok(NULL, "\n")) {
        if (sscanf(line, "%10[0-9]=%d", list[n].rfid, &list[n].skin) == 2 &&
            screen_skin_known(list[n].skin)) n++;
    }
    return n;
}

/* skin 0 is automatic: the remote's line goes. Every other remote's line
 * stays, listed by the radio now or not: hal leaves a paired remote out of a
 * list when one of its radio queries times out. When RF_SLOTS others have a
 * line, a new one replaces the oldest whose remote isn't in paired, an rf.info
 * reply taken to have every paired remote. Without one (NULL) nothing is
 * written and this returns -2. */
static int save_remote_model(const char *rfid, int skin, const char *paired) {
    struct remote_model list[RF_SLOTS];
    char text[RF_SLOTS * 16 + 1] = "";
    int i, n = read_remote_models(list), lines = 0, full = skin && n == RF_SLOTS, gone = -1;
    size_t len = 0;
    for (i = 0; i < n; i++) {
        if (strcmp(list[i].rfid, rfid) == 0) full = 0;
        else if (paired && !rf_equad_of(paired, list[i].rfid)) gone = i;
    }
    if (full && gone < 0) return -2;
    if (skin) {
        len = (size_t)snprintf(text, sizeof(text), "%s=%d\n", rfid, skin);
        lines = 1;
    }
    for (i = 0; i < n && lines < RF_SLOTS; i++) {
        if (strcmp(list[i].rfid, rfid) == 0 || (full && i == gone)) continue;
        len += (size_t)snprintf(text + len, sizeof(text) - len, "%s=%d\n", list[i].rfid, list[i].skin);
        lines++;
    }
    return write_file_atomic_binary(REMOTE_MODELS_CONF, text, len);
}

static void write_remote_models(FILE *f) {
    struct remote_model list[RF_SLOTS];
    int i, n = read_remote_models(list);
    fputs(",\"modelOverrides\":{", f);
    for (i = 0; i < n; i++) fprintf(f, "%s\"%s\":\"%d\"", i ? "," : "", list[i].rfid, list[i].skin);
    fputc('}', f);
}

/* The gates rcS.local gave the hal_remotes copy, which also serves two-screen
 * and USB Ethernet: two-screen, multi-remote, serial, then USB Ethernet. 0 when
 * that copy isn't the one bound. */
static int read_hal_gates(char *gates, size_t len) {
    return read_text("/var/run/codex_hal_gates", gates, len) >= 3;
}

/* 1 when the hal_remotes copy runs without two-screen: it carries multi-remote
 * itself, so no hal_multiremote is built from it (rcS.local keeps it). */
static int shared_hal_without_two_screen(void) {
    char gates[8];
    return read_hal_gates(gates, sizeof(gates)) && gates[0] == '0';
}

/* 1 when the multi-remote hal runs: rcS.local bind-mounts it over
 * /usr/bin/hal, which shows in /proc/mounts as a mount on that path. The
 * hal_remotes copy mounts there too, and says in its gates whether it does. */
static int multi_remote_active(void) {
    char gates[8];
    char line[512];
    int found = 0;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char *first = strchr(line, ' ');
        if (first && strncmp(first + 1, "/usr/bin/hal ", 13) == 0) found = 1;
    }
    fclose(f);
    if (found && read_hal_gates(gates, sizeof(gates))) return gates[1] == '1';
    return found;
}

/* 1 when rf.info's reply lists a remote in this slot. */
static int rf_slot_used(const char *info, int slot) {
    char want[32];
    snprintf(want, sizeof(want), "\"DeviceIndex\":\"%d\"", slot);
    return strstr(info, want) != NULL;
}

void render_remotes_json(int fd) {
    char reply[4096];
    int lock, ok, cached = 0;
    FILE *f;
    lock = rf_pair_lock();
    if (lock == -1) {
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"pairing\":true}\n", f);
        fclose(f);
        return;
    }
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    ok = read_rf_info(reply, sizeof(reply)) == 0;
    close(lock);
    if (ok) {
        remember_rf_info(reply);
    } else if (cached_rf_info(reply, sizeof(reply))) {
        ok = cached = 1;
    }
    f = send_json_start(fd, ok ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"pairing\":false,\"multiRemote\":%s,\"slots\":%d",
        ok ? "true" : "false", multi_remote_active() ? "true" : "false", RF_SLOTS);
    if (cached) fputs(",\"cached\":true", f);
    if (!ok) fputs(",\"error\":\"The hub's radio didn't list its paired remotes.\"", f);
    write_remote_models(f);
    fputs(",\"reply\":", f);
    json_write_string(f, reply[0] ? reply : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* The EquadID of the paired remote with this RFID in rf.info's reply; 0 when it lists none. */
static int rf_equad_of(const char *info, const char *rfid) {
    const char *devices = strstr(info, "\"Devices\""), *obj, *end;
    char id[16], equad[16];
    for (obj = devices ? strchr(devices, '{') : NULL; obj; obj = strchr(end, '{')) {
        end = strchr(obj, '}');
        if (!end) return 0;
        json_string_range(obj, end, "RFID", id, sizeof(id));
        json_string_range(obj, end, "EquadID", equad, sizeof(equad));
        if (strcmp(id, rfid) == 0) return atoi(equad);
    }
    return 0;
}

/* How long hal (libhal_get_paired_device_info) waits for the radio to answer
 * for a slot, by the same clock as hold_now_ms(), before it leaves the slot
 * out of rf.info. The radio says at once that a slot is empty. */
#define RF_ANSWER_MS 2000

/* Say which model a paired remote with a screen is, or with skinId 0 go back
 * to the skin the radio has for it. The remote is named by its RFID and looked
 * up in the slot table as the radio gives it now, never in the cached one. */
void render_remote_model_set_json(int fd, const struct request *req) {
    char info[4096], again[4096], rfid[16];
    int lock, equad, saved, skin = req->body ? json_top_int(req->body, "skinId", -1) : -1;
    long long started;
    FILE *f;
    if ((skin != 0 && !screen_skin_known(skin)) || json_top_string(req->body, "rfid", rfid, sizeof(rfid)) != 1) {
        send_multi_remote_error(fd, "400 Bad Request",
            "Send the remote's \"rfid\" and its \"skinId\": 99, 100, 102, 105, 108, 111 or 112, or 0 for automatic.", NULL, NULL);
        return;
    }
    lock = rf_pair_lock();
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    started = hold_now_ms();
    if (read_rf_info(info, sizeof(info)) != 0) {
        close(lock);
        send_multi_remote_error(fd, "502 Bad Gateway",
            "The hub's radio didn't list its paired remotes, so the model wasn't changed.", NULL, NULL);
        return;
    }
    equad = rf_equad_of(info, rfid);
    saved = equad == 16417 ? save_remote_model(rfid, skin, NULL) : -1;
    /* Every line is taken. info may lack a paired remote whose slot didn't
     * answer, or whose answer went to the engine reading rf.info at the same
     * moment. Only the same list twice, in less than RF_ANSWER_MS, is taken to
     * have them all. */
    if (saved == -2 && read_rf_info(again, sizeof(again)) == 0 &&
        strcmp(info, again) == 0 && hold_now_ms() - started < RF_ANSWER_MS) {
        saved = save_remote_model(rfid, skin, info);
    }
    close(lock);
    if (!equad) {
        send_multi_remote_error(fd, "404 Not Found",
            "The hub's radio doesn't list that remote now, so its model wasn't changed.", NULL, NULL);
        return;
    }
    if (equad != 16417) {
        send_multi_remote_error(fd, "409 Conflict", "Only a remote with a screen has a model to set.", NULL, NULL);
        return;
    }
    if (saved == -2) {
        send_multi_remote_error(fd, "502 Bad Gateway",
            "Six remotes already have a model, and the hub couldn't tell which of them are still paired, so the model wasn't changed. Try again.", NULL, NULL);
        return;
    }
    if (saved != 0) {
        send_multi_remote_error(fd, "500 Internal Server Error", "The hub couldn't save the remote's model.", NULL, NULL);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true", f);
    write_remote_models(f);
    fputs(",\"reply\":", f);
    json_write_string(f, info);
    fputs("}\n", f);
    fclose(f);
}

void render_remote_pair_json(int fd, const struct request *req) {
    char before[4096], after[4096], pair[4096], cmd[160];
    int lock, seconds;
    long long started, elapsed;
    FILE *f;
    seconds = req->body ? json_int(req->body, "seconds", RF_PAIR_DEFAULT_SECONDS) : RF_PAIR_DEFAULT_SECONDS;
    if (seconds < RF_PAIR_MIN_SECONDS) seconds = RF_PAIR_MIN_SECONDS;
    if (seconds > RF_PAIR_MAX_SECONDS) seconds = RF_PAIR_MAX_SECONDS;
    lock = rf_pair_lock();
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    if (multi_remote_off_pending()) {
        close(lock);
        f = send_json_start(fd, "409 Conflict");
        if (!f) return;
        fputs("{\"ok\":false,\"restarting\":true,\"error\":\"The hub is about to restart to turn off multiple remotes of one model. Pair the remote after it restarts.\"}\n", f);
        fclose(f);
        return;
    }
    if (read_rf_info(before, sizeof(before)) != 0) {
        close(lock);
        f = send_json_start(fd, "502 Bad Gateway");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The hub's radio didn't list its paired remotes, so the pairing window didn't open.\",\"before\":", f);
        json_write_string(f, before[0] ? before : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    }
    /* The broker's lane 3 takes rf.pairing, so a 120 s window never parks a
       button press; the in-process client and the helper exec stay as the
       fallback.  Give it the window plus room for hal's post-pair clean-up. */
    snprintf(cmd, sizeof(cmd), "{\"timeout\":%d}", seconds);
    started = hold_now_ms();
    run_hal_long_call("rf.pairing", cmd, seconds + 15, 0, pair, sizeof(pair));
    elapsed = hold_now_ms() - started;
    sleep(1);
    if (read_rf_info(after, sizeof(after)) != 0) {
        sleep(2);
        read_rf_info(after, sizeof(after));
    }
    close(lock);
    /* Query and fill missing device maps in the Lua writer, after the RF
       window has closed. This also works when the caller disconnects. */
    int repair_fd = open(PAIRED_DEVICE_MAP_FLAG, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (repair_fd >= 0) close(repair_fd);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"seconds\":%d,\"elapsedMs\":%lld,\"pairCode\":%d,\"multiRemote\":%s,\"pair\":",
        seconds, elapsed, json_int(pair, "code", -1), multi_remote_active() ? "true" : "false");
    json_write_string(f, pair[0] ? pair : "no response");
    fputs(",\"before\":", f);
    json_write_string(f, before);
    fputs(",\"after\":", f);
    json_write_string(f, after[0] ? after : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Multiple remotes of one model (docs/MULTI_REMOTE.md), switched on and off
 * from Settings. Stock hal keeps one remote per model: it unpairs an older one
 * after every pair, and its key threads keep per-model state, so two remotes
 * of one model hang its radio dispatcher. The multi-remote hal is the hub's
 * own /usr/bin/hal with the edits below (payload/helpers/
 * hal_multiremote_patch.json; a test keeps the two identical). It is built
 * here, on the hub, only for the exact stock build and only if the result has
 * the exact expected md5; rcS.local bind-mounts it over /usr/bin/hal at boot
 * while multi_remote.conf says 1. hal starts once at boot, so a change reboots
 * the hub. Turning it off is refused while two remotes of one model are
 * paired: the stock hal would hang its radio on them. */
#define HAL_PATH "/usr/bin/hal"
#define HAL_MULTI_PATH "/data/codex/bin/hal_multiremote"
#define MULTI_REMOTE_CONF "/data/codex/multi_remote.conf"
#define MULTI_REMOTE_LOCK "/var/run/codex-multi-remote.lock"
#define HAL_SIZE 363640
#define HAL_STOCK_MD5 "a3fdd823440c43f36e235fe51c45f008"
#define HAL_MULTI_MD5 "cafdd7930309c7d74a6a41a87642f0c1"
/* Free flash the copy needs: its size plus a margin (jffs2 compresses it to about half). */
#define HAL_MULTI_FLASH_NEED (HAL_SIZE + 128 * 1024)

struct hal_edit { unsigned int offset; unsigned char stock[4], patched[4]; };
static const struct hal_edit HAL_MULTI_EDITS[] = {
    {0x07b04, {0x8c, 0x92, 0x00, 0x00}, {0x00, 0x80, 0x90, 0x21}},
    {0x07b60, {0x24, 0x02, 0x40, 0x1e}, {0x8f, 0xbc, 0x00, 0x18}},
    {0x07b64, {0x12, 0x42, 0x01, 0x8b}, {0x8f, 0x99, 0x85, 0xf0}},
    {0x07b68, {0x8f, 0xbc, 0x00, 0x18}, {0x03, 0x20, 0xf8, 0x09}},
    {0x07b6c, {0x24, 0x03, 0x40, 0x27}, {0x24, 0x04, 0x00, 0x5c}},
    {0x07b70, {0x12, 0x43, 0x01, 0x8b}, {0x8f, 0xbc, 0x00, 0x18}},
    {0x07b74, {0x3c, 0x06, 0x00, 0x46}, {0x00, 0x40, 0x88, 0x21}},
    {0x07b78, {0x24, 0x04, 0x40, 0x26}, {0x00, 0x10, 0x40, 0x80}},
    {0x07b7c, {0x12, 0x44, 0x01, 0x8a}, {0x3c, 0x09, 0x00, 0x46}},
    {0x07b80, {0x3c, 0x07, 0x00, 0x46}, {0x01, 0x28, 0x48, 0x21}},
    {0x07b84, {0x00, 0x00, 0x88, 0x21}, {0xad, 0x22, 0x3e, 0x00}},
    {0x08194, {0x3c, 0x11, 0x00, 0x46}, {0x00, 0x10, 0x40, 0x80}},
    {0x08198, {0x08, 0x10, 0x1e, 0xe2}, {0x3c, 0x09, 0x00, 0x46}},
    {0x0819c, {0x26, 0x31, 0x3d, 0xcc}, {0x01, 0x28, 0x48, 0x21}},
    {0x081a0, {0x08, 0x10, 0x1e, 0xe2}, {0x8d, 0x24, 0x3e, 0x00}},
    {0x081a4, {0x24, 0xd1, 0x3e, 0x28}, {0x14, 0x80, 0x03, 0x45}},
    {0x081a8, {0x08, 0x10, 0x1e, 0xe2}, {0xad, 0x20, 0x3e, 0x00}},
    {0x081ac, {0x24, 0xf1, 0x3e, 0x84}, {0x08, 0x10, 0x22, 0xde}},
    {0x08be0, {0x27, 0xde, 0x3e, 0xe8}, {0x27, 0xde, 0x3d, 0xcc}},
    {0x08ca0, {0x00, 0x00, 0xa0, 0x21}, {0x01, 0x40, 0xa0, 0x21}},
    {0x08cdc, {0x24, 0xe7, 0x3e, 0xe0}, {0x8c, 0xe7, 0x3e, 0xe0}},
    {0x08d50, {0x24, 0x14, 0x00, 0x01}, {0x03, 0x00, 0xa0, 0x21}},
    {0x08d6c, {0x24, 0x14, 0x00, 0x02}, {0x01, 0x40, 0xa0, 0x21}},
    {0x08e54, {0x00, 0x00, 0x80, 0x21}, {0x02, 0xa0, 0x80, 0x21}},
    {0x08e70, {0x24, 0xa3, 0x3e, 0xe8}, {0x24, 0xa3, 0x3d, 0xcc}},
    {0x08e9c, {0x26, 0xc7, 0x3e, 0xe0}, {0x8e, 0xc7, 0x3e, 0xe0}},
    {0x08eb0, {0x3c, 0x1e, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08eb4, {0x27, 0xc4, 0x3d, 0xcc}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08eb8, {0x00, 0x00, 0x80, 0x21}, {0x00, 0x00, 0x00, 0x00}},
    {0x08ee0, {0x25, 0x8b, 0x3e, 0xe8}, {0x25, 0x8b, 0x3d, 0xcc}},
    {0x08f30, {0x24, 0x10, 0x00, 0x01}, {0x02, 0x40, 0x80, 0x21}},
    {0x08f34, {0x3c, 0x04, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08f38, {0x24, 0x84, 0x3e, 0x84}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08f3c, {0x08, 0x10, 0x23, 0xaf}, {0x00, 0x00, 0x00, 0x00}},
    {0x08f40, {0x24, 0x10, 0x00, 0x01}, {0x00, 0x00, 0x00, 0x00}},
    {0x08f5c, {0x24, 0x10, 0x00, 0x02}, {0x01, 0xa0, 0x80, 0x21}},
    {0x08fa0, {0x3c, 0x17, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08fa4, {0x26, 0xe4, 0x3e, 0x28}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08fa8, {0x08, 0x10, 0x23, 0xaf}, {0x00, 0x00, 0x00, 0x00}},
    {0x08fac, {0x24, 0x10, 0x00, 0x02}, {0x00, 0x00, 0x00, 0x00}},
    {0x27cdc, {0x34, 0x06, 0x88, 0x0e}, {0x24, 0x66, 0xbf, 0xdf}},
    {0x27ce0, {0x10, 0x66, 0xff, 0xdb}, {0x2c, 0xc6, 0x00, 0x04}},
    {0x27ce4, {0x24, 0x42, 0x00, 0x18}, {0x10, 0xc0, 0xff, 0xd9}},
    {0x27ce8, {0x24, 0x02, 0x40, 0x21}, {0x30, 0x66, 0x00, 0x01}},
    {0x27cec, {0x14, 0x62, 0x00, 0x04}, {0x10, 0xc0, 0x00, 0x04}},
};

/* Set under the RF pairing lock once turning multi-remote off has checked the
 * slot table, until the reboot (it lives in RAM): /api/remote-pair refuses
 * while it's there, so no remote of an already-paired model can join between
 * the check and the stock hal starting. It lapses after 10 minutes in case
 * the reboot never comes. The installers write it the same way. */
#define MULTI_REMOTE_PENDING "/var/run/codex-multi-remote-pending"
#define MULTI_REMOTE_PENDING_SECONDS 600

static int multi_remote_off_pending(void) {
    struct stat st;
    long long age;
    if (stat(MULTI_REMOTE_PENDING, &st) != 0) return 0;
    age = (long long)time(NULL) - (long long)st.st_mtime;
    return age < MULTI_REMOTE_PENDING_SECONDS;
}

/* 0 once the guard is written and reads as active; -1 otherwise. */
static int mark_multi_remote_off_pending(void) {
    int fd = open(MULTI_REMOTE_PENDING, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int ok;
    if (fd < 0) return -1;
    ok = write(fd, "1\n", 2) == 2;
    if (close(fd) != 0) ok = 0;
    return ok && multi_remote_off_pending() ? 0 : -1;
}

static int multi_remote_enabled(void) {
    char raw[16];
    if (read_text(MULTI_REMOTE_CONF, raw, sizeof(raw)) <= 0) return 0;
    return raw[0] == '1';
}

/* Free bytes on the /data flash, or -1. */
static long long data_flash_free(void) {
    struct statvfs st;
    if (statvfs("/data", &st) != 0) return -1;
    return (long long)st.f_bavail * (long long)st.f_frsize;
}

/* Can this hub run the multi-remote hal? 1 = yes; 0 = no, with the reason. */
static int multi_remote_supported(char *hal_md5, size_t md5len, char *reason, size_t reasonlen) {
    hal_md5[0] = 0;
    reason[0] = 0;
    if (file_md5(HAL_PATH, hal_md5, md5len) != 0) {
        snprintf(reason, reasonlen, "The hub's hal (" HAL_PATH ") couldn't be read.");
        return 0;
    }
    if (strcmp(hal_md5, HAL_STOCK_MD5) == 0) return 1;
    if (strcmp(hal_md5, HAL_MULTI_MD5) == 0) return 1; /* already the multi-remote hal (bind-mounted) */
    if (shared_hal_without_two_screen()) return 1;
    snprintf(reason, reasonlen,
        "This hub's hal is not the build the multi-remote change was made for, so it can't be "
        "turned on safely. Its MD5 is %s; the change needs the Harmony Hub firmware 4.15.600 hal, "
        "MD5 " HAL_STOCK_MD5 ".", hal_md5);
    return 0;
}

/* Build HAL_MULTI_PATH from the hub's own hal; 0 on success, else -1 with the reason. */
static int build_multi_remote_hal(char *reason, size_t reasonlen) {
    char md5[40] = "", tmp[96];
    unsigned char *buf;
    size_t len = 0, i, k;
    FILE *f;
    long long avail;
    if (shared_hal_without_two_screen()) return 0;
    if (file_md5(HAL_MULTI_PATH, md5, sizeof(md5)) == 0 && strcmp(md5, HAL_MULTI_MD5) == 0) return 0;
    md5[0] = 0;
    avail = data_flash_free();
    if (avail >= 0 && avail < HAL_MULTI_FLASH_NEED) {
        snprintf(reason, reasonlen, "The hub's flash has %lld KB free; the multi-remote hal needs about %d KB.",
            avail / 1024, HAL_MULTI_FLASH_NEED / 1024);
        return -1;
    }
    buf = (unsigned char *)read_file_alloc(HAL_PATH, HAL_SIZE + 16, &len);
    if (!buf || len != HAL_SIZE) {
        free(buf);
        snprintf(reason, reasonlen, "The hub's hal couldn't be read whole.");
        return -1;
    }
    md5[0] = 0;
    if (file_md5(HAL_PATH, md5, sizeof(md5)) != 0) {
        free(buf);
        snprintf(reason, reasonlen, "The hub's hal's MD5 couldn't be read.");
        return -1;
    }
    if (strcmp(md5, HAL_STOCK_MD5) != 0) {
        /* Bind-mounted already: HAL_PATH is the multi-remote hal itself; copy it as is. */
        if (strcmp(md5, HAL_MULTI_MD5) != 0) {
            free(buf);
            snprintf(reason, reasonlen, "The hub's hal changed while it was being read.");
            return -1;
        }
    } else {
        for (i = 0; i < sizeof(HAL_MULTI_EDITS) / sizeof(HAL_MULTI_EDITS[0]); i++) {
            const struct hal_edit *e = &HAL_MULTI_EDITS[i];
            if (e->offset + 4 > len || memcmp(buf + e->offset, e->stock, 4) != 0) {
                free(buf);
                snprintf(reason, reasonlen, "The hub's hal has unexpected bytes at 0x%x.", e->offset);
                return -1;
            }
            for (k = 0; k < 4; k++) buf[e->offset + k] = e->patched[k];
        }
    }
    snprintf(tmp, sizeof(tmp), "%s.codex-new", HAL_MULTI_PATH);
    f = fopen(tmp, "wb");
    if (!f || fwrite(buf, 1, len, f) != len) {
        if (f) fclose(f);
        unlink(tmp);
        free(buf);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be written to flash.");
        return -1;
    }
    free(buf);
    if (fclose(f) != 0 || chmod(tmp, 0755) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be written to flash.");
        return -1;
    }
    sync();
    md5[0] = 0;
    if (file_md5(tmp, md5, sizeof(md5)) != 0 || strcmp(md5, HAL_MULTI_MD5) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The built multi-remote hal doesn't match its expected MD5 (%s), so it was discarded.",
            md5[0] ? md5 : "unreadable");
        return -1;
    }
    if (rename(tmp, HAL_MULTI_PATH) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be put in place.");
        return -1;
    }
    sync();
    return 0;
}

/* Models without a screen paired more than once, as "16414 (slots 1, 2)" text; "" when none. */
static void rf_duplicate_models(const char *info, char *out, size_t outlen) {
    static const char *models[] = {"16414", "16422", "16423"};
    size_t m, used = 0;
    out[0] = 0;
    for (m = 0; m < sizeof(models) / sizeof(models[0]); m++) {
        char want[48], slots[32] = "";
        const char *p = info;
        int count = 0;
        snprintf(want, sizeof(want), "\"EquadID\":\"%s\"", models[m]);
        while ((p = strstr(p, want)) != NULL) {
            const char *obj = p, *end = strchr(p, '}'), *idx;
            while (obj > info && *obj != '{') obj--;
            idx = strstr(obj, "\"DeviceIndex\":\"");
            if (idx && end && idx < end) {
                size_t sl = strlen(slots);
                snprintf(slots + sl, sizeof(slots) - sl, "%s%c", count ? ", " : "", idx[15]);
            }
            count++;
            p += strlen(want);
        }
        if (count > 1 && used < outlen) {
            used += (size_t)snprintf(out + used, outlen - used, "%s%s (slots %s)", used ? "; " : "", models[m], slots);
        }
    }
}

static void multi_remote_reboot_soon(void) {
    system("(sleep 3; /sbin/reboot) >/dev/null 2>&1 &");
}

/* For the setup diagnostics (routes_remote_diag.c): the radio's slot table,
 * read the way GET /api/remotes reads it. 0: out holds hal's reply; -1: the
 * radio didn't answer; -2: a pairing window is open, and nothing reads rf.info
 * while one is. */
int remotes_snapshot(char *out, size_t outlen) {
    int lock, rc;
    if (outlen) out[0] = 0;
    lock = rf_pair_lock();
    if (lock == -1) return -2;
    if (lock < 0) return -1;
    rc = read_rf_info(out, outlen);
    close(lock);
    return rc == 0 ? 0 : -1;
}

void remotes_multi_remote_state(int *enabled, int *active) {
    *enabled = multi_remote_enabled();
    *active = multi_remote_active();
}

void render_multi_remote_json(int fd) {
    char md5[40], reason[512];
    int supported = multi_remote_supported(md5, sizeof(md5), reason, sizeof(reason));
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"enabled\":%s,\"active\":%s,\"supported\":%s,\"halMd5\":",
        multi_remote_enabled() ? "true" : "false", multi_remote_active() ? "true" : "false",
        supported ? "true" : "false");
    json_write_string(f, md5);
    fputs(",\"stockMd5\":\"" HAL_STOCK_MD5 "\",\"patchedMd5\":\"" HAL_MULTI_MD5 "\",\"reason\":", f);
    json_write_string(f, reason);
    fputs("}\n", f);
    fclose(f);
}

void send_multi_remote_error(int fd, const char *status, const char *error, const char *field, const char *value) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, error);
    if (field) {
        fprintf(f, ",\"%s\":", field);
        json_write_string(f, value ? value : "");
    }
    fputs("}\n", f);
    fclose(f);
}

void render_multi_remote_set_json(int fd, const struct request *req) {
    char md5[40], reason[512], info[4096], dups[160], msg[384];
    int want, force, lock_fd, rf_lock, reboot;
    FILE *f;
    want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    /* "force" (off only): for a radio that has stopped answering, skip the slot
       table check and the pairing lock, and just write 0 and restart. */
    force = req->body ? json_top_bool(req->body, "force", -1) : -1;
    if (want < 0 || (force < 0 && req->body && json_top_member(req->body, "force"))) {
        send_multi_remote_error(fd, "400 Bad Request",
            "Send {\"enabled\": true} or {\"enabled\": false} (and optionally \"force\": true to turn it off).", NULL, NULL);
        return;
    }
    force = force == 1 && !want;
    lock_fd = open(MULTI_REMOTE_LOCK, O_RDWR | O_CREAT, 0600);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict", "The hub is already changing this setting.", NULL, NULL);
        return;
    }
    if (want) {
        if (!multi_remote_supported(md5, sizeof(md5), reason, sizeof(reason))) {
            close(lock_fd);
            send_multi_remote_error(fd, "409 Conflict", reason, "halMd5", md5);
            return;
        }
        if (build_multi_remote_hal(reason, sizeof(reason)) != 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", reason, NULL, NULL);
            return;
        }
        if (write_file_atomic(MULTI_REMOTE_CONF, "1", 1) != 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        reboot = !multi_remote_active();
    } else if (force) {
        /* The radio may be hung, so nothing here asks hal anything, and a pair
           stuck behind it may hold the pairing lock. The guard is best effort.
           If two remotes of one model are still paired the stock hal hangs too;
           turning this back on (which doesn't need the radio) recovers. */
        rf_lock = rf_pair_lock();
        if (multi_remote_active()) mark_multi_remote_off_pending();
        if (rf_lock >= 0) close(rf_lock);
        if (write_file_atomic(MULTI_REMOTE_CONF, "0", 1) != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        reboot = multi_remote_active();
        if (!reboot) {
            unlink(HAL_MULTI_PATH);
            sync();
        }
    } else {
        /* Stock hal hangs its radio on two remotes of one model: refuse until they're unpaired. */
        rf_lock = rf_pair_lock();
        if (rf_lock < 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "409 Conflict", "A pairing window is open on the hub. Try again when it closes.", NULL, NULL);
            return;
        }
        if (read_rf_info(info, sizeof(info)) != 0) {
            close(rf_lock);
            close(lock_fd);
            send_multi_remote_error(fd, "502 Bad Gateway", "The hub's radio didn't list its paired remotes, so the setting wasn't changed.", NULL, NULL);
            return;
        }
        rf_duplicate_models(info, dups, sizeof(dups));
        if (dups[0]) {
            close(rf_lock);
            close(lock_fd);
            snprintf(msg, sizeof(msg), "More than one remote of the same model is paired (EquadID %s). "
                "The hub's stock software can't run two of one model, so unpair the extra ones first.", dups);
            send_multi_remote_error(fd, "409 Conflict", msg, "duplicates", dups);
            return;
        }
        /* Still holding the pairing lock: block pairing until the reboot, or don't go on. */
        if (multi_remote_active() && mark_multi_remote_off_pending() != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(rf_lock);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error",
                "The hub couldn't block new pairings until it restarts, so the setting wasn't changed.", NULL, NULL);
            return;
        }
        close(rf_lock);
        if (write_file_atomic(MULTI_REMOTE_CONF, "0", 1) != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        /* While the copy is bind-mounted, deleting it leaves /usr/bin/hal a stale
           handle: rcS.local deletes it at the next boot instead, before hal starts. */
        reboot = multi_remote_active();
        if (!reboot) {
            unlink(HAL_MULTI_PATH);
            sync();
        }
    }
    close(lock_fd);
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"enabled\":%s,\"rebooting\":%s%s}\n", want ? "true" : "false", reboot ? "true" : "false",
            force ? ",\"forced\":true" : "");
        fclose(f);
    }
    if (reboot) {
        /* End the response now: the reboot job inherits this socket and would
           otherwise hold the close-delimited reply open until the hub goes down. */
        shutdown(fd, SHUT_WR);
        multi_remote_reboot_soon();
    }
}

/* Unpair the remote in one radio slot (rf.unpair). Refused while a pairing
 * window is open, for an empty slot, and outside 1..6 (hal's own range). */
void render_remote_unpair_json(int fd, const struct request *req) {
    char before[4096], after[4096], reply[1024], params[48];
    int lock, slot, code;
    FILE *f;
    slot = req->body ? json_top_int(req->body, "slot", 0) : 0;
    if (slot < 1 || slot > RF_SLOTS) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"Give the remote's slot, 1 to 6.\"}\n", f);
        fclose(f);
        return;
    }
    lock = rf_pair_lock();
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    if (read_rf_info(before, sizeof(before)) != 0) {
        close(lock);
        f = send_json_start(fd, "502 Bad Gateway");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The hub's radio didn't list its paired remotes, so nothing was unpaired.\"}\n", f);
        fclose(f);
        return;
    }
    if (!rf_slot_used(before, slot)) {
        close(lock);
        f = send_json_start(fd, "404 Not Found");
        if (!f) return;
        fprintf(f, "{\"ok\":false,\"error\":\"No remote is paired in slot %d.\",\"before\":", slot);
        json_write_string(f, before);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    snprintf(params, sizeof(params), "{\"deviceIdx\":%d}", slot);
    run_hal_json("rf.unpair", params, 10, reply, sizeof(reply));
    code = json_int(reply, "code", -1);
    if (read_rf_info(after, sizeof(after)) != 0) {
        sleep(1);
        read_rf_info(after, sizeof(after));
    }
    close(lock);
    f = send_json_start(fd, code == 200 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"slot\":%d,\"code\":%d", code == 200 ? "true" : "false", slot, code);
    if (code != 200) fputs(",\"error\":\"The hub's radio didn't unpair that remote.\"", f);
    fputs(",\"reply\":", f);
    json_write_string(f, reply[0] ? reply : "no response");
    fputs(",\"before\":", f);
    json_write_string(f, before);
    fputs(",\"after\":", f);
    json_write_string(f, after[0] ? after : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Remote backgrounds (docs/REMOTE_BACKGROUNDS.md). The hub keeps the paired
 * screen remote's own settings in the Settings resource, its background among
 * them. The web app frames and scales a picture itself and sends two base64
 * PNGs: the 240x320 background and the 60x80 thumbnail the remote's settings
 * page shows. They are checked here, staged in RAM under this process's id and
 * handed to codexactivity (CommitRemoteBackground), which saves them as images
 * in the resource store and updates Settings; netservicestarter.lua answers
 * the remote's own image fetches from there. */
#define REMOTE_SETTINGS "/data/resources/Settings.json"
#define MAX_REMOTE_SETTINGS (64 * 1024)
#define MAX_REMOTE_BACKGROUND (512 * 1024)
/* An exact-size picture (a background, an activity icon) is stored at most
 * this large: a screen remote pulls pictures at about 7 KB/s, so 32 KB
 * transfers in a few seconds, well inside the hub watchdog's 15 s (#463).
 * Pictures of any size (Logitech's own logos) keep MAX_REMOTE_BACKGROUND. */
#define MAX_REMOTE_PICTURE (32 * 1024)

/* A picture's base name in the resource store: letters, digits, _ and -. */
static int remote_image_name_ok(const char *name) {
    size_t i, n = strlen(name);
    if (n == 0 || n > 96) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int png_dimensions(const unsigned char *d, size_t len, unsigned long *w, unsigned long *h) {
    if (len < 24 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) != 0 || memcmp(d + 12, "IHDR", 4) != 0) return -1;
    *w = ((unsigned long)d[16] << 24) | ((unsigned long)d[17] << 16) |
        ((unsigned long)d[18] << 8) | (unsigned long)d[19];
    *h = ((unsigned long)d[20] << 24) | ((unsigned long)d[21] << 16) |
        ((unsigned long)d[22] << 8) | (unsigned long)d[23];
    return 0;
}

/* GET: the remote's settings as the hub holds them ({"settings":null} before
   a remote with a screen has synced with this hub); remote-background-model.js
   reads them. */
void render_remote_background_json(int fd) {
    size_t len = 0;
    char *settings = read_file_alloc(REMOTE_SETTINGS, MAX_REMOTE_SETTINGS, &len);
    FILE *f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true,\"settings\":", f);
        if (settings && len && settings[0] == '{') fwrite(settings, 1, len, f);
        else fputs("null", f);
        fputs("}\n", f);
        fclose(f);
    }
    free(settings);
}

/* GET ?name=<name>: one image saved on the hub, for the web app's previews.
   cacheable: let the browser keep it for a day (a remote image's name never
   gets other content); a missing image is never cached. */
void render_remote_image(int fd, const struct request *req, int cacheable) {
    char name[128], path[192], hdr[256];
    char *data;
    size_t len = 0;
    query_value(req->path, "name", name, sizeof(name));
    if (!remote_image_name_ok(name)) {
        send_text(fd, "400 Bad Request", "Give a picture name: letters, digits, _ and -.\n");
        return;
    }
    snprintf(path, sizeof(path), "/data/resources/%s.png", name);
    data = read_file_alloc(path, MAX_REMOTE_BACKGROUND, &len);
    if (!data || len < 8 || memcmp(data, "\x89PNG\r\n\x1a\n", 8) != 0) {
        free(data);
        send_text(fd, "404 Not Found", "That picture isn't saved on this hub.\n");
        return;
    }
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: %lu\r\n"
        "Cache-Control: %s\r\nConnection: close\r\n\r\n", (unsigned long)len,
        cacheable ? "private, max-age=86400" : "no-store");
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, data, len);
    free(data);
}

void render_remote_background_image(int fd, const struct request *req) {
    render_remote_image(fd, req, 0);
}

/* Largest side of an image stored for the remote at any size (activity icons
   and channel logos the desktop app downloaded from Logitech). */
#define MAX_REMOTE_IMAGE_SIDE 512UL

/* One base64 PNG (a data: URL is fine), decoded, checked and staged at path.
   want_w/want_h 0: any size up to MAX_REMOTE_IMAGE_SIDE a side.
   0, or -1 with msg set. */
int stage_png_text(
    const char *text,
    unsigned long want_w,
    unsigned long want_h,
    const char *path,
    const char *what,
    char *msg,
    size_t msg_len
) {
    char *bytes = (char *)malloc(MAX_REMOTE_BACKGROUND + 2);
    const char *b64;
    unsigned long w = 0, h = 0;
    int n, rc = -1;
    if (!bytes) {
        snprintf(msg, msg_len, "Not enough memory on the hub for the %s.", what);
        goto out;
    }
    if (!text || !text[0]) {
        snprintf(msg, msg_len, "The %s is missing.", what);
        goto out;
    }
    b64 = text;
    if (strncmp(b64, "data:", 5) == 0) {
        b64 = strchr(b64, ',');
        if (!b64) {
            snprintf(msg, msg_len, "The %s isn't base64.", what);
            goto out;
        }
        b64++;
    }
    if (strlen(b64) / 4 * 3 > MAX_REMOTE_BACKGROUND + 3) {
        snprintf(msg, msg_len, "The %s is larger than 512 KB.", what);
        goto out;
    }
    n = base64_decode_text(b64, bytes, MAX_REMOTE_BACKGROUND + 2);
    if (n <= 0 || (size_t)n > MAX_REMOTE_BACKGROUND) {
        snprintf(msg, msg_len, "The %s isn't base64, or is larger than 512 KB.", what);
        goto out;
    }
    if (png_dimensions((const unsigned char *)bytes, (size_t)n, &w, &h) != 0) {
        snprintf(msg, msg_len, "The %s isn't a PNG.", what);
        goto out;
    }
    if (want_w && (w != want_w || h != want_h)) {
        snprintf(msg, msg_len, "The %s must be %lux%lu pixels, not %lux%lu.", what, want_w, want_h, w, h);
        goto out;
    }
    /* Exact-size pictures (a background, an activity icon) must be kinds a
     * screen remote shows (#238, #462): 8-bit RGBA (colour type 6, what a
     * browser canvas writes) or 8-bit palette (colour type 3, what an Elite
     * shows). An RGB picture stays blank on an Ultimate, so accepting one
     * would save a picture that never appears. Pictures of any size
     * (Logitech's own logos) keep whatever kind Logitech sent. */
    if (want_w && (n < 26 || bytes[24] != 8 || (bytes[25] != 6 && bytes[25] != 3))) {
        snprintf(msg, msg_len, "The %s must be an 8-bit RGBA or palette PNG.", what);
        goto out;
    }
    /* An exact-size picture is stored at most MAX_REMOTE_PICTURE: a screen
     * remote pulls about 7 KB/s, so this stays well inside the watchdog. */
    if (want_w && (size_t)n > MAX_REMOTE_PICTURE) {
        snprintf(msg, msg_len, "The %s is larger than 32 KB.", what);
        goto out;
    }
    if (!want_w && (w < 1 || h < 1 || w > MAX_REMOTE_IMAGE_SIDE || h > MAX_REMOTE_IMAGE_SIDE)) {
        snprintf(msg, msg_len, "The %s must be at most %lux%lu pixels, not %lux%lu.", what,
            MAX_REMOTE_IMAGE_SIDE, MAX_REMOTE_IMAGE_SIDE, w, h);
        goto out;
    }
    if (write_file_atomic_binary(path, bytes, (size_t)n) != 0) {
        snprintf(msg, msg_len, "The hub couldn't hold the %s for saving.", what);
        goto out;
    }
    chmod(path, 0600);
    rc = 0;
out:
    free(bytes);
    return rc;
}

/* One base64 PNG top-level member of the request, staged like
   stage_png_text(). */
static int stage_remote_png(
    const struct request *req,
    const char *key,
    unsigned long want_w,
    unsigned long want_h,
    const char *path,
    const char *what,
    char *msg,
    size_t msg_len
) {
    char *text = (char *)malloc(req->body_len + 1);
    int rc;
    if (!text) {
        snprintf(msg, msg_len, "Not enough memory on the hub for the %s.", what);
        return -1;
    }
    if (json_top_string(req->body, key, text, req->body_len + 1) != 1) text[0] = 0;
    rc = stage_png_text(text, want_w, want_h, path, what, msg, msg_len);
    free(text);
    return rc;
}

/* POST {"action":"upload","image":<base64>,"thumbnail":<base64>},
   {"action":"select","image":"<name>.png"} or {"action":"default"}. */
void render_remote_background_set_json(int fd, const struct request *req) {
    char action[16], image[128], base[128], request[768], request_id[96], msg[768], reply[4096];
    char image_file[96], thumb_file[96];
    const char *status;
    size_t image_len;
    int staged = 0, written, rc;
    FILE *f;
    action[0] = image[0] = msg[0] = reply[0] = 0;
    image_file[0] = thumb_file[0] = 0;
    if (!req->body || req->body_truncated ||
        json_top_string(req->body, "action", action, sizeof(action)) != 1) {
        snprintf(msg, sizeof(msg), "Send {\"action\":\"upload\"|\"select\"|\"default\"} as JSON.");
        goto refuse;
    }
    if (strcmp(action, "upload") == 0) {
        snprintf(image_file, sizeof(image_file), "/var/volatile/codex-remote-background-%ld.png", (long)getpid());
        snprintf(thumb_file, sizeof(thumb_file), "/var/volatile/codex-remote-background-%ld-small.png", (long)getpid());
        staged = 1;
        if (stage_remote_png(req, "image", 240, 320, image_file, "picture", msg, sizeof(msg)) != 0 ||
            stage_remote_png(req, "thumbnail", 60, 80, thumb_file, "thumbnail", msg, sizeof(msg)) != 0) {
            goto refuse;
        }
    } else if (strcmp(action, "select") == 0) {
        image_len = 0;
        if (json_top_string(req->body, "image", image, sizeof(image)) == 1) image_len = strlen(image);
        if (image_len > 4 && strcmp(image + image_len - 4, ".png") == 0) {
            memcpy(base, image, image_len - 4);
            base[image_len - 4] = 0;
        } else {
            base[0] = 0;
        }
        if (!remote_image_name_ok(base)) {
            snprintf(msg, sizeof(msg), "Give the picture to use, as <name>.png.");
            goto refuse;
        }
    } else if (strcmp(action, "default") != 0) {
        snprintf(msg, sizeof(msg), "The action must be upload, select or default.");
        goto refuse;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    if (staged) {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"upload\","
            "\"imageFile\":\"%s\",\"thumbnailFile\":\"%s\"}",
            request_id, image_file, thumb_file);
    } else if (image[0]) {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"select\",\"image\":\"%s\"}",
            request_id, image);
    } else {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"default\"}", request_id);
    }
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    if (staged) {
        unlink(image_file);
        unlink(thumb_file);
    }
    status = rc == 0 ? "200 OK" : (reply[0] ? "422 Unprocessable Entity" : "503 Service Unavailable");
    f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"saved\":%s,\"localOnly\":true",
        rc == 0 ? "true" : "false", rc == 0 ? "true" : "false");
    if (rc == 0) {
        fputs(",\"message\":\"Saved. Sync the remote to see it.\"", f);
    } else {
        fputs(",\"error\":", f);
        json_write_string(f, msg[0] ? msg : "The background was not saved.");
    }
    fputs(",\"reply\":", f);
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
    return;
refuse:
    if (staged) {
        unlink(image_file);
        unlink(thumb_file);
    }
    f = send_json_start(fd, "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* Remote images (docs/REMOTE_IMAGES.md): activity icons and favorite
 * channel logos a screen remote fetches through the hub. codexactivity lists
 * the ones the hub's own data asks for (RemoteImages), stores synced ones
 * from that list (CommitRemoteImages) and stores a new activity icon under a
 * fresh name (CommitActivityIcon); netservicestarter.lua answers the remote's
 * fetches from the resource store. The hub never fetches an image itself. */
#define REMOTE_IMAGE_REPLY 32768
#define MAX_REMOTE_IMAGES_PER_REQUEST 64

static void send_image_refusal(int fd, const char *msg) {
    FILE *f = send_json_start(fd, "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* GET: every image the hub's activities and favorites use, and which ones
   the hub holds: {"ok","images":[{kind,name,uri,stored,...}],"missing",
   "total","truncated","offset","contentImageHost"}. */
void render_remote_images_json(int fd, const struct request *req) {
    char request[192], request_id[96], msg[512], offset_text[16];
    char *reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    int written, rc, offset;
    msg[0] = 0;
    /* ?offset=N skips the first N missing images (ones a caller could not
       sync), so it can reach the ones after them. */
    query_value(req->path, "offset", offset_text, sizeof(offset_text));
    offset = atoi(offset_text);
    if (offset < 0 || offset > 100000) offset = 0;
    if (!reply) {
        send_text(fd, "503 Service Unavailable", "Not enough memory on the hub.\n");
        return;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-images", (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"RemoteImages\",\"offset\":%d}",
        request_id, offset);
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    send_writer_reply(fd, rc, reply, msg, "The hub couldn't list its images.");
    free(reply);
}

/* POST {"images":[{"name":"<name>","image":<base64 PNG>},...]}: store
   synced images. Only names from the GET list are accepted (codexactivity
   checks); each PNG may be up to 512x512 and 512 KB. One revision follows. */
void render_remote_images_set_json(int fd, const struct request *req) {
    char files[MAX_REMOTE_IMAGES_PER_REQUEST][96];
    char name[128], msg[768], request_id[96];
    char *request = NULL, *reply = NULL, *text = NULL;
    const char *p, *end, *obj, *obj_end, *v, *v_end;
    size_t used = 0, cap = 64 + MAX_REMOTE_IMAGES_PER_REQUEST * 256;
    int count = 0, i, rc, depth;
    msg[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"images\":[{\"name\":...,\"image\":...}]} as JSON, at most 1 MB.");
        return;
    }
    p = json_top_member(req->body, "images");
    if (!p || *p != '[') {
        send_image_refusal(fd, "Send {\"images\":[{\"name\":...,\"image\":...}]} as JSON.");
        return;
    }
    end = req->body + req->body_len;
    request = (char *)malloc(cap);
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    text = (char *)malloc(req->body_len + 1);
    if (!request || !reply || !text) {
        snprintf(msg, sizeof(msg), "Not enough memory on the hub for the images.");
        goto refuse;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    used = (size_t)snprintf(request, cap,
        "{\"id\":\"%s\",\"op\":\"CommitRemoteImages\",\"images\":[", request_id);
    /* Walk the array's objects. Names and base64 hold no braces or quotes,
       so the next '}' ends the object. */
    for (p++; p < end; p++) {
        if (*p == ']') break;
        if (*p != '{') continue;
        obj = p;
        for (depth = 0, obj_end = p; obj_end < end; obj_end++) {
            if (*obj_end == '{') depth++;
            else if (*obj_end == '}' && --depth == 0) break;
        }
        if (obj_end >= end) break;
        if (count >= MAX_REMOTE_IMAGES_PER_REQUEST) {
            snprintf(msg, sizeof(msg), "At most %d images in one request.", MAX_REMOTE_IMAGES_PER_REQUEST);
            goto refuse;
        }
        if (!json_plain_string_in(obj, obj_end, "name", &v, &v_end) ||
                (size_t)(v_end - v) >= sizeof(name)) {
            snprintf(msg, sizeof(msg), "Image %d has no name.", count + 1);
            goto refuse;
        }
        memcpy(name, v, (size_t)(v_end - v));
        name[v_end - v] = 0;
        if (!remote_image_name_ok(name)) {
            snprintf(msg, sizeof(msg), "Image %d: a name is letters, digits, _ and -.", count + 1);
            goto refuse;
        }
        if (!json_plain_string_in(obj, obj_end, "image", &v, &v_end)) {
            snprintf(msg, sizeof(msg), "Image %s has no image.", name);
            goto refuse;
        }
        memcpy(text, v, (size_t)(v_end - v));
        text[v_end - v] = 0;
        snprintf(files[count], sizeof(files[count]), "/var/volatile/codex-remote-image-%ld-%d.png",
            (long)getpid(), count);
        if (stage_png_text(text, 0, 0, files[count], "image", msg, sizeof(msg)) != 0) {
            count++; /* staging may have left a partial file */
            goto refuse;
        }
        count++;
        used += (size_t)snprintf(request + used, cap - used, "%s{\"name\":\"%s\",\"file\":\"%s\"}",
            count > 1 ? "," : "", name, files[count - 1]);
        p = obj_end;
    }
    if (count == 0) {
        snprintf(msg, sizeof(msg), "No images were sent.");
        goto refuse;
    }
    used += (size_t)snprintf(request + used, cap - used, "]}");
    rc = offline_writer_request(request, used, request_id, reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    for (i = 0; i < count; i++) unlink(files[i]);
    send_writer_reply(fd, rc, reply, msg, "The images were not saved.");
    free(request);
    free(reply);
    free(text);
    return;
refuse:
    for (i = 0; i < count; i++) unlink(files[i]);
    free(request);
    free(reply);
    free(text);
    send_image_refusal(fd, msg);
}

/* POST {"image":<base64 70x70 PNG>,"thumbnail":<base64 38x38 PNG>}: store a
   new activity icon. The answer's imageKey goes into the activity's ImageKey
   with the next activity save. */
void render_activity_icon_set_json(int fd, const struct request *req) {
    char image_file[96], thumb_file[96], request[512], request_id[96], msg[768], reply[2048];
    int written, rc;
    msg[0] = reply[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"image\":...,\"thumbnail\":...} as JSON.");
        return;
    }
    snprintf(image_file, sizeof(image_file), "/var/volatile/codex-activity-icon-%ld.png", (long)getpid());
    snprintf(thumb_file, sizeof(thumb_file), "/var/volatile/codex-activity-icon-%ld-small.png", (long)getpid());
    if (stage_remote_png(req, "image", 70, 70, image_file, "icon", msg, sizeof(msg)) != 0 ||
            stage_remote_png(req, "thumbnail", 38, 38, thumb_file, "icon thumbnail", msg, sizeof(msg)) != 0) {
        unlink(image_file);
        unlink(thumb_file);
        send_image_refusal(fd, msg);
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"CommitActivityIcon\",\"imageFile\":\"%s\",\"thumbnailFile\":\"%s\"}",
        request_id, image_file, thumb_file);
    rc = offline_writer_request(request, (size_t)written, request_id, reply, sizeof(reply), msg, sizeof(msg));
    unlink(image_file);
    unlink(thumb_file);
    send_writer_reply(fd, rc, reply, msg, "The icon was not saved.");
}

/* Favorite channels (docs/REMOTE_IMAGES.md): the channels a screen remote
 * lists for an activity's channel changing device, each with a number, a
 * name and a logo. codexactivity reads and replaces a device's list
 * (Favorites, CommitFavorites); logos are remote images named ci_<uuid>. */
#define MAX_FAVORITE_LOGOS 64
#define MAX_FAVORITE_POSITIONS_TEXT (48 * 1024)
#define FAVORITE_LOGO_FILE_FORMAT "/var/volatile/codex-favorite-logo-%ld-%d.png"

/* A device id as the hub writes it: 1 to 12 digits. */
int favorites_device_ok(const char *id) {
    size_t n = 0;
    if (!id) return 0;
    for (; id[n]; n++) {
        if (!isdigit((unsigned char)id[n]) || n >= 12) return 0;
    }
    return n > 0;
}

/* The request a favorites POST becomes for codexactivity: deviceId, the
   etag and positions exactly as sent, and the staged logo files. Returns the
   length written, or -1 with msg when the body isn't a favorites request.
   *logos is set to the body's logos array, or NULL when it has none. */
int favorites_commit_request(const char *body, const char *request_id,
        long pid, int logo_count,
        char *out, size_t outlen, char *msg, size_t msg_len) {
    char device[16];
    const char *etag = json_top_member(body, "etag");
    const char *etag_end = NULL;
    const char *positions = json_top_member(body, "positions");
    const char *positions_end;
    size_t used;
    int i;
    if (json_top_string(body, "deviceId", device, sizeof(device)) != 1 || !favorites_device_ok(device)) {
        snprintf(msg, msg_len, "deviceId must be a device's number, as a string.");
        return -1;
    }
    if (!positions || *positions != '[' || !(positions_end = find_matching_json(positions, '[', ']'))) {
        snprintf(msg, msg_len, "Send {\"deviceId\":...,\"positions\":[...]} as JSON.");
        return -1;
    }
    if ((size_t)(positions_end - positions) > MAX_FAVORITE_POSITIONS_TEXT) {
        snprintf(msg, msg_len, "The list of favorites is too long.");
        return -1;
    }
    if (etag && *etag == '"') {
        etag_end = json_string_close(etag);
        if (!etag_end || etag_end - etag > 160) {
            snprintf(msg, msg_len, "etag must be the one the hub gave with the list.");
            return -1;
        }
    }
    used = (size_t)snprintf(out, outlen, "{\"id\":\"%s\",\"op\":\"CommitFavorites\",\"deviceId\":\"%s\"",
        request_id, device);
    if (etag_end && used < outlen) {
        used += (size_t)snprintf(out + used, outlen - used, ",\"etag\":%.*s", (int)(etag_end - etag + 1), etag);
    }
    if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, ",\"logoFiles\":[");
    for (i = 0; i < logo_count && used < outlen; i++) {
        used += (size_t)snprintf(out + used, outlen - used, "%s\"", i ? "," : "");
        if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, FAVORITE_LOGO_FILE_FORMAT, pid, i);
        if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, "\"");
    }
    if (used < outlen) {
        used += (size_t)snprintf(out + used, outlen - used, "],\"positions\":%.*s}",
            (int)(positions_end - positions + 1), positions);
    }
    if (used >= outlen) {
        snprintf(msg, msg_len, "The list of favorites is too long.");
        return -1;
    }
    return (int)used;
}

/* GET ?deviceId=<id>: {"ok","deviceId","exists","canCreate","reason",
   "serviceId","etag","count","max","positions":[{number,name,station,image,
   logo,stored}]}. positions is left out when the device has no favorites. */
void render_favorites_json(int fd, const struct request *req) {
    char request[192], request_id[96], msg[512], device[32];
    char *reply;
    int written, rc;
    msg[0] = 0;
    query_value(req->path, "deviceId", device, sizeof(device));
    if (!favorites_device_ok(device)) {
        send_image_refusal(fd, "deviceId must be a device's number.");
        return;
    }
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    if (!reply) {
        send_text(fd, "503 Service Unavailable", "Not enough memory on the hub.\n");
        return;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-favorites", (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"Favorites\",\"deviceId\":\"%s\"}",
        request_id, device);
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    send_writer_reply(fd, rc, reply, msg, "The hub couldn't list the favorites.");
    free(reply);
}

/* POST {"deviceId":"<id>","etag":<from GET>,"positions":[{"number","name",
   "station"?,"image"?,"logo"?}],"logos":[<base64 PNG>,...]}: replace the
   device's favorites. "station" and "image" keep an entry and its logo;
   "logo" is a place (from 0) in logos, an uploaded PNG of up to 512x512 and
   512 KB that is stored under a fresh name. The answer is the new list. */
void render_favorites_set_json(int fd, const struct request *req) {
    char file[96], msg[768], request_id[96];
    char *request = NULL, *reply = NULL, *text = NULL;
    const char *p, *close;
    size_t cap;
    int count = 0, i, rc, used;
    msg[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"deviceId\":...,\"positions\":[...]} as JSON, at most 1 MB.");
        return;
    }
    cap = 512 + MAX_FAVORITE_POSITIONS_TEXT + MAX_FAVORITE_LOGOS * 96;
    request = (char *)malloc(cap);
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    text = (char *)malloc(req->body_len + 1);
    if (!request || !reply || !text) {
        snprintf(msg, sizeof(msg), "Not enough memory on the hub for the favorites.");
        goto refuse;
    }
    reply[0] = 0;
    /* Stage the logos: plain base64 strings, so a quote ends each one. */
    p = json_top_member(req->body, "logos");
    if (p && *p == '[') {
        for (p++; *p && *p != ']'; p++) {
            if (*p != '"') {
                if (*p == ',' || isspace((unsigned char)*p)) continue;
                snprintf(msg, sizeof(msg), "logos must be a list of PNG images.");
                goto refuse;
            }
            close = strchr(p + 1, '"');
            if (!close || memchr(p + 1, '\\', (size_t)(close - p - 1))) {
                snprintf(msg, sizeof(msg), "Logo %d isn't an image.", count + 1);
                goto refuse;
            }
            if (count >= MAX_FAVORITE_LOGOS) {
                snprintf(msg, sizeof(msg), "At most %d new logos in one request.", MAX_FAVORITE_LOGOS);
                goto refuse;
            }
            memcpy(text, p + 1, (size_t)(close - p - 1));
            text[close - p - 1] = 0;
            snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), count);
            count++; /* counted first: staging may leave a partial file */
            if (stage_png_text(text, 0, 0, file, "logo", msg, sizeof(msg)) != 0) goto refuse;
            p = close;
        }
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    used = favorites_commit_request(req->body, request_id, (long)getpid(), count,
        request, cap, msg, sizeof(msg));
    if (used < 0) goto refuse;
    rc = offline_writer_request(request, (size_t)used, request_id, reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    for (i = 0; i < count; i++) {
        snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), i);
        unlink(file);
    }
    send_writer_reply(fd, rc, reply, msg, "The favorites were not saved.");
    free(request);
    free(reply);
    free(text);
    return;
refuse:
    for (i = 0; i < count; i++) {
        snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), i);
        unlink(file);
    }
    free(request);
    free(reply);
    free(text);
    send_image_refusal(fd, msg);
}

