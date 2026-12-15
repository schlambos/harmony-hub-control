#include "config_paths.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_pairing.h"
#include "semjson.h"
#include "sysconfig.h"
#include "sysread.h"

int is_resource_backup_name(const char *name) {
    size_t i;
    if (!name || strlen(name) != 15 || name[8] != '_') return 0;
    for (i = 0; i < 15; i++) {
        if (i == 8) continue;
        if (!isdigit((unsigned char)name[i])) return 0;
    }
    return 1;
}

void prune_resource_backups(int keep) {
    struct resource_backup_entry { char name[32]; } entries[64], tmp;
    DIR *d = opendir(RESOURCE_BACKUP_DIR);
    struct dirent *de;
    int count = 0, i, j;
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (!is_resource_backup_name(de->d_name)) continue;
        if (count >= (int)(sizeof(entries) / sizeof(entries[0]))) break;
        snprintf(entries[count].name, sizeof(entries[count].name),
            "%s", de->d_name);
        count++;
    }
    closedir(d);
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (strcmp(entries[j].name, entries[i].name) > 0) {
                tmp = entries[i];
                entries[i] = entries[j];
                entries[j] = tmp;
            }
        }
    }
    if (keep < 0) keep = 0;
    for (i = keep; i < count; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s",
            RESOURCE_BACKUP_DIR, entries[i].name);
        remove_tree_simple(path);
    }
}

/* settings_YYYYMMDD_HHMMSS backup directories (B14). They hold plaintext
   Wi-Fi and MQTT secrets, so they are pruned like the resource backups
   and written 0600; is_resource_backup_name() stays resource-only. */
int is_settings_backup_name(const char *name) {
    size_t i;
    if (!name || strncmp(name, "settings_", 9) != 0) return 0;
    name += 9;
    if (strlen(name) != 15 || name[8] != '_') return 0;
    for (i = 0; i < 15; i++) {
        if (i == 8) continue;
        if (!isdigit((unsigned char)name[i])) return 0;
    }
    return 1;
}

void prune_settings_backups(int keep) {
    struct resource_backup_entry { char name[32]; } entries[64], tmp;
    DIR *d = opendir(RESOURCE_BACKUP_DIR);
    struct dirent *de;
    int count = 0, i, j;
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (!is_settings_backup_name(de->d_name)) continue;
        if (count >= (int)(sizeof(entries) / sizeof(entries[0]))) break;
        snprintf(entries[count].name, sizeof(entries[count].name),
            "%s", de->d_name);
        count++;
    }
    closedir(d);
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (strcmp(entries[j].name, entries[i].name) > 0) {
                tmp = entries[i];
                entries[i] = entries[j];
                entries[j] = tmp;
            }
        }
    }
    if (keep < 0) keep = 0;
    for (i = keep; i < count; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s",
            RESOURCE_BACKUP_DIR, entries[i].name);
        remove_tree_simple(path);
    }
}

/* Appends: codexactivity reads every name in the flag (and "all" wins), so a
 * later request never drops an earlier one. */
void request_resource_reload_names(const char *names) {
    char pending[256];
    FILE *f;
    if (!names || !names[0]) names = "all\n";
    /* Updated DeviceList must reach the activity writer, even while the
       legacy MQTT reload reader is running. */
    snprintf(pending, sizeof(pending), "%s%s", names,
        strstr(names, "DeviceList\n") ? "RefreshDeviceMaps\n" : "");
    f = fopen(RESOURCE_RELOAD_FLAG, "a");
    if (f) {
        fputs(pending, f);
        fclose(f);
    }
    sync();
    trigger_mqtt_discover();
}

void request_resource_reload(void) {
    request_resource_reload_names("DeviceList\nFunctionList\nProtocolList\n");
}

/* The backup folders keep the names the shell made them with:
   RESOURCE_BACKUP_DIR/YYYYMMDD_HHMMSS and .../settings_YYYYMMDD_HHMMSS.  The
   work itself is now mkdir + copy, with no shell, no date and no cp. */
static void backup_copy_into(const char *dir, const char *const *sources, size_t count, int secret) {
    size_t i;
    for (i = 0; i < count; i++) {
        char dst[768];
        const char *base = strrchr(sources[i], '/');
        snprintf(dst, sizeof(dst), "%s/%s", dir, base ? base + 1 : sources[i]);
        if (sys_copy_file(sources[i], dst) != 0) continue; /* cp ... 2>/dev/null */
        if (secret) chmod(dst, 0600);
    }
}

void backup_resources_to(char *dir_out, size_t dir_out_len) {
    static const char *const sources[] = {
        DEVICE_LIST, FUNCTION_LIST, PROTOCOL_LIST,
        ACTIVITY_LIST, MAP_LIST, AUTOMATION_CONFIG
    };
    char dir[512], stamp[32];
    if (dir_out && dir_out_len) dir_out[0] = 0;
    mkdir(RESOURCE_BACKUP_DIR, 0755);
    prune_resource_backups(4);
    if (sys_backup_stamp(stamp, sizeof(stamp)) == 0) {
        snprintf(dir, sizeof(dir), "%s/%s", RESOURCE_BACKUP_DIR, stamp);
        if (mkdir(dir, 0755) == 0 || errno == EEXIST) {
            backup_copy_into(dir, sources, sizeof(sources) / sizeof(sources[0]), 0);
            if (dir_out && dir_out_len) snprintf(dir_out, dir_out_len, "%s", dir);
        }
    }
    prune_resource_backups(5);
}

void backup_resources(void) {
    backup_resources_to(NULL, 0);
}

void backup_settings(void) {
    static const char *const sources[] = {
        MQTT_CONFIG, WPA_CONFIG, CLOUD_BLOCKER_CONFIG, BT_DEVICE_STORE,
        ACTIVITY_RESTRICTIONS, TIMEZONE_CONFIG, NTP_SERVERS_CONFIG,
        BACKUP_TWO_SCREEN_CONF, BACKUP_MULTI_REMOTE_CONF,
        ACCOUNT_PREFERENCES_FILE, ACCOUNT_STATEDIGEST_FILE,
        ACCOUNT_POLICYMGR_FILE, RESOURCES_DIR "/Context.json"
    };
    char dir[512], stamp[32];
    /* Settings backups hold plaintext secrets (and the Logitech account
       files, which hold tokens): prune them like the other resource backups
       (newest few) and keep the copies owner-only (B14). */
    mkdir(RESOURCE_BACKUP_DIR, 0755);
    prune_settings_backups(4);
    if (sys_backup_stamp(stamp, sizeof(stamp)) == 0) {
        snprintf(dir, sizeof(dir), "%s/settings_%s", RESOURCE_BACKUP_DIR, stamp);
        if (mkdir(dir, 0700) == 0 || errno == EEXIST) {
            chmod(dir, 0700);
            backup_copy_into(dir, sources, sizeof(sources) / sizeof(sources[0]), 1);
        }
    }
    prune_settings_backups(5);
}

void activity_revision(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    char *out,
    size_t outlen
) {
    snprintf(out, outlen, "%08x-%08x-%08x",
        resource_hash(activities, activities_len),
        resource_hash(maps, maps_len),
        resource_hash(functions, functions_len));
}

/* Each connection is served by its own child, and every writer request
   shares one request file and one response file: two at once delete each
   other's files, and one waits out its whole 120 s. So requests take turns.
   The wait outlasts one whole request; the lock goes when the fd closes or
   the child exits. */
static int offline_writer_lock_timed(int wait_ms) {
    int fd = open(ACTIVITY_LOCK_FILE, O_RDWR | O_CREAT, 0600), turn, turns;
    if (fd < 0) return -1;
    turns = wait_ms / 100;
    if (turns < 1) turns = 1;
    for (turn = 0; turn < turns; turn++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        usleep(100 * 1000);
    }
    close(fd);
    return -1;
}

int offline_writer_lock(void) {
    return offline_writer_lock_timed(OFFLINE_WRITER_LOCK_WAIT_MS);
}

/* Is the writer plugin up? Its own heartbeat says so: the worker's first
   pass writes CONFIG_READY_FILE and every later pass rewrites it (about
   every 2 s), stamped with /proc/uptime.
   Why the answer can't be stale:
   - the file lives in /var/volatile, which is RAM: a reboot empties it, so a
     file that exists was written by this boot's worker;
   - the stamp is seconds since boot, not the wall clock, so a clock set by
     NTP or by hand moves neither side of the comparison;
   - a worker that stops removes the file (configReady.clear);
   - a worker that is killed, or stuck, leaves the file behind and its stamp
     stops: after OFFLINE_WRITER_STALE_S it reads as stopped. Until then the
     request is handed over as before and the answer wait catches it.
   No heartbeat inside the boot allowance is a hub that is still starting:
   say when to try again. After it, the plugin never came up. */
int offline_writer_unavailable(char *msg, size_t msg_len, int *retry_after_s) {
    char text[256];
    long now, stamp;
    int wait;
    if (retry_after_s) *retry_after_s = 0;
    if (read_text(CONFIG_READY_UPTIME_FILE, text, sizeof(text)) <= 0) return 0;
    now = atol(text);
    if (now < 0) return 0;
    if (read_text(CONFIG_READY_FILE, text, sizeof(text)) > 0) {
        stamp = json_top_int(text, "uptime", -1);
        if (stamp >= 0 && stamp <= now && now - stamp <= OFFLINE_WRITER_STALE_S) return 0;
    } else if (now < OFFLINE_WRITER_BOOT_ALLOWANCE_S) {
        wait = (int)(OFFLINE_WRITER_EXPECTED_UP_S - now);
        if (wait < OFFLINE_WRITER_MIN_RETRY_S) wait = OFFLINE_WRITER_MIN_RETRY_S;
        wait = ((wait + 4) / 5) * 5;
        if (msg && msg_len) snprintf(msg, msg_len, OFFLINE_WRITER_STARTING_FMT, wait);
        if (retry_after_s) *retry_after_s = wait;
        return OFFLINE_WRITER_STARTING;
    }
    if (msg && msg_len) snprintf(msg, msg_len, "%s", OFFLINE_WRITER_STOPPED_MSG);
    if (retry_after_s) *retry_after_s = OFFLINE_WRITER_STOPPED_RETRY_S;
    return OFFLINE_WRITER_STOPPED;
}

void send_writer_unavailable(int fd, int why, const char *msg, int retry_after_s) {
    FILE *f;
    http_set_retry_after(retry_after_s);
    f = send_json_start(fd, "503 Service Unavailable");
    if (!f) return;
    fprintf(f, "{\"ok\":false,\"saved\":false,\"localOnly\":true,\"starting\":%s,\"retryAfter\":%d,\"error\":",
        why == OFFLINE_WRITER_STARTING ? "true" : "false", retry_after_s);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* Admission for engine writer work (Stage 3, 32 MB heavy paths). A writer
   request makes the Lua plugin snapshot and decode the hub's resource
   files, on top of its ~8 MB resident set. On a 32 MB hub with only a few
   MB usable, starting that work anyway does not fail the allocation: the
   kernel OOM-killer takes dbus-daemon and then the engine's Lua instead
   (VM-proven at mem=23M), and nothing restarts either. So writer work is
   admitted only when the usable RAM covers the decode with room to
   spare; otherwise it is refused before anything is written, with what
   to do, like the activity-save refusal. The sizes come from the files
   themselves, so a bigger setup needs proportionally more room. When
   memory cannot be read at all, work proceeds (a host test, or a kernel
   without /proc/meminfo, must not lose the writer). */
int offline_writer_memory_ok(size_t request_len, char *msg, size_t msg_len) {
    static const char *const files[] = {
        DEVICE_LIST, FUNCTION_LIST, PROTOCOL_LIST,
        ACTIVITY_LIST, MAP_LIST, AUTOMATION_CONFIG
    };
    long total_kb = 0, usable_kb = 0, need_kb;
    size_t bytes = 0, i;
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        struct stat st;
        if (stat(files[i], &st) == 0 && st.st_size > 0) {
            bytes += (size_t)st.st_size;
        }
    }
    need_kb = 3072 + 2 * (long)(bytes / 1024) + (long)(request_len / 1024);
    if (sys_memory_kb(&total_kb, &usable_kb) != 0) return 1;
    if (usable_kb >= need_kb) return 1;
    if (msg && msg_len) {
        snprintf(msg, msg_len,
            "not enough free memory on this hub right now to save safely; "
            "nothing was changed; try again in a moment, and restart the "
            "hub if it keeps happening");
    }
    return 0;
}

/* Hand one request to the codexactivity plugin through its request file and
   wait up to 120 s for the response that carries the same id. A save with a
   running activity has taken over 45 s on hardware. No answer in time
   returns OFFLINE_WRITER_NO_ANSWER: the plugin may still be applying the
   request, so the caller must not undo it. */

static int offline_writer_held_lock_fd = -1;

int offline_writer_wait_locked(
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len,
    int answer_wait_ms
) {
    char response_id[96], error[512];
    char *response = NULL;
    size_t response_len = 0;
    int attempt, attempts, rc = -1;
    if (reply && reply_len) reply[0] = 0;
    if (msg && msg_len) msg[0] = 0;
    attempts = answer_wait_ms / 100;
    if (attempts < 1) attempts = 1;
    for (attempt = 0; attempt < attempts; attempt++) {
        response = read_file_alloc(ACTIVITY_RESPONSE_FILE, max_response, &response_len);
        if (response) {
            response_id[0] = 0;
            json_string(response, "id", response_id, sizeof(response_id));
            if (strcmp(response_id, request_id) == 0) {
                unlink(ACTIVITY_RESPONSE_FILE);
                if (reply && reply_len) snprintf(reply, reply_len, "%s", response);
                if (json_bool(response, "ok", 0)) {
                    rc = 0;
                } else {
                    error[0] = 0;
                    json_string(response, "error", error, sizeof(error));
                    snprintf(msg, msg_len, "%s",
                        error[0] ? error : "the offline activity writer rejected the transaction");
                }
                goto out;
            }
            free(response);
            response = NULL;
        }
        usleep(100 * 1000);
    }
    snprintf(msg, msg_len,
        "the offline activity writer did not answer; its local plugin may not be running");
    rc = OFFLINE_WRITER_NO_ANSWER;
out:
    unlink(ACTIVITY_REQUEST_FILE);
    free(response);
    return rc;
}

int offline_writer_request_timed(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len,
    int lock_wait_ms,
    int answer_wait_ms
) {
    int rc = -1, lock_fd = -1, retry_after = 0;
    if (reply && reply_len) reply[0] = 0;
    /* Admission for lack of memory comes first (stage 3): it reads the
       hub's files and /proc/meminfo and refuses before anything else. */
    if (!offline_writer_memory_ok(request_len, msg, msg_len)) return -1;
    /* A caller that already holds the lock is inside a transaction whose
       first step asked. */
    if (offline_writer_held_lock_fd < 0 && offline_writer_unavailable(msg, msg_len, &retry_after)) {
        http_set_retry_after(retry_after);
        return -1;
    }
    if (offline_writer_held_lock_fd < 0) {
        lock_fd = offline_writer_lock_timed(lock_wait_ms);
        if (lock_fd < 0) {
            snprintf(msg, msg_len, "another change is still being saved on the hub; try again");
            return -1;
        }
    }
    unlink(ACTIVITY_RESPONSE_FILE);
    unlink(ACTIVITY_REQUEST_FILE);
    if (write_file_atomic(ACTIVITY_REQUEST_FILE, request, request_len) != 0) {
        snprintf(msg, msg_len, "could not submit the local activity transaction");
        unlink(ACTIVITY_REQUEST_FILE);
        goto out;
    }
    chmod(ACTIVITY_REQUEST_FILE, 0600);
    rc = offline_writer_wait_locked(request_id, reply, reply_len, max_response,
        msg, msg_len, answer_wait_ms);
out:
    if (lock_fd >= 0) close(lock_fd);
    return rc;
}

int offline_writer_request_sized(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    size_t max_response,
    char *msg,
    size_t msg_len
) {
    return offline_writer_request_timed(request, request_len, request_id,
        reply, reply_len, max_response, msg, msg_len,
        OFFLINE_WRITER_LOCK_WAIT_MS, OFFLINE_WRITER_ANSWER_WAIT_MS);
}

int offline_writer_request(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
) {
    return offline_writer_request_sized(request, request_len, request_id,
        reply, reply_len, OFFLINE_WRITER_REPLY_MAX, msg, msg_len);
}

int offline_writer_request_locked(
    const char *request,
    size_t request_len,
    const char *request_id,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
) {
    int prev = offline_writer_held_lock_fd;
    int rc;
    offline_writer_held_lock_fd = 1;
    rc = offline_writer_request(request, request_len, request_id,
        reply, reply_len, msg, msg_len);
    offline_writer_held_lock_fd = prev;
    return rc;
}

void offline_activity_stage_cleanup(void) {
    unlink(ACTIVITY_STAGE_ACTIVITIES);
    unlink(ACTIVITY_STAGE_MAPS);
    unlink(ACTIVITY_STAGE_FUNCTIONS);
}

static int eng_write_staged_commit_request(
    const char *request_id,
    const char *base_revision,
    const char *backup_dir,
    int restore_from_backup,
    int activity_changed,
    int map_changed,
    int function_changed,
    const char *act_file,
    const char *map_file,
    const char *fn_file
) {
    char tmp[256];
    FILE *f;
    int fd, ok = 1;
    if (snprintf(tmp, sizeof(tmp), "%s.new", ACTIVITY_REQUEST_FILE) >= (int)sizeof(tmp)) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    fchmod(fd, 0600);
    f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    fputs("{\"id\":", f);
    json_write_string(f, request_id);
    fputs(",\"op\":\"CommitActivityResources\",\"staged\":true", f);
    if (base_revision && base_revision[0]) {
        fputs(",\"baseRevision\":", f);
        json_write_string(f, base_revision);
    }
    if (backup_dir && backup_dir[0]) {
        fputs(",\"backupDir\":", f);
        json_write_string(f, backup_dir);
    }
    if (restore_from_backup) {
        fputs(",\"restoreFromBackup\":true", f);
    }
    fprintf(f, ",\"activityChanged\":%s,\"mapChanged\":%s,\"functionChanged\":%s",
        activity_changed ? "true" : "false",
        map_changed ? "true" : "false",
        function_changed ? "true" : "false");
    if (act_file && act_file[0]) {
        fputs(",\"activityListFile\":", f);
        json_write_string(f, act_file);
    }
    if (map_file && map_file[0]) {
        fputs(",\"mapListFile\":", f);
        json_write_string(f, map_file);
    }
    if (fn_file && fn_file[0]) {
        fputs(",\"functionListFile\":", f);
        json_write_string(f, fn_file);
    }
    fputs("}\n", f);
    if (ferror(f) || fflush(f) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, ACTIVITY_REQUEST_FILE) != 0) {
        unlink(tmp);
        return -1;
    }
    chmod(ACTIVITY_REQUEST_FILE, 0600);
    return 0;
}

int offline_activity_stage_and_submit(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    const char *base_revision,
    const char *backup_dir,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *request_id_out,
    size_t request_id_len,
    char *msg,
    size_t msg_len
) {
    char request_id[96];
    char act_path[512], map_path[512], fn_path[512];
    int restore_from_backup = 0;
    if (request_id_out && request_id_len) request_id_out[0] = 0;
    if (msg && msg_len) msg[0] = 0;
    /* A pure reload (engine reload / activity-sync: no staged files, no
       backup to restore) makes the plugin decode the same resources, so
       it takes the same admission as any other writer work. Saves and
       rollbacks are not gated here: the save path has already done its
       own, more precise memory check, and a rollback must always run. */
    if (!backup_dir && !activity_changed && !map_changed && !function_changed &&
            !offline_writer_memory_ok(0, msg, msg_len)) {
        return -1;
    }
    act_path[0] = 0;
    map_path[0] = 0;
    fn_path[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x-%08x",
        (long)getpid(), (long)time(NULL),
        activities ? resource_hash(activities, activities_len) : 0u,
        (maps ? resource_hash(maps, maps_len) : 0u) ^
            (functions ? resource_hash(functions, functions_len) : 0u));
    unlink(ACTIVITY_RESPONSE_FILE);
    unlink(ACTIVITY_REQUEST_FILE);
    offline_activity_stage_cleanup();

    if (activity_changed) {
        if (activities) {
            if (write_file_atomic_ex(ACTIVITY_STAGE_ACTIVITIES, activities, activities_len, 0, 0600) != 0) {
                snprintf(msg, msg_len, "not enough memory or space to stage ActivityList");
                goto fail;
            }
            snprintf(act_path, sizeof(act_path), "%s", ACTIVITY_STAGE_ACTIVITIES);
        } else if (backup_dir && backup_dir[0]) {
            restore_from_backup = 1;
            snprintf(act_path, sizeof(act_path), "%s/ActivityList.json", backup_dir);
        } else {
            snprintf(msg, msg_len, "ActivityList source unavailable for staging");
            goto fail;
        }
    }
    if (map_changed) {
        if (maps) {
            if (write_file_atomic_ex(ACTIVITY_STAGE_MAPS, maps, maps_len, 0, 0600) != 0) {
                snprintf(msg, msg_len, "not enough memory or space to stage MapList");
                goto fail;
            }
            snprintf(map_path, sizeof(map_path), "%s", ACTIVITY_STAGE_MAPS);
        } else if (backup_dir && backup_dir[0]) {
            restore_from_backup = 1;
            snprintf(map_path, sizeof(map_path), "%s/MapList.json", backup_dir);
        } else {
            snprintf(msg, msg_len, "MapList source unavailable for staging");
            goto fail;
        }
    }
    if (function_changed) {
        if (functions) {
            if (write_file_atomic_ex(ACTIVITY_STAGE_FUNCTIONS, functions, functions_len, 0, 0600) != 0) {
                snprintf(msg, msg_len, "not enough memory or space to stage FunctionList");
                goto fail;
            }
            snprintf(fn_path, sizeof(fn_path), "%s", ACTIVITY_STAGE_FUNCTIONS);
        } else if (backup_dir && backup_dir[0]) {
            restore_from_backup = 1;
            snprintf(fn_path, sizeof(fn_path), "%s/FunctionList.json", backup_dir);
        } else {
            snprintf(msg, msg_len, "FunctionList source unavailable for staging");
            goto fail;
        }
    }
    if (eng_write_staged_commit_request(request_id, base_revision, backup_dir,
            restore_from_backup, activity_changed, map_changed, function_changed,
            act_path, map_path, fn_path) != 0) {
        snprintf(msg, msg_len, "could not submit the local activity transaction");
        goto fail;
    }
    if (request_id_out && request_id_len) {
        snprintf(request_id_out, request_id_len, "%s", request_id);
    }
    return 0;
fail:
    unlink(ACTIVITY_REQUEST_FILE);
    offline_activity_stage_cleanup();
    return -1;
}

int offline_activity_commit_locked(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    const char *base_revision,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
) {
    char request_id[96], tmp[256];
    FILE *f;
    int fd, ok = 1, rc;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x-%08x",
        (long)getpid(), (long)time(NULL),
        resource_hash(activities, activities_len),
        resource_hash(maps, maps_len) ^ resource_hash(functions, functions_len));
    if (snprintf(tmp, sizeof(tmp), "%s.new", ACTIVITY_REQUEST_FILE) >= (int)sizeof(tmp)) {
        snprintf(msg, msg_len, "offline activity transaction path was too long");
        return -1;
    }
    unlink(ACTIVITY_RESPONSE_FILE);
    unlink(ACTIVITY_REQUEST_FILE);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        snprintf(msg, msg_len, "could not submit the local activity transaction");
        return -1;
    }
    fchmod(fd, 0600);
    f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(tmp);
        snprintf(msg, msg_len, "could not submit the local activity transaction");
        return -1;
    }
    fputs("{\"id\":", f);
    json_write_string(f, request_id);
    fputs(",\"op\":\"CommitActivityResources\"", f);
    if (base_revision && base_revision[0]) {
        fputs(",\"baseRevision\":", f);
        json_write_string(f, base_revision);
    }
    fprintf(f, ",\"activityChanged\":%s,\"mapChanged\":%s,\"functionChanged\":%s",
        activity_changed ? "true" : "false",
        map_changed ? "true" : "false",
        function_changed ? "true" : "false");
    fputs(",\"activityList\":", f);
    if (activities_len && fwrite(activities, 1, activities_len, f) != activities_len) ok = 0;
    fputs(",\"mapList\":", f);
    if (ok && maps_len && fwrite(maps, 1, maps_len, f) != maps_len) ok = 0;
    fputs(",\"functionList\":", f);
    if (ok && functions_len && fwrite(functions, 1, functions_len, f) != functions_len) ok = 0;
    fputs("}\n", f);
    if (ferror(f) || fflush(f) != 0) ok = 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, ACTIVITY_REQUEST_FILE) != 0) {
        unlink(tmp);
        snprintf(msg, msg_len, "could not submit the local activity transaction");
        return -1;
    }
    chmod(ACTIVITY_REQUEST_FILE, 0600);
    rc = offline_writer_wait_locked(request_id, reply, reply_len,
        OFFLINE_WRITER_REPLY_MAX, msg, msg_len, OFFLINE_WRITER_ANSWER_WAIT_MS);
    return rc;
}

int offline_activity_commit(
    const char *activities,
    size_t activities_len,
    const char *maps,
    size_t maps_len,
    const char *functions,
    size_t functions_len,
    int activity_changed,
    int map_changed,
    int function_changed,
    char *reply,
    size_t reply_len,
    char *msg,
    size_t msg_len
) {
    int lock_fd, rc, retry_after = 0;
    if (reply && reply_len) reply[0] = 0;
    if (offline_writer_unavailable(msg, msg_len, &retry_after)) {
        http_set_retry_after(retry_after);
        return -1;
    }
    lock_fd = offline_writer_lock();
    if (lock_fd < 0) {
        snprintf(msg, msg_len, "another change is still being saved on the hub; try again");
        return -1;
    }
    rc = offline_activity_commit_locked(
        activities, activities_len,
        maps, maps_len,
        functions, functions_len,
        NULL,
        activity_changed, map_changed, function_changed,
        reply, reply_len, msg, msg_len);
    close(lock_fd);
    return rc;
}

/* What a tap came to: SEND_OK once the engine answers 200. */
/* The top-level "code" of an engine reply ({"cmd","id","code","msg",...});
 * the engine writes it as a number or as a quoted string.  A "code" nested
 * deeper (inside data or msg) is skipped.  No code, or one that isn't a
 * number, counts as 200. */
int engine_reply_code(const char *reply) {
    const char *p = reply;
    int depth = 0;
    while (*p) {
        if (*p == '"') {
            const char *key = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            if (!*p) break;
            if (depth == 1 && p - key == 4 && strncmp(key, "code", 4) == 0) {
                const char *v = p + 1;
                while (isspace((unsigned char)*v)) v++;
                if (*v == ':') {
                    v++;
                    while (isspace((unsigned char)*v) || *v == '"') v++;
                    return isdigit((unsigned char)*v) ? atoi(v) : 200;
                }
            }
        } else if (*p == '{' || *p == '[') {
            depth++;
        } else if (*p == '}' || *p == ']') {
            depth--;
        }
        p++;
    }
    return 200;
}

/* Extra members for a reply about a send or start that failed
 * (docs/API.md "Send failures"), so a client can tell the person what
 * happened instead of showing the engine's text:
 *   engineCode    the engine's own code, when it answered;
 *   needsPairing  {deviceId, kind, reason} when pairing the device with the
 *                 hub again is the fix.
 * The engine names the device in data.deviceId; device_id is the fallback.
 * It also leaves the device's pairing marker (GET /api/pairing); command is
 * the one that failed, NULL for an activity start.
 * Every reply keeps its status and its ok, so older clients are unaffected. */
#define ENGINE_CODE_IP_FORBIDDEN 403
#define ENGINE_CODE_BT_TIMEOUT 506
void write_send_problem(FILE *f, const char *device_id, const char *command, const char *reply, int bt_failed) {
    const char *kind = NULL, *reason = NULL, *data;
    char msg[160], named[64];
    int code = engine_reply_code_or(reply, -1);
    if (code >= 0) fprintf(f, ",\"engineCode\":%d", code);
    msg[0] = 0;
    if (reply && json_top_string(reply, "msg", msg, sizeof(msg)) != 1) msg[0] = 0;
    if (bt_failed || code == ENGINE_CODE_BT_TIMEOUT) {
        /* Melodious's own connect before the send, or the engine's
         * "Bluetooth connection timeout" (a profile with no saved address). */
        kind = "bluetooth";
        reason = "bt-not-connected";
    } else if (code == ENGINE_CODE_IP_FORBIDDEN && strstr(msg, "Reauthentication")) {
        /* An IP device registered with a PIN (a Sony TV) no longer knows the
         * hub: after a hub swap, or a renewal the device refused. */
        kind = "ip-register";
        reason = "ip-reauth";
    }
    if (!reason) return;
    named[0] = 0;
    data = reply ? json_top_member(reply, "data") : NULL;
    if (data && *data == '{') {
        /* A data.deviceId that isn't a plain label is ignored: the request's
         * device, if any, stands. */
        if (json_top_string(data, "deviceId", named, sizeof(named)) != 1 || !safe_label(named)) named[0] = 0;
    }
    if (named[0]) device_id = named;
    if (!device_id || !safe_label(device_id)) return;
    /* A Bluetooth keyboard target fails the same way; say what it is, so a
     * client offers its own pairing (the Bluetooth page). */
    if (strcmp(kind, "bluetooth") == 0) {
        const char *real = device_pairing_kind(device_id);
        if (real && strcmp(real, "bt-keyboard") == 0) kind = real;
    }
    pairing_marker_set(device_id, reason, command);
    fputs(",\"needsPairing\":{\"deviceId\":", f);
    json_write_string(f, device_id);
    fprintf(f, ",\"kind\":\"%s\",\"reason\":\"%s\"}", kind, reason);
}

/* engine_reply_code, but `missing` when the reply has no top-level code or
 * isn't the engine's at all (codex_hbus's own error text), so a caller can
 * tell "the engine said 200" from "nobody answered". */
int engine_reply_code_or(const char *reply, int missing) {
    const char *v = reply ? json_top_member(reply, "code") : NULL;
    if (!v) return missing;
    if (*v == '"') v++;
    return isdigit((unsigned char)*v) ? atoi(v) : missing;
}

/* What a tap's engine answer means: SEND_OK only for code 200. */
int send_result_of(const char *reply) {
    return engine_reply_code_or(reply, -1) == 200 ? SEND_OK : SEND_REFUSED;
}

void send_writer_reply(int fd, int rc, const char *reply, const char *msg, const char *fallback) {
    const char *status = rc == 0 ? "200 OK" : (reply[0] ? "422 Unprocessable Entity" : "503 Service Unavailable");
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    if (rc == 0 && reply[0] == '{') {
        fputs(reply, f);
        fputc('\n', f);
    } else {
        fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
        json_write_string(f, msg[0] ? msg : fallback);
        fputs(",\"reply\":", f);
        if (reply[0] == '{') fputs(reply, f);
        else fputs("null", f);
        fputs("}\n", f);
    }
    fclose(f);
}

