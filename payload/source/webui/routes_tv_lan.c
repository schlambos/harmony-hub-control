#include "config_paths.h"
#include "routes_tv_lan.h"
#include "routes_ble.h"
#include "../plugins/proto.h"
#include "../plugins/wire.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "wol.h"

/* A device set the hub already holds must cost nothing: Home Assistant re-sends
   its set whenever it thinks it changed, and each full pass copies every
   resource to flash (JFFS2 GC) and parks the engine in the writer, so remote
   presses time out. The memo in RAM keys the last committed set by its hash
   plus the resources' identities; a match skips the backup, and once the
   writer has answered "unchanged" for it, the writer too. */
#define DEVICE_SET_MEMO_FMT "/var/volatile/codex-%s.last"

static void device_set_memo_key(char *out, size_t out_len, unsigned int set_hash) {
    static const char *const paths[] = {
        DEVICE_LIST, PROTOCOL_LIST, MAP_LIST, ACTIVITY_LIST, FUNCTION_LIST, AUTOMATION_CONFIG
    };
    struct stat st;
    size_t used, i;
    int n = snprintf(out, out_len, "%08x", set_hash);
    used = n > 0 ? (size_t)n : 0;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]) && used < out_len; i++) {
        if (stat(paths[i], &st) != 0) memset(&st, 0, sizeof(st));
        n = snprintf(out + used, out_len - used, " %lu.%ld.%ld",
            (unsigned long)st.st_ino, (long)st.st_size, (long)st.st_mtime);
        if (n < 0) break;
        used += (size_t)n;
    }
}

/* Memo layout: "<key>\n<0|1><reply>", 1 marking a refusal. Returns 1 when
   the memo holds this key; *cached gets the stored writer reply, if any. */
static int device_set_memo_lookup(const char *path, const char *key, int *refused, char **cached) {
    size_t len = 0, key_len = strlen(key);
    char *data = read_file_alloc(path, MAX_HA_DEVICE_REPLY + 512, &len);
    *cached = NULL;
    *refused = 0;
    if (!data) return 0;
    if (len <= key_len + 1 || strncmp(data, key, key_len) != 0 || data[key_len] != '\n') {
        free(data);
        return 0;
    }
    *refused = data[key_len + 1] == '1';
    if (data[key_len + 2] == '{') {
        *cached = strdup(data + key_len + 2);
    }
    free(data);
    return 1;
}

static void device_set_memo_store(const char *path, const char *key, int refused, const char *reply) {
    size_t key_len = strlen(key), reply_len = reply ? strlen(reply) : 0;
    char *data = (char *)malloc(key_len + reply_len + 3);
    if (!data) {
        unlink(path);
        return;
    }
    memcpy(data, key, key_len);
    data[key_len] = '\n';
    data[key_len + 1] = refused ? '1' : '0';
    if (reply_len) memcpy(data + key_len + 2, reply, reply_len);
    if (write_file_atomic(path, data, key_len + 2 + reply_len) != 0) unlink(path);
    free(data);
}

/* The Home Assistant device set: {"webhook":..,"devices":[..],"dryRun":bool}.
   codexactivity validates it, reconciles the devices it owns, saves DeviceList
   and ProtocolList with new etags, reloads the engine and publishes, so the
   Touch pulls the change. Its JSON reply is the response body. */
/* A whole device set for one of codexactivity's IP device families:
   CommitHaDevices (Home Assistant entities) or CommitAndroidTvDevices (network
   Android/Google TVs driven by codex_androidtv). */
void render_device_set_json(int fd, const struct request *req, const char *op, const char *label) {
    const char *start = req->body, *end = NULL, *trail;
    char request_id[96], msg[768], memo_path[96], memo_key[160];
    char *request = NULL, *reply = NULL, *cached = NULL;
    size_t set_len = 0, request_len;
    int written, rc, dry_run, memo_hit = 0, refused = 0;
    unsigned int set_hash;
    FILE *f;
    while (start && *start && isspace((unsigned char)*start)) start++;
    if (start && *start == '{') end = find_matching_json(start, '{', '}');
    for (trail = end ? end + 1 : NULL; trail && *trail; trail++) {
        if (!isspace((unsigned char)*trail)) {
            end = NULL;
            break;
        }
    }
    if (end) set_len = (size_t)(end - start) + 1;
    if (!end || set_len > MAX_HA_DEVICE_SET) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must be one JSON object with a devices list\"}\n", f);
            fclose(f);
        }
        return;
    }
    dry_run = json_bool(start, "dryRun", 0);
    set_hash = resource_hash(start, set_len);
    snprintf(memo_path, sizeof(memo_path), DEVICE_SET_MEMO_FMT, op);
    if (!dry_run) {
        device_set_memo_key(memo_key, sizeof(memo_key), set_hash);
        memo_hit = device_set_memo_lookup(memo_path, memo_key, &refused, &cached);
        if (cached) {
            size_t n = strlen(cached);
            while (n && isspace((unsigned char)cached[n - 1])) cached[--n] = 0;
            f = send_json_start(fd, refused ? "422 Unprocessable Entity" : "200 OK");
            if (f) {
                fputs(cached, f);
                fputc('\n', f);
                fclose(f);
            }
            free(cached);
            return;
        }
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), set_hash);
    request_len = set_len + strlen(request_id) + 128;
    request = (char *)malloc(request_len);
    reply = (char *)malloc(MAX_HA_DEVICE_REPLY);
    if (!request || !reply) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory for the device set\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    written = snprintf(request, request_len,
        "{\"id\":\"%s\",\"op\":\"%s\",\"dryRun\":%s,\"set\":%.*s}",
        request_id, op, dry_run ? "true" : "false", (int)set_len, start);
    if (!dry_run && !memo_hit) backup_resources();
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, MAX_HA_DEVICE_REPLY, msg, sizeof(msg));
    if (!dry_run) {
        if (rc == 0 && reply[0] == '{') {
            /* After a write the files have new identities; key on those. Only
               an "unchanged" reply is safe to replay for the same set. */
            device_set_memo_key(memo_key, sizeof(memo_key), set_hash);
            device_set_memo_store(memo_path, memo_key, 0,
                json_bool(reply, "changed", 1) ? NULL : reply);
        } else if (reply[0] == '{') {
            /* A refusal depends only on the set and the files, which it left
               alone; the same set gets the same answer. */
            device_set_memo_store(memo_path, memo_key, 1, reply);
        } else {
            unlink(memo_path);
        }
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            char fallback[96];
            snprintf(fallback, sizeof(fallback), "The %s devices were not saved.", label);
            json_write_string(f, msg[0] ? msg : fallback);
            fputs("}\n", f);
            fclose(f);
        }
    }
out:
    free(request);
    free(reply);
}

void render_ha_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitHaDevices", "Home Assistant");
}

void render_androidtv_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitAndroidTvDevices", "network TV");
}

void render_switch2_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitSwitch2Devices", "Nintendo Switch 2");
}

void render_webos_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitWebOsDevices", "LG webOS TV");
}

void render_roku_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitRokuDevices", "Roku");
}
void render_firetv_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitFireTvDevices", "Fire TV");
}

void render_sonos_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitSonosDevices", "Sonos speaker");
}

void render_sony_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitSonyDevices", "Sony Bravia TV");
}

void render_xbox_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitXboxDevices", "Xbox");
}

void render_denon_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitDenonDevices", "Denon / Marantz receiver");
}

void render_heos_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitHeosDevices", "HEOS player");
}

void render_enigma2_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitEnigma2Devices", "Enigma2 receiver");
}

void render_wol_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitWolDevices", "Wake on LAN");
}

/* Home-control devices added in the Logitech app (#352). They live in
   AutomationConfig.json, which Melodious only edited for the #301 key-binding
   repair; nothing removed a device from it. Both routes go through the
   offline writer, so the list an app confirms against and the removal it then
   asks for can never disagree: codexactivity's ListAutomationDevices and
   CommitRemoveAutomationDevice read the same files and share one scan.
   The writer's own reply is the response body. Its reply file is read with a
   cap, so a truncated answer is refused rather than sent as JSON.

   The cap is 256 KB, not the 32 KB every other writer reply uses: a hub with
   many lights and scenes answers with one entry per device, and Hub 1's 57
   devices already fill 22 KB of it. At 32 KB a hub with about 85 home-control
   devices got no answer at all (the reader skips a file over the cap), so the
   Devices page waited two minutes and then showed no group at all (#352). */
#define MAX_AUTOMATION_REPLY 262144
/* A removal's answer is small: it names what it cleared, not every device. */
#define MAX_AUTOMATION_REMOVE_REPLY 32768

/* An AutomationConfig device id as a client may send it: 1 to 128 printable
   bytes with no quote and no backslash, so it can go into the writer request
   as it is. Real ids look like hue-00:17:88:01:0d:67:e5:c8-0b, hueScene-abc or
   smartthings/z1CW-EWtaebLfRjI_yH5RQ. */
static int safe_automation_device_id(const char *value) {
    size_t i, n;
    if (!value) return 0;
    n = strlen(value);
    if (n == 0 || n > 128) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c < 0x21 || c > 0x7e || c == '"' || c == '\\') return 0;
    }
    return 1;
}

static void send_automation_unavailable(int fd, const char *msg) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (!f) return;
    fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* The writer answered, but its reply did not fit the 32 KB the response file
   is read with. A truncated JSON body would be worse than an error, so an
   answer that is at the cap or does not end in a closing brace is refused. */
static int automation_reply_truncated(const char *reply, size_t cap) {
    size_t n, end;
    if (!reply || !cap) return 0;
    n = strlen(reply);
    if (n + 1 >= cap) return 1;
    end = n;
    while (end > 0 && isspace((unsigned char)reply[end - 1])) end--;
    return end == 0 || reply[end - 1] != '}';
}

void render_home_control_devices_json(int fd) {
    char request_id[96], msg[768], request[192];
    char *reply = NULL;
    int written, rc;
    FILE *f;
    reply = (char *)malloc(MAX_AUTOMATION_REPLY + 1);
    if (!reply) {
        send_automation_unavailable(fd, "not enough memory for the home-control device list");
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-home-control-list",
        (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"ListAutomationDevices\"}", request_id);
    if (written < 0 || (size_t)written >= sizeof(request)) {
        free(reply);
        send_automation_unavailable(fd, "the home-control device list request was too large");
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    /* A read: no backup, and the writer takes the shared lock anyway. It
       gets the short read budgets, so a device list being polled while a
       save runs fails fast (a 503 the app retries) instead of holding a web
       child behind the writer lock for two minutes. */
    rc = offline_writer_request_timed(request, (size_t)written, request_id,
        reply, MAX_AUTOMATION_REPLY + 1, MAX_AUTOMATION_REPLY,
        msg, sizeof(msg),
        OFFLINE_WRITER_READ_LOCK_WAIT_MS, OFFLINE_WRITER_READ_ANSWER_WAIT_MS);
    if (rc == 0 && automation_reply_truncated(reply, MAX_AUTOMATION_REPLY)) {
        free(reply);
        send_automation_unavailable(fd,
            "the hub's home-control device list is too large to send in one answer");
        return;
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        send_automation_unavailable(fd,
            msg[0] ? msg : "The hub couldn't list its home-control devices.");
    }
    free(reply);
}

/* POST /api/home-control/remove {"deviceId":"hue-..","dryRun":false}. Removes
   the device and every reference to it, and the bridge or account entry when
   nothing is left on it. codexactivity backs the resources up itself and
   refuses when it cannot, so no backup is taken here.
   POST /api/home-control/restore {"deviceId":"hue-.."} (#504). Adds a removed
   device back: clears its recorded removal, so a bridge that still reports
   it keeps it instead of having it swept out again. */
static void render_home_control_change_json(int fd, const struct request *req,
    const char *op, int include_dry_run) {
    char device_id[160], request_id[96], msg[768], request[512];
    char *reply = NULL;
    int written, rc, dry_run;
    size_t device_len;
    FILE *f;
    device_id[0] = 0;
    if (req->body) json_string(req->body, "deviceId", device_id, sizeof(device_id));
    if (!safe_automation_device_id(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain a home-control deviceId\"}\n", f);
            fclose(f);
        }
        return;
    }
    dry_run = include_dry_run && req->body ? json_bool(req->body, "dryRun", 0) : 0;
    device_len = strlen(device_id);
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(device_id, device_len));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"%s\","
        "\"deviceId\":\"%s\",\"dryRun\":%s}",
        request_id, op, device_id, dry_run ? "true" : "false");
    if (written < 0 || (size_t)written >= sizeof(request)) {
        send_automation_unavailable(fd, "the home-control request was too large");
        return;
    }
    /* A removal or restore answers with what it changed, not the whole list. */
    reply = (char *)malloc(MAX_AUTOMATION_REMOVE_REPLY);
    if (!reply) {
        send_automation_unavailable(fd, "not enough memory for the home-control change");
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, MAX_AUTOMATION_REMOVE_REPLY, msg, sizeof(msg));
    if (rc == 0 && automation_reply_truncated(reply, MAX_AUTOMATION_REMOVE_REPLY)) {
        free(reply);
        send_automation_unavailable(fd,
            "the hub's answer to the home-control change is too large to send");
        return;
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        send_automation_unavailable(fd,
            msg[0] ? msg : "The home-control device was not changed.");
    }
    free(reply);
}

void render_home_control_remove_json(int fd, const struct request *req) {
    render_home_control_change_json(fd, req, "CommitRemoveAutomationDevice", 1);
}

void render_home_control_restore_json(int fd, const struct request *req) {
    render_home_control_change_json(fd, req, "CommitRestoreAutomationDevice", 0);
}

/* Nintendo Switch 2 BLE wake beacon (Option C).
   Replays the PoC-verified 31-byte BLE advertisement over hci0 using
   Own_Address_Type = 0x01 (random address = bonded controller MAC), 2-second
   burst, then disables advertising. Never touches the hub's public BD_ADDR,
   never invokes bccmd, and never interpolates user input into a shell. */
static int switch2_hex_nibble(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Strict 6-byte MAC parser: accepts AA:BB:CC:DD:EE:FF, AA-BB-CC-DD-EE-FF, or
   AABBCCDDEEFF (with optional leading/trailing ASCII whitespace). Rejects
   mixed separators, non-hex, all-zero and broadcast FF:FF:FF:FF:FF:FF. */
static int switch2_parse_mac(const char *text, unsigned char out[6]) {
    const char *p, *end;
    size_t len;
    int sep = 0, i, all_zero = 1, all_ff = 1;
    if (!text || !out) return -1;
    p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    len = (size_t)(end - p);
    if (len == 17) {
        sep = p[2];
        if (sep != ':' && sep != '-') return -1;
    } else if (len != 12) {
        return -1;
    }
    for (i = 0; i < 6; i++) {
        int hi = switch2_hex_nibble((unsigned char)p[0]);
        int lo = switch2_hex_nibble((unsigned char)p[1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
        if (out[i] != 0x00) all_zero = 0;
        if (out[i] != 0xFF) all_ff = 0;
        p += 2;
        if (sep && i < 5) {
            if (*p != sep) return -1;
            p++;
        }
    }
    if (p != end || all_zero || all_ff) return -1;
    return 0;
}

/* Strict 2-byte PID parser in BLE wire order (<PID lo> <PID hi>): accepts
   "66 20", "66:20", "66-20", or "6620". */
static int switch2_parse_pid(const char *text, unsigned char out[2]) {
    const char *p, *end;
    size_t len;
    int h0, l0, h1, l1;
    if (!text || !out) return -1;
    p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    len = (size_t)(end - p);
    if (len == 5) {
        if (p[2] != ' ' && p[2] != ':' && p[2] != '-') return -1;
    } else if (len != 4) {
        return -1;
    }
    h0 = switch2_hex_nibble((unsigned char)p[0]);
    l0 = switch2_hex_nibble((unsigned char)p[1]);
    p += (len == 5) ? 3 : 2;
    h1 = switch2_hex_nibble((unsigned char)p[0]);
    l1 = switch2_hex_nibble((unsigned char)p[1]);
    if (h0 < 0 || l0 < 0 || h1 < 0 || l1 < 0) return -1;
    out[0] = (unsigned char)((h0 << 4) | l0);
    out[1] = (unsigned char)((h1 << 4) | l1);
    return 0;
}

/* Exact 31-byte Switch 2 BLE wake advertisement payload from the hardware PoC:
   02 01 06 1B FF 53 05 01 00 03 7E 05 <PID lo> <PID hi> 00 01 81
   <Switch 2 MAC reversed> 0F 00 00 00 00 00 00 00 */
static void switch2_build_payload(
    const unsigned char switch2_mac[6],
    const unsigned char pid[2],
    unsigned char out[31]
) {
    static const unsigned char prefix[12] = {
        0x02, 0x01, 0x06, 0x1B, 0xFF, 0x53, 0x05, 0x01, 0x00, 0x03, 0x7E, 0x05
    };
    memcpy(out, prefix, 12);
    out[12] = pid[0];
    out[13] = pid[1];
    out[14] = 0x00;
    out[15] = 0x01;
    out[16] = 0x81;
    out[17] = switch2_mac[5];
    out[18] = switch2_mac[4];
    out[19] = switch2_mac[3];
    out[20] = switch2_mac[2];
    out[21] = switch2_mac[1];
    out[22] = switch2_mac[0];
    out[23] = 0x0F;
    memset(out + 24, 0, 7);
}

/* Parse the status byte of BlueZ hcitool's Command Complete output:
   "> HCI Event: 0x0e plen 4\n  01 <ocf_lo> <ocf_hi> <status>".
   Returns 0x00..0xFF when found, or -1 if no Command Complete line is present. */
static int switch2_parse_hci_cc_status(const char *text) {
    const char *p = text;
    if (!p) return -1;
    while ((p = strstr(p, "HCI Event:")) != NULL) {
        const char *nl;
        unsigned int b0, b1, b2, b3;
        if (strstr(p, "0x0e") == NULL && strstr(p, "0x0E") == NULL) break;
        nl = strchr(p, '\n');
        if (!nl) break;
        if (sscanf(nl + 1, " %x %x %x %x", &b0, &b1, &b2, &b3) == 4 && b3 <= 0xFF) {
            return (int)b3;
        }
        p = nl + 1;
    }
    return -1;
}

/* Run hcitool directly via fork()+execv() with zero shell interpolation.
   Returns 0 only when the child exits 0 and any reported HCI Command Complete
   status is 0x00. */
static int switch2_run_hcitool(char *const argv[], char *out, size_t outlen, int *hci_status) {
    struct sigaction old_chld, default_chld;
    int restore_chld = 0;
    int pipefd[2];
    pid_t pid;
    int status = 0;
    int rc = -1;
    size_t used = 0;
    ssize_t n;
    if (out && outlen) out[0] = 0;
    if (hci_status) *hci_status = -1;
    if (pipe(pipefd) < 0) {
        if (out && outlen) snprintf(out, outlen, "pipe failed: %s", strerror(errno));
        return -1;
    }
    memset(&default_chld, 0, sizeof(default_chld));
    default_chld.sa_handler = SIG_DFL;
    sigemptyset(&default_chld.sa_mask);
    if (sigaction(SIGCHLD, NULL, &old_chld) == 0 &&
        sigaction(SIGCHLD, &default_chld, NULL) == 0) {
        restore_chld = 1;
    }
    pid = fork();
    if (pid < 0) {
        int saved_errno = errno;
        if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
        close(pipefd[0]);
        close(pipefd[1]);
        if (out && outlen) snprintf(out, outlen, "fork failed: %s", strerror(saved_errno));
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        close(pipefd[0]);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(SWITCH2_HCITOOL_PATH, argv);
        fprintf(stderr, "exec %s failed: %s\n", SWITCH2_HCITOOL_PATH, strerror(errno));
        _exit(127);
    }
    close(pipefd[1]);
    while (1) {
        char buf[256];
        n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (out && outlen && used + 1 < outlen) {
            size_t avail = outlen - 1 - used;
            size_t take = (size_t)n < avail ? (size_t)n : avail;
            memcpy(out + used, buf, take);
            used += take;
            out[used] = 0;
        }
    }
    close(pipefd[0]);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            if (out && outlen && !out[0]) snprintf(out, outlen, "waitpid failed: %s", strerror(errno));
            goto cleanup;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        goto cleanup;
    }
    if (out && outlen) {
        int cc = switch2_parse_hci_cc_status(out);
        if (hci_status) *hci_status = cc;
        if (cc > 0) goto cleanup;
    }
    rc = 0;

cleanup:
    if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
    return rc;
}

static void switch2_sleep_ms(int ms) {
    struct timespec req, rem;
    if (ms <= 0) return;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
}

/* Execute one serialized Switch 2 BLE wake burst. Always runs advertise-off
   (LE_Set_Advertise_Enable 0x00) in cleanup even if an earlier step fails. */
static int switch2_execute_wake_burst(
    const unsigned char switch2_mac[6],
    const unsigned char controller_mac[6],
    const unsigned char pid[2],
    char *err,
    size_t errlen
) {
    unsigned char payload[31];
    char ctrl_hex[6][5];
    char payload_hex[31][5];
    char out[512];
    int lock_fd = -1, rc = -1, hci_st = -1, i;
    char *argv_rand[13];
    char *argv_params[22] = {
        "hcitool", "-i", "hci0", "cmd", "0x08", "0x0006",
        "0x20", "0x00", "0x40", "0x00", "0x00", "0x01",
        "0x00", "0x00", "0x00", "0x00", "0x00", "0x00",
        "0x00", "0x07", "0x00", NULL
    };
    char *argv_data[39];
    char *argv_on[8]  = {"hcitool", "-i", "hci0", "cmd", "0x08", "0x000A", "0x01", NULL};
    char *argv_off[8] = {"hcitool", "-i", "hci0", "cmd", "0x08", "0x000A", "0x00", NULL};

    if (err && errlen) err[0] = 0;
    switch2_build_payload(switch2_mac, pid, payload);
    for (i = 0; i < 6; i++) {
        snprintf(ctrl_hex[i], sizeof(ctrl_hex[i]), "0x%02X", (unsigned)controller_mac[5 - i]);
    }
    for (i = 0; i < 31; i++) {
        snprintf(payload_hex[i], sizeof(payload_hex[i]), "0x%02X", (unsigned)payload[i]);
    }

    argv_rand[0] = "hcitool"; argv_rand[1] = "-i"; argv_rand[2] = "hci0";
    argv_rand[3] = "cmd"; argv_rand[4] = "0x08"; argv_rand[5] = "0x0005";
    for (i = 0; i < 6; i++) argv_rand[6 + i] = ctrl_hex[i];
    argv_rand[12] = NULL;

    argv_data[0] = "hcitool"; argv_data[1] = "-i"; argv_data[2] = "hci0";
    argv_data[3] = "cmd"; argv_data[4] = "0x08"; argv_data[5] = "0x0008";
    argv_data[6] = "0x1F";
    for (i = 0; i < 31; i++) argv_data[7 + i] = payload_hex[i];
    argv_data[38] = NULL;

    lock_fd = open(SWITCH2_LOCK_FILE, O_CREAT | O_RDWR, 0600);
    if (lock_fd < 0) {
        if (err && errlen) snprintf(err, errlen, "could not open wake lock %s: %s", SWITCH2_LOCK_FILE, strerror(errno));
        return -1;
    }
    while (flock(lock_fd, LOCK_EX) < 0) {
        if (errno != EINTR) {
            if (err && errlen) snprintf(err, errlen, "could not acquire wake lock: %s", strerror(errno));
            close(lock_fd);
            return -1;
        }
    }

    if (switch2_run_hcitool(argv_rand, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Random_Address rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Random_Address failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_params, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertising_Parameters rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertising_Parameters failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_data, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertising_Data rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertising_Data failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_on, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertise_Enable(on) rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertise_Enable(on) failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    switch2_sleep_ms(SWITCH2_BURST_MS);
    rc = 0;

cleanup:
    {
        char off_out[512];
        int off_st = -1;
        int off_rc = switch2_run_hcitool(argv_off, off_out, sizeof(off_out), &off_st);
        /* 0x0C (Command Disallowed) means advertising was already off. Only
           report an advertise-off failure when the burst itself had enabled
           advertising and disabling did not succeed (and wasn't already off). */
        if (rc == 0 && off_rc != 0 && off_st != 0x0C) {
            rc = -1;
            if (err && errlen) {
                if (off_st > 0) snprintf(err, errlen, "LE_Set_Advertise_Enable(off) rejected (HCI status 0x%02X)", off_st);
                else snprintf(err, errlen, "LE_Set_Advertise_Enable(off) failed%s%s", off_out[0] ? ": " : "", off_out);
            }
        }
    }
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    return rc;
}

/* POST /api/switch2/cmd:
   {"device":"switch2...","command":"Wake","switch2Mac":"...","controllerMac":"...","pid":"6620"} */
void render_switch2_cmd_json(int fd, const struct request *req) {
    char cmd_name[48], s2_str[32], ctrl_str[32], pid_str[16], err[512];
    unsigned char s2_mac[6], ctrl_mac[6], pid[2];
    FILE *f;
    cmd_name[0] = s2_str[0] = ctrl_str[0] = pid_str[0] = err[0] = 0;
    if (!req->body || !req->body[0]) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"request body is required\"}\n", f); fclose(f); }
        return;
    }
    json_string(req->body, "command", cmd_name, sizeof(cmd_name));
    json_string(req->body, "switch2Mac", s2_str, sizeof(s2_str));
    json_string(req->body, "controllerMac", ctrl_str, sizeof(ctrl_str));
    json_string(req->body, "pid", pid_str, sizeof(pid_str));
    if (strcasecmp(cmd_name, "Wake") != 0 && strcasecmp(cmd_name, "PowerOn") != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"unsupported Switch 2 command; only Wake is supported\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_mac(s2_str, s2_mac) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid Switch 2 Bluetooth MAC address\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_mac(ctrl_str, ctrl_mac) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid bonded controller MAC address\"}\n", f); fclose(f); }
        return;
    }
    if (memcmp(s2_mac, ctrl_mac, 6) == 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"bonded controller MAC must differ from Switch 2 MAC\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_pid(pid_str, pid) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid controller PID (expected 2 hex bytes, e.g. 66 20)\"}\n", f); fclose(f); }
        return;
    }
    /* W7: when the USB BLE dongle (hci1) is active, route the wake burst
       through codex_ble for the better external antenna; fall back to the
       hci0 hcitool burst when codex_ble is absent or refuses. */
    if (ble_daemon_bound() && ble_try_switch2_wake(req->body)) {
        f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":true,\"via\":\"hci1\"}\n", f);
            fclose(f);
        }
        return;
    }
    if (switch2_execute_wake_burst(s2_mac, ctrl_mac, pid, err, sizeof(err)) != 0) {
        chomp(err);
        f = send_json_start(fd, "500 Internal Server Error");
        if (f) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, err[0] ? err : "Switch 2 wake burst failed");
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true}\n", f);
        fclose(f);
    }
}

/* POST /api/wol/cmd:
   {"device":"wol...","command":"Wake","mac":"AA:BB:CC:11:22:33"} */
void render_wol_cmd_json(int fd, const struct request *req) {
    char device[64], cmd_name[48], mac_str[32], via[200], err_detail[192];
    unsigned char mac[6];
    int global = 0, err = 0;
    size_t i;
    FILE *f;
    device[0] = cmd_name[0] = mac_str[0] = 0;
    if (!req->body || !req->body[0]) {
        fprintf(stderr, "codex_webui: Wake-on-LAN request refused (device -): request body is required\n");
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"request body is required\"}\n", f); fclose(f); }
        return;
    }
    json_string(req->body, "device", device, sizeof(device));
    json_string(req->body, "command", cmd_name, sizeof(cmd_name));
    json_string(req->body, "mac", mac_str, sizeof(mac_str));
    for (i = 0; device[i]; i++)
        if ((unsigned char)device[i] < 0x20 || (unsigned char)device[i] == 0x7f) device[i] = '?';
    for (i = 0; cmd_name[i]; i++)
        if ((unsigned char)cmd_name[i] < 0x20 || (unsigned char)cmd_name[i] == 0x7f) cmd_name[i] = '?';
    if (strcasecmp(cmd_name, "Wake") != 0 && strcasecmp(cmd_name, "PowerOn") != 0) {
        fprintf(stderr, "codex_webui: Wake-on-LAN request refused (device %s, command %s): unsupported command\n",
                device[0] ? device : "-", cmd_name[0] ? cmd_name : "-");
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"unsupported Wake on LAN command; only Wake is supported\"}\n", f); fclose(f); }
        return;
    }
    if (wol_parse_mac(mac_str, mac) != 0) {
        fprintf(stderr, "codex_webui: Wake-on-LAN request refused (device %s, command %s): invalid MAC address\n",
                device[0] ? device : "-", cmd_name);
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid MAC address\"}\n", f); fclose(f); }
        return;
    }
    if (!wol_send(mac, via, sizeof(via), &global, &err, err_detail, sizeof(err_detail))) {
        fprintf(stderr, "codex_webui: Wake-on-LAN for device %s command %s to %02X:%02X:%02X:%02X:%02X:%02X failed: %s\n",
                device[0] ? device : "-", cmd_name,
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                err_detail[0] ? err_detail : strerror(err));
        f = send_json_start(fd, "500 Internal Server Error");
        if (f) { fputs("{\"ok\":false,\"error\":\"Wake-on-LAN send failed\"}\n", f); fclose(f); }
        return;
    }
    fprintf(stderr, "codex_webui: sent Wake-on-LAN for device %s command %s to %02X:%02X:%02X:%02X:%02X:%02X via %s%s%s\n",
            device[0] ? device : "-", cmd_name,
            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
            via, via[0] && global ? ", " : "", global ? "255.255.255.255" : "");
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true}\n", f);
        fclose(f);
    }
}

/* The Android TV worker is the device plugin com.melodious.androidtv, run by
   plugin-service. The web app's /api/androidtv/... routes keep the request and
   response shapes they always had; each is one RPC on the service's root-only
   control socket. The hub's own identity and every TV's certificate never leave
   the plugin vault: the worker answers with paired: true|false only. The engine's
   own commands never come through here: they POST to plugin-service's
   compatibility port on 8095. */
#define ANDROIDTV_PLUGIN_ID "com.melodious.androidtv"
/* A TV's input profile comes back JSON-escaped: up to twice its 12 KB. */
#define ANDROIDTV_REPLY_MAX 32768
#define ANDROIDTV_PARAMS_MAX 16384
#define ANDROIDTV_PROFILE_MAX 12288
#define ANDROIDTV_PRESETS_PATH "/data/codex/androidtv-input-presets.json"
#define ANDROIDTV_PRESETS_MAX 65536

static void androidtv_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's network TV plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

/* Run one RPC and write the legacy reply. A worker result {...} becomes
   {"ok":true,...}; a worker error becomes {"ok":false,"error":"<message>"}.
   cmd_only collapses a success to exactly {"ok":true}. */
static void androidtv_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(ANDROIDTV_PARAMS_MAX + 512), *reply = malloc(ANDROIDTV_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, ANDROIDTV_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        ANDROIDTV_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= ANDROIDTV_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, ANDROIDTV_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    androidtv_unavailable(fd);
done:
    free(request);
    free(reply);
}

/* A client-supplied string as a quoted JSON value for a request we build. */
static int androidtv_quote(char *out, size_t cap, size_t *pos, const char *text) {
    return plugin_json_append_str(out, cap, pos, text);
}

/* The request body is the worker's own parameter object, optionally with one
   member put in front of it. A body that isn't an object is an empty one. */
static void androidtv_body_params(char *params, size_t cap, const char *body, size_t body_len,
                                  const char *prefix) {
    const char *p = body;
    while (body_len && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; body_len--; }
    if (!body || !body_len || *p != '{') {
        snprintf(params, cap, "%s}", prefix && prefix[0] ? prefix : "");
        return;
    }
    size_t n = strlen(prefix);
    if (n + body_len + 2 > cap) { snprintf(params, cap, "{\"}"); return; }
    memcpy(params, prefix, n);
    memcpy(params + n, p + 1, body_len - 1);   /* keep the members, drop the brace */
    snprintf(params + n + body_len - 1, cap - n - body_len + 1, "}");
}

void render_androidtv_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[ANDROIDTV_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > ANDROIDTV_PARAMS_MAX) body_len = ANDROIDTV_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        androidtv_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        androidtv_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        androidtv_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        androidtv_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        androidtv_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/try")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{\"action\":\"try_input\",");
        androidtv_rpc(fd, "action", params, 4000, 1);
    } else if (!strcmp(path, "/pair/finish")) {
        a[0] = '\0';
        if (req->body) (void)plugin_json_text(req->body, body_len, "code", a, sizeof(a));
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"code\":") != 0 ||
            androidtv_quote(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            androidtv_unavailable(fd);
            return;
        }
        androidtv_rpc(fd, "pair.submit", params, 4000, 0);
    } else if (!strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            androidtv_quote(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              androidtv_quote(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            androidtv_unavailable(fd);
            return;
        }
        androidtv_rpc(fd, !strcmp(path, "/rename") ? "settings.apply" : "unpair", params, 5000,
                      !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Fire TV worker is the device plugin com.melodious.firetv. The web app's
   /api/firetv/... routes have the same shape as the Android TV ones; each is
   one RPC on the service's control socket. Pairing is the TV's own "Allow USB
   debugging?" prompt, so there is no code to submit. */
#define FIRETV_PLUGIN_ID "com.melodious.firetv"
#define FIRETV_REPLY_MAX 32768
#define FIRETV_PARAMS_MAX 16384

static void firetv_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Fire TV plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void firetv_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(FIRETV_PARAMS_MAX + 512), *reply = malloc(FIRETV_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, FIRETV_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        FIRETV_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= FIRETV_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, FIRETV_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    firetv_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_firetv_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[FIRETV_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > FIRETV_PARAMS_MAX) body_len = FIRETV_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        firetv_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        firetv_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        firetv_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        firetv_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        firetv_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            firetv_unavailable(fd);
            return;
        }
        firetv_rpc(fd, !strcmp(path, "/rename") ? "settings.apply" : "unpair", params, 5000,
                   !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Sonos worker is the device plugin com.melodious.sonos, run by
   plugin-service. The web app's /api/sonos/... routes mirror the Fire TV
   ones; each is one RPC on the service's root-only control socket. A Sonos
   speaker has no pairing secret and no code to enter: adding one probes
   its UPnP description, group topology and Favourites list, and the rest
   of the conversation is plain SOAP to the speaker. */
#define SONOS_PLUGIN_ID "com.melodious.sonos"
#define SONOS_REPLY_MAX 32768
#define SONOS_PARAMS_MAX 4096

static void sonos_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Sonos plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

/* Run one RPC and write the legacy reply. A worker result {...} becomes
   {"ok":true,...}; a worker error becomes {"ok":false,"error":"<message>"}.
   cmd_only collapses a success to exactly {"ok":true}. */
static void sonos_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(SONOS_PARAMS_MAX + 512), *reply = malloc(SONOS_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, SONOS_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        SONOS_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= SONOS_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, SONOS_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[512] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    sonos_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_sonos_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[SONOS_PARAMS_MAX + 1], a[80], b[200];
    size_t pos = 0;
    (void)method;
    if (body_len > SONOS_PARAMS_MAX) body_len = SONOS_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        sonos_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        sonos_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        sonos_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        sonos_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        /* The request body is the worker's own parameter object: host, name.
           A body that isn't an object is an empty one. */
        const char *p = req->body;
        while (body_len && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; body_len--; }
        if (!body_len || *p != '{') { memcpy(params, "{}", 3); }
        else { memcpy(params, p, body_len); params[body_len] = '\0'; }
        sonos_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/refresh") || !strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{") != 0 ||
            (!strcmp(path, "/refresh") &&
             plugin_buf_printf(params, sizeof(params), &pos, "\"action\":\"refresh_choices\",") != 0) ||
            plugin_buf_printf(params, sizeof(params), &pos, "\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            sonos_unavailable(fd);
            return;
        }
        sonos_rpc(fd, !strcmp(path, "/refresh") ? "action" : !strcmp(path, "/rename") ? "settings.apply" : "unpair",
                 params, 4000, !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Sony Bravia worker is the device plugin com.melodious.sony. The web
   app's /api/sony/... routes have the same shape as the Fire TV ones; each
   is one RPC on the service's control socket. Pairing is the pre-shared key
   the user set on the TV (sent in the pair.start body, over the hub's own
   signed-in connection), so the worker checks it against the TV itself. */
#define SONY_PLUGIN_ID "com.melodious.sony"
#define SONY_REPLY_MAX 32768
#define SONY_PARAMS_MAX 16384

static void sony_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Sony Bravia plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void sony_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(SONY_PARAMS_MAX + 512), *reply = malloc(SONY_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, SONY_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        SONY_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= SONY_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, SONY_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[220] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    sony_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_sony_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[SONY_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > SONY_PARAMS_MAX) body_len = SONY_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        sony_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        sony_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        sony_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        sony_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        sony_rpc(fd, "pair.start", params, 15000, 0);
    } else if (!strcmp(path, "/refresh") || !strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{") != 0 ||
            (!strcmp(path, "/refresh") &&
             plugin_buf_printf(params, sizeof(params), &pos, "\"action\":\"refresh_choices\",") != 0) ||
            plugin_buf_printf(params, sizeof(params), &pos, "\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            sony_unavailable(fd);
            return;
        }
        sony_rpc(fd, !strcmp(path, "/refresh") ? "action" : !strcmp(path, "/rename") ? "settings.apply" : "unpair",
                 params, 8000, !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Enigma2 worker is the device plugin com.melodious.enigma2. The web app's
   /api/enigma2/... routes have the same shape as the Fire TV ones; each is one
   RPC on the service's control socket. Pairing is a connection test: the worker
   reads the receiver's power state (with any login the person typed) and only
   then saves the box; the password rides this root-only socket into the
   worker's vault and is never answered back. */
#define ENIGMA2_PLUGIN_ID "com.melodious.enigma2"
#define ENIGMA2_REPLY_MAX 32768
#define ENIGMA2_PARAMS_MAX 16384

static void enigma2_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Enigma2 plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void enigma2_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(ENIGMA2_PARAMS_MAX + 512), *reply = malloc(ENIGMA2_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, ENIGMA2_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        ENIGMA2_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= ENIGMA2_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, ENIGMA2_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    enigma2_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_enigma2_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[ENIGMA2_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > ENIGMA2_PARAMS_MAX) body_len = ENIGMA2_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        enigma2_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        enigma2_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        enigma2_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        enigma2_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        enigma2_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            enigma2_unavailable(fd);
            return;
        }
        enigma2_rpc(fd, !strcmp(path, "/rename") ? "settings.apply" : "unpair", params, 5000,
                   !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}


/* The Denon/Marantz + HEOS worker is the device plugin
   com.melodious.denon. The web app's /api/denon/... routes mirror the
   Fire TV ones; each is one RPC on the service's control socket.
   Pairing is a probe (no prompt on the receiver), so pair.start answers
   at once and pair.status carries the outcome. Receiver devices commit
   through /api/denon/devices (CommitDenonDevices) and HEOS players
   through /api/denon/heos-devices (CommitHeosDevices): two engine
   families, one plugin. */
#define DENON_PLUGIN_ID "com.melodious.denon"
#define DENON_REPLY_MAX 32768
#define DENON_PARAMS_MAX 16384

static void denon_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Denon plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void denon_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(DENON_PARAMS_MAX + 512), *reply = malloc(DENON_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, DENON_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        DENON_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= DENON_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, DENON_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    denon_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_denon_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[DENON_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > DENON_PARAMS_MAX) body_len = DENON_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        denon_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        denon_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover/status")) {
        denon_rpc(fd, "discover.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        denon_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        denon_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        denon_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/refresh")) {
        a[0] = '\0';
        if (req->body) (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"action\":\"refresh_choices\",\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            denon_unavailable(fd);
            return;
        }
        denon_rpc(fd, "action", params, 5000, 0);
    } else if (!strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = '\0';
        b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            denon_unavailable(fd);
            return;
        }
        denon_rpc(fd, !strcmp(path, "/rename") ? "settings.apply" : "unpair", params, 5000,
                   !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* A codex_androidtv TV id: "androidtv" and hex digits. */
static int androidtv_id_ok(const char *id) {
    size_t i, n = strlen(id);
    if (n < 10 || n > 23 || strncmp(id, "androidtv", 9) != 0) return 0;
    for (i = 9; i < n; i++)
        if (!isxdigit((unsigned char)id[i])) return 0;
    return 1;
}

static void send_androidtv_error(int fd, const char *status, const char *message) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

/* The Xbox worker is the device plugin com.melodious.xbox. The web app's
   /api/xbox/... routes have the same shape as the Android TV ones; each is
   one RPC on the service's control socket. Pairing is a network probe of the
   awake console, so there is no code to submit and nothing to confirm. */
#define XBOX_PLUGIN_ID "com.melodious.xbox"
#define XBOX_REPLY_MAX 32768
#define XBOX_PARAMS_MAX 16384

static void xbox_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Xbox plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void xbox_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(XBOX_PARAMS_MAX + 512), *reply = malloc(XBOX_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, XBOX_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        XBOX_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= XBOX_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, XBOX_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[220] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    xbox_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_xbox_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[XBOX_PARAMS_MAX + 1], a[80], b[220];
    size_t pos = 0;
    (void)method;
    if (body_len > XBOX_PARAMS_MAX) body_len = XBOX_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        xbox_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        xbox_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        xbox_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        xbox_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        androidtv_body_params(params, sizeof(params), req->body, body_len, "{");
        xbox_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            androidtv_quote(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              androidtv_quote(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            xbox_unavailable(fd);
            return;
        }
        xbox_rpc(fd, !strcmp(path, "/rename") ? "settings.apply" : "unpair", params, 5000,
                   !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* GET /api/androidtv/inputs?device=<id>: the TV's input profile. */
void render_androidtv_inputs_get(int fd, const struct request *req) {
    char id[32] = "", params[256];
    size_t pos = 0;
    const char *q = strstr(req->path, "device=");
    if (q) sscanf(q + 7, "%31[^&]", id);
    if (!androidtv_id_ok(id)) {
        send_androidtv_error(fd, "400 Bad Request", "device must be a network TV id such as androidtv1a2b3c4d");
        return;
    }
    if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
        androidtv_quote(params, sizeof(params), &pos, id) != 0 ||
        plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
        androidtv_unavailable(fd);
        return;
    }
    androidtv_rpc(fd, "settings.get", params, 4000, 0);
}

/* POST /api/androidtv/inputs {"device":"<id>","profile":"<text>"}: save the
   TV's input profile (codex_androidtv checks it; "" goes back to built-in). */
void render_androidtv_inputs_set(int fd, const struct request *req) {
    char id[32] = "", params[ANDROIDTV_PROFILE_MAX * 2 + 512], *profile;
    size_t pos = 0;
    if (!req->body || req->body_truncated) {
        send_androidtv_error(fd, "413 Payload Too Large", "the input settings are too long");
        return;
    }
    json_string(req->body, "device", id, sizeof(id));
    if (!androidtv_id_ok(id)) {
        send_androidtv_error(fd, "400 Bad Request", "device must be a network TV id such as androidtv1a2b3c4d");
        return;
    }
    profile = (char *)malloc(ANDROIDTV_PROFILE_MAX + 2);
    if (!profile) {
        send_androidtv_error(fd, "503 Service Unavailable", "out of memory");
        return;
    }
    /* "profile":"" is the one way back to the built-in behaviour: a request
       without the key is refused, not taken as a reset. */
    if (!json_string(req->body, "profile", profile, ANDROIDTV_PROFILE_MAX + 2)) {
        free(profile);
        send_androidtv_error(fd, "400 Bad Request", "profile (the input settings as text, or \"\" for the built-in behaviour) is required");
        return;
    }
    if (strlen(profile) > ANDROIDTV_PROFILE_MAX) {
        free(profile);
        send_androidtv_error(fd, "413 Payload Too Large", "the input settings are too long");
        return;
    }
    if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
        androidtv_quote(params, sizeof(params), &pos, id) != 0 ||
        plugin_buf_printf(params, sizeof(params), &pos, ",\"profile\":") != 0 ||
        androidtv_quote(params, sizeof(params), &pos, profile) != 0 ||
        plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
        free(profile);
        androidtv_unavailable(fd);
        return;
    }
    free(profile);
    androidtv_rpc(fd, "settings.apply", params, 5000, 1);
}

/* GET /api/androidtv/input-presets: the brand presets file as it is; the web
   app checks it. A missing file is {"ok":false,...}: no suggestions. */
void render_androidtv_presets(int fd) {
    FILE *in = fopen(ANDROIDTV_PRESETS_PATH, "rb"), *f;
    char *buf;
    size_t n;
    if (!in) {
        send_androidtv_error(fd, "200 OK", "no input presets file on the hub");
        return;
    }
    buf = (char *)malloc(ANDROIDTV_PRESETS_MAX + 1);
    if (!buf) {
        fclose(in);
        send_androidtv_error(fd, "503 Service Unavailable", "out of memory");
        return;
    }
    n = fread(buf, 1, ANDROIDTV_PRESETS_MAX + 1, in);
    fclose(in);
    if (n == 0 || n > ANDROIDTV_PRESETS_MAX || buf[0] != '{') {
        free(buf);
        send_androidtv_error(fd, "200 OK", "the input presets file isn't usable");
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fwrite(buf, 1, n, f);
        fclose(f);
    }
    free(buf);
}

/* The LG webOS TV worker is the device plugin com.melodious.webos, run by
   plugin-service. The web app's /api/webos/... routes keep the request and
   response shapes they always had; each is one RPC on the service's root-only
   control socket. Pairing client-keys never leave the plugin vault: the worker
   answers with paired: true|false only. The engine's own commands never come
   through here: they POST to plugin-service's compatibility port. */
#define WEBOS_PLUGIN_ID "com.melodious.webos"
#define WEBOS_REPLY_MAX 32768
#define WEBOS_PARAMS_MAX 4096

static void webos_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's LG webOS TV plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

/* Run one RPC and write the legacy reply. A worker result {...} becomes
   {"ok":true,...}; a worker error becomes {"ok":false,"error":"<message>"}.
   cmd_only collapses a success to exactly {"ok":true}. */
static void webos_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(WEBOS_PARAMS_MAX + 512), *reply = malloc(WEBOS_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, WEBOS_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        WEBOS_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= WEBOS_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, WEBOS_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    webos_unavailable(fd);
done:
    free(request);
    free(reply);
}

/* A client-supplied string as a quoted JSON value for a request we build. */
static int webos_quote(char *out, size_t cap, size_t *pos, const char *text) {
    return plugin_json_append_str(out, cap, pos, text);
}

void render_webos_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[WEBOS_PARAMS_MAX + 1], a[80], b[200];
    size_t pos = 0;
    (void)method;
    if (body_len > WEBOS_PARAMS_MAX) body_len = WEBOS_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        webos_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        webos_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        webos_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start") || !strcmp(path, "/save")) {
        /* The request body is the worker's own parameter object: id, host, mac,
           name, proto, wsPort, wssPort. A body that isn't an object is an empty one. */
        const char *p = req->body;
        while (body_len && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; body_len--; }
        if (!body_len || *p != '{') { memcpy(params, "{}", 3); }
        else { memcpy(params, p, body_len); params[body_len] = '\0'; }
        webos_rpc(fd, !strcmp(path, "/save") ? "settings.apply" : "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/cmd")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "device", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "command", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            webos_quote(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, ",\"commandId\":") != 0 ||
            webos_quote(params, sizeof(params), &pos, b) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos,
                ",\"phase\":\"fire\",\"deadlineMs\":1500,\"configuration\":{}}") != 0) {
            webos_unavailable(fd);
            return;
        }
        webos_rpc(fd, "send", params, 1500, 1);
    } else if (!strcmp(path, "/refresh") || !strcmp(path, "/forget")) {
        a[0] = '\0';
        if (req->body) (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
        if (plugin_buf_printf(params, sizeof(params), &pos, "{") != 0 ||
            (!strcmp(path, "/refresh") &&
             plugin_buf_printf(params, sizeof(params), &pos, "\"action\":\"refresh_choices\",") != 0) ||
            plugin_buf_printf(params, sizeof(params), &pos, "\"deviceId\":") != 0 ||
            webos_quote(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            webos_unavailable(fd);
            return;
        }
        webos_rpc(fd, !strcmp(path, "/refresh") ? "action" : "unpair", params, 4000, 0);
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Roku worker is the device plugin com.melodious.roku, run by
   plugin-service. The web app's /api/roku/... routes mirror the webOS ones;
   each is one RPC on the service's root-only control socket. A Roku has no
   pairing secret and no code to enter: adding one is a probe of its ECP
   endpoints, and the rest of the conversation is plain HTTP to the device. */
#define ROKU_PLUGIN_ID "com.melodious.roku"
#define ROKU_REPLY_MAX 32768
#define ROKU_PARAMS_MAX 4096

static void roku_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Roku plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

/* Run one RPC and write the legacy reply. A worker result {...} becomes
   {"ok":true,...}; a worker error becomes {"ok":false,"error":"<message>"}.
   cmd_only collapses a success to exactly {"ok":true}. */
static void roku_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(ROKU_PARAMS_MAX + 512), *reply = malloc(ROKU_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, ROKU_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        ROKU_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= ROKU_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, ROKU_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    roku_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_roku_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[ROKU_PARAMS_MAX + 1], a[80], b[200];
    size_t pos = 0;
    (void)method;
    if (body_len > ROKU_PARAMS_MAX) body_len = ROKU_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        roku_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/discover")) {
        roku_rpc(fd, "discover.start", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        roku_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        roku_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start")) {
        /* The request body is the worker's own parameter object: host, mac,
           name. A body that isn't an object is an empty one. */
        const char *p = req->body;
        while (body_len && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; body_len--; }
        if (!body_len || *p != '{') { memcpy(params, "{}", 3); }
        else { memcpy(params, p, body_len); params[body_len] = '\0'; }
        roku_rpc(fd, "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/refresh") || !strcmp(path, "/forget") || !strcmp(path, "/rename")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "name", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{") != 0 ||
            (!strcmp(path, "/refresh") &&
             plugin_buf_printf(params, sizeof(params), &pos, "\"action\":\"refresh_choices\",") != 0) ||
            plugin_buf_printf(params, sizeof(params), &pos, "\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            (!strcmp(path, "/rename") &&
             (plugin_buf_printf(params, sizeof(params), &pos, ",\"name\":") != 0 ||
              plugin_json_append_str(params, sizeof(params), &pos, b) != 0)) ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            roku_unavailable(fd);
            return;
        }
        roku_rpc(fd, !strcmp(path, "/refresh") ? "action" : !strcmp(path, "/rename") ? "settings.apply" : "unpair",
                 params, 4000, !strcmp(path, "/rename"));
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* The Samsung Tizen TV worker is the device plugin com.melodious.samsung,
   run by plugin-service. The web app's /api/samsung/... routes follow the
   webOS pattern above: one RPC on the control socket per request. Pairing
   tokens never leave the plugin vault: the worker answers with
   paired/ipPaired booleans only. The engine's own commands go through the
   plugin compatibility port, never through here. */
#define SAMSUNG_PLUGIN_ID "com.melodious.samsung"

static void samsung_unavailable(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's Samsung TV plugin isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void samsung_rpc(int fd, const char *method, const char *params, unsigned timeout_ms, int cmd_only) {
    char *request = malloc(WEBOS_PARAMS_MAX + 512), *reply = malloc(WEBOS_REPLY_MAX + 1);
    size_t reply_len = 0, rlen = 0;
    const char *raw = NULL;
    FILE *f;
    int n;
    if (!request || !reply) goto unavailable;
    n = snprintf(request, WEBOS_PARAMS_MAX + 512,
        "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"%s\",\"params\":%s,\"timeoutMs\":%u}",
        SAMSUNG_PLUGIN_ID, method, params, timeout_ms);
    if (n <= 0 || n >= WEBOS_PARAMS_MAX + 512) goto unavailable;
    if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, request, (size_t)n, reply, WEBOS_REPLY_MAX,
                        &reply_len, (int)timeout_ms + 1000) != 0) goto unavailable;
    if (plugin_json_raw_field(reply, reply_len, "result", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        if (cmd_only || rlen == 2) fputs("{\"ok\":true}", f);
        else {
            fputs("{\"ok\":true,", f);
            fwrite(raw + 1, 1, rlen - 1, f);
        }
        fputc('\n', f);
        fclose(f);
    } else if (plugin_json_raw_field(reply, reply_len, "error", &raw, &rlen) == 0 && rlen >= 2 && raw[0] == '{') {
        char message[200] = "";
        if (plugin_json_text(raw, rlen, "message", message, sizeof(message)) != 0 || !message[0]) goto unavailable;
        f = send_json_start(fd, "200 OK");
        if (!f) goto done;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, message);
        fputs("}\n", f);
        fclose(f);
    } else {
        goto unavailable;
    }
    goto done;
unavailable:
    samsung_unavailable(fd);
done:
    free(request);
    free(reply);
}

void render_samsung_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    char params[WEBOS_PARAMS_MAX + 1], a[80], b[200];
    size_t pos = 0;
    (void)method;
    if (body_len > WEBOS_PARAMS_MAX) body_len = WEBOS_PARAMS_MAX;
    if (!strcmp(path, "/status")) {
        samsung_rpc(fd, "state.get", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/status")) {
        samsung_rpc(fd, "pair.status", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/cancel")) {
        samsung_rpc(fd, "pair.cancel", "{}", 4000, 0);
    } else if (!strcmp(path, "/pair/start") || !strcmp(path, "/save") || !strcmp(path, "/pair/submit")) {
        /* The request body is the worker's own parameter object: id, host, mac,
           name, proto, skipIpControl. A body that isn't an object is an empty one. */
        const char *p = req->body;
        while (body_len && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; body_len--; }
        if (!body_len || *p != '{') { memcpy(params, "{}", 3); }
        else { memcpy(params, p, body_len); params[body_len] = '\0'; }
        samsung_rpc(fd, !strcmp(path, "/save") ? "settings.apply" :
                    !strcmp(path, "/pair/submit") ? "pair.submit" : "pair.start", params, 4000, 0);
    } else if (!strcmp(path, "/cmd")) {
        a[0] = b[0] = '\0';
        if (req->body) {
            (void)plugin_json_text(req->body, body_len, "device", a, sizeof(a));
            (void)plugin_json_text(req->body, body_len, "command", b, sizeof(b));
        }
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, ",\"commandId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, b) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos,
                ",\"phase\":\"fire\",\"deadlineMs\":1500,\"configuration\":{}}") != 0) {
            samsung_unavailable(fd);
            return;
        }
        samsung_rpc(fd, "send", params, 1500, 1);
    } else if (!strcmp(path, "/refresh") || !strcmp(path, "/forget")) {
        a[0] = '\0';
        if (req->body) (void)plugin_json_text(req->body, body_len, "id", a, sizeof(a));
        if (plugin_buf_printf(params, sizeof(params), &pos, "{") != 0 ||
            (!strcmp(path, "/refresh") &&
             plugin_buf_printf(params, sizeof(params), &pos, "\"action\":\"refresh_choices\",") != 0) ||
            plugin_buf_printf(params, sizeof(params), &pos, "\"deviceId\":") != 0 ||
            plugin_json_append_str(params, sizeof(params), &pos, a) != 0 ||
            plugin_buf_printf(params, sizeof(params), &pos, "}") != 0) {
            samsung_unavailable(fd);
            return;
        }
        samsung_rpc(fd, !strcmp(path, "/refresh") ? "action" : "unpair", params, 4000, 0);
    } else {
        FILE *f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unknown request\"}\n", f);
            fclose(f);
        }
    }
}

/* One device's Touch screen: deviceId, remove/dryRun, and optional hardKeys
   (a patch of key choices) or resetKeys.
   codexactivity builds the screen from the device's commands (or removes
   it), saves MapList with a new etag, reloads the engine and publishes, so
   the Touch pulls it. Its JSON reply is the response body. */
/* Volatile Home Assistant device state (POST/GET /api/ha-state).
 * Stored only in /var/volatile (tmpfs, never flash) via temp file + rename.
 * codex_webui forks per request, so version, last receive time and per-IP
 * rate-limit timestamps live in the volatile file under an flock. */
static int parse_ha_states_array(
    const char *raw,
    const char **out_arr,
    size_t *out_len,
    int *out_count,
    char *msg,
    size_t msglen
) {
    const char *start = raw, *end = NULL, *trail, *field, *colon, *arr, *arr_end, *p;
    int count = 0;
    *out_arr = NULL;
    *out_len = 0;
    *out_count = 0;
    if (!raw || !raw[0]) {
        snprintf(msg, msglen, "body must be one JSON object with a states array");
        return -1;
    }
    while (*start && isspace((unsigned char)*start)) start++;
    if (*start != '{') {
        snprintf(msg, msglen, "body must be one JSON object with a states array");
        return -1;
    }
    end = find_matching_json(start, '{', '}');
    if (!end) {
        snprintf(msg, msglen, "body contains unbalanced JSON");
        return -1;
    }
    for (trail = end + 1; *trail; trail++) {
        if (!isspace((unsigned char)*trail)) {
            snprintf(msg, msglen, "body must be one JSON object with a states array");
            return -1;
        }
    }
    field = find_key_range(start, end, "states");
    colon = field ? strchr(field + 8, ':') : NULL;
    if (!colon || colon >= end) {
        snprintf(msg, msglen, "body is missing its states array");
        return -1;
    }
    arr = colon + 1;
    while (arr < end && isspace((unsigned char)*arr)) arr++;
    if (arr >= end || *arr != '[') {
        snprintf(msg, msglen, "states must be a JSON array");
        return -1;
    }
    arr_end = find_matching_json(arr, '[', ']');
    if (!arr_end || arr_end > end) {
        snprintf(msg, msglen, "states array contains unbalanced JSON");
        return -1;
    }
    p = arr + 1;
    while (p < arr_end) {
        while (p < arr_end && isspace((unsigned char)*p)) p++;
        if (p >= arr_end) break;
        if (*p != '{') {
            snprintf(msg, msglen, "each entry in states must be a JSON object");
            return -1;
        }
        const char *item_end = find_matching_json(p, '{', '}');
        if (!item_end || item_end >= arr_end) {
            snprintf(msg, msglen, "state entry contains unbalanced JSON");
            return -1;
        }
        count++;
        if (count > MAX_HA_STATES) {
            snprintf(msg, msglen, "at most %d states are accepted per push", MAX_HA_STATES);
            return -1;
        }
        p = item_end + 1;
        while (p < arr_end && isspace((unsigned char)*p)) p++;
        if (p < arr_end) {
            if (*p != ',') {
                snprintf(msg, msglen, "states array contains malformed JSON");
                return -1;
            }
            p++;
            while (p < arr_end && isspace((unsigned char)*p)) p++;
            if (p >= arr_end) {
                snprintf(msg, msglen, "states array contains trailing comma");
                return -1;
            }
        }
    }
    *out_arr = arr;
    *out_len = (size_t)(arr_end - arr) + 1;
    *out_count = count;
    return 0;
}

static const char *skip_json_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return NULL;
    p++;
    while (p < end) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return NULL;
}

static int parse_ha_automation_object(
    const char *raw,
    const char **out_obj,
    size_t *out_len,
    int *out_count,
    char *msg,
    size_t msglen
) {
    const char *start = raw, *end = NULL, *val = NULL, *obj_end = NULL, *p;
    int count = 0;
    *out_obj = NULL;
    *out_len = 0;
    *out_count = 0;
    if (!raw) return 0;
    while (*start && isspace((unsigned char)*start)) start++;
    if (*start != '{') return 0;
    end = find_matching_json(start, '{', '}');
    if (!end) return -1;
    val = find_top_level_key(start, end, "automation");
    if (!val) return 0;
    if (*val != '{') {
        snprintf(msg, msglen, "automation must be a JSON object");
        return -1;
    }
    obj_end = find_matching_json(val, '{', '}');
    if (!obj_end || obj_end > end) {
        snprintf(msg, msglen, "automation object contains unbalanced JSON");
        return -1;
    }
    p = val + 1;
    while (p < obj_end) {
        const char *kend, *item_end;
        while (p < obj_end && isspace((unsigned char)*p)) p++;
        if (p >= obj_end) break;
        if (*p != '"') {
            snprintf(msg, msglen, "automation keys must be JSON strings");
            return -1;
        }
        kend = skip_json_string(p, obj_end);
        if (!kend) {
            snprintf(msg, msglen, "automation key contains unbalanced JSON");
            return -1;
        }
        p = kend;
        while (p < obj_end && isspace((unsigned char)*p)) p++;
        if (p >= obj_end || *p != ':') {
            snprintf(msg, msglen, "automation object contains malformed JSON");
            return -1;
        }
        p++;
        while (p < obj_end && isspace((unsigned char)*p)) p++;
        if (p >= obj_end || *p != '{') {
            snprintf(msg, msglen, "each entry in automation must be a JSON object");
            return -1;
        }
        item_end = find_matching_json(p, '{', '}');
        if (!item_end || item_end >= obj_end) {
            snprintf(msg, msglen, "automation entry contains unbalanced JSON");
            return -1;
        }
        count++;
        if (count > MAX_HA_AUTOMATION_ENTITIES) {
            snprintf(msg, msglen, "at most %d automation entities are accepted per push",
                MAX_HA_AUTOMATION_ENTITIES);
            return -1;
        }
        p = item_end + 1;
        while (p < obj_end && isspace((unsigned char)*p)) p++;
        if (p < obj_end) {
            if (*p != ',') {
                snprintf(msg, msglen, "automation object contains malformed JSON");
                return -1;
            }
            p++;
            while (p < obj_end && isspace((unsigned char)*p)) p++;
            if (p >= obj_end) {
                snprintf(msg, msglen, "automation object contains trailing comma");
                return -1;
            }
        }
    }
    *out_obj = val;
    *out_len = (size_t)(obj_end - val) + 1;
    *out_count = count;
    return 0;
}

static void read_ha_state_file_snapshot(
    long *out_version,
    int *out_stale,
    char **out_states,
    size_t *out_states_len,
    char **out_automation,
    size_t *out_automation_len
) {
    char *raw = NULL;
    size_t raw_len = 0, arr_len = 0, auto_len = 0;
    const char *arr = NULL, *auto_obj = NULL;
    int count = 0, auto_count = 0;
    char msg[128];
    long version = 0, received = 0, now = (long)time(NULL);
    *out_version = 0;
    *out_stale = 1;
    *out_states = NULL;
    *out_states_len = 0;
    if (out_automation) *out_automation = NULL;
    if (out_automation_len) *out_automation_len = 0;
    raw = read_file_alloc(HA_STATE_FILE, MAX_HA_STATE_BODY + 4096, &raw_len);
    if (!raw) return;
    version = json_long_range(raw, raw + raw_len, "version", 0);
    received = json_long_range(raw, raw + raw_len, "received", 0);
    if (version > 0 && parse_ha_states_array(raw, &arr, &arr_len, &count, msg, sizeof(msg)) == 0) {
        char *copy = (char *)malloc(arr_len + 1);
        if (copy) {
            memcpy(copy, arr, arr_len);
            copy[arr_len] = 0;
            *out_version = version;
            *out_stale = (received <= 0 || now < received || (now - received) > HA_STATE_STALE_SECONDS) ? 1 : 0;
            *out_states = copy;
            *out_states_len = arr_len;
            if (out_automation && out_automation_len &&
                parse_ha_automation_object(raw, &auto_obj, &auto_len, &auto_count, msg, sizeof(msg)) == 0 &&
                auto_obj && auto_len > 0) {
                char *acopy = (char *)malloc(auto_len + 1);
                if (acopy) {
                    memcpy(acopy, auto_obj, auto_len);
                    acopy[auto_len] = 0;
                    *out_automation = acopy;
                    *out_automation_len = auto_len;
                }
            }
        }
    }
    free(raw);
}

void read_ha_state_snapshot(
    long *out_version,
    int *out_stale,
    char **out_states,
    size_t *out_states_len
) {
    read_ha_state_file_snapshot(out_version, out_stale, out_states, out_states_len, NULL, NULL);
}

static void send_rate_limited_json(int fd) {
    const char *body = "{\"ok\":false,\"error\":\"at most one state push per second is accepted\"}\n";
    char hdr[320];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 429 Too Many Requests\r\n"
        "Content-Type: application/json\r\n"
        "Cache-Control: no-store\r\n"
        "Retry-After: 2\r\n"
        "Connection: close\r\n\r\n");
    send(fd, hdr, strlen(hdr), 0);
    send(fd, body, strlen(body), 0);
}

void render_ha_state_post_json(int fd, const struct request *req) {
    const char *arr = NULL, *auto_obj = NULL;
    size_t arr_len = 0, auto_len = 0, old_len = 0, stored_cap = 0;
    int count = 0, auto_count = 0, lock_fd = -1, turn;
    char msg[256], ip[64];
    char *old_raw = NULL, *stored = NULL;
    long version = 0, now_sec = (long)time(NULL);
    long long now_ms = now_unix_ms();
    struct rate_entry { char ip[64]; long long ms; } rates[8];
    int rate_count = 0, rate_idx = -1, i;
    FILE *f;

    if (req->body_len > MAX_HA_STATE_BODY) {
        f = send_json_start(fd, "413 Payload Too Large");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"state push exceeds 64 KiB\"}\n", f);
            fclose(f);
        }
        return;
    }
    msg[0] = 0;
    if (parse_ha_states_array(req->body, &arr, &arr_len, &count, msg, sizeof(msg)) != 0 ||
        parse_ha_automation_object(req->body, &auto_obj, &auto_len, &auto_count, msg, sizeof(msg)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, msg[0] ? msg : "invalid state payload");
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    peer_ip_string(fd, ip, sizeof(ip));
    lock_fd = open(HA_STATE_LOCK_FILE, O_RDWR | O_CREAT, 0600);
    if (lock_fd >= 0) {
        for (turn = 0; turn < 50; turn++) {
            if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) break;
            usleep(20 * 1000);
        }
    }
    old_raw = read_file_alloc(HA_STATE_FILE, MAX_HA_STATE_BODY + 4096, &old_len);
    if (old_raw) {
        const char *rfield = find_key_range(old_raw, old_raw + old_len, "rates");
        const char *rcolon = rfield ? strchr(rfield + 7, ':') : NULL;
        const char *rarr = rcolon ? strchr(rcolon + 1, '[') : NULL;
        const char *rend = rarr ? find_matching_json(rarr, '[', ']') : NULL;
        version = json_long_range(old_raw, old_raw + old_len, "version", 0);
        if (rarr && rend) {
            const char *p = strchr(rarr, '{');
            while (p && p < rend && rate_count < 8) {
                const char *e = find_matching_json(p, '{', '}');
                if (!e || e >= rend) break;
                rates[rate_count].ip[0] = 0;
                json_string_range(p, e, "ip", rates[rate_count].ip, sizeof(rates[rate_count].ip));
                const char *mfield = find_key_range(p, e, "ms");
                const char *mcolon = mfield ? strchr(mfield + 4, ':') : NULL;
                rates[rate_count].ms = mcolon ? strtoll(mcolon + 1, NULL, 10) : 0;
                if (rates[rate_count].ip[0]) {
                    if (strcmp(rates[rate_count].ip, ip) == 0) rate_idx = rate_count;
                    rate_count++;
                }
                p = strchr(e + 1, '{');
            }
        }
        free(old_raw);
    }
    if (rate_idx >= 0 && now_ms >= rates[rate_idx].ms &&
            (now_ms - rates[rate_idx].ms) < HA_STATE_RATE_LIMIT_MS) {
        if (lock_fd >= 0) close(lock_fd);
        send_rate_limited_json(fd);
        return;
    }
    if (rate_idx >= 0) {
        rates[rate_idx].ms = now_ms;
    } else if (rate_count < 8) {
        snprintf(rates[rate_count].ip, sizeof(rates[rate_count].ip), "%s", ip);
        rates[rate_count].ms = now_ms;
        rate_count++;
    } else {
        int oldest = 0;
        for (i = 1; i < rate_count; i++) {
            if (rates[i].ms < rates[oldest].ms) oldest = i;
        }
        snprintf(rates[oldest].ip, sizeof(rates[oldest].ip), "%s", ip);
        rates[oldest].ms = now_ms;
    }
    version = version > 0 ? version + 1 : 1;
    stored_cap = arr_len + auto_len + 1024;
    stored = (char *)malloc(stored_cap);
    if (!stored) {
        if (lock_fd >= 0) close(lock_fd);
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory for Home Assistant state\"}\n", f);
            fclose(f);
        }
        return;
    }
    {
        /* pos is clamped after every snprintf: snprintf returns the
           would-be length, so an unchecked += can push pos past
           stored_cap and turn the memcpy into a heap overflow (B8).
           Stored rate IPs are JSON-escaped for the same reason. */
        size_t pos = (size_t)snprintf(stored, stored_cap,
            "{\"version\":%ld,\"received\":%ld,\"rates\":[", version, now_sec);
        int fits = pos < stored_cap;
        for (i = 0; fits && i < rate_count; i++) {
            char *esc_ip = json_escape_alloc(rates[i].ip);
            if (!esc_ip) fits = 0;
            else {
                pos += (size_t)snprintf(stored + pos, stored_cap - pos,
                    "%s{\"ip\":%s,\"ms\":%lld}", i ? "," : "", esc_ip, rates[i].ms);
                free(esc_ip);
                if (pos >= stored_cap) fits = 0;
            }
        }
        if (fits) {
            pos += (size_t)snprintf(stored + pos, stored_cap - pos, "],\"states\":");
            if (pos >= stored_cap || arr_len > stored_cap - pos - 2) fits = 0;
        }
        if (fits) {
            memcpy(stored + pos, arr, arr_len);
            pos += arr_len;
            if (auto_obj && auto_len > 0) {
                const char *prefix = ",\"automation\":";
                size_t plen = strlen(prefix);
                if (plen > stored_cap - pos - 2 || auto_len > stored_cap - pos - plen - 2) {
                    fits = 0;
                } else {
                    memcpy(stored + pos, prefix, plen);
                    pos += plen;
                    memcpy(stored + pos, auto_obj, auto_len);
                    pos += auto_len;
                }
            }
        }
        if (!fits) {
            free(stored);
            if (lock_fd >= 0) close(lock_fd);
            f = send_json_start(fd, "503 Service Unavailable");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"not enough memory for Home Assistant state\"}\n", f);
                fclose(f);
            }
            return;
        }
        stored[pos++] = '}';
        stored[pos] = 0;
        if (write_file_atomic(HA_STATE_FILE, stored, pos) != 0) {
            free(stored);
            if (lock_fd >= 0) close(lock_fd);
            f = send_json_start(fd, "503 Service Unavailable");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"could not store Home Assistant state\"}\n", f);
                fclose(f);
            }
            return;
        }
    }
    free(stored);
    if (lock_fd >= 0) close(lock_fd);
    f = send_json_start(fd, "200 OK");
    if (f) {
        if (auto_obj) {
            fprintf(f, "{\"ok\":true,\"version\":%ld,\"stored\":%d,\"automationStored\":%d}\n",
                version, count, auto_count);
        } else {
            fprintf(f, "{\"ok\":true,\"version\":%ld,\"stored\":%d}\n", version, count);
        }
        fclose(f);
    }
}

void render_ha_state_get_json(int fd, const struct request *req) {
    char since_str[32];
    long since = -1, version = 0;
    int stale = 1, changed = 1, code = 200, i;
    char *states = NULL, *automation = NULL;
    size_t states_len = 0, automation_len = 0;
    FILE *f;
    query_value(req->path, "since", since_str, sizeof(since_str));
    if (since_str[0]) {
        for (i = 0; since_str[i]; i++) {
            if (since_str[i] < '0' || since_str[i] > '9') break;
        }
        if (!since_str[i]) since = strtol(since_str, NULL, 10);
    }
    read_ha_state_file_snapshot(&version, &stale, &states, &states_len, &automation, &automation_len);
    if (since >= 0 && since == version && !stale) {
        changed = 0;
        code = 304;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"code\":%d,\"version\":%ld,\"changed\":%s,\"stale\":%s,\"states\":",
            code, version, changed ? "true" : "false", stale ? "true" : "false");
        if (states && states_len) fwrite(states, 1, states_len, f);
        else fputs("[]", f);
        fputs(",\"automation\":", f);
        if (automation && automation_len) fwrite(automation, 1, automation_len, f);
        else fputs("{}", f);
        fputs("}\n", f);
        fclose(f);
    }
    free(states);
    free(automation);
}

