#include "config_paths.h"
#include "routes_tv_lan.h"
#include "ble.h"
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
        DEVICE_LIST, PROTOCOL_LIST, MAP_LIST, ACTIVITY_LIST, FUNCTION_LIST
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
static void render_device_set_json(int fd, const struct request *req, const char *op, const char *label) {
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

/* render_androidtv_devices_json and render_webos_devices_json are with the
   on-demand TV services below: writing such a device starts its service. */

void render_switch2_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitSwitch2Devices", "Nintendo Switch 2");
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

/* The two network TV daemons start on demand (docs/ARCHITECTURE.md, "What runs
   while the hub is idle"). init.sh starts one at boot only on a hub that has
   such a TV: a paired TV in its tvs.tsv, or a device in DeviceList.json with
   its tag. On any other hub the first request that needs the daemon starts
   its service here, so adding, pairing or looking for a TV works with no
   restart. The one request that must not start it is the status poll: the
   Devices page asks on every hub, and a hub with no TV answers it idle. */
#define ANDROIDTV_DAEMON_PORT 8095
#define WEBOS_DAEMON_PORT 8096

int tv_setup_present(const char *tvs_file, const char *device_tag) {
    struct stat st;
    if (stat(tvs_file, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) return 1;
    return file_has_text(DEVICE_LIST, device_tag);
}

static int tv_daemon_connect(int port) {
    struct sockaddr_in addr;
    struct timeval tv = {4, 0};
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(sock);
        return -1;
    }
    return sock;
}

/* Start a TV service script ("start": regardless of the setup) detached from
   this request child. The script keeps one copy of itself, so asking twice
   is harmless. */
void tv_service_start(const char *script) {
    pid_t pid;
    if (access(script, X_OK) != 0) return;
    pid = fork();
    if (pid == 0) {
        int nullfd, i;
        setsid();
        nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, 0);
            dup2(nullfd, 1);
            dup2(nullfd, 2);
        }
        /* Not the web app's connection or anything else this request child
           has open: the service outlives the request by days. */
        for (i = 3; i < 256; i++) close(i);
        /* A second fork: the service is not this request child's to reap. */
        if (fork() != 0) _exit(0);
        execl("/bin/sh", "sh", script, "start", (char *)NULL);
        _exit(127);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
}

/* Start the service unless its daemon already answers: for the paths that
   need it running but do not talk to it themselves. */
static void tv_service_ensure(int port, const char *script) {
    int sock = tv_daemon_connect(port);
    if (sock >= 0) {
        close(sock);
        return;
    }
    tv_service_start(script);
}

/* A connection to the daemon, starting its service first when it is not
   running. The daemon listens as soon as it starts; 5 s covers a busy hub. */
static int tv_daemon_open(int port, const char *script) {
    int sock = tv_daemon_connect(port), attempt;
    if (sock >= 0) return sock;
    tv_service_start(script);
    for (attempt = 0; attempt < 50 && sock < 0; attempt++) {
        usleep(100000);
        sock = tv_daemon_connect(port);
    }
    return sock;
}

/* GET .../status on a hub with no such TV and no daemon: the daemon's own
   empty answer, without starting it. 1 when answered. */
static int tv_status_answered_idle(int fd, const char *method, const char *path, int port,
        const char *tvs_file, const char *device_tag) {
    int sock;
    FILE *f;
    if (strcmp(method, "GET") != 0 || strcmp(path, "/status") != 0) return 0;
    sock = tv_daemon_connect(port);
    if (sock >= 0) {
        close(sock);
        return 0;
    }
    if (tv_setup_present(tvs_file, device_tag)) return 0;
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true,\"service\":\"idle\",\"identity\":\"none\",\"tvs\":[]}\n", f);
        fclose(f);
    }
    return 1;
}

/* The services this setup uses, started if they are not running: after a
   backup is restored, which can bring a TV with it. Each script checks the
   setup itself and exits at once when it has no such TV. */
void start_setup_tv_services(void) {
    if (tv_setup_present(ANDROIDTV_TVS_FILE, ANDROIDTV_DEVICE_TAG)) tv_service_ensure(ANDROIDTV_DAEMON_PORT, ANDROIDTV_SERVICE);
    if (tv_setup_present(WEBOS_TVS_FILE, WEBOS_DEVICE_TAG)) tv_service_ensure(WEBOS_DAEMON_PORT, WEBOS_SERVICE);
}

/* Writing a network TV device: the engine sends its commands straight to the
   daemon, so the service is started here if the hub had no such TV at boot. */
void render_androidtv_devices_json(int fd, const struct request *req) {
    tv_service_ensure(ANDROIDTV_DAEMON_PORT, ANDROIDTV_SERVICE);
    render_device_set_json(fd, req, "CommitAndroidTvDevices", "network TV");
}

void render_webos_devices_json(int fd, const struct request *req) {
    tv_service_ensure(WEBOS_DAEMON_PORT, WEBOS_SERVICE);
    render_device_set_json(fd, req, "CommitWebOsDevices", "LG webOS TV");
}

/* codex_androidtv: the network TV daemon, on 127.0.0.1 only. The web app's
   /api/androidtv/... routes are relayed to it as they are; it answers JSON with
   HTTP 200, errors as {"ok":false,"error":...}. */
/* A TV's input profile comes back JSON-escaped: up to twice its 12 KB. */
#define ANDROIDTV_REPLY_MAX 32768
#define ANDROIDTV_PROFILE_MAX 12288
#define ANDROIDTV_PRESETS_PATH "/data/codex/androidtv-input-presets.json"
#define ANDROIDTV_PRESETS_MAX 65536

/* Send method+path (and body) to codex_androidtv and relay its JSON answer. */
static void androidtv_relay(int fd, const char *method, const char *path, const char *req_body, size_t body_len) {
    char head[384], *reply = NULL, *body;
    size_t got = 0;
    int sock = -1, n;
    FILE *f;
    if (tv_status_answered_idle(fd, method, path, ANDROIDTV_DAEMON_PORT,
            ANDROIDTV_TVS_FILE, ANDROIDTV_DEVICE_TAG)) return;
    reply = (char *)malloc(ANDROIDTV_REPLY_MAX + 1);
    if (!reply) goto unavailable;
    sock = tv_daemon_open(ANDROIDTV_DAEMON_PORT, ANDROIDTV_SERVICE);
    if (sock < 0) goto unavailable;
    n = snprintf(head, sizeof(head),
        "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
        "Content-Length: %u\r\n\r\n", method, path, (unsigned)body_len);
    if (n <= 0 || (size_t)n >= sizeof(head)) goto unavailable;
    if (send(sock, head, (size_t)n, MSG_NOSIGNAL) != n) goto unavailable;
    if (body_len && send(sock, req_body, body_len, MSG_NOSIGNAL) != (ssize_t)body_len) goto unavailable;
    for (;;) {
        ssize_t r = recv(sock, reply + got, ANDROIDTV_REPLY_MAX - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        if (got >= ANDROIDTV_REPLY_MAX) break;
    }
    reply[got] = 0;
    body = strstr(reply, "\r\n\r\n");
    if (!body || body[4] != '{') goto unavailable;
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs(body + 4, f);
        fputc('\n', f);
        fclose(f);
    }
    close(sock);
    free(reply);
    return;
unavailable:
    if (sock >= 0) close(sock);
    free(reply);
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's network TV service (codex_androidtv) isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

void render_androidtv_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    if (body_len > 4096) body_len = 4096;
    androidtv_relay(fd, method, path, req->body, body_len);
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

/* GET /api/androidtv/inputs?device=<id>: the TV's input profile. */
void render_androidtv_inputs_get(int fd, const struct request *req) {
    char id[32] = "", path[64];
    const char *q = strstr(req->path, "device=");
    if (q) sscanf(q + 7, "%31[^&]", id);
    if (!androidtv_id_ok(id)) {
        send_androidtv_error(fd, "400 Bad Request", "device must be a network TV id such as androidtv1a2b3c4d");
        return;
    }
    snprintf(path, sizeof(path), "/inputs?device=%s", id);
    androidtv_relay(fd, "GET", path, NULL, 0);
}

/* POST /api/androidtv/inputs {"device":"<id>","profile":"<text>"}: save the
   TV's input profile (codex_androidtv checks it; "" goes back to built-in). */
void render_androidtv_inputs_set(int fd, const struct request *req) {
    char id[32] = "", path[64], *profile;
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
    snprintf(path, sizeof(path), "/inputs?device=%s", id);
    androidtv_relay(fd, "POST", path, profile, strlen(profile));
    free(profile);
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

/* codex_webos: native LG webOS TV daemon, on 127.0.0.1:8096 only. The web app's
   /api/webos/... routes are relayed to it; pairing client-keys never leave the daemon. */
#define WEBOS_REPLY_MAX 32768

static void webos_relay(int fd, const char *method, const char *path, const char *req_body, size_t body_len) {
    char head[384], *reply = NULL, *body;
    size_t got = 0;
    int sock = -1, n;
    FILE *f;
    if (tv_status_answered_idle(fd, method, path, WEBOS_DAEMON_PORT,
            WEBOS_TVS_FILE, WEBOS_DEVICE_TAG)) return;
    reply = (char *)malloc(WEBOS_REPLY_MAX + 1);
    if (!reply) goto unavailable;
    sock = tv_daemon_open(WEBOS_DAEMON_PORT, WEBOS_SERVICE);
    if (sock < 0) goto unavailable;
    n = snprintf(head, sizeof(head),
        "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
        "Content-Length: %u\r\n\r\n", method, path, (unsigned)body_len);
    if (n <= 0 || (size_t)n >= sizeof(head)) goto unavailable;
    if (send(sock, head, (size_t)n, MSG_NOSIGNAL) != n) goto unavailable;
    if (body_len && send(sock, req_body, body_len, MSG_NOSIGNAL) != (ssize_t)body_len) goto unavailable;
    for (;;) {
        ssize_t r = recv(sock, reply + got, WEBOS_REPLY_MAX - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        if (got >= WEBOS_REPLY_MAX) break;
    }
    reply[got] = 0;
    body = strstr(reply, "\r\n\r\n");
    if (!body || body[4] != '{') goto unavailable;
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs(body + 4, f);
        fputc('\n', f);
        fclose(f);
    }
    close(sock);
    free(reply);
    return;
unavailable:
    if (sock >= 0) close(sock);
    free(reply);
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's LG webOS TV service (codex_webos) isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

void render_webos_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    if (body_len > 4096) body_len = 4096;
    webos_relay(fd, method, path, req->body, body_len);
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

void read_ha_state_snapshot(
    long *out_version,
    int *out_stale,
    char **out_states,
    size_t *out_states_len
) {
    char *raw = NULL;
    size_t raw_len = 0, arr_len = 0;
    const char *arr = NULL;
    int count = 0;
    char msg[128];
    long version = 0, received = 0, now = (long)time(NULL);
    *out_version = 0;
    *out_stale = 1;
    *out_states = NULL;
    *out_states_len = 0;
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
        }
    }
    free(raw);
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
    const char *arr = NULL;
    size_t arr_len = 0, old_len = 0, stored_cap = 0;
    int count = 0, lock_fd = -1, turn;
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
    if (parse_ha_states_array(req->body, &arr, &arr_len, &count, msg, sizeof(msg)) != 0) {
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
    stored_cap = arr_len + 1024;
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
        memcpy(stored + pos, arr, arr_len);
        pos += arr_len;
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
        fprintf(f, "{\"ok\":true,\"version\":%ld,\"stored\":%d}\n", version, count);
        fclose(f);
    }
}

void render_ha_state_get_json(int fd, const struct request *req) {
    char since_str[32];
    long since = -1, version = 0;
    int stale = 1, changed = 1, code = 200, i;
    char *states = NULL;
    size_t states_len = 0;
    FILE *f;
    query_value(req->path, "since", since_str, sizeof(since_str));
    if (since_str[0]) {
        for (i = 0; since_str[i]; i++) {
            if (since_str[i] < '0' || since_str[i] > '9') break;
        }
        if (!since_str[i]) since = strtol(since_str, NULL, 10);
    }
    read_ha_state_snapshot(&version, &stale, &states, &states_len);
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
        fputs("}\n", f);
        fclose(f);
    }
    free(states);
}

