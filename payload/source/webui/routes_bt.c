#include "config_paths.h"
#include "routes_bt.h"
#include "engine.h"
#include "html_legacy.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_ir.h"
#include "ble.h"

static int run_bt_saved_script(const char *type, const char *bdaddr, const char *script, int gap_ms, int press_ms, char *out, size_t outlen);
static int bt_harmony_commit(const struct bt_inventory *inv, int dry_run, char *reply, size_t reply_len, char *msg, size_t msg_len);
static int bt_harmony_cleanup_retained(struct bt_inventory *inv, const char *reply);
static int bt_harmony_name_publishable(const char *raw);

static int safe_bt_store_id(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 36) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != '_' && *p != '-') return 0;
        p++;
    }
    return 1;
}

static int safe_bt_script_text(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n >= MAX_BT_SCRIPT_LEN) return 0;
    while (*p) {
        if (*p < 32 && *p != '\n' && *p != '\r' && *p != '\t') return 0;
        if (*p == 127) return 0;
        p++;
    }
    return 1;
}

static void make_bt_device_id(char *out, size_t outlen) {
    snprintf(out, outlen, "bt_%ld_%d", (long)time(NULL), (int)(getpid() % 10000));
}

static int bt_harmony_device_type_allowed(const char *type) {
    return !type[0] ||
        strcmp(type, "Home Appliance") == 0 ||
        strcmp(type, "Projector") == 0 ||
        strcmp(type, "Television") == 0 ||
        strcmp(type, "Media Player") == 0 ||
        strcmp(type, "Game Console") == 0;
}

static int bt_harmony_can_publish_type(const char *type) {
    return type && (strcmp(type, "btkeyboard") == 0 || strcmp(type, "btkeyboard-xgimi") == 0);
}

static const char *bt_hal_profile(const char *type) {
    if (type && strcmp(type, "btkeyboard-xgimi") == 0) return "btkeyboard";
    return (type && type[0]) ? type : "btkeyboard";
}

int load_bt_inventory(struct bt_inventory *inv) {
    char *raw;
    const char *key, *arr, *arr_end, *dpos;
    memset(inv, 0, sizeof(*inv));
    raw = read_file_alloc(BT_DEVICE_STORE, MAX_RESOURCE_FILE, NULL);
    if (!raw) return 0;
    key = strstr(raw, "\"devices\"");
    arr = key ? strchr(key, '[') : NULL;
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) {
        free(raw);
        return 0;
    }
    dpos = arr + 1;
    while ((dpos = strchr(dpos, '{')) != NULL && dpos < arr_end && inv->device_count < MAX_BT_DEVICES) {
        struct bt_saved_device *dev = &inv->devices[inv->device_count];
        const char *dev_end = find_matching_json(dpos, '{', '}');
        const char *cmd_key, *cmd_arr, *cmd_end, *cpos;
        if (!dev_end || dev_end > arr_end) break;
        json_string_range(dpos, dev_end, "id", dev->id, sizeof(dev->id));
        json_string_range(dpos, dev_end, "name", dev->name, sizeof(dev->name));
        json_string_range(dpos, dev_end, "type", dev->type, sizeof(dev->type));
        json_string_range(dpos, dev_end, "bdaddr", dev->bdaddr, sizeof(dev->bdaddr));
        dev->harmony = json_bool_range(dpos, dev_end, "harmony", 0);
        json_string_range(dpos, dev_end, "harmonyType", dev->harmony_type, sizeof(dev->harmony_type));
        if (!bt_harmony_device_type_allowed(dev->harmony_type)) dev->harmony_type[0] = 0;
        dev->press_ms = (int)json_long_range(dpos, dev_end, "pressMs", 5);
        if (dev->press_ms < 5) dev->press_ms = 5;
        if (dev->press_ms > 500) dev->press_ms = 500;
        if (!dev->id[0] || !dev->name[0]) {
            dpos = dev_end + 1;
            continue;
        }
        if (!dev->type[0]) strcpy(dev->type, "btkeyboard");
        cmd_key = strstr(dpos, "\"commands\"");
        cmd_arr = (cmd_key && cmd_key < dev_end) ? strchr(cmd_key, '[') : NULL;
        cmd_end = cmd_arr ? find_matching_json(cmd_arr, '[', ']') : NULL;
        if (cmd_arr && cmd_end && cmd_end < dev_end) {
            cpos = cmd_arr + 1;
            while ((cpos = strchr(cpos, '{')) != NULL && cpos < cmd_end && dev->command_count < MAX_BT_COMMANDS) {
                struct bt_saved_command *cmd = &dev->commands[dev->command_count];
                const char *obj_end = find_matching_json(cpos, '{', '}');
                if (!obj_end || obj_end > cmd_end) break;
                memset(cmd, 0, sizeof(*cmd));
                json_string_range(cpos, obj_end, "id", cmd->id, sizeof(cmd->id));
                if (cmd->id[0]) {
                    size_t idi;
                    for (idi = 0; cmd->id[idi]; idi++) {
                        if (!isalnum((unsigned char)cmd->id[idi])) {
                            cmd->id[0] = 0;
                            break;
                        }
                    }
                }
                json_string_range(cpos, obj_end, "name", cmd->name, sizeof(cmd->name));
                json_string_range(cpos, obj_end, "legacyName", cmd->legacy_name, sizeof(cmd->legacy_name));
                json_string_range(cpos, obj_end, "script", cmd->script, sizeof(cmd->script));
                cmd->retained = json_bool_range(cpos, obj_end, "retained", 0);
                cmd->delay_ms = (int)json_long_range(cpos, obj_end, "delayMs", 35);
                if (cmd->delay_ms < 15) cmd->delay_ms = 35;
                if (cmd->delay_ms > 5000) cmd->delay_ms = 5000;
                if (cmd->name[0] && cmd->script[0]) dev->command_count++;
                cpos = obj_end + 1;
            }
        }
        inv->device_count++;
        dpos = dev_end + 1;
    }
    free(raw);
    return 0;
}

static int save_bt_inventory(const struct bt_inventory *inv) {
    char tmp[256];
    FILE *f;
    int i, j;
    snprintf(tmp, sizeof(tmp), "%s.new", BT_DEVICE_STORE);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    fputs("{\"version\":1,\"devices\":[", f);
    for (i = 0; i < inv->device_count; i++) {
        const struct bt_saved_device *dev = &inv->devices[i];
        if (i) fputc(',', f);
        fputs("{\"id\":", f); json_write_string(f, dev->id);
        fputs(",\"name\":", f); json_write_string(f, dev->name);
        fputs(",\"type\":", f); json_write_string(f, dev->type);
        fputs(",\"bdaddr\":", f); json_write_string(f, dev->bdaddr);
        if (dev->harmony) fputs(",\"harmony\":true", f);
        if (dev->harmony_type[0]) {
            fputs(",\"harmonyType\":", f); json_write_string(f, dev->harmony_type);
        }
        fputs(",\"pressMs\":", f); fprintf(f, "%d", dev->press_ms);
        fputs(",\"commands\":[", f);
        for (j = 0; j < dev->command_count; j++) {
            const struct bt_saved_command *cmd = &dev->commands[j];
            if (j) fputc(',', f);
            fputc('{', f);
            if (cmd->id[0]) {
                fputs("\"id\":", f); json_write_string(f, cmd->id);
                fputc(',', f);
            }
            fputs("\"name\":", f); json_write_string(f, cmd->name);
            if (cmd->legacy_name[0]) {
                fputs(",\"legacyName\":", f); json_write_string(f, cmd->legacy_name);
            }
            fputs(",\"delayMs\":", f); fprintf(f, "%d", cmd->delay_ms);
            fputs(",\"script\":", f); json_write_string(f, cmd->script);
            if (cmd->retained) fputs(",\"retained\":true", f);
            fputc('}', f);
        }
        fputs("]}", f);
    }
    fputs("]}\n", f);
    if (fclose(f) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, BT_DEVICE_STORE) != 0) {
        unlink(tmp);
        return -1;
    }
    chmod(BT_DEVICE_STORE, 0644);
    sync();
    return 0;
}

static void bt_assign_command_id(const struct bt_saved_device *dev, char *out, size_t outlen) {
    static unsigned long seq = 0;
    unsigned long base = (unsigned long)time(NULL);
    int attempt;
    if (!out || outlen == 0) return;
    for (attempt = 0; attempt < 256; attempt++) {
        char cand[32];
        int i, dup = 0;
        seq++;
        snprintf(cand, sizeof(cand), "c%08lx%04lx",
            base & 0xffffffffUL, ((unsigned long)getpid() ^ (seq + (unsigned long)attempt)) & 0xffffUL);
        for (i = 0; dev && i < dev->command_count; i++) {
            if (strcmp(dev->commands[i].id, cand) == 0) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            copy_text(out, outlen, cand);
            return;
        }
    }
    copy_text(out, outlen, "");
}

/* ---- Bluetooth script queue: first-come, first-served -------------------
 * Detached webhook workers and synchronous send_bt_saved_command calls
 * serialize scripts on BT_WEBHOOK_LOCK_FILE. A plain flock retry loop is
 * NOT fair: waiters polling LOCK_EX|LOCK_NB race for the lock, and
 * whoever polls first after it frees runs next, so two scripts queued
 * behind a long one can execute out of order (65 swaps in 200 runs of
 * three queued scripts through /api/bt-webhook). Ready key sends must
 * keep their ticket order: "Up" then "Enter" must never become "Enter"
 * then "Up".
 *
 * Admission is therefore a ticket queue beside the lock file:
 *   <lock>.queue/       one file per outstanding ticket, t<seq>
 *   <lock>.queue.lock   short flock guarding scans and updates
 * A waiter takes the next ticket at arrival and holds an flock on its
 * own ticket file for its whole wait and run. Tickets start P (pending),
 * become R while their worker reconnects under a separate lock, then S
 * (ready to send). P and S tickets preserve arrival order; R tickets are
 * skipped and rejoin at the back as S, so a reconnect does not hold ready
 * key sends behind it or let the reconnected press overtake them. The
 * webhook route takes the ticket in the request handler before forking the
 * worker, so ticket order is arrival order even if the detached
 * grandchild is scheduled late; the grandchild inherits the ticket fd
 * across both forks (flock locks live on the shared open file
 * description and drop only when every duplicate fd is closed, so the
 * handler and intermediate parent closing their copies is harmless).
 *
 * A waiter that dies drops its ticket flock in the kernel and leaves
 * the file behind; the next waiter reaching that head finds the file
 * lockable, unlinks it and moves on - nobody wedges behind a corpse,
 * and the script lock itself is likewise freed by the kernel if its
 * holder dies. The queue is bounded: arrival is refused with a "busy"
 * answer once BT_SCRIPT_QUEUE_MAX tickets are outstanding, and the
 * wait itself is bounded (BT_SCRIPT_WAIT_MS; ~30 s is far longer than
 * any single script step's own timeouts, #550). */
#define BT_SCRIPT_QUEUE_MAX 32
#define BT_SCRIPT_WAIT_MS 30000
#define BT_RECONNECT_WAIT_MS 35000
#define BT_SCRIPT_POLL_US 5000

struct bt_script_lock {
    int exec_fd;
    int ticket_fd;
    unsigned long seq;
    char state;
};

static int bt_script_queue_dir(char *out, size_t outlen) {
    int n = snprintf(out, outlen, "%s.queue", BT_WEBHOOK_LOCK_FILE);
    return (n < 0 || (size_t)n >= outlen) ? -1 : 0;
}

static int bt_script_queue_lock_path(char *out, size_t outlen) {
    int n = snprintf(out, outlen, "%s.queue.lock", BT_WEBHOOK_LOCK_FILE);
    return (n < 0 || (size_t)n >= outlen) ? -1 : 0;
}

static int bt_script_ticket_path(unsigned long seq, char *out, size_t outlen) {
    char dir[1024];
    int n;
    if (bt_script_queue_dir(dir, sizeof(dir)) != 0) return -1;
    n = snprintf(out, outlen, "%s/t%010lu", dir, seq);
    return (n < 0 || (size_t)n >= outlen) ? -1 : 0;
}

/* Opens and flocks the queue lock file. Held only for instant queue
 * updates, never while waiting or running a script, so a blocking
 * flock here cannot deadlock; a holder that dies drops it in the
 * kernel. Returns the fd, or -1 with err set. */
static int bt_script_queue_lock(char *err, size_t errlen) {
    char path[1024];
    int fd;
    if (bt_script_queue_lock_path(path, sizeof(path)) != 0) {
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: path too long");
        return -1;
    }
    fd = open(path, O_RDWR | O_CREAT, 0600);
    if (fd < 0) {
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(errno));
        return -1;
    }
    while (flock(fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(errno));
            close(fd);
            return -1;
        }
    }
    return fd;
}

static void bt_script_queue_unlock(int fd) {
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

static int bt_script_queue_ensure_dir(char *err, size_t errlen) {
    char dir[1024];
    if (bt_script_queue_dir(dir, sizeof(dir)) != 0) {
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: path too long");
        return -1;
    }
    if (mkdir(dir, 0700) == 0) return 0;
    if (errno == EEXIST) {
        struct stat st;
        if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;
        errno = ENOTDIR;
    }
    if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(errno));
    return -1;
}

static char bt_script_ticket_state(unsigned long seq) {
    char path[1024], state = 'P';
    int fd;
    ssize_t got;
    if (bt_script_ticket_path(seq, path, sizeof(path)) != 0) return 'P';
    fd = open(path, O_RDWR);
    if (fd < 0) return 'P';
    got = pread(fd, &state, 1, 0);
    close(fd);
    if (got != 1 || (state != 'P' && state != 'R' && state != 'S')) return 'P';
    return state;
}

struct bt_script_queue_scan {
    unsigned long min_seq;
    unsigned long max_seq;
    int count;
    int found;
    int earlier_blocking;
    char state;
};

static int bt_script_queue_scan(unsigned long want_seq, struct bt_script_queue_scan *scan) {
    char dir[1024];
    DIR *d;
    struct dirent *ent;
    memset(scan, 0, sizeof(*scan));
    if (bt_script_queue_dir(dir, sizeof(dir)) != 0) return -1;
    d = opendir(dir);
    if (!d) return -1;
    while ((ent = readdir(d)) != NULL) {
        char *end = NULL;
        unsigned long seq;
        char state;
        if (ent->d_name[0] != 't') continue;
        seq = strtoul(ent->d_name + 1, &end, 10);
        if (!end || *end != 0) continue;
        state = bt_script_ticket_state(seq);
        if (scan->count == 0 || seq < scan->min_seq) scan->min_seq = seq;
        if (seq > scan->max_seq) scan->max_seq = seq;
        if (seq == want_seq) {
            scan->found = 1;
            scan->state = state;
        }
        if (want_seq && seq < want_seq && state != 'R') scan->earlier_blocking = 1;
        scan->count++;
    }
    closedir(d);
    return 0;
}

static int bt_script_mark_state(struct bt_script_lock *lk, char state, char *err, size_t errlen) {
    int meta_fd, e;
    ssize_t written;
    meta_fd = bt_script_queue_lock(err, errlen);
    if (meta_fd < 0) return -1;
    if (state == 'S' && lk->state == 'R') {
        struct bt_script_queue_scan scan;
        char old_path[1024], new_path[1024];
        unsigned long new_seq;
        /* Rejoin at the back so the old ticket cannot overtake presses
         * that became ready during the reconnect. */
        e = 0;
        if (bt_script_queue_scan(0, &scan) != 0) {
            e = errno ? errno : EIO;
        } else {
            new_seq = scan.max_seq + 1;
            if (bt_script_ticket_path(lk->seq, old_path, sizeof(old_path)) != 0 ||
                    bt_script_ticket_path(new_seq, new_path, sizeof(new_path)) != 0) {
                e = ENAMETOOLONG;
            } else if (rename(old_path, new_path) != 0) {
                e = errno;
            } else {
                lk->seq = new_seq;
            }
        }
        if (e) {
            bt_script_queue_unlock(meta_fd);
            if (err && errlen) snprintf(err, errlen, "could not update Bluetooth script lock queue: %s", strerror(e));
            return -1;
        }
    }
    written = pwrite(lk->ticket_fd, &state, 1, 0);
    e = written < 0 ? errno : EIO;
    bt_script_queue_unlock(meta_fd);
    if (written != 1) {
        if (err && errlen) snprintf(err, errlen, "could not update Bluetooth script lock queue: %s", strerror(e));
        return -1;
    }
    lk->state = state;
    return 0;
}

/* Caller holds the queue lock. Unlinks any ticket whose owner is gone
 * (its ticket flock is free again), even behind a live reconnecting
 * head. */
static void bt_script_queue_prune_dead(void) {
    char dir[1024];
    int guard;
    if (bt_script_queue_dir(dir, sizeof(dir)) != 0) return;
    for (guard = 0; guard < 256; guard++) {
        DIR *d = opendir(dir);
        struct dirent *ent;
        unsigned long dead[64];
        int ndead = 0, more = 0, i;
        if (!d) return;
        while ((ent = readdir(d)) != NULL) {
            char *end = NULL, path[1024];
            unsigned long seq;
            int fd;
            if (ent->d_name[0] != 't') continue;
            seq = strtoul(ent->d_name + 1, &end, 10);
            if (!end || *end != 0) continue;
            if (bt_script_ticket_path(seq, path, sizeof(path)) != 0) continue;
            fd = open(path, O_RDWR);
            if (fd < 0) continue;
            if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
                if (ndead < (int)(sizeof(dead) / sizeof(dead[0]))) dead[ndead++] = seq;
                else more = 1;
                flock(fd, LOCK_UN);
            }
            close(fd);
            if (more) break;
        }
        closedir(d);
        if (ndead == 0) return;
        for (i = 0; i < ndead; i++) {
            char path[1024];
            if (bt_script_ticket_path(dead[i], path, sizeof(path)) == 0) unlink(path);
        }
        if (!more) return;
    }
}

/* Gives up the ticket (unlinking its file) and closes both fds. The
 * ticket file goes first, while the script lock is still held, so the
 * next waiter becomes head but cannot take the script lock until the
 * exec fd closes microseconds later. Safe on a partially built lock
 * and safe to call twice. */
static void bt_script_lock_release(struct bt_script_lock *lk) {
    if (!lk) return;
    if (lk->ticket_fd >= 0) {
        char err[256];
        char path[1024];
        int meta_fd;
        err[0] = 0;
        meta_fd = bt_script_queue_lock(err, sizeof(err));
        if (bt_script_ticket_path(lk->seq, path, sizeof(path)) == 0) unlink(path);
        if (meta_fd >= 0) bt_script_queue_unlock(meta_fd);
        close(lk->ticket_fd);
        lk->ticket_fd = -1;
    }
    lk->seq = 0;
    if (lk->exec_fd >= 0) {
        close(lk->exec_fd);
        lk->exec_fd = -1;
    }
}

/* Takes the next ticket in arrival order. On success lk holds the
 * ticket fd (flocked) and seq; exec_fd stays -1 until the turn comes. */
static int bt_script_take_ticket(struct bt_script_lock *lk, char *err, size_t errlen) {
    struct bt_script_queue_scan scan;
    char path[1024];
    int meta_fd, fd;
    lk->exec_fd = -1;
    lk->ticket_fd = -1;
    lk->seq = 0;
    lk->state = 'P';
    if (bt_script_queue_ensure_dir(err, errlen) != 0) return -1;
    meta_fd = bt_script_queue_lock(err, errlen);
    if (meta_fd < 0) return -1;
    bt_script_queue_prune_dead();
    if (bt_script_queue_scan(0, &scan) != 0) {
        int e = errno ? errno : EIO;
        bt_script_queue_unlock(meta_fd);
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(e));
        return -1;
    }
    if (scan.count >= BT_SCRIPT_QUEUE_MAX) {
        bt_script_queue_unlock(meta_fd);
        if (err && errlen) snprintf(err, errlen, "Bluetooth script lock busy; Bluetooth script queue is full");
        return -1;
    }
    lk->seq = scan.count ? scan.max_seq + 1 : 1;
    if (bt_script_ticket_path(lk->seq, path, sizeof(path)) != 0) {
        lk->seq = 0;
        bt_script_queue_unlock(meta_fd);
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: path too long");
        return -1;
    }
    fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        int e = errno;
        lk->seq = 0;
        bt_script_queue_unlock(meta_fd);
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(e));
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        close(fd);
        unlink(path);
        lk->seq = 0;
        bt_script_queue_unlock(meta_fd);
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(e));
        return -1;
    }
    {
        char note[32];
        int n = snprintf(note, sizeof(note), "P%ld\n", (long)getpid());
        if (n > 0) {
            ssize_t wr = write(fd, note, (size_t)n);
            (void)wr;
        }
    }
    lk->ticket_fd = fd;
    bt_script_queue_unlock(meta_fd);
    return 0;
}

/* Waits (bounded) until no earlier pending or ready ticket blocks this
 * one, then takes the script lock. Reconnecting tickets are skipped. On
 * any failure the ticket is given up before returning -1, so callers need
 * no cleanup. */
static int bt_script_wait_turn(struct bt_script_lock *lk, char *err, size_t errlen) {
    long long deadline;
    /* The webhook worker inherits the handler's ticket fd across
     * forks; re-asserting the flock is a no-op on the shared file
     * description and re-takes it if a platform dropped it. */
    if (lk->ticket_fd >= 0) {
        int ignored = flock(lk->ticket_fd, LOCK_EX | LOCK_NB);
        (void)ignored;
    }
    if (lk->state == 'P' && bt_script_mark_state(lk, 'S', err, errlen) < 0) {
        bt_script_lock_release(lk);
        return -1;
    }
    lk->exec_fd = open(BT_WEBHOOK_LOCK_FILE, O_RDWR | O_CREAT, 0600);
    if (lk->exec_fd < 0) {
        if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock: %s", strerror(errno));
        bt_script_lock_release(lk);
        return -1;
    }
    deadline = now_unix_ms() + (long long)BT_SCRIPT_WAIT_MS;
    for (;;) {
        struct bt_script_queue_scan scan;
        int meta_fd = bt_script_queue_lock(err, errlen);
        int have_scan, at_head;
        if (meta_fd < 0) {
            bt_script_lock_release(lk);
            return -1;
        }
        bt_script_queue_prune_dead();
        have_scan = bt_script_queue_scan(lk->seq, &scan) == 0;
        {
            int scan_errno = errno;
            at_head = have_scan && scan.found && scan.state == 'S' && !scan.earlier_blocking;
            bt_script_queue_unlock(meta_fd);
            if (!have_scan) errno = scan_errno;
        }
        if (!have_scan) {
            int e = errno ? errno : EIO;
            if (err && errlen) snprintf(err, errlen, "could not open Bluetooth script lock queue: %s", strerror(e));
            bt_script_lock_release(lk);
            return -1;
        }
        if (!scan.found) {
            /* Our ticket file is gone, which cannot happen while we
             * hold its flock. Fail loudly rather than run out of
             * order. */
            if (err && errlen) snprintf(err, errlen, "Bluetooth script lock queue lost this script's ticket; refusing to run out of order");
            bt_script_lock_release(lk);
            return -1;
        }
        if (at_head) {
            if (flock(lk->exec_fd, LOCK_EX | LOCK_NB) == 0) return 0;
            if (errno != EWOULDBLOCK && errno != EINTR) {
                if (err && errlen) snprintf(err, errlen, "could not lock Bluetooth script lock: %s", strerror(errno));
                bt_script_lock_release(lk);
                return -1;
            }
        }
        if (now_unix_ms() >= deadline) {
            if (err && errlen) snprintf(err, errlen, "Bluetooth script lock busy after ~30 s; another command is still running");
            bt_script_lock_release(lk);
            return -1;
        }
        usleep(BT_SCRIPT_POLL_US);
    }
}

static int bt_script_lock_acquire(struct bt_script_lock *lk, char *err, size_t errlen) {
    if (bt_script_take_ticket(lk, err, errlen) != 0) return -1;
    return bt_script_wait_turn(lk, err, errlen);
}

static int find_bt_device_index(const struct bt_inventory *inv, const char *device_id) {
    int i;
    for (i = 0; i < inv->device_count; i++) {
        if (strcmp(inv->devices[i].id, device_id) == 0) return i;
    }
    return -1;
}

static int find_bt_command_index(const struct bt_saved_device *dev, const char *name) {
    int i;
    for (i = 0; i < dev->command_count; i++) {
        if (!dev->commands[i].retained && strcmp(dev->commands[i].name, name) == 0) return i;
    }
    return -1;
}

static void bt_harmony_sync_after_save(struct bt_inventory *inv, char *msg, size_t msglen) {
    char *reply = (char *)malloc(BT_HARMONY_REPLY);
    char note[512], err[256];
    int rc = reply ? bt_harmony_commit(inv, 0, reply, BT_HARMONY_REPLY, note, sizeof(note)) : -1;
    size_t used = strlen(msg);
    if (rc != 0) {
        err[0] = 0;
        if (reply && reply[0] == '{') json_string(reply, "error", err, sizeof(err));
        if (err[0]) {
            snprintf(msg + used, msglen - used,
                " The Harmony device was not updated (%s).", err);
        } else {
            snprintf(msg + used, msglen - used,
                " The Harmony device was not updated; save it again or remove it from Harmony.");
        }
    } else if (reply && strstr(reply, "\"retainedCommands\"") != NULL) {
        snprintf(msg + used, msglen - used,
            " Kept the previous command on the Harmony device because an activity or button still uses it.");
    }
    if (rc == 0 && reply) {
        int cleaned = bt_harmony_cleanup_retained(inv, reply);
        if (cleaned > 0) {
            backup_settings();
            if (save_bt_inventory(inv) != 0) {
                used = strlen(msg);
                snprintf(msg + used, msglen - used,
                    " The Harmony device was updated, but local retained-script cleanup could not be saved.");
            }
        }
    }
    free(reply);
}

static int upsert_bt_device(const char *device_id, const char *name, const char *type, const char *bdaddr, int press_ms, char *msg, size_t msglen) {
    struct bt_inventory inv;
    int idx;
    if (!safe_label(name) || !bt_type_allowed(type) || !safe_bt_addr(bdaddr)) {
        snprintf(msg, msglen, "Bluetooth device needs a name, supported keyboard type, and address.");
        return -1;
    }
    load_bt_inventory(&inv);
    if (device_id && device_id[0]) {
        if (!safe_bt_store_id(device_id)) {
            snprintf(msg, msglen, "Invalid Bluetooth device id.");
            return -1;
        }
        idx = find_bt_device_index(&inv, device_id);
        if (idx < 0) {
            snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
            return -1;
        }
    } else {
        if (inv.device_count >= MAX_BT_DEVICES) {
            snprintf(msg, msglen, "Bluetooth device limit reached.");
            return -1;
        }
        idx = inv.device_count++;
        memset(&inv.devices[idx], 0, sizeof(inv.devices[idx]));
        make_bt_device_id(inv.devices[idx].id, sizeof(inv.devices[idx].id));
    }
    if (inv.devices[idx].harmony && !bt_harmony_can_publish_type(type)) {
        snprintf(msg, msglen,
            "Bluetooth device %s is a Harmony device; remove it from Harmony before changing its keyboard type.",
            inv.devices[idx].name);
        return -1;
    }
    copy_text(inv.devices[idx].name, sizeof(inv.devices[idx].name), name);
    copy_text(inv.devices[idx].type, sizeof(inv.devices[idx].type), type);
    copy_text(inv.devices[idx].bdaddr, sizeof(inv.devices[idx].bdaddr), bdaddr);
    if (press_ms < 0) {
        if (!inv.devices[idx].press_ms) inv.devices[idx].press_ms = 5;
    } else {
        if (press_ms < 5) press_ms = 5;
        if (press_ms > 500) press_ms = 500;
        inv.devices[idx].press_ms = press_ms;
    }
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to save Bluetooth devices.");
        return -1;
    }
    save_bthid_target(type, bdaddr);
    save_bthid_profile(type);
    snprintf(msg, msglen, "Saved Bluetooth device %s.", name);
    if (inv.devices[idx].harmony) {
        /* Keep the Harmony device's name in step. */
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int delete_bt_device(const char *device_id, char *msg, size_t msglen) {
    struct bt_inventory inv;
    int idx, i;
    if (!safe_bt_store_id(device_id)) {
        snprintf(msg, msglen, "Invalid Bluetooth device id.");
        return -1;
    }
    load_bt_inventory(&inv);
    idx = find_bt_device_index(&inv, device_id);
    if (idx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    if (inv.devices[idx].harmony) {
        snprintf(msg, msglen,
            "Bluetooth device %s is a Harmony device; remove it from Harmony first.",
            inv.devices[idx].name);
        return -1;
    }
    for (i = idx; i + 1 < inv.device_count; i++) inv.devices[i] = inv.devices[i + 1];
    inv.device_count--;
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to delete Bluetooth device.");
        return -1;
    }
    snprintf(msg, msglen, "Deleted Bluetooth device %s.", device_id);
    return 0;
}

static int upsert_bt_command(const char *device_id, const char *old_name, const char *name, const char *script, int delay_ms, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    int didx, cidx;
    if (!safe_bt_store_id(device_id) || !safe_label(name) || !safe_bt_script_text(script)) {
        snprintf(msg, msglen, "Bluetooth command needs a saved device, command name, and script.");
        return -1;
    }
    if (delay_ms < 15) delay_ms = 35;
    if (delay_ms > 5000) delay_ms = 5000;
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    if (old_name && old_name[0]) {
        if (!safe_label(old_name)) {
            snprintf(msg, msglen, "Invalid old Bluetooth command name.");
            return -1;
        }
        cidx = find_bt_command_index(dev, old_name);
        if (cidx < 0) {
            snprintf(msg, msglen, "Bluetooth command %s was not found.", old_name);
            return -1;
        }
        if (strcmp(old_name, name) != 0 && find_bt_command_index(dev, name) >= 0) {
            snprintf(msg, msglen, "Bluetooth command %s already exists.", name);
            return -1;
        }
    } else {
        if (find_bt_command_index(dev, name) >= 0) {
            snprintf(msg, msglen, "Bluetooth command %s already exists.", name);
            return -1;
        }
        if (dev->command_count >= MAX_BT_COMMANDS) {
            snprintf(msg, msglen, "Bluetooth command limit reached for this device.");
            return -1;
        }
        cidx = dev->command_count++;
        memset(&dev->commands[cidx], 0, sizeof(dev->commands[cidx]));
        bt_assign_command_id(dev, dev->commands[cidx].id, sizeof(dev->commands[cidx].id));
    }
    if (!dev->commands[cidx].id[0]) {
        /* Upgrading a legacy script must not orphan its already-published
           saved<old-name> token when its name changes. */
        copy_text(dev->commands[cidx].legacy_name, sizeof(dev->commands[cidx].legacy_name), old_name);
        bt_assign_command_id(dev, dev->commands[cidx].id, sizeof(dev->commands[cidx].id));
        if (!dev->commands[cidx].id[0]) {
            snprintf(msg, msglen, "Could not assign a stable Bluetooth command ID.");
            return -1;
        }
    }
    copy_text(dev->commands[cidx].name, sizeof(dev->commands[cidx].name), name);
    copy_text(dev->commands[cidx].script, sizeof(dev->commands[cidx].script), script);
    dev->commands[cidx].delay_ms = delay_ms;
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to save Bluetooth command.");
        return -1;
    }
    snprintf(msg, msglen, "Saved Bluetooth command %s.", name);
    if (dev->harmony) {
        if (!bt_harmony_name_publishable(name)) {
            size_t used = strlen(msg);
            snprintf(msg + used, msglen - used,
                " Not added to the Harmony device because the name has no ASCII letters or digits.");
        }
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int delete_bt_command(const char *device_id, const char *name, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    int didx, cidx, i;
    if (!safe_bt_store_id(device_id) || !safe_label(name)) {
        snprintf(msg, msglen, "Invalid Bluetooth command request.");
        return -1;
    }
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    cidx = find_bt_command_index(dev, name);
    if (cidx < 0) {
        snprintf(msg, msglen, "Bluetooth command %s was not found.", name);
        return -1;
    }
    if (dev->harmony) {
        /* Commits omit retained scripts, but keep their tokens executable until
           codexactivity confirms that no Harmony reference retains them. */
        dev->commands[cidx].retained = 1;
    } else {
        for (i = cidx; i + 1 < dev->command_count; i++) dev->commands[i] = dev->commands[i + 1];
        dev->command_count--;
    }
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to delete Bluetooth command.");
        return -1;
    }
    snprintf(msg, msglen, "Deleted Bluetooth command %s.", name);
    if (dev->harmony) {
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int send_bt_saved_command(const char *device_id, const char *name, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    struct bt_saved_command *cmd;
    struct bt_script_lock script_lock;
    int didx, cidx, rc;
    char reply[8192];
    if (!safe_bt_store_id(device_id) || !safe_label(name)) {
        snprintf(msg, msglen, "Invalid Bluetooth command request.");
        return -1;
    }
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    cidx = find_bt_command_index(dev, name);
    if (cidx < 0) {
        snprintf(msg, msglen, "Bluetooth command %s was not found.", name);
        return -1;
    }
    cmd = &dev->commands[cidx];
    reply[0] = 0;
    if (bt_script_lock_acquire(&script_lock, reply, sizeof(reply)) < 0) {
        snprintf(msg, msglen, "Failed to send Bluetooth command %s on %s. %s",
            name, dev->name, reply);
        return -1;
    }
    rc = run_bt_saved_script(dev->type, dev->bdaddr, cmd->script, cmd->delay_ms, dev->press_ms, reply, sizeof(reply));
    bt_script_lock_release(&script_lock);
    snprintf(msg, msglen, "%s Bluetooth command %s on %s. %s",
        rc == 0 ? "Sent" : "Failed to send", name, dev->name, reply[0] ? reply : "");
    return rc;
}

/* The saved device's press duration for a Bluetooth-page send, which has
   only a type and address in hand. 5 ms when no saved device matches. */
static int bt_press_ms_for_addr(const char *bdaddr) {
    struct bt_inventory inv;
    int i;
    if (!bdaddr || !bdaddr[0]) return 5;
    load_bt_inventory(&inv);
    for (i = 0; i < inv.device_count; i++) {
        if (strcasecmp(inv.devices[i].bdaddr, bdaddr) == 0) return inv.devices[i].press_ms;
    }
    return 5;
}

int safe_bt_addr(const char *s) {
    int i;
    if (strlen(s) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return 1;
}

static int safe_bt_token(const char *s, size_t maxlen) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > maxlen) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != '_' && *p != '-') return 0;
        p++;
    }
    return 1;
}

static int safe_bt_pin(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (strlen(s) > 16) return 0;
    while (*p) {
        if (!isdigit(*p)) return 0;
        p++;
    }
    return 1;
}

static int safe_bt_name(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 48) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != ' ' && *p != '_' && *p != '-' && *p != '.') return 0;
        p++;
    }
    return 1;
}

int extract_bt_addr_from_text(const char *text, char *out, size_t outlen) {
    const char *p = text;
    if (!text || !out || outlen < 18) return 0;
    out[0] = 0;
    while (*p) {
        int i;
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcmp(candidate, "00:00:00:00:00:00") != 0) {
                snprintf(out, outlen, "%s", candidate);
                return 1;
            }
        }
        p++;
    }
    return 0;
}

static int detect_connected_bt_addr(char *out, size_t outlen, char *raw, size_t rawlen) {
    char reply[2048];
    if (!out || outlen < 18) return 0;
    out[0] = 0;
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) {
        snprintf(raw, rawlen, "%s", reply);
    }
    return extract_bt_addr_from_text(reply, out, outlen);
}

static int bt_text_has_addr(const char *text, const char *wanted) {
    const char *p = text;
    if (!text || !safe_bt_addr(wanted)) return 0;
    while (*p) {
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            int i;
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcasecmp(candidate, wanted) == 0) return 1;
        }
        p++;
    }
    return 0;
}

int bt_connection_active(const char *wanted, char *raw, size_t rawlen) {
    char reply[2048], detected[32];
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) snprintf(raw, rawlen, "%s", reply);
    if (wanted && safe_bt_addr(wanted) && strcmp(wanted, "00:00:00:00:00:00") != 0) {
        return bt_text_has_addr(reply, wanted);
    }
    return extract_bt_addr_from_text(reply, detected, sizeof(detected));
}

int bt_connection_authenticated(const char *wanted, char *raw, size_t rawlen) {
    char reply[2048];
    const char *line;

    if (!wanted || !safe_bt_addr(wanted) ||
        strcmp(wanted, "00:00:00:00:00:00") == 0) {
        return 0;
    }
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) snprintf(raw, rawlen, "%s", reply);
    line = reply;
    while (*line) {
        const char *end = strchr(line, '\n');
        char sample[512];
        size_t length = end ? (size_t)(end - line) : strlen(line);
        if (length >= sizeof(sample)) length = sizeof(sample) - 1;
        memcpy(sample, line, length);
        sample[length] = 0;
        if (bt_text_has_addr(sample, wanted) &&
            strstr(sample, "AUTH") && strstr(sample, "ENCRYPT")) {
            return 1;
        }
        if (!end) break;
        line = end + 1;
    }
    return 0;
}

/* Five consecutive authenticated samples, 250 ms apart, count as a stable
   link. The bound is wall clock: each sample runs hcitool, which is itself
   bounded, so counting only the 250 ms sleeps let a slow radio stretch an
   8 second wait into minutes (#288). */
int wait_for_bt_connection(const char *bdaddr, int timeout_seconds, char *raw, size_t rawlen) {
    int stable_samples = 0;
    char sample[2048];
    long long deadline;
    if (timeout_seconds < 1) timeout_seconds = 1;
    if (timeout_seconds > 30) timeout_seconds = 30;
    deadline = now_unix_ms() + (long long)timeout_seconds * 1000LL;
    while (now_unix_ms() < deadline) {
        int active = bt_connection_authenticated(bdaddr, sample, sizeof(sample));
        if (raw && rawlen) snprintf(raw, rawlen, "%s", sample);
        if (active) {
            stable_samples++;
            if (stable_samples >= 5) return 1;
        } else {
            stable_samples = 0;
        }
        if (now_unix_ms() + 250 >= deadline) break;
        usleep(250000);
    }
    return 0;
}

void ensure_bt_hid_control_runtime(void) {
    char reply[512];
    run_cmd_timed(
        "if [ -x " BT_PAIR_AGENT_BIN " ]; then "
        "running=0; pid=$(cat " BT_HID_CONTROL_PID " 2>/dev/null); "
        "if [ -n \"$pid\" ] && kill -0 \"$pid\" 2>/dev/null; then "
        "if tr '\\000' ' ' < /proc/$pid/cmdline 2>/dev/null | "
        "grep 'hid-control-daemon' >/dev/null 2>&1; then running=1; fi; "
        "fi; "
        "if [ \"$running\" != 1 ]; then "
        "rm -f " BT_HID_CONTROL_PID "; "
        BT_PAIR_AGENT_BIN " btkeyboard 600 --hid-control-daemon </dev/null "
        "> " BT_HID_CONTROL_LOG " 2>&1 & "
        "echo $! > " BT_HID_CONTROL_PID "; "
        "fi; "
        "fi",
        reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

/* The Bluetooth keyboard helpers (the HID control daemon above and the text
   runtime below) run only on a hub that has a keyboard target, and start the
   moment one is paired or connected: see docs/ARCHITECTURE.md, "What runs
   while the hub is idle". The same three files init.sh's
   bt_keyboard_configured reads: the target and profile the last pairing or
   pick saved, and a device saved in the web app. */
static int file_not_empty(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

int bt_keyboard_configured(void) {
    return file_not_empty(BT_TARGET_FILE) || file_not_empty(BT_PROFILE_FILE) ||
        file_has_text(BT_DEVICE_STORE, "\"bdaddr\":");
}

static int bthid_status_runtime_alive(const char *raw);

/* The text runtime (codex_bthid_keyboard: /api/bt-text and saved scripts)
   and its friendly link. One copy: a running one is left alone, and costs
   this call nothing (it is on the connect path). The link is init.sh's to
   keep (temp + rename at every boot); it is only made here when missing, so
   a connect never writes flash. */
void start_bthid_keyboard_runtime(void) {
    char status[1024];
    pid_t pid;
    if (access(BTHID_KEYBOARD_BIN, X_OK) != 0) return;
    if (read_text(BT_TEXT_STATUS, status, sizeof(status)) > 0 &&
        bthid_status_runtime_alive(status)) return;
    pid = fork();
    if (pid == 0) {
        int i;
        setsid();
        /* Called from request children too now: the runtime must not keep
           the web app's connection open. */
        for (i = 3; i < 256; i++) close(i);
        execl("/bin/sh", "sh", "-c",
              "mkdir -p /cache/bin; "
              "[ -e /cache/bin/bthid_keyboard ] || "
              "ln -s " BTHID_KEYBOARD_BIN " /cache/bin/bthid_keyboard; "
              "if ! ps | grep '[c]odex_bthid_keyboard' >/dev/null 2>&1; then "
              BTHID_KEYBOARD_BIN " </dev/null >> " BTHID_KEYBOARD_LOG " 2>&1 & "
              "fi",
              (char *)NULL);
        _exit(127);
    }
}

/* Both helpers, for the paths that are about to use a keyboard target:
   pairing, connecting, and start-up on a hub that has one. */
void ensure_bt_keyboard_runtime(void) {
    ensure_bt_hid_control_runtime();
    start_bthid_keyboard_runtime();
}

int load_bt_link_key(const char *bdaddr) {
    char cmd[256], reply[512];
    if (!safe_bt_addr(bdaddr) ||
        strcmp(bdaddr, "00:00:00:00:00:00") == 0) {
        return -1;
    }
    snprintf(cmd, sizeof(cmd),
        "hciconfig hci0 putkey '%s' 2>&1", bdaddr);
    return run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

/* ---- #308: the engine's stock Bluetooth pairing record ------------------
 * A remote with a screen asks setup.content?getbtsettings before every press
 * on a Bluetooth device and refuses ("You have to use the Harmony App to pair
 * this device") unless the engine's own settings file carries a btAddresses
 * entry for that device. The engine writes that entry in bluetoothPairing
 * only when the connect answers with an address different from the one the
 * device already had, and a device imported from a Logitech account already
 * has one (DeviceList's BTAddress). So an imported or offline-set-up device
 * never gets the record, even with the BlueZ link key in place and the web
 * app driving the device fine.
 *
 * This rebuilds only the missing records from what the hub knows: a device
 * with a BTAddress on a Bluetooth transport, a BlueZ link key for that
 * address, and no entry yet. No entry is removed or changed, nothing else in
 * the file is touched, and the file is copied aside first.
 */
#ifndef ENGINE_BT_SETTINGS
#define ENGINE_BT_SETTINGS "/data/luaworks/harmonyengine/settings"
#endif
#ifndef BT_LINKKEYS_ROOT
#define BT_LINKKEYS_ROOT "/var/lib/bluetooth"
#endif
/* Transport is a bitmask (#312). 8 is the classic Bluetooth profile (PS3,
 * Wii), 32 the HID one (btkeyboard, Fire TV); 40 is the mask the engine's own
 * Bluetooth command lookup tests. */
#define BT_TRANSPORT_MASK 40
#define MAX_BT_PAIRING_REPAIRS 32
#define ENGINE_BT_BACKUP_PREFIX "engine-bt-settings-"
#define ENGINE_BT_BACKUP_KEEP 4

struct bt_pairing_repair {
    char id[24];
    char address[24];
};

/* BlueZ keeps a link key per adapter in <root>/<adapter>/linkkeys, one peer
 * address per line. Any adapter's file counts: the hub has one radio. */
int bt_link_key_present(const char *address) {
    DIR *dir;
    struct dirent *entry;
    int found = 0;
    if (!safe_bt_addr(address)) return 0;
    dir = opendir(BT_LINKKEYS_ROOT);
    if (!dir) return 0;
    while (!found && (entry = readdir(dir)) != NULL) {
        char path[320], line[256], peer[32];
        FILE *f;
        if (entry->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s/linkkeys", BT_LINKKEYS_ROOT, entry->d_name);
        f = fopen(path, "r");
        if (!f) continue;
        while (fgets(line, sizeof(line), f)) {
            peer[0] = 0;
            if (sscanf(line, "%31s", peer) != 1) continue;
            if (safe_bt_addr(peer) && strcasecmp(peer, address) == 0) {
                found = 1;
                break;
            }
        }
        fclose(f);
    }
    closedir(dir);
    return found;
}

/* Is "key" a member name of the JSON object spanning [open, close]? A value
   that merely contains the text does not count: the name has to be followed
   by a colon. */
static int json_object_has_key(const char *open, const char *close, const char *key) {
    char needle[64];
    const char *p = open;
    if (!open || !close || open >= close) return 0;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    while (p && p < close) {
        p = strstr(p, needle);
        if (!p || p >= close) return 0;
        p += strlen(needle);
        while (p < close && isspace((unsigned char)*p)) p++;
        if (p < close && *p == ':') return 1;
    }
    return 0;
}

static int json_object_has_members(const char *open, const char *close) {
    const char *p;
    if (!open || !close || open >= close) return 0;
    p = open + 1;
    while (p < close && isspace((unsigned char)*p)) p++;
    return p < close && *p != '}';
}

/* Creates the directory holding ENGINE_BT_SETTINGS, parents included,
 * the way stock createFolder()/lfs.mkdir (works/system.lua) would when the
 * engine saves: mode 0755, owned like the nearest existing ancestor (root
 * on the hub, as every /data/luaworks task folder is; codex_webui runs as
 * root too). Only directories created here get the mode/owner; existing
 * ones are left exactly as they are.
 *
 * #308 follow-up: way-lo's hub had no harmonyengine folder at all (its
 * siblings did), because the engine only creates it when it saves settings,
 * which for a hub with no recorded pairing it never had. The old write then
 * failed with ENOENT and the repair returned -1 unlogged. */
static int ensure_engine_bt_settings_dir(void) {
    char dir[512], probe[512];
    struct stat st;
    uid_t owner_uid = 0;
    gid_t owner_gid = 0;
    int have_owner = 0;
    const char *slash = strrchr(ENGINE_BT_SETTINGS, '/');
    size_t len, i, cut;

    if (!slash) return 0; /* no directory part */
    len = (size_t)(slash - ENGINE_BT_SETTINGS);
    if (len == 0) return 0; /* the file sits at the root */
    if (len >= sizeof(dir)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(dir, ENGINE_BT_SETTINGS, len);
    dir[len] = 0;

    /* Owner of the deepest ancestor that already exists. */
    cut = len;
    while (cut > 0) {
        char *s;
        memcpy(probe, dir, cut);
        probe[cut] = 0;
        if (stat(probe, &st) == 0) {
            owner_uid = st.st_uid;
            owner_gid = st.st_gid;
            have_owner = 1;
            break;
        }
        s = strrchr(probe, '/');
        if (!s) break;
        cut = (size_t)(s - probe);
        if (cut == 0) {
            if (stat("/", &st) == 0) {
                owner_uid = st.st_uid;
                owner_gid = st.st_gid;
                have_owner = 1;
            }
            break;
        }
    }

    for (i = 1; i <= len; i++) {
        if (i < len && dir[i] != '/') continue;
        memcpy(probe, dir, i);
        probe[i] = 0;
        if (stat(probe, &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                errno = ENOTDIR;
                return -1;
            }
            continue;
        }
        if (mkdir(probe, 0755) != 0) {
            if (errno != EEXIST) return -1;
            if (stat(probe, &st) != 0 || !S_ISDIR(st.st_mode)) {
                errno = ENOTDIR;
                return -1;
            }
            continue;
        }
        /* mkdir's mode is masked by the umask; set the expected one. */
        if (chmod(probe, 0755) != 0) return -1;
        if (have_owner && chown(probe, owner_uid, owner_gid) != 0) return -1;
    }
    return 0;
}

static long engine_bt_uptime_seconds(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return -1;
    return (long)ts.tv_sec;
}

/* The backup's name. A repair at boot runs before NTP sets the clock, so
 * its wall time is 1970-01-01 plus a few seconds: name those boot<uptime>
 * so a pre-NTP backup is obvious at a glance instead of looking like a
 * genuine 1970 timestamp. Boot names sort after every clocked name ('b'
 * past '2'), so pruning never deletes the backup just made at boot, and
 * the zero-padded uptime orders boot backups within one boot. */
static void engine_bt_backup_path(char *out, size_t outlen, const struct tm *tm,
                                  long uptime_s) {
    if (tm->tm_year + 1900 < 2000) {
        snprintf(out, outlen, "%s/%sboot%06ld_%04d%02d%02d_%02d%02d%02d.json",
            RESOURCE_BACKUP_DIR, ENGINE_BT_BACKUP_PREFIX,
            uptime_s > 0 ? uptime_s : 0,
            tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
            tm->tm_hour, tm->tm_min, tm->tm_sec);
    } else {
        snprintf(out, outlen, "%s/%s%04d%02d%02d_%02d%02d%02d.json",
            RESOURCE_BACKUP_DIR, ENGINE_BT_BACKUP_PREFIX,
            tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
            tm->tm_hour, tm->tm_min, tm->tm_sec);
    }
}

/* The newest few backups of the engine's settings file, so a repair can be
   undone. Timestamped names sort, so the oldest go first. */
static void prune_engine_bt_backups(void) {
    char names[ENGINE_BT_BACKUP_KEEP + 8][64];
    int count = 0, i, j;
    DIR *d = opendir(RESOURCE_BACKUP_DIR);
    struct dirent *de;
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, ENGINE_BT_BACKUP_PREFIX, strlen(ENGINE_BT_BACKUP_PREFIX)) != 0) continue;
        if (count < (int)(sizeof(names) / sizeof(names[0]))) {
            snprintf(names[count], sizeof(names[count]), "%s", de->d_name);
            count++;
        }
    }
    closedir(d);
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (strcmp(names[j], names[i]) < 0) {
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "%s", names[i]);
                snprintf(names[i], sizeof(names[i]), "%s", names[j]);
                snprintf(names[j], sizeof(names[j]), "%s", tmp);
            }
        }
    }
    for (i = 0; i < count - ENGINE_BT_BACKUP_KEEP; i++) {
        char path[320];
        snprintf(path, sizeof(path), "%s/%s", RESOURCE_BACKUP_DIR, names[i]);
        unlink(path);
    }
}

static int backup_engine_bt_settings(const char *data, size_t len) {
    char path[320];
    time_t now = time(NULL);
    struct tm tm;
    FILE *f;
    if (!localtime_r(&now, &tm)) return -1;
    mkdir(RESOURCE_BACKUP_DIR, 0755);
    engine_bt_backup_path(path, sizeof(path), &tm, engine_bt_uptime_seconds());
    f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) {
        int saved = errno;
        fclose(f);
        unlink(path);
        errno = saved;
        return -1;
    }
    fclose(f);
    prune_engine_bt_backups();
    return 0;
}

/* Adds the records the engine is missing. Returns how many it added, or -1
   when it could not write the file (the hub is then left exactly as it was). */
int repair_engine_bt_pairing_records(void) {
    struct bt_pairing_repair want[MAX_BT_PAIRING_REPAIRS];
    int want_count = 0, i, added = 0;
    char *devices, *settings = NULL, *out = NULL;
    size_t devices_len = 0, settings_len = 0, out_cap, out_len = 0, entries_len = 0;
    char entries[1024];
    const char *p, *s_obj = NULL, *s_end = NULL;
    const char *b_open = NULL, *b_close = NULL, *b_value = NULL;

    devices = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &devices_len);
    if (!devices) return 0;
    settings = read_file_alloc(ENGINE_BT_SETTINGS, MAX_RESOURCE_FILE, &settings_len);

    /* Where the engine's btAddresses map is, when the file already has one. */
    if (settings) {
        p = settings;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '{') {
            s_obj = p;
            s_end = find_matching_json(s_obj, '{', '}');
        }
        if (s_obj && s_end) {
            const char *k = find_key_range(s_obj, s_end, "btAddresses");
            const char *v = k ? strchr(k + strlen("\"btAddresses\""), ':') : NULL;
            if (v && v < s_end) {
                v++;
                while (v < s_end && isspace((unsigned char)*v)) v++;
                if (v < s_end) {
                    b_value = v;
                    if (*v == '{') {
                        b_open = v;
                        b_close = find_matching_json(b_open, '{', '}');
                    }
                }
            }
        }
    }

    /* The key is there but its value isn't an object with its closing brace:
     * malformed JSON. Adding a second key would leave the engine with two
     * and hide the problem. Leave the file exactly as it is and say so.
     * Same when the outer object has no closing brace: the file cannot be
     * read, so do not guess at it (and never truncate it). */
    if ((s_obj && !s_end) ||
        (b_value && !(b_open && b_close && b_close < s_end))) {
        log_bt_route("pairing_record_unreadable", "repair", "engine", "",
            "engine settings has btAddresses without a closing brace; file left untouched");
        free(devices);
        free(settings);
        return 0;
    }

    for (p = devices; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *obj = strchr(p, '{');
        const char *end = obj ? find_matching_json(obj, '{', '}') : NULL;
        char address[32], id[24];
        long device_id, transport;
        if (!obj || !end) break;
        p = end + 1;
        device_id = json_long_range(obj, end, "Id-", 0);
        if (device_id <= 0) continue;
        transport = json_long_range(obj, end, "Transport", 0);
        if ((transport & BT_TRANSPORT_MASK) == 0) continue;
        if (!json_string_range(obj, end, "BTAddress", address, sizeof(address))) continue;
        if (!safe_bt_addr(address) || strcmp(address, "00:00:00:00:00:00") == 0) continue;
        snprintf(id, sizeof(id), "%ld", device_id);
        if (b_open && b_close && json_object_has_key(b_open, b_close, id)) continue;
        if (!bt_link_key_present(address)) continue;
        if (want_count >= MAX_BT_PAIRING_REPAIRS) break;
        snprintf(want[want_count].id, sizeof(want[want_count].id), "%s", id);
        snprintf(want[want_count].address, sizeof(want[want_count].address), "%s", address);
        want_count++;
    }
    free(devices);
    if (want_count == 0) {
        free(settings);
        return 0;
    }

    entries[0] = 0;
    for (i = 0; i < want_count; i++) {
        int n = snprintf(entries + entries_len, sizeof(entries) - entries_len,
            "%s\"%s\":\"%s\"", i ? "," : "", want[i].id, want[i].address);
        if (n < 0 || (size_t)n >= sizeof(entries) - entries_len) {
            free(settings);
            return 0; /* too many to stage; leave the hub alone */
        }
        entries_len += (size_t)n;
    }

    out_cap = (settings ? settings_len : 0) + entries_len + 64;
    out = (char *)malloc(out_cap);
    if (!out) {
        char detail[256];
        snprintf(detail, sizeof(detail),
            "could not stage the settings rewrite: %s; file left unchanged",
            strerror(errno ? errno : ENOMEM));
        log_bt_route("pairing_record_write_failed", "repair", "engine", "", detail);
        free(settings);
        return -1;
    }

    if (!s_obj || !s_end) {
        /* No file, or not an object: start one. */
        out_len = (size_t)snprintf(out, out_cap, "{\"btAddresses\":{%s}}", entries);
        added = want_count;
    } else if (b_open && b_close) {
        /* Put the entries just inside the map the engine already keeps. */
        size_t head = (size_t)(b_close - settings);
        int comma = json_object_has_members(b_open, b_close);
        memcpy(out, settings, head);
        out_len = head;
        if (comma) out[out_len++] = ',';
        memcpy(out + out_len, entries, entries_len);
        out_len += entries_len;
        memcpy(out + out_len, b_close, settings_len - head);
        out_len += settings_len - head;
        added = want_count;
    } else {
        /* An object without the map: add it as the first member. */
        size_t head = (size_t)(s_obj + 1 - settings);
        int comma = json_object_has_members(s_obj, s_end);
        memcpy(out, settings, head);
        out_len = head;
        out_len += (size_t)snprintf(out + out_len, out_cap - out_len,
            "\"btAddresses\":{%s}%s", entries, comma ? "," : "");
        memcpy(out + out_len, settings + head, settings_len - head);
        out_len += settings_len - head;
        added = want_count;
    }

    /* Create the engine's folder first: it may not exist on a hub whose
     * engine never saved settings (see ensure_engine_bt_settings_dir). A
     * failed repair is logged with its reason, so it cannot be mistaken
     * for "nothing to repair" in the route log. */
    {
        const char *stage = NULL;
        int why = 0;
        if (ensure_engine_bt_settings_dir() != 0) {
            stage = "create the engine settings directory";
            why = errno;
        } else if (backup_engine_bt_settings(settings ? settings : "", settings_len) != 0) {
            stage = "back up the engine settings file";
            why = errno;
        } else if (write_file_atomic(ENGINE_BT_SETTINGS, out, out_len) != 0) {
            stage = "write the engine settings file";
            why = errno;
        }
        if (stage) {
            char detail[320];
            snprintf(detail, sizeof(detail),
                "could not %s: %s; file left unchanged", stage,
                strerror(why ? why : EIO));
            log_bt_route("pairing_record_write_failed", "repair", "engine", "", detail);
            free(out);
            free(settings);
            return -1;
        }
    }

    /* The engine must use the records without a second reboot. It applies
     * btAddresses only in postLoad (harmonyengine/main.lua:106-118: read the
     * settings file, set each device's btAddress, save the map back), which
     * runs on its initial load and on every config_new. The existing reload
     * hook does the rest: codexactivity forwards a DeviceList flag as
     * config_new {"DeviceList"}, whose table form always ends in postLoad.
     * Either ordering works: written before the engine's first load, the
     * initial postLoad reads it; written after, this reload re-reads it.
     * The flag stays on disk until the engine is listening, so a boot-time
     * repair is picked up whenever codexactivity starts forwarding. */
    request_resource_reload_names("DeviceList\n");

    free(out);
    free(settings);
    for (i = 0; i < want_count; i++) {
        char note[96];
        snprintf(note, sizeof(note), "device %s -> %s", want[i].id, want[i].address);
        log_bt_route("pairing_record_rebuilt", "repair", "engine", want[i].address, note);
    }
    return added;
}

static int start_bt_pair_agent(const char *type, char *reply, size_t replylen) {
    char cmd[1024];
    if (!bt_type_allowed(type) ||
        access(BT_PAIR_AGENT_BIN, X_OK) != 0) {
        if (reply && replylen) {
            snprintf(reply, replylen,
                "local Bluetooth pairing helper is not installed");
        }
        return -1;
    }
    snprintf(cmd, sizeof(cmd),
        "oldpid=$(cat " BT_PAIR_AGENT_PID " 2>/dev/null); "
        "if [ -n \"$oldpid\" ]; then kill \"$oldpid\" 2>/dev/null; fi; "
        "rm -f " BT_PAIR_AGENT_PID "; "
        BT_PAIR_AGENT_BIN " '%s' 600 </dev/null "
        ">> " BT_PAIR_AGENT_LOG " 2>&1 & "
        "newpid=$!; echo $newpid > " BT_PAIR_AGENT_PID "; "
        "sleep 1; kill -0 \"$newpid\" 2>/dev/null",
        bt_hal_profile(type));
    return run_cmd_timed(cmd, reply, replylen, BT_CMD_TIMEOUT_MS);
}

void stop_bt_pair_agent(void) {
    char reply[256];
    run_cmd_timed(
        "oldpid=$(cat " BT_PAIR_AGENT_PID " 2>/dev/null); "
        "if [ -n \"$oldpid\" ]; then kill \"$oldpid\" 2>/dev/null; fi; "
        "rm -f " BT_PAIR_AGENT_PID,
        reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

int bt_type_allowed(const char *type) {
    return strcmp(type, "fire") == 0 ||
        strcmp(type, "btkeyboard") == 0 ||
        strcmp(type, "btkeyboard-xgimi") == 0 ||
        strcmp(type, "btkeyboard-nexus") == 0 ||
        strcmp(type, "ps3") == 0 ||
        strcmp(type, "wii") == 0;
}

void read_bthid_profile(char *type, size_t typelen) {
    char raw[128], *value;
    if (!type || typelen == 0) return;
    snprintf(type, typelen, "btkeyboard");
    if (read_text(BT_PROFILE_FILE, raw, sizeof(raw)) <= 0) return;
    chomp(raw);
    value = strncmp(raw, "type=", 5) == 0 ? raw + 5 : raw;
    chomp(value);
    if (bt_type_allowed(value)) snprintf(type, typelen, "%s", value);
}

void save_bthid_target(const char *type, const char *bdaddr) {
    char buf[128];
    if (!bt_type_allowed(type) || !safe_bt_addr(bdaddr) || strcmp(bdaddr, "00:00:00:00:00:00") == 0) return;
    snprintf(buf, sizeof(buf), "type=%s\nbdaddr=%s\n", type, bdaddr);
    write_file_atomic(BT_TARGET_FILE, buf, strlen(buf));
    chmod(BT_TARGET_FILE, 0644);
}

void save_bthid_profile(const char *type) {
    char buf[80];
    if (!bt_type_allowed(type)) return;
    snprintf(buf, sizeof(buf), "type=%s\n", type);
    if (write_file_atomic(BT_PROFILE_FILE, buf, strlen(buf)) == 0) chmod(BT_PROFILE_FILE, 0644);
}

int bt_native_code(const char *reply) {
    return json_int(reply, "code", -1);
}

int bt_native_reply_ok(const char *reply) {
    return bt_native_code(reply) == 200;
}

static void append_reply_note(char *reply, size_t replylen, const char *note) {
    size_t used;
    if (!reply || !replylen || !note || !note[0]) return;
    used = strlen(reply);
    if (used && used + 1 < replylen) reply[used++] = '\n';
    if (used < replylen) snprintf(reply + used, replylen - used, "%s", note);
}

static int bt_hex_payload_from_input(const char *s, char *out, size_t outlen) {
    const char *p = s;
    int saw_prefix = 0, saw_separator = 0;
    size_t n = 0, digits = 0;
    if (!s || !out || outlen < 3) return 0;
    out[0] = 0;
    if (strncasecmp(p, "hex:", 4) == 0) {
        saw_prefix = 1;
        p += 4;
    }
    while (*p) {
        if (*p == ' ' || *p == ':' || *p == '-' || *p == '\t' || *p == '\r' || *p == '\n') {
            saw_separator = 1;
            p++;
            continue;
        }
        if (*p == '0' && (p[1] == 'x' || p[1] == 'X')) {
            saw_prefix = 1;
            p += 2;
            continue;
        }
        if (!isxdigit((unsigned char)*p)) return 0;
        if (n + 2 >= outlen) return 0;
        out[n++] = (char)toupper((unsigned char)*p);
        digits++;
        p++;
    }
    out[n] = 0;
    if (!digits || (digits & 1)) return 0;
    if (!saw_prefix && !saw_separator && digits < 8) return 0;
    if (digits > 64) return 0;
    return 1;
}

static int bt_key_usage(const char *key) {
    if (!key || !key[0]) return -1;
    if (strlen(key) == 1) {
        if (key[0] >= 'a' && key[0] <= 'z') return 0x04 + (key[0] - 'a');
        if (key[0] >= '1' && key[0] <= '9') return 0x1e + (key[0] - '1');
        if (key[0] == '0') return 0x27;
    }
    if (strncmp(key, "number", 6) == 0 && key[6] && !key[7]) {
        if (key[6] >= '1' && key[6] <= '9') return 0x1e + (key[6] - '1');
        if (key[6] == '0') return 0x27;
    }
    if (key[0] == 'f' && isdigit((unsigned char)key[1])) {
        int n = atoi(key + 1);
        if (n >= 1 && n <= 12) return 0x3a + (n - 1);
    }
    if (strcmp(key, "enter") == 0 || strcmp(key, "return") == 0) return 0x28;
    if (strcmp(key, "escape") == 0 || strcmp(key, "esc") == 0 || strcmp(key, "back") == 0) return 0x29;
    if (strcmp(key, "backspace") == 0) return 0x2a;
    if (strcmp(key, "tab") == 0) return 0x2b;
    if (strcmp(key, "space") == 0) return 0x2c;
    if (strcmp(key, "minus") == 0 || strcmp(key, "dash") == 0) return 0x2d;
    if (strcmp(key, "equal") == 0 || strcmp(key, "equals") == 0) return 0x2e;
    if (strcmp(key, "leftbracket") == 0 || strcmp(key, "openbracket") == 0) return 0x2f;
    if (strcmp(key, "rightbracket") == 0 || strcmp(key, "closebracket") == 0) return 0x30;
    if (strcmp(key, "backslash") == 0) return 0x31;
    if (strcmp(key, "semicolon") == 0) return 0x33;
    if (strcmp(key, "apostrophe") == 0 || strcmp(key, "quote") == 0) return 0x34;
    if (strcmp(key, "grave") == 0 || strcmp(key, "graveaccent") == 0) return 0x35;
    if (strcmp(key, "comma") == 0) return 0x36;
    if (strcmp(key, "period") == 0 || strcmp(key, "dot") == 0) return 0x37;
    if (strcmp(key, "slash") == 0) return 0x38;
    if (strcmp(key, "capslock") == 0) return 0x39;
    if (strcmp(key, "printscreen") == 0) return 0x46;
    if (strcmp(key, "scrolllock") == 0) return 0x47;
    if (strcmp(key, "pause") == 0) return 0x48;
    if (strcmp(key, "insert") == 0) return 0x49;
    if (strcmp(key, "home") == 0) return 0x4a;
    if (strcmp(key, "pageup") == 0 || strcmp(key, "pgup") == 0) return 0x4b;
    if (strcmp(key, "delete") == 0 || strcmp(key, "del") == 0) return 0x4c;
    if (strcmp(key, "end") == 0) return 0x4d;
    if (strcmp(key, "pagedown") == 0 || strcmp(key, "pgdn") == 0) return 0x4e;
    if (strcmp(key, "directionright") == 0 || strcmp(key, "right") == 0) return 0x4f;
    if (strcmp(key, "directionleft") == 0 || strcmp(key, "left") == 0) return 0x50;
    if (strcmp(key, "directiondown") == 0 || strcmp(key, "down") == 0) return 0x51;
    if (strcmp(key, "directionup") == 0 || strcmp(key, "up") == 0) return 0x52;
    if (strcmp(key, "menu") == 0 || strcmp(key, "application") == 0) return 0x65;
    if (strcmp(key, "kbvolumeup") == 0) return 0x80;
    if (strcmp(key, "kbvolumedown") == 0) return 0x81;
    return -1;
}

/* Consumer page (0x0C) keys. The stock btkeyboard HID report descriptor
   declares report ID 3 as a Consumer Control collection with two 16-bit
   usages, 0x001-0x2FF, so these need no re-pairing. Every name here goes out
   in report 3, whatever its usage number; the keyboard-page names in
   bt_key_usage() (home, menu, escape, ...) keep their keyboard reports.
   achome/acback are what the Chromecast with Google TV remote sends; the
   rest are standard usages that Android's Generic.kl maps, so a host
   without its own key layout (the hub's keyboard is vendor 0xFFFF) still
   gets Home, Back, OK and the media keys. The tv* names are the ones the
   hub's Bluetooth Harmony devices send (see BT_HARMONY_COMMANDS). "consumer"
   plus a hex usage sends any other one. */
static int bt_consumer_usage(const char *key) {
    static const struct { const char *name; int usage; } keys[] = {
        {"achome", 0x223},      /* AC Home */
        {"tvhome", 0x223}, {"homepage", 0x223},
        {"acback", 0x224},      /* AC Back */
        {"tvback", 0x224},
        {"acmenu", 0x040},      /* Menu */
        {"tvmenu", 0x040},
        {"acsearch", 0x221},    /* AC Search */
        {"acguide", 0x08d},     /* Media Select Program Guide */
        {"acinfo", 0x1bd},      /* AL OEM Features/Tips/Tutorial Browser */
        {"acsettings", 0x096},  /* Media Select Tape (Google TV SETTINGS) */
        {"acexit", 0x204},      /* AC Exit */
        {"acvoice", 0x0cf},     /* Voice Command */
        {"acpanel", 0x2a2},     /* AC Desktop Show All Applications */
        {"select", 0x041}, {"ok", 0x041},   /* Menu Pick: DPAD_CENTER */
        /* Power. HAL's system-control collection (report 4) carries only
           System Sleep (0x01/0x82), not System Wake Up (0x01/0x83), so
           waking uses AC Home: any key press over Bluetooth wakes an
           Android TV box, and Home is harmless when it is already on. */
        {"tvwake", 0x223},                  /* AC Home: wake */
        {"tvsleep", 0x032}, {"sleep", 0x032},   /* Sleep: KEY_SLEEP, discrete standby */
        {"tvpower", 0x030}, {"power", 0x030},   /* Power: KEY_POWER, toggles */
        {"playpause", 0x0cd},
        {"stop", 0x0b7}, {"mediastop", 0x0b7},
        {"nexttrack", 0x0b5}, {"next", 0x0b5},
        {"previoustrack", 0x0b6}, {"previous", 0x0b6},
        {"fastforward", 0x0b3},
        {"rewind", 0x0b4},
        {"channelup", 0x09c},
        {"channeldown", 0x09d},
        {"mute", 0x0e2},
        {"volumeup", 0x0e9},
        {"volumedown", 0x0ea},
    };
    size_t i;
    if (!key || !key[0]) return -1;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strcmp(key, keys[i].name) == 0) return keys[i].usage;
    }
    if (strncmp(key, "consumer", 8) == 0) {
        const char *hex = key + 8;
        char *end = NULL;
        long usage;
        if (hex[0] == '0' && hex[1] == 'x') hex += 2;
        if (!hex[0] || strlen(hex) > 3) return -1;
        usage = strtol(hex, &end, 16);
        if (end && !*end && usage >= 0x001 && usage <= 0x2ff) return (int)usage;
    }
    return -1;
}

static int bt_keyboard_report_hex(const char *input, char *press, size_t presslen, char *release, size_t releaselen, char *err, size_t errlen) {
    char norm[80], key[80];
    const char *p = input;
    size_t n = 0;
    unsigned int mod = 0;
    int usage;

    if (!input || !input[0]) {
        snprintf(err, errlen, "missing Bluetooth HID command");
        return -1;
    }
    if (bt_hex_payload_from_input(input, press, presslen)) {
        release[0] = 0;
        return 0;
    }
    while (*p && n + 1 < sizeof(norm)) {
        if (isalnum((unsigned char)*p)) norm[n++] = (char)tolower((unsigned char)*p);
        p++;
    }
    norm[n] = 0;
    copy_text(key, sizeof(key), norm);
    while (key[0]) {
        if (strncmp(key, "control", 7) == 0) {
            mod |= 0x01;
            memmove(key, key + 7, strlen(key + 7) + 1);
        } else if (strncmp(key, "ctrl", 4) == 0) {
            mod |= 0x01;
            memmove(key, key + 4, strlen(key + 4) + 1);
        } else if (strncmp(key, "shift", 5) == 0) {
            mod |= 0x02;
            memmove(key, key + 5, strlen(key + 5) + 1);
        } else if (strncmp(key, "altgr", 5) == 0) {
            mod |= 0x40;
            memmove(key, key + 5, strlen(key + 5) + 1);
        } else if (strncmp(key, "alt", 3) == 0) {
            mod |= 0x04;
            memmove(key, key + 3, strlen(key + 3) + 1);
        } else if (strncmp(key, "windows", 7) == 0) {
            mod |= 0x08;
            memmove(key, key + 7, strlen(key + 7) + 1);
        } else if (strncmp(key, "win", 3) == 0) {
            mod |= 0x08;
            memmove(key, key + 3, strlen(key + 3) + 1);
        } else if (strncmp(key, "cmd", 3) == 0 || strncmp(key, "meta", 4) == 0) {
            mod |= 0x08;
            memmove(key, key + (key[0] == 'm' ? 4 : 3), strlen(key + (key[0] == 'm' ? 4 : 3)) + 1);
        } else {
            break;
        }
    }
    usage = bt_consumer_usage(key);
    if (usage > 0) {
        if (mod) {
            snprintf(err, errlen, "TV and media keys take no modifiers: %s", input);
            return -1;
        }
        /*
         * Consumer Control report ID 3: A1 (HID DATA input) + 03 + two
         * 16-bit usages = 6 bytes.  The descriptor's second usage field is
         * zero (one key at a time).  Do not add padding: the report is
         * exactly 4 payload bytes after the report ID.  The usage decides
         * nothing here: Menu (0x040) is a Consumer key as much as Home
         * (0x223) is.
         */
        snprintf(press, presslen, "A103%02X%02X0000",
            usage & 0xff, (usage >> 8) & 0xff);
        snprintf(release, releaselen, "A10300000000");
        return 0;
    }
    usage = bt_key_usage(key);
    if (usage < 0) {
        snprintf(err, errlen, "unsupported Bluetooth keyboard command: %s", input);
        return -1;
    }
    /* Keyboard report ID 1: A1 + 01 + modifier + reserved + 6 keys. */
    snprintf(press, presslen, "A101%02X00%02X0000000000", mod & 0xff, usage & 0xff);
    snprintf(release, releaselen, "A1010000000000000000");
    return 0;
}

static int bt_sequence_add_code(const char *input, char **seq, size_t *seq_len, size_t *seq_cap, int *keys, char *err, size_t errlen) {
    char code[128], press[96], release[32];
    char *clean;
    copy_text(code, sizeof(code), input);
    clean = trim_in_place(code);
    while (*clean && clean[strlen(clean) - 1] == '\r') clean[strlen(clean) - 1] = 0;
    if (!clean[0]) return 0;
    if (bt_keyboard_report_hex(clean, press, sizeof(press), release, sizeof(release), err, errlen) != 0) {
        return -1;
    }
    /* Keep press and release on one sequence line. The HAL sequencer uses
       '|' for the short intra-key release delay, then newline for the gap
       before the next key. */
    if (append_text(seq, seq_len, seq_cap, press, 0) != 0 ||
        (release[0] && (append_text(seq, seq_len, seq_cap, "|", 0) != 0 ||
        append_text(seq, seq_len, seq_cap, release, 0) != 0)) ||
        append_text(seq, seq_len, seq_cap, "\n", 0) != 0) {
        snprintf(err, errlen, "not enough memory for Bluetooth report sequence");
        return -1;
    }
    if (keys) (*keys)++;
    return 0;
}

static int bthid_status_runtime_alive(const char *raw) {
    int pid;
    if (!raw || !json_bool(raw, "runtime", 0)) return 0;
    pid = json_int(raw, "pid", 0);
    if (pid <= 0) {
        char ps[256];
        return run_cmd("ps | grep '[c]odex_bthid_keyboard'", ps, sizeof(ps)) == 0 && ps[0] != 0;
    }
    if (kill((pid_t)pid, 0) == 0) return 1;
    return errno == EPERM;
}

static void write_bthid_missing_status(FILE *f, const char *state, const char *message, int sent, int skipped) {
    fputs("{\"ok\":true,\"runtime\":false,\"state\":", f);
    json_write_string(f, state ? state : "missing");
    fputs(",\"target\":\"\",\"sent\":", f);
    fprintf(f, "%d", sent);
    fputs(",\"skipped\":", f);
    fprintf(f, "%d", skipped);
    fputs(",\"error\":", f);
    json_write_string(f, message ? message : "Bluetooth FIFO runtime is not running");
    fputs("}\n", f);
}

static int write_bt_text_fifo(const char *text, char *err, size_t errlen) {
    int fd, idle_waits = 0, max_idle_waits;
    size_t len, off = 0;
    char status[1024], state[48], target[64];
    if (!text || !text[0]) {
        snprintf(err, errlen, "missing Bluetooth text");
        return -1;
    }
    len = strlen(text);
    if (len > MAX_BT_SEQUENCE_BODY) {
        snprintf(err, errlen, "Bluetooth text is too large");
        return -1;
    }
    status[0] = 0;
    state[0] = 0;
    target[0] = 0;
    if (read_text(BT_TEXT_STATUS, status, sizeof(status)) <= 0 ||
        !bthid_status_runtime_alive(status)) {
        /* The runtime is not started at boot on a hub that had no keyboard
           target then. Text is being sent now, so start it and give it up to
           3 s to write its status before answering. */
        int attempt;
        start_bthid_keyboard_runtime();
        for (attempt = 0; attempt < 12; attempt++) {
            usleep(250000);
            if (read_text(BT_TEXT_STATUS, status, sizeof(status)) > 0 &&
                bthid_status_runtime_alive(status)) break;
        }
        if (attempt == 12) {
            snprintf(err, errlen, "Bluetooth text runtime is not running");
            return -1;
        }
    }
    json_string(status, "state", state, sizeof(state));
    json_string(status, "target", target, sizeof(target));
    if (strcmp(state, "listening") != 0 || !safe_bt_addr(target) ||
        !bt_connection_authenticated(target, NULL, 0)) {
        snprintf(err, errlen, "no live Bluetooth HID connection; reconnect the paired target first");
        return -1;
    }
    fd = open(BT_TEXT_FIFO, O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        char status[512];
        if (read_text(BT_TEXT_STATUS, status, sizeof(status)) > 0 && strstr(status, "\"runtime\":true")) {
            if (!bthid_status_runtime_alive(status)) {
                snprintf(err, errlen, "Bluetooth text runtime status is stale; restart bthid_keyboard");
            } else if (strstr(status, "\"state\":\"no_target\"")) {
                snprintf(err, errlen, "Bluetooth text runtime is waiting for a paired target");
            } else {
                snprintf(err, errlen, "Bluetooth text runtime is not ready for FIFO writes");
            }
        } else {
            snprintf(err, errlen, "Bluetooth text FIFO is not available; start bthid_keyboard first");
        }
        return -1;
    }
    max_idle_waits = 600 + (int)(len / 16);
    if (max_idle_waits > 6000) max_idle_waits = 6000;
    while (off < len) {
        ssize_t n = write(fd, text + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            idle_waits = 0;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            fd_set wfds;
            struct timeval tv;
            if (idle_waits++ >= max_idle_waits) {
                snprintf(err, errlen, "Bluetooth FIFO write timed out after %lu/%lu bytes; target may be disconnected or busy",
                    (unsigned long)off, (unsigned long)len);
                close(fd);
                return -1;
            }
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            tv.tv_sec = 0;
            tv.tv_usec = 10000;
            select(fd + 1, NULL, &wfds, NULL, &tv);
            continue;
        }
        snprintf(err, errlen, "Bluetooth FIFO write failed at byte %lu: %s", (unsigned long)off, strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static void append_run_status(char *out, size_t outlen, const char *text) {
    size_t used;
    if (!out || !outlen || !text || !text[0]) return;
    used = strlen(out);
    if (used + 2 >= outlen) return;
    snprintf(out + used, outlen - used, "%s%s", used ? "\n" : "", text);
}

static int flush_bt_saved_sequence(const char *type, const char *bdaddr, char **seq, size_t *seq_len, size_t *seq_cap, int *chunk_keys, int gap_ms, int press_ms, int *total_keys, char *out, size_t outlen) {
    char params[256], reply[2048], note[256];
    char *jt = NULL, *ja = NULL;
    int rc;
    if (!seq || !*seq || !seq_len || *seq_len == 0 || !chunk_keys || *chunk_keys <= 0) return 0;
    jt = json_escape_alloc(type);
    ja = json_escape_alloc(bdaddr);
    if (!jt || !ja) {
        free(jt); free(ja);
        append_run_status(out, outlen, "not enough memory to send Bluetooth key sequence");
        return -1;
    }
    snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
    free(jt);
    free(ja);
    reply[0] = 0;
    rc = run_hal_json_binary_sequence("bthid.report", params, *seq, 8, gap_ms, press_ms, reply, sizeof(reply));
    if (rc != 0 || !bt_native_reply_ok(reply)) {
        snprintf(note, sizeof(note), "key sequence rejected after %d keys (native code %d): %s",
            total_keys ? *total_keys : 0, bt_native_code(reply), reply[0] ? reply : "no response");
        append_run_status(out, outlen, note);
        free(*seq);
        *seq = NULL;
        *seq_len = 0;
        *seq_cap = 0;
        *chunk_keys = 0;
        return -1;
    }
    if (total_keys) *total_keys += *chunk_keys;
    snprintf(note, sizeof(note), "sent %d key%s", *chunk_keys, *chunk_keys == 1 ? "" : "s");
    append_run_status(out, outlen, note);
    free(*seq);
    *seq = NULL;
    *seq_len = 0;
    *seq_cap = 0;
    *chunk_keys = 0;
    return 0;
}

static void bt_sleep_ms(int ms) {
    struct timespec req, rem;
    if (ms <= 0) return;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
}

/* After a fresh BT reconnect, codex_bthid_keyboard may still be in its 1-2 s
   poll sleep before switching /tmp/bthid_status from no_target to listening.
   Wait briefly when the runtime is alive and the link is already authenticated. */
static void wait_for_bt_text_fifo_ready(const char *bdaddr) {
    char status[1024], state[48], target[64];
    int attempt;
    for (attempt = 0; attempt < 10; attempt++) {
        status[0] = 0;
        state[0] = 0;
        target[0] = 0;
        if (read_text(BT_TEXT_STATUS, status, sizeof(status)) <= 0 ||
            !bthid_status_runtime_alive(status)) {
            return;
        }
        json_string(status, "state", state, sizeof(state));
        json_string(status, "target", target, sizeof(target));
        if (strcmp(state, "listening") == 0 && safe_bt_addr(target) &&
            (!bdaddr || !bdaddr[0] || strcasecmp(target, bdaddr) == 0)) {
            return;
        }
        bt_sleep_ms(250);
    }
}

static int bt_script_starts_with_wake(const char *script) {
    const char *p = script;
    if (!p) return 0;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return strncasecmp(p, "XGIMI_WAKE", 10) == 0 || strncasecmp(p, "XGIMIWAKE", 9) == 0;
}

static int run_bt_saved_script(const char *type, const char *bdaddr, const char *script, int gap_ms, int press_ms, char *out, size_t outlen) {
    char *copy, *line, *save;
    char *seq = NULL;
    size_t seq_len = 0, seq_cap = 0, script_len;
    int chunk_keys = 0, total_keys = 0, text_bytes = 0, waits = 0;
    char err[256], note[256];
    if (out && outlen) out[0] = 0;
    if (!bt_type_allowed(type) || !safe_bt_addr(bdaddr)) {
        snprintf(out, outlen, "saved Bluetooth device has an invalid keyboard type or address");
        return -1;
    }
    if (!safe_bt_script_text(script)) {
        snprintf(out, outlen, "saved Bluetooth script is empty or contains unsupported control characters");
        return -1;
    }
    if (gap_ms < 15) gap_ms = 35;
    if (gap_ms > 5000) gap_ms = 5000;
    if (press_ms < 5) press_ms = 5;
    if (press_ms > 500) press_ms = 500;
    // If a Bluetooth command is a BLE wake command, it doesn't require a connection
    if (!bt_script_starts_with_wake(script) && !bt_connection_authenticated(bdaddr, NULL, 0)) {
        snprintf(out, outlen, "saved Bluetooth target has no authenticated encrypted connection");
        return -1;
    }
    save_bthid_profile(type);
    save_bthid_target(type, bdaddr);
    script_len = strlen(script);
    copy = (char *)malloc(script_len + 1);
    if (!copy) {
        snprintf(out, outlen, "not enough memory to run Bluetooth script");
        return -1;
    }
    memcpy(copy, script, script_len + 1);
    line = strtok_r(copy, "\n", &save);
    while (line) {
        char *clean = trim_in_place(line);
        char *arg = clean;
        while (*clean && clean[strlen(clean) - 1] == '\r') clean[strlen(clean) - 1] = 0;
        if (!clean[0] || clean[0] == '#') {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        while (*arg && !isspace((unsigned char)*arg)) arg++;
        if (*arg) {
            *arg++ = 0;
            while (*arg == ' ' || *arg == '\t') arg++;
        }
        if (strcasecmp(clean, "WAIT") == 0 || strcasecmp(clean, "SLEEP") == 0) {
            int ms = atoi(arg);
            if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, press_ms, &total_keys, out, outlen) != 0) {
                free(copy);
                return -1;
            }
            if (ms < 0) ms = 0;
            if (ms > 60000) ms = 60000;
            bt_sleep_ms(ms);
            waits++;
        } else if (strcasecmp(clean, "XGIMI_WAKE") == 0 || strcasecmp(clean, "XGIMIWAKE") == 0) {
            unsigned char mac[6];
            int dwell_ms = arg[0] ? atoi(arg) : XGIMI_WAKE_BURST_MS;
            if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, press_ms, &total_keys, out, outlen) != 0) {
                free(copy);
                return -1;
            }
            if (switch2_parse_mac(bdaddr, mac) != 0) {
                snprintf(out, outlen, "XGIMI_WAKE requires a valid Bluetooth MAC address");
                free(copy);
                return -1;
            }
            if (xgimi_execute_wake_burst(mac, -1, dwell_ms, err, sizeof(err)) != 0) {
                snprintf(out, outlen, "XGIMI BLE wake failed: %s", err[0] ? err : "unknown error");
                free(copy);
                return -1;
            }
            append_run_status(out, outlen, "sent XGIMI BLE wake");
        } else if (strcasecmp(clean, "TEXT") == 0 || strcasecmp(clean, "TYPE") == 0) {
            size_t chars = strlen(arg);
            int settle_ms;
            if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, press_ms, &total_keys, out, outlen) != 0) {
                free(copy);
                return -1;
            }
            if (!chars) {
                snprintf(out, outlen, "TEXT step needs text after the command");
                free(copy);
                return -1;
            }
            wait_for_bt_text_fifo_ready(bdaddr);
            if (write_bt_text_fifo(arg, err, sizeof(err)) != 0) {
                snprintf(out, outlen, "Bluetooth text helper failed: %s", err);
                free(copy);
                return -1;
            }
            text_bytes += (int)chars;
            settle_ms = 100 + (int)chars * (gap_ms + 5);
            if (settle_ms > 120000) settle_ms = 120000;
            bt_sleep_ms(settle_ms);
            snprintf(note, sizeof(note), "typed %lu text byte%s", (unsigned long)chars, chars == 1 ? "" : "s");
            append_run_status(out, outlen, note);
        } else {
            const char *key = clean;
            if (strcasecmp(clean, "KEY") == 0 || strcasecmp(clean, "SEND") == 0 ||
                strcasecmp(clean, "PRESS") == 0 || strcasecmp(clean, "COMBO") == 0 ||
                strcasecmp(clean, "HOTKEY") == 0) {
                key = arg;
            }
            if (!key || !key[0] || bt_sequence_add_code(key, &seq, &seq_len, &seq_cap, &chunk_keys, err, sizeof(err)) != 0) {
                snprintf(out, outlen, "%s", err[0] ? err : "unsupported Bluetooth keyboard script line");
                free(seq);
                free(copy);
                return -1;
            }
            if (chunk_keys >= 64 || seq_len > 12000) {
                if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, press_ms, &total_keys, out, outlen) != 0) {
                    free(copy);
                    return -1;
                }
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, press_ms, &total_keys, out, outlen) != 0) {
        free(copy);
        return -1;
    }
    snprintf(note, sizeof(note), "script complete: %d key%s, %d text byte%s, %d wait%s",
        total_keys, total_keys == 1 ? "" : "s",
        text_bytes, text_bytes == 1 ? "" : "s",
        waits, waits == 1 ? "" : "s");
    append_run_status(out, outlen, note);
    free(copy);
    return 0;
}

void render_bluetooth_text_json(int fd, const struct request *req) {
    char text[MAX_BT_SEQUENCE_BODY], err[256];
    FILE *f;
    form_value(req->body, "text", text, sizeof(text));
    if (write_bt_text_fifo(text, err, sizeof(err)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":", f); json_write_string(f, err);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"path\":\"/api/bt-text\",\"bytes\":", f);
    fprintf(f, "%lu", (unsigned long)strlen(text));
    fputs("}\n", f);
    fclose(f);
}

void render_bluetooth_text_status_json(int fd) {
    char raw[1024];
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    if (read_text(BT_TEXT_STATUS, raw, sizeof(raw)) > 0 && raw[0] == '{') {
        if (bthid_status_runtime_alive(raw)) {
            fputs(raw, f);
            if (raw[strlen(raw) - 1] != '\n') fputc('\n', f);
        } else {
            write_bthid_missing_status(f, "stale", "Bluetooth FIFO runtime status is stale; restart bthid_keyboard",
                json_int(raw, "sent", 0), json_int(raw, "skipped", 0));
        }
    } else if (!bt_keyboard_configured()) {
        /* Not an error: the runtime only runs on a hub that has a keyboard
           target, and this one has none yet. The same state the idle runtime
           used to report, so the apps show what they always did. */
        write_bthid_missing_status(f, "no_target",
            "No Bluetooth keyboard target is set up on this hub yet. "
            "The typing helper starts when one is paired or connected.", 0, 0);
    } else {
        write_bthid_missing_status(f, "missing", "Bluetooth FIFO runtime is not running", 0, 0);
    }
    fclose(f);
}

void render_bluetooth_call_json(int fd, const struct request *req) {
    char action[32], type[40], bdaddr[32], pin[24], code[MAX_BT_SEQUENCE_BODY], name[64], timeout_text[24], gap_text[24];
    char params[768], reply[8192], profile_reply[2048], pair_agent_reply[2048], error[256], cmd[2048], esc_name[128], *jt = NULL, *ja = NULL, *jp = NULL;
    char detected_addr[32], connection_raw[2048], profile_probe_raw[2048];
    const char *cmd_name = NULL;
    int timeout, call_timeout, gap_ms, auto_detected_addr = 0, command_rc = 0;
    int connected = 0, native_code = -1, profile_settle_ms = 0;
    FILE *f;

    form_value(req->body, "action", action, sizeof(action));
    form_value(req->body, "type", type, sizeof(type));
    form_value(req->body, "bdaddr", bdaddr, sizeof(bdaddr));
    form_value(req->body, "pin", pin, sizeof(pin));
    form_value(req->body, "code", code, sizeof(code));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "timeout", timeout_text, sizeof(timeout_text));
    form_value(req->body, "gapMs", gap_text, sizeof(gap_text));
    chomp(action);
    chomp(type);
    chomp(bdaddr);
    chomp(pin);
    chomp(code);
    chomp(name);
    if (!type[0]) strcpy(type, "btkeyboard");
    const char *bttype = bt_hal_profile(type);
    if (!name[0]) strcpy(name, "Harmony Keyboard");
    log_bt_route("request", action, type, bdaddr, NULL);
    timeout = atoi(timeout_text);
    if (timeout < 1) timeout = 2;
    if (timeout > 20) timeout = 20;
    gap_ms = atoi(gap_text);
    if (gap_ms < 15) gap_ms = 35;
    if (gap_ms > 5000) gap_ms = 5000;
    params[0] = 0;
    error[0] = 0;
    detected_addr[0] = 0;
    connection_raw[0] = 0;
    profile_probe_raw[0] = 0;

    if (strcmp(action, "adapter_status") == 0) {
        reply[0] = 0;
        run_cmd_timed("echo '--- adapter ---'; hciconfig hci0 -a 2>&1; echo; echo '--- connections ---'; hcitool con 2>&1; echo; echo '--- bluez ---'; adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; else echo 'BlueZ adapter not found'; fi", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        connected = detect_connected_bt_addr(detected_addr, sizeof(detected_addr),
            connection_raw, sizeof(connection_raw));
        if (connected) {
            connected = bt_connection_authenticated(detected_addr,
                connection_raw, sizeof(connection_raw));
        }
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"adapter_status\",\"params\":\"\",\"connected\":", f);
        fputs(connected ? "true" : "false", f);
        if (connected) {
            fputs(",\"detectedAddress\":", f);
            json_write_string(f, detected_addr);
        }
        fputs(",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "xgimi_wake") == 0) {
        char counter_text[16], dwell_text[16], wake_err[256];
        unsigned char mac[6];
        int counter_override = -1;
        int dwell_ms = XGIMI_WAKE_BURST_MS;
        form_value(req->body, "counter", counter_text, sizeof(counter_text));
        form_value(req->body, "dwellMs", dwell_text, sizeof(dwell_text));
        chomp(counter_text);
        chomp(dwell_text);
        if (counter_text[0]) {
            char *end = NULL;
            long v = strtol(counter_text, &end, 10);
            if (!end || *end || v < 0 || v > 255) {
                f = send_json_start(fd, "400 Bad Request");
                if (!f) return;
                fputs("{\"ok\":false,\"error\":\"counter must be 0..255\"}\n", f);
                fclose(f);
                return;
            }
            counter_override = (int)v;
        }
        if (dwell_text[0]) dwell_ms = atoi(dwell_text);
        if (dwell_ms < 200) dwell_ms = XGIMI_WAKE_BURST_MS;
        if (dwell_ms > 5000) dwell_ms = 5000;
        if (switch2_parse_mac(bdaddr, mac) != 0) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"invalid Bluetooth address for xgimi_wake\"}\n", f);
            fclose(f);
            return;
        }
        wake_err[0] = 0;
        if (xgimi_execute_wake_burst(mac, counter_override, dwell_ms, wake_err, sizeof(wake_err)) != 0) {
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"action\":\"xgimi_wake\",\"error\":", f);
            json_write_string(f, wake_err[0] ? wake_err : "XGIMI BLE wake burst failed");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":\"xgimi_wake\",\"bdaddr\":", f);
        json_write_string(f, bdaddr);
        fprintf(f, ",\"dwellMs\":%d}\n", dwell_ms);
        fclose(f);
        return;
    } else if (strcmp(action, "pairing_on") == 0) {
        if (!safe_bt_name(name) || !bt_type_allowed(type)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"invalid Bluetooth display name or keyboard type\"}\n", f);
            fclose(f);
            return;
        }
        shell_escape_single(name, esc_name, sizeof(esc_name));
        snprintf(cmd, sizeof(cmd),
            "echo '--- preparing keyboard adapter ---'; "
            "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); "
            "if [ -n \"$adapter\" ]; then "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; "
            "fi; "
            "hciconfig hci0 up 2>&1; "
            "hciconfig hci0 name '%s' 2>&1; "
            "hciconfig hci0 class 0x002540 2>&1; "
            "hciconfig hci0 pscan 2>&1",
            esc_name);
        reply[0] = 0;
        command_rc = run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        /* A hub with no keyboard target yet started neither helper at boot:
           pairing is what starts them, with no restart. */
        ensure_bt_keyboard_runtime();
        snprintf(params, sizeof(params), "{\"type\":\"%s\"}", bttype);
        profile_reply[0] = 0;
        if (command_rc == 0) {
            command_rc = run_hal_json("bthid.connect", params, 4, profile_reply, sizeof(profile_reply));
        }
        native_code = bt_native_code(profile_reply);
        if (command_rc != 0 || native_code != 200) {
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Harmony could not register the selected Bluetooth HID profile before pairing\",\"profile\":", f);
            json_write_string(f, type);
            fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
            fputs(",\"responseRaw\":", f); json_write_string(f, profile_reply[0] ? profile_reply : reply);
            fputs("}\n", f);
            fclose(f);
            return;
        }
        pair_agent_reply[0] = 0;
        if (start_bt_pair_agent(type, pair_agent_reply,
                sizeof(pair_agent_reply)) != 0) {
            run_cmd_timed("hciconfig hci0 pscan 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Local Bluetooth pairing helper could not start\",\"profile\":", f);
            json_write_string(f, type);
            fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
            fputs(",\"profileResponse\":", f); json_write_string(f, profile_reply);
            fputs(",\"responseRaw\":", f);
            json_write_string(f, pair_agent_reply[0] ? pair_agent_reply : "pairing helper exited during startup");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        usleep(750000);
        profile_settle_ms = 1750;
        profile_probe_raw[0] = 0;
        run_cmd_timed("hcitool con 2>&1", profile_probe_raw, sizeof(profile_probe_raw), BT_CMD_TIMEOUT_MS);
        save_bthid_profile(type);
        snprintf(cmd, sizeof(cmd),
            "echo '--- enabling keyboard pairing mode ---'; "
            "hciconfig hci0 name '%s' 2>&1; "
            "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); "
            "if [ -n \"$adapter\" ]; then "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Pairable variant:boolean:true 2>&1; "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:true 2>&1; "
            "fi; "
            "hciconfig hci0 piscan 2>&1; "
            "echo; echo '--- adapter ---'; hciconfig hci0 -a 2>&1; "
            "echo; echo '--- bluez ---'; if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; fi",
            esc_name);
        reply[0] = 0;
        command_rc = run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        if (command_rc != 0) {
            stop_bt_pair_agent();
            run_cmd_timed("hciconfig hci0 pscan 2>&1", profile_probe_raw,
                sizeof(profile_probe_raw), BT_CMD_TIMEOUT_MS);
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Bluetooth adapter could not enter pairing mode\",\"responseRaw\":", f);
            json_write_string(f, reply[0] ? reply : "no response");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"pairing_on\",\"params\":", f); json_write_string(f, name);
        fputs(",\"profile\":", f); json_write_string(f, type);
        fputs(",\"profileRegistered\":true,\"profileSettled\":true,\"profileSettleMs\":", f);
        fprintf(f, "%d", profile_settle_ms);
        fputs(",\"pairAgent\":true,\"connected\":false,\"profileResponse\":", f);
        json_write_string(f, profile_reply);
        fputs(",\"pairAgentResponse\":", f);
        json_write_string(f, pair_agent_reply[0] ? pair_agent_reply : "local pairing helper running");
        fputs(",\"profileProbeRaw\":", f);
        json_write_string(f, profile_probe_raw[0] ? profile_probe_raw : "Connections:\n");
        fputs(",\"responseRaw\":", f); json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "pairing_off") == 0) {
        stop_bt_pair_agent();
        reply[0] = 0;
        run_cmd_timed("echo '--- disabling discoverable mode ---'; adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; fi; hciconfig hci0 pscan 2>&1; echo; echo '--- adapter ---'; hciconfig hci0 -a 2>&1; echo; echo '--- bluez ---'; if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; fi", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"pairing_off\",\"params\":\"\",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "scan") == 0) {
        cmd_name = "bt.lediscovery";
        snprintf(params, sizeof(params), "{\"timeout\":%d}", timeout);
        call_timeout = timeout + 3;
    } else if (strcmp(action, "classic_scan") == 0) {
        reply[0] = 0;
        run_cmd_timed("hcitool scan 2>&1", reply, sizeof(reply), BT_SCAN_TIMEOUT_MS);
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"hcitool scan\",\"params\":\"\",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else {
        if (!bt_type_allowed(type)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"unsupported Bluetooth HID type\"}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "status") == 0) {
            if (bdaddr[0] && !safe_bt_addr(bdaddr)) {
                f = send_json_start(fd, "400 Bad Request");
                if (!f) return;
                fputs("{\"ok\":false,\"error\":\"invalid Bluetooth address\"}\n", f);
                fclose(f);
                return;
            }
            if (bdaddr[0]) {
                connected = bt_connection_authenticated(bdaddr,
                    connection_raw, sizeof(connection_raw));
            } else {
                int detected = detect_connected_bt_addr(
                    detected_addr, sizeof(detected_addr), connection_raw, sizeof(connection_raw));
                connected = detected && bt_connection_authenticated(detected_addr,
                    connection_raw, sizeof(connection_raw));
                if (detected) {
                    copy_text(bdaddr, sizeof(bdaddr), detected_addr);
                    auto_detected_addr = 1;
                }
            }
            f = send_json_start(fd, "200 OK");
            if (!f) return;
            fputs("{\"ok\":true,\"action\":\"status\",\"cmd\":\"hcitool con\",\"connected\":", f);
            fputs(connected ? "true" : "false", f);
            if (connected && bdaddr[0]) {
                fputs(",\"detectedAddress\":", f);
                json_write_string(f, bdaddr);
            }
            fputs(",\"responseRaw\":", f);
            json_write_string(f, connection_raw[0] ? connection_raw : "Connections:\n");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        if (!bdaddr[0] && (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0 || strcmp(action, "disconnect") == 0)) {
            auto_detected_addr = detect_connected_bt_addr(detected_addr, sizeof(detected_addr), connection_raw, sizeof(connection_raw));
            if (auto_detected_addr) copy_text(bdaddr, sizeof(bdaddr), detected_addr);
        }
        if (!bdaddr[0] && (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"no connected Bluetooth target found; pair the target, click Adapter Status, or enter the paired target address\"}\n", f);
            fclose(f);
            return;
        }
        if (!safe_bt_addr(bdaddr) || !safe_bt_pin(pin)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"invalid Bluetooth address or PIN\"}\n", f);
            fclose(f);
            return;
        }
        if ((strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) &&
            !bt_connection_authenticated(bdaddr, connection_raw, sizeof(connection_raw))) {
            f = send_json_start(fd, "409 Conflict");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Bluetooth target is not on an authenticated encrypted HID link; no report was sent\",\"connected\":false,\"responseRaw\":", f);
            json_write_string(f, connection_raw[0] ? connection_raw : "Connections:\n");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "connect") == 0) {
            ensure_bt_keyboard_runtime();
            load_bt_link_key(bdaddr);
            if (bt_connection_active(bdaddr, connection_raw,
                    sizeof(connection_raw)) &&
                !bt_connection_authenticated(bdaddr, connection_raw,
                    sizeof(connection_raw))) {
                snprintf(cmd, sizeof(cmd), "hcitool dc '%s' 2>&1", bdaddr);
                run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
                usleep(500000);
            }
        }
        jt = json_escape_alloc(bttype);
        ja = json_escape_alloc(bdaddr);
        jp = json_escape_alloc(pin);
        if (!jt || !ja || !jp) {
            free(jt); free(ja); free(jp);
            f = send_json_start(fd, "500 Internal Server Error");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"not enough memory for Bluetooth command\"}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "connect") == 0) {
            cmd_name = "bthid.connect";
            if (pin[0]) snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s,\"pin\":%s}", jt, ja, jp);
            else snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        } else if (strcmp(action, "disconnect") == 0) {
            cmd_name = "bthid.disconnect";
            snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        } else if (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) {
            cmd_name = "bthid.report";
            snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        }
        free(jt); free(ja); free(jp);
        call_timeout = 8;
    }

    if (!cmd_name) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"unknown Bluetooth action\"}\n", f);
        fclose(f);
        return;
    }

    reply[0] = 0;
    if (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) {
        char *seq = NULL, *line, *save;
        size_t seq_len = 0, seq_cap = 0;
        int sent_keys = 0;
        char report_err[160];
        if (strcmp(action, "report") == 0) {
            if (bt_sequence_add_code(code, &seq, &seq_len, &seq_cap, &sent_keys, report_err, sizeof(report_err)) != 0) {
                free(seq);
                f = send_json_start(fd, "400 Bad Request");
                if (!f) return;
                fputs("{\"ok\":false,\"error\":", f); json_write_string(f, report_err);
                fputs("}\n", f);
                fclose(f);
                return;
            }
        } else {
            line = strtok_r(code, "\n", &save);
            while (line) {
                if (bt_sequence_add_code(line, &seq, &seq_len, &seq_cap, &sent_keys, report_err, sizeof(report_err)) != 0) {
                    free(seq);
                    f = send_json_start(fd, "400 Bad Request");
                    if (!f) return;
                    fputs("{\"ok\":false,\"error\":", f); json_write_string(f, report_err);
                    fputs("}\n", f);
                    fclose(f);
                    return;
                }
                line = strtok_r(NULL, "\n", &save);
            }
        }
        if (!seq || sent_keys <= 0) {
            free(seq);
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"no Bluetooth keyboard reports to send\"}\n", f);
            fclose(f);
            return;
        }
        {
            int press_ms = bt_press_ms_for_addr(bdaddr);
            command_rc = run_hal_json_binary_sequence(cmd_name, params, seq, call_timeout, gap_ms, press_ms, reply, sizeof(reply));
            free(seq);
            {
                size_t used = strlen(reply);
                snprintf(reply + used, sizeof(reply) - used, "\nkeys=%d gapMs=%d pressMs=%d", sent_keys, gap_ms, press_ms);
            }
        }
    } else {
        command_rc = run_hal_json(cmd_name, params, call_timeout, reply, sizeof(reply));
    }
    native_code = bt_native_code(reply);
    if (command_rc == RUN_CMD_TIMED_OUT) {
        /* The radio or hal never answered. Say so instead of reporting a
           generic failure, and never let the wait run on (#288). */
        command_rc = -1;
        snprintf(error, sizeof(error),
            "%s did not answer within its time limit; the Bluetooth command was abandoned", cmd_name);
        append_reply_note(reply, sizeof(reply), "timed out: the command was killed, the hub is still serving");
        log_bt_route("timeout", action, type, bdaddr, cmd_name);
    } else if (command_rc == RUN_CMD_REFUSED) {
        /* The native HID gate refused: hal's own status did not report the
           target connected.  The Bluetooth link can be up while hal's HID
           state is not (a hal restart, a dropped interrupt channel), so say
           the reason instead of the generic failure (#574). */
        command_rc = -1;
        snprintf(error, sizeof(error),
            "Harmony's native HID link to %s is not connected; no report was sent. "
            "Connect the target again, then retry", bdaddr[0] ? bdaddr : "the target");
        log_bt_route("refused", action, type, bdaddr, cmd_name);
    } else if (command_rc == 0 && native_code != 200) {
        command_rc = -1;
        snprintf(error, sizeof(error), "Harmony HAL rejected %s (native code %d)", cmd_name, native_code);
    }
    log_bt_route("hal_reply", action, type, bdaddr, reply);
    if (command_rc == 0 && strcmp(action, "connect") == 0) {
        connected = wait_for_bt_connection(bdaddr, call_timeout, connection_raw, sizeof(connection_raw));
        if (!connected) {
            command_rc = -1;
            snprintf(error, sizeof(error),
                "Harmony accepted the connect request but no stable Bluetooth HID link formed");
            append_reply_note(reply, sizeof(reply),
                "connection verification failed: hcitool never showed a stable target link");
        } else {
            save_bthid_profile(type);
            save_bthid_target(type, bdaddr);
        }
    } else if (command_rc == 0 &&
        (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0)) {
        connected = bt_connection_authenticated(bdaddr, connection_raw,
            sizeof(connection_raw));
        save_bthid_profile(type);
        save_bthid_target(type, bdaddr);
    } else if (strcmp(action, "disconnect") == 0) {
        connected = bt_connection_active(bdaddr, connection_raw, sizeof(connection_raw));
        if (command_rc == 0 && connected) {
            command_rc = -1;
            snprintf(error, sizeof(error), "Harmony accepted disconnect but the Bluetooth link is still active");
        } else if (command_rc == 0) {
            unlink(BT_TARGET_FILE);
        }
    }
    if (command_rc != 0 && !error[0]) {
        snprintf(error, sizeof(error), "%s failed before Harmony returned a valid success response", cmd_name);
    }
    /* The link state after the call, so a report that went out and then lost
       the link (the Fire TV's "disconnecting the keyboard") is visible. */
    log_bt_route(connected ? "link_up" : "link_down", action, type, bdaddr, connection_raw);
    f = send_json_start(fd, command_rc == 0 ? "200 OK" :
        (strcmp(action, "connect") == 0 ? "409 Conflict" : "502 Bad Gateway"));
    if (!f) return;
    fputs("{\"ok\":", f); fputs(command_rc == 0 ? "true" : "false", f);
    fputs(",\"action\":", f); json_write_string(f, action);
    fputs(",\"cmd\":", f); json_write_string(f, cmd_name);
    fputs(",\"params\":", f); json_write_string(f, params);
    fputs(",\"exitCode\":", f); fprintf(f, "%d", command_rc);
    fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
    fputs(",\"connected\":", f); fputs(connected ? "true" : "false", f);
    if (error[0]) {
        fputs(",\"error\":", f);
        json_write_string(f, error);
    }
    fputs(",\"responseRaw\":", f); json_write_string(f, reply[0] ? reply : "no response");
    if (auto_detected_addr) {
        fputs(",\"detectedAddress\":", f); json_write_string(f, detected_addr);
        fputs(",\"connectionRaw\":", f); json_write_string(f, connection_raw);
    } else if (connection_raw[0]) {
        fputs(",\"connectionRaw\":", f); json_write_string(f, connection_raw);
    }
    fputs("}\n", f);
    fclose(f);
}

void handle_bt_device(int fd, const struct request *req) {
    char device_id[64], name[128], type[40], bdaddr[32], press_text[24], msg[512];
    int press_ms;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "type", type, sizeof(type));
    form_value(req->body, "bdaddr", bdaddr, sizeof(bdaddr));
    form_value(req->body, "pressMs", press_text, sizeof(press_text));
    if (!type[0]) strcpy(type, "btkeyboard");
    /* No pressMs field (older forms): -1 keeps the saved value. */
    press_ms = press_text[0] ? atoi(press_text) : -1;
    upsert_bt_device(device_id, name, type, bdaddr, press_ms, msg, sizeof(msg));
    render_page(fd, msg);
}

void handle_bt_delete_device(int fd, const struct request *req) {
    char device_id[64], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    delete_bt_device(device_id, msg, sizeof(msg));
    render_page(fd, msg);
}

void handle_bt_command(int fd, const struct request *req) {
    char device_id[64], old_name[128], name[128], delay_text[24], msg[512];
    char *script;
    int delay_ms;
    if (req->body_truncated) {
        render_page(fd, "Bluetooth script was too large.");
        return;
    }
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "oldName", old_name, sizeof(old_name));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "delayMs", delay_text, sizeof(delay_text));
    script = (char *)malloc(MAX_BT_SCRIPT_LEN);
    if (!script) {
        render_page(fd, "Not enough memory to save Bluetooth command.");
        return;
    }
    form_value(req->body, "script", script, MAX_BT_SCRIPT_LEN);
    delay_ms = atoi(delay_text);
    upsert_bt_command(device_id, old_name, name, script, delay_ms, msg, sizeof(msg));
    render_page(fd, msg);
    free(script);
}

void handle_bt_delete_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    delete_bt_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

void handle_bt_send_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[1024];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    send_bt_saved_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

void render_bt_saved_command_json(int fd, const struct request *req) {
    char device_id[64], command[128], msg[1024];
    int rc;
    FILE *f;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    rc = send_bt_saved_command(device_id, command, msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" : "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
    fputs(",\"message\":", f); json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* The saved Bluetooth devices marked "harmony" become Harmony devices: IP
   devices whose protocol posts to /api/bt-webhook on this hub, so a
   Harmony remote, the Touch and activities can use them like any other
   device. codexactivity (CommitBtDevices) owns them, separately from the
   Home Assistant devices. Each gets this fixed Android TV command set; the
   value is the key name bt_keyboard_report_hex() understands. Play and
   Pause both send Play/Pause, as Logitech's own Android TV devices do.
   Power is discrete (PowerFeature on/off, so the device can take an
   activity role): PowerOff sends Sleep, PowerOn wakes it with AC Home, and
   PowerToggle (Power) is there for a button, not for activities. */
static const struct {
    const char *name;
    const char *key;
} BT_HARMONY_COMMANDS[] = {
    {"PowerOn", "tvwake"}, {"PowerOff", "tvsleep"}, {"PowerToggle", "tvpower"},
    {"DirectionUp", "directionup"}, {"DirectionDown", "directiondown"},
    {"DirectionLeft", "directionleft"}, {"DirectionRight", "directionright"},
    {"Select", "select"}, {"Back", "tvback"}, {"Home", "tvhome"}, {"Menu", "tvmenu"},
    {"PlayPause", "playpause"}, {"Play", "playpause"}, {"Pause", "playpause"},
    {"Stop", "stop"}, {"NextTrack", "nexttrack"}, {"PreviousTrack", "previoustrack"},
    {"FastForward", "fastforward"}, {"Rewind", "rewind"},
    {"ChannelUp", "channelup"}, {"ChannelDown", "channeldown"},
    {"Mute", "mute"}, {"VolumeUp", "volumeup"}, {"VolumeDown", "volumedown"},
    {"0", "number0"}, {"1", "number1"}, {"2", "number2"}, {"3", "number3"},
    {"4", "number4"}, {"5", "number5"}, {"6", "number6"}, {"7", "number7"},
    {"8", "number8"}, {"9", "number9"},
};

/* The XGIMI remote uses a combination of HID and CONSUMER commands.
   The settings and focus buttons need specific keypress timing so these won't work for now.
   It has a special BLE wake sequence implemented like a custom script with dedicated code in ble.c */
static const struct {
    const char *name;
    const char *key;
} BT_XGIMI_HARMONY_COMMANDS[] = {
    {"PowerOn", "xgimiwake"}, {"PowerOff", "tvsleep"}, {"PowerToggle", "tvpower"},
    {"DirectionUp", "directionup"}, {"DirectionDown", "directiondown"},
    {"DirectionLeft", "directionleft"}, {"DirectionRight", "directionright"},
    {"Select", "enter"}, {"Back", "esc"}, {"Home", "achome"}, {"Menu", "home"},
    {"Settings Menu", "f8"}, {"Game Menu", "application"},
    // F6 through F9 seem to be some sort of microphone effect settings (Original, KTV, Minions, Monster)
    {"Autofocus", "f11"}, {"Manual Focus", "f4"},
    {"Input", "consumer1bc"}, {"Picture", "consumer223"},
    {"Shortcut 1", "consumer21d"}, {"Shortcut 2", "consumer21f"},
    {"Shortcut 3", "consumer221"}, {"Shortcut 4", "consumer222"},
    {"Mute", "consumer1bd"}, {"VolumeUp", "kbvolumeup"}, {"VolumeDown", "kbvolumedown"},
};
#define BT_HARMONY_MODEL "Bluetooth keyboard"
#define BT_HARMONY_MAX_COMMANDS 128

/* Transliterate UTF-8 Latin letters (Latin-1 Supplement + Latin Extended-A)
   to ASCII so accented saved-command names become readable Harmony command
   names (e.g. "Déverrouiller" -> "Deverrouiller") instead of losing letters.
   NFD combining marks (U+0300..U+036F) are dropped; dashes map to '-'; other
   non-ASCII code points become spaces so words stay separated. */
static void bt_transliterate_utf8(const char *in, char *out, size_t outlen) {
    static const char *const LATIN1[64] = {
        "A","A","A","A","A","A","AE","C",  /* C0..C7 */
        "E","E","E","E","I","I","I","I",   /* C8..CF */
        "D","N","O","O","O","O","O"," ",   /* D0..D7 */
        "O","U","U","U","U","Y","TH","ss", /* D8..DF */
        "a","a","a","a","a","a","ae","c",  /* E0..E7 */
        "e","e","e","e","i","i","i","i",   /* E8..EF */
        "d","n","o","o","o","o","o"," ",   /* F0..F7 */
        "o","u","u","u","u","y","th","y",  /* F8..FF */
    };
    static const char *const LATIN_EXT_A[128] = {
        "A","a","A","a","A","a","C","c",   /* 100..107 */
        "C","c","C","c","C","c","D","d",   /* 108..10F */
        "D","d","E","e","E","e","E","e",   /* 110..117 */
        "E","e","E","e","G","g","G","g",   /* 118..11F */
        "G","g","G","g","H","h","H","h",   /* 120..127 */
        "I","i","I","i","I","i","I","i",   /* 128..12F */
        "I","i","IJ","ij","J","j","K","k", /* 130..137 */
        "k","L","l","L","l","L","l","L",   /* 138..13F */
        "l","L","l","N","n","N","n","N",   /* 140..147 */
        "n","n","N","n","O","o","O","o",   /* 148..14F */
        "O","o","OE","oe","R","r","R","r", /* 150..157 */
        "R","r","S","s","S","s","S","s",   /* 158..15F */
        "S","s","T","t","T","t","T","t",   /* 160..167 */
        "U","u","U","u","U","u","U","u",   /* 168..16F */
        "U","u","U","u","W","w","Y","y",   /* 170..177 */
        "Y","Z","z","Z","z","Z","z","s",   /* 178..17F */
    };
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    size_t w = 0;
    if (!out || outlen == 0) return;
    while (*p && w + 1 < outlen) {
        const char *rep = NULL;
        if (*p < 0x80) {
            out[w++] = (char)*p++;
            continue;
        }
        if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            unsigned int cp = ((unsigned int)(p[0] & 0x1f) << 6) | (unsigned int)(p[1] & 0x3f);
            p += 2;
            if (cp == 0x00a0) rep = " ";
            else if (cp >= 0x00c0 && cp <= 0x00ff) rep = LATIN1[cp - 0x00c0];
            else if (cp >= 0x0100 && cp <= 0x017f) rep = LATIN_EXT_A[cp - 0x0100];
            else if (cp >= 0x0300 && cp <= 0x036f) rep = "";
            else rep = " ";
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            unsigned int cp = ((unsigned int)(p[0] & 0x0f) << 12) |
                ((unsigned int)(p[1] & 0x3f) << 6) | (unsigned int)(p[2] & 0x3f);
            p += 3;
            if (cp >= 0x2010 && cp <= 0x2015) rep = "-";
            else rep = " ";
        } else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 &&
                   (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            p += 4;
            rep = " ";
        } else {
            p++;
            rep = " ";
        }
        while (*rep && w + 1 < outlen) out[w++] = *rep++;
    }
    out[w] = 0;
}

static int bt_harmony_name_publishable(const char *raw) {
    char trans[256];
    size_t i;
    bt_transliterate_utf8(raw, trans, sizeof(trans));
    for (i = 0; trans[i]; i++) {
        if (isalnum((unsigned char)trans[i])) return 1;
    }
    return 0;
}

static int bt_harmony_is_fixed_name(const char *name) {
    size_t i;
    for (i = 0; i < sizeof(BT_HARMONY_COMMANDS) / sizeof(BT_HARMONY_COMMANDS[0]); i++) {
        if (strcasecmp(BT_HARMONY_COMMANDS[i].name, name) == 0) return 1;
    }
    for (i = 0; i < sizeof(BT_XGIMI_HARMONY_COMMANDS) / sizeof(BT_XGIMI_HARMONY_COMMANDS[0]); i++) {
        if (strcasecmp(BT_XGIMI_HARMONY_COMMANDS[i].name, name) == 0) return 1;
    }
    return 0;
}

static int bt_harmony_name_taken(const char *name, char (*used)[52], size_t used_count) {
    size_t i;
    for (i = 0; i < used_count; i++) {
        if (strcasecmp(used[i], name) == 0) return 1;
    }
    return 0;
}

static void bt_harmony_with_suffix(const char *base, const char *suffix, char *out, size_t outlen) {
    size_t slen = strlen(suffix);
    size_t max_base = slen < 48 ? 48 - slen : 0;
    size_t blen = strlen(base);
    if (blen > max_base) blen = max_base;
    while (blen > 0 && base[blen - 1] == ' ') blen--;
    if (blen + slen + 1 > outlen) {
        if (outlen > 0) out[0] = 0;
        return;
    }
    memcpy(out, base, blen);
    memcpy(out + blen, suffix, slen + 1);
}

/* Produce a unique Harmony command name matching ^[A-Za-z0-9][A-Za-z0-9 _.+-]*$
   with length <= 48, mirroring planBtHarmonyCommands() in bluetooth-model.js.
   Returns 0 on success, -1 if raw has no ASCII alphanumerics after transliteration. */
static int bt_harmony_resolve_name(const char *raw, char (*used)[52], size_t used_count, char *out, size_t outlen) {
    char trans[256], clean[256], base[52], cand[52], suffix[24];
    size_t i, w = 0, start = 0, len;
    int last_space = 0, n;
    bt_transliterate_utf8(raw, trans, sizeof(trans));
    for (i = 0; trans[i] && w + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)trans[i];
        if (isalnum(c) || c == '_' || c == '.' || c == '+' || c == '-') {
            clean[w++] = (char)c;
            last_space = 0;
        } else {
            if (!last_space) {
                clean[w++] = ' ';
                last_space = 1;
            }
        }
    }
    clean[w] = 0;
    while (clean[start] && !isalnum((unsigned char)clean[start])) start++;
    len = strlen(clean + start);
    while (len > 0 && clean[start + len - 1] == ' ') len--;
    if (len > 48) len = 48;
    while (len > 0 && clean[start + len - 1] == ' ') len--;
    if (len == 0) return -1;
    memcpy(base, clean + start, len);
    base[len] = 0;
    if (!bt_harmony_name_taken(base, used, used_count)) {
        copy_text(out, outlen, base);
        return 0;
    }
    if (bt_harmony_is_fixed_name(base)) {
        bt_harmony_with_suffix(base, " Saved", cand, sizeof(cand));
        if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
            copy_text(out, outlen, cand);
            return 0;
        }
        for (n = 2; n <= 99; n++) {
            snprintf(suffix, sizeof(suffix), " Saved %d", n);
            bt_harmony_with_suffix(base, suffix, cand, sizeof(cand));
            if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
                copy_text(out, outlen, cand);
                return 0;
            }
        }
        return -1;
    }
    for (n = 2; n <= 99; n++) {
        snprintf(suffix, sizeof(suffix), " %d", n);
        bt_harmony_with_suffix(base, suffix, cand, sizeof(cand));
        if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
            copy_text(out, outlen, cand);
            return 0;
        }
    }
    return -1;
}

/* Value for a saved Bluetooth script command: "saved" + lowercase hex of raw_name
   when <= 45 UTF-8 bytes (total <= 95 <= codexactivity's 96-byte value cap), else
   "savedh" + 16-hex FNV-1a-64 + 4-hex byte length (26 alphanumeric chars). */
static void bt_harmony_encode_saved_value(const char *raw_name, char *out, size_t outlen) {
    static const char HEX[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)(raw_name ? raw_name : "");
    size_t len = strlen((const char *)p), i;
    if (!out || outlen == 0) return;
    out[0] = 0;
    if (len == 0) return;
    if (len <= 45) {
        if (5 + len * 2 + 1 > outlen) return;
        memcpy(out, "saved", 5);
        for (i = 0; i < len; i++) {
            out[5 + i * 2] = HEX[(p[i] >> 4) & 0x0f];
            out[5 + i * 2 + 1] = HEX[p[i] & 0x0f];
        }
        out[5 + len * 2] = 0;
    } else {
        uint64_t h = 0xcbf29ce484222325ULL;
        for (i = 0; i < len; i++) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001b3ULL;
        }
        snprintf(out, outlen, "savedh%016llx%04x",
            (unsigned long long)h, (unsigned)(len & 0xffff));
    }
}

static void bt_harmony_encode_command_value(const struct bt_saved_command *cmd, char *out, size_t outlen) {
    if (!out || outlen == 0) return;
    out[0] = 0;
    if (!cmd) return;
    if (cmd->id[0]) {
        snprintf(out, outlen, "savedid%s", cmd->id);
        return;
    }
    bt_harmony_encode_saved_value(cmd->name, out, outlen);
}

/* Resolve a "saved..." webhook key back to the saved command on dev.
   Sets *syntax_ok = 1 when key has valid savedid<id>, saved<hex>, or savedh<20hex> syntax. */
static const struct bt_saved_command *bt_harmony_find_saved_command(const struct bt_saved_device *dev, const char *key, int *syntax_ok) {
    int i;
    if (syntax_ok) *syntax_ok = 0;
    if (!dev || !key || strncmp(key, "saved", 5) != 0) return NULL;
    if (strncmp(key, "savedid", 7) == 0) {
        const char *id = key + 7;
        size_t idlen = strlen(id), j;
        if (idlen == 0 || idlen >= 32) return NULL;
        for (j = 0; j < idlen; j++) {
            if (!isalnum((unsigned char)id[j])) return NULL;
        }
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (dev->commands[i].id[0] && strcmp(dev->commands[i].id, id) == 0) {
                return &dev->commands[i];
            }
        }
        return NULL;
    }
    if (key[5] == 'h') {
        char expected[40];
        if (strlen(key) != 26) return NULL;
        for (i = 6; i < 26; i++) {
            if (!isxdigit((unsigned char)key[i])) return NULL;
        }
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (strlen(dev->commands[i].name) > 45) {
                bt_harmony_encode_saved_value(dev->commands[i].name, expected, sizeof(expected));
                if (strcasecmp(key, expected) == 0) return &dev->commands[i];
            }
            if (dev->commands[i].legacy_name[0] && strlen(dev->commands[i].legacy_name) > 45) {
                bt_harmony_encode_saved_value(dev->commands[i].legacy_name, expected, sizeof(expected));
                if (strcasecmp(key, expected) == 0) return &dev->commands[i];
            }
        }
        return NULL;
    }
    {
        const char *hex = key + 5;
        size_t hlen = strlen(hex), j;
        char decoded[128];
        if (hlen < 2 || (hlen & 1) != 0 || hlen / 2 >= sizeof(decoded)) return NULL;
        for (j = 0; j < hlen; j += 2) {
            int hi = hexval(hex[j]), lo = hexval(hex[j + 1]);
            if (hi < 0 || lo < 0) return NULL;
            decoded[j / 2] = (char)((hi << 4) | lo);
        }
        decoded[hlen / 2] = 0;
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (strcmp(dev->commands[i].name, decoded) == 0 ||
                (dev->commands[i].legacy_name[0] && strcmp(dev->commands[i].legacy_name, decoded) == 0)) {
                return &dev->commands[i];
            }
        }
        return NULL;
    }
}

/* Match retainedCommands by saved-device entity and Harmony token, rather than
   by a display name that may have been transliterated or disambiguated. */
static int bt_harmony_reply_retains(const char *reply, const struct bt_saved_device *dev,
        const struct bt_saved_command *cmd, int *valid) {
    const char *key, *arr, *arr_end, *pos;
    char wanted[104], legacy[104];
    *valid = 1;
    wanted[0] = 0;
    legacy[0] = 0;
    bt_harmony_encode_command_value(cmd, wanted, sizeof(wanted));
    if (cmd->legacy_name[0]) {
        bt_harmony_encode_saved_value(cmd->legacy_name, legacy, sizeof(legacy));
    }
    key = strstr(reply, "\"retainedCommands\"");
    if (!key) return 0;
    arr = strchr(key, '[');
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) {
        *valid = 0;
        return 0;
    }
    pos = arr + 1;
    while ((pos = strchr(pos, '{')) != NULL && pos < arr_end) {
        const char *end = find_matching_json(pos, '{', '}');
        char entity[48], value[104];
        if (!end || end > arr_end) {
            *valid = 0;
            return 0;
        }
        entity[0] = 0;
        value[0] = 0;
        json_string_range(pos, end, "entity", entity, sizeof(entity));
        json_string_range(pos, end, "value", value, sizeof(value));
        if (!entity[0] || !value[0]) {
            *valid = 0;
            return 0;
        }
        if (strcmp(entity, dev->id) == 0 &&
            ((wanted[0] && strcmp(value, wanted) == 0) ||
             (legacy[0] && strcmp(value, legacy) == 0))) {
            return 1;
        }
        pos = end + 1;
    }
    return 0;
}

/* A successful writer response lists every referenced retained token. Remove
   hidden records it no longer lists; never erase one on a malformed response. */
static int bt_harmony_cleanup_retained(struct bt_inventory *inv, const char *reply) {
    int i, j, changed = 0;
    if (!inv || !reply || reply[0] != '{') return -1;
    for (i = 0; i < inv->device_count; i++) {
        struct bt_saved_device *dev = &inv->devices[i];
        int kept = 0;
        for (j = 0; j < dev->command_count; j++) {
            struct bt_saved_command *cmd = &dev->commands[j];
            int valid = 1;
            if (cmd->retained && !bt_harmony_reply_retains(reply, dev, cmd, &valid)) {
                if (!valid) return -1;
                changed++;
                continue;
            }
            if (kept != j) dev->commands[kept] = *cmd;
            kept++;
        }
        dev->command_count = kept;
    }
    return changed;
}

/* {"devices":[...]} for every saved btkeyboard / btkeyboard-xgimi device marked harmony. */
static char *bt_harmony_set_json(const struct bt_inventory *inv) {
    char *out;
    char (*used_names)[52];
    size_t cap = 512, used = 0;
    size_t fixed_count = sizeof(BT_HARMONY_COMMANDS) / sizeof(BT_HARMONY_COMMANDS[0]);
    size_t fixed_count_xgimi = sizeof(BT_XGIMI_HARMONY_COMMANDS) / sizeof(BT_XGIMI_HARMONY_COMMANDS[0]);
    int i, k, first = 1;
    size_t j;
    for (i = 0; i < inv->device_count; i++) {
        const size_t dev_fixed_count = strcmp(inv->devices[i].type, "btkeyboard-xgimi") == 0 ? fixed_count_xgimi : fixed_count;
        /* escaped id and name (<= 6 bytes per char) plus fixed and saved commands */
        cap += 2048 + dev_fixed_count * 64 + (size_t)inv->devices[i].command_count * 256;
    }
    out = (char *)malloc(cap);
    used_names = (char (*)[52])calloc(BT_HARMONY_MAX_COMMANDS, sizeof(*used_names));
    if (!out || !used_names) {
        free(out);
        free(used_names);
        return NULL;
    }
    used += (size_t)snprintf(out + used, cap - used, "{\"devices\":[");
    for (i = 0; i < inv->device_count; i++) {
        const struct bt_saved_device *dev = &inv->devices[i];
        char *name, *id;
        size_t name_count = 0;
        if (!dev->harmony || !bt_harmony_can_publish_type(dev->type)) continue;
        const char *dtype;
        int is_xgimi = strcmp(dev->type, "xgimi-titan-noir") == 0;
        const size_t dev_fixed_count = is_xgimi == 0 ? fixed_count_xgimi : fixed_count;
        dtype = dev->harmony_type[0] ? dev->harmony_type : "";
        name = json_escape_alloc(dev->name);
        id = json_escape_alloc(dev->id);
        if (!name || !id) {
            free(name);
            free(id);
            free(out);
            free(used_names);
            return NULL;
        }
        used += (size_t)snprintf(out + used, cap - used,
            "%s{\"entity\":%s,\"name\":%s,\"model\":\"" BT_HARMONY_MODEL "\",",
            first ? "" : ",", id, name);
        if (dtype[0]) {
            used += (size_t)snprintf(out + used, cap - used,
                ",\"deviceType\":\"%s\"", dtype);
        }
        used += (size_t)snprintf(out + used, cap - used,
            ",\"power\":{\"on\":\"PowerOn\",\"off\":\"PowerOff\"},\"commands\":[");
        
        free(name);
        free(id);
        // Add fixed commands
        for (j = 0; j < dev_fixed_count && name_count < BT_HARMONY_MAX_COMMANDS; j++) {
            const char *cname = is_xgimi ? BT_XGIMI_HARMONY_COMMANDS[j].name : BT_HARMONY_COMMANDS[j].name;
            const char *ckey = is_xgimi ? BT_XGIMI_HARMONY_COMMANDS[j].key : BT_HARMONY_COMMANDS[j].key;
            used += (size_t)snprintf(out + used, cap - used,
                "%s{\"name\":\"%s\",\"value\":\"%s\"}", j ? "," : "",
                cname, ckey);
            copy_text(used_names[name_count++], sizeof(used_names[0]), cname);
        }
        // Add custom commands
        for (k = 0; k < dev->command_count && name_count < BT_HARMONY_MAX_COMMANDS; k++) {
            char cmd_name[52], cmd_value[104];
            if (dev->commands[k].retained) continue;
            if (bt_harmony_resolve_name(dev->commands[k].name, used_names, name_count,
                    cmd_name, sizeof(cmd_name)) != 0) {
                continue;
            }
            bt_harmony_encode_command_value(&dev->commands[k], cmd_value, sizeof(cmd_value));
            if (!cmd_value[0]) continue;
            used += (size_t)snprintf(out + used, cap - used,
                ",{\"name\":\"%s\",\"value\":\"%s\"}", cmd_name, cmd_value);
            copy_text(used_names[name_count++], sizeof(used_names[0]), cmd_name);
        }
        used += (size_t)snprintf(out + used, cap - used, "]}");
        first = 0;
    }
    snprintf(out + used, cap - used, "]}");
    free(used_names);
    return out;
}

/* Ask codexactivity to make the Bluetooth Harmony devices match inv.
   0 = the writer answered ok; reply holds its JSON answer either way. */
static int bt_harmony_commit(const struct bt_inventory *inv, int dry_run, char *reply, size_t reply_len, char *msg, size_t msg_len) {
    char request_id[96];
    char *set, *request;
    size_t request_len;
    int written, rc;
    reply[0] = 0;
    msg[0] = 0;
    set = bt_harmony_set_json(inv);
    if (!set) {
        snprintf(msg, msg_len, "not enough memory for the Bluetooth Harmony devices");
        return -1;
    }
#ifdef BT_HARMONY_TEST_HOOKS
    {
        const char *forced_reply = getenv("BT_HARMONY_TEST_REPLY");
        if (forced_reply) {
            copy_text(reply, reply_len, forced_reply);
            free(set);
            return 0;
        }
    }
#endif
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(set, strlen(set)));
    request_len = strlen(set) + strlen(request_id) + 128;
    request = (char *)malloc(request_len);
    if (!request) {
        free(set);
        snprintf(msg, msg_len, "not enough memory for the Bluetooth Harmony devices");
        return -1;
    }
    written = snprintf(request, request_len,
        "{\"id\":\"%s\",\"op\":\"CommitBtDevices\",\"dryRun\":%s,\"set\":%s}",
        request_id, dry_run ? "true" : "false", set);
    if (!dry_run) backup_resources();
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, reply_len, msg, msg_len);
    free(request);
    free(set);
    return rc;
}

/* POST /api/bt-harmony-device  deviceId, publish=1|0, dryRun=1|0, deviceType=...
   Shows a saved Bluetooth device on the Harmony side (or removes it). */
void render_bt_harmony_device_json(int fd, const struct request *req) {
    char device_id[48], publish_text[8], dry_text[8], device_type[32], previous_type[32], msg[768];
    char *reply = NULL;
    struct bt_inventory *inv = NULL;
    struct bt_saved_device *dev;
    int idx, publish, dry_run, previous, rc, cleaned = 0;
    FILE *f;
    const char *status = "200 OK";
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "publish", publish_text, sizeof(publish_text));
    form_value(req->body, "dryRun", dry_text, sizeof(dry_text));
    form_value(req->body, "deviceType", device_type, sizeof(device_type));
    publish = strcmp(publish_text, "1") == 0 || strcmp(publish_text, "true") == 0;
    dry_run = strcmp(dry_text, "1") == 0 || strcmp(dry_text, "true") == 0;
    msg[0] = 0;
    inv = (struct bt_inventory *)malloc(sizeof(*inv));
    reply = (char *)malloc(BT_HARMONY_REPLY);
    if (!inv || !reply) {
        status = "503 Service Unavailable";
        snprintf(msg, sizeof(msg), "not enough memory");
        goto fail;
    }
    if (!safe_bt_store_id(device_id)) {
        status = "400 Bad Request";
        snprintf(msg, sizeof(msg), "Invalid Bluetooth device id.");
        goto fail;
    }
    load_bt_inventory(inv);
    idx = find_bt_device_index(inv, device_id);
    if (idx < 0) {
        status = "404 Not Found";
        snprintf(msg, sizeof(msg), "Bluetooth device %s was not found.", device_id);
        goto fail;
    }
    dev = &inv->devices[idx];
    if (publish && !bt_harmony_can_publish_type(dev->type)) {
        status = "400 Bad Request";
        snprintf(msg, sizeof(msg),
            "Only the Standard keyboard (Android TV / SHIELD) and XGIMI profiles can be a Harmony device.");
        goto fail;
    }
    if (device_type[0] && !bt_harmony_device_type_allowed(device_type)) {
        status = "400 Bad Request";
        snprintf(msg, sizeof(msg), "Unsupported Harmony device type.");
        goto fail;
    }
    previous = dev->harmony;
    dev->harmony = publish;
    copy_text(previous_type, sizeof(previous_type), dev->harmony_type);
    if (device_type[0]) copy_text(dev->harmony_type, sizeof(dev->harmony_type), device_type);
    rc = bt_harmony_commit(inv, dry_run, reply, BT_HARMONY_REPLY, msg, sizeof(msg));
    if (rc == 0 && !dry_run) {
        cleaned = bt_harmony_cleanup_retained(inv, reply);
        if (cleaned < 0) cleaned = 0;
    }
    if (reply[0] != '{') {
        status = "503 Service Unavailable";
        if (!msg[0]) snprintf(msg, sizeof(msg), "The Harmony device was not saved.");
        goto fail;
    }
    if (rc == 0 && !dry_run && (previous != publish || strcmp(previous_type, dev->harmony_type) != 0 || cleaned > 0)) {
        backup_settings();
        if (save_bt_inventory(inv) != 0) {
            status = "500 Internal Server Error";
            snprintf(msg, sizeof(msg),
                "The Harmony device changed, but the saved Bluetooth device could not be updated.");
            goto fail;
        }
    }
    f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
    if (f) {
        fputs(reply, f);
        fputc('\n', f);
        fclose(f);
    }
    free(inv);
    free(reply);
    return;
fail:
    f = send_json_start(fd, status);
    if (f) {
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
    }
    free(inv);
    free(reply);
}

#ifdef BT_HARMONY_TEST_HOOKS
static pid_t bt_webhook_fork(int stage) {
    const char *fail = getenv("BT_WEBHOOK_FAIL_FORK");
    if (fail && ((stage == 1 && strcmp(fail, "outer") == 0) ||
                 (stage == 2 && strcmp(fail, "inner") == 0))) {
        errno = EAGAIN;
        return -1;
    }
    return fork();
}
#else
#define bt_webhook_fork(stage) fork()
#endif

static int bt_webhook_reconnect(const struct bt_saved_device *dev, long long deadline_ms, char *detail, size_t detail_len) {
    int reconnect_fd, rc;
    reconnect_fd = open(BT_WEBHOOK_LOCK_FILE ".reconnect", O_RDWR | O_CREAT, 0600);
    if (reconnect_fd < 0) {
        snprintf(detail, detail_len, "could not open Bluetooth reconnect lock: %s", strerror(errno));
        return -1;
    }
    for (;;) {
        if (flock(reconnect_fd, LOCK_EX | LOCK_NB) == 0) break;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            snprintf(detail, detail_len, "could not lock Bluetooth reconnect lock: %s", strerror(errno));
            close(reconnect_fd);
            return -1;
        }
        if (now_unix_ms() >= deadline_ms) {
            snprintf(detail, detail_len, "Bluetooth reconnect lock busy after ~%d s; another reconnect is still running",
                BT_RECONNECT_WAIT_MS / 1000);
            close(reconnect_fd);
            return -1;
        }
        usleep(BT_SCRIPT_POLL_US);
    }
    if (bt_connection_authenticated(dev->bdaddr, NULL, 0)) {
        rc = 0;
    } else if (now_unix_ms() >= deadline_ms) {
        snprintf(detail, detail_len, "Bluetooth reconnect lock busy after ~%d s; another reconnect is still running",
            BT_RECONNECT_WAIT_MS / 1000);
        rc = -1;
    } else {
        rc = ensure_bt_address_connection(dev->name, dev->bdaddr, dev->type, detail, detail_len);
        if (rc >= 0 && now_unix_ms() >= deadline_ms) {
            snprintf(detail, detail_len, "Bluetooth reconnect timed out after ~%d s",
                BT_RECONNECT_WAIT_MS / 1000);
            rc = -1;
        }
    }
    close(reconnect_fd);
    return rc;
}

static void bt_webhook_execute(const struct bt_saved_device *dev, const struct bt_saved_command *saved_cmd, const char *key, struct bt_script_lock *script_lock) {
    char detail[512], reply[4096];
    int rc;
    long long reconnect_deadline = 0;
    detail[0] = 0;
    reply[0] = 0;

    // A wake command (similar to switch2) does not require the device to be awake and available to connect to
    if (strcasecmp(key, "xgimiwake") == 0 || (saved_cmd && bt_script_starts_with_wake(saved_cmd->script))) {
        rc = run_bt_saved_script(dev->type, dev->bdaddr,
            saved_cmd ? saved_cmd->script : "XGIMI_WAKE",
            saved_cmd ? saved_cmd->delay_ms : 35, dev->press_ms, reply, sizeof(reply));
    }

    else {
        /* Classify the link before taking the script lock and recheck at send
        * time. A reconnecting ticket does not block ready followers and
        * rejoins at the back once connected. */
        for (;;) {
            if (bt_connection_authenticated(dev->bdaddr, NULL, 0)) {
                rc = 0;
            } else {
                if (reconnect_deadline == 0) {
                    reconnect_deadline = now_unix_ms() + (long long)BT_RECONNECT_WAIT_MS;
                }
                if (now_unix_ms() >= reconnect_deadline) {
                    snprintf(detail, sizeof(detail), "Bluetooth reconnect timed out after ~%d s",
                        BT_RECONNECT_WAIT_MS / 1000);
                    rc = -1;
                } else if (bt_script_mark_state(script_lock, 'R', detail, sizeof(detail)) < 0) {
                    rc = -1;
                } else {
                    rc = bt_webhook_reconnect(dev, reconnect_deadline, detail, sizeof(detail));
                }
            }
            if (rc >= 0 && bt_script_mark_state(script_lock, 'S', detail, sizeof(detail)) < 0) rc = -1;
            if (rc < 0) {
                fprintf(stderr, "bt-webhook device=%s command=%s result=failed %s\n",
                    dev->id, saved_cmd ? saved_cmd->name : key, detail);
                bt_script_lock_release(script_lock);
                return;
            }
            if (bt_script_wait_turn(script_lock, detail, sizeof(detail)) < 0) {
                fprintf(stderr, "bt-webhook device=%s command=%s result=failed %s\n",
                    dev->id, saved_cmd ? saved_cmd->name : key, detail);
                return;
            }
            if (bt_connection_authenticated(dev->bdaddr, NULL, 0)) break;
            close(script_lock->exec_fd);
            script_lock->exec_fd = -1;
        }
        
        if (saved_cmd) {
            rc = run_bt_saved_script(dev->type, dev->bdaddr, saved_cmd->script, saved_cmd->delay_ms, dev->press_ms, reply, sizeof(reply));
        } else {
            rc = run_bt_saved_script(dev->type, dev->bdaddr, key, 35, dev->press_ms, reply, sizeof(reply));
        }
    }
    fprintf(stderr, "bt-webhook device=%s command=%s result=%s %s%s\n",
        dev->id, saved_cmd ? saved_cmd->name : key, rc >= 0 ? "sent" : "failed", detail,
        rc < 0 && reply[0] ? reply : "");
    bt_script_lock_release(script_lock);
}

/* POST /api/bt-webhook  {"device":"bt_...","command":"tvhome" | "saved..."}
   Called by the Harmony engine for the Bluetooth Harmony devices (their
   protocol, see codexactivity). It launches a detached worker first and
   verifies the handoff over a pipe before answering 200 queued, so a failed
   fork is reported as 503 instead of a false success. The worker serializes
   ready scripts with flock in arrival order via the script ticket queue;
   reconnecting tickets do not block ready followers. */
void render_bt_webhook_json(int fd, const struct request *req) {
    char device_id[48], key[128], press[96], release[32], err[256];
    struct bt_inventory *inv = NULL;
    const struct bt_saved_device *dev = NULL;
    const struct bt_saved_command *saved_cmd = NULL;
    const char *problem = NULL;
    const char *status = "200 OK";
    struct bt_script_lock script_lock;
    int idx;
    size_t i;
    pid_t pid;
    FILE *f;
    script_lock.exec_fd = -1;
    script_lock.ticket_fd = -1;
    script_lock.seq = 0;
    script_lock.state = 'P';
    device_id[0] = 0;
    key[0] = 0;
    if (req->body) {
        json_string(req->body, "device", device_id, sizeof(device_id));
        json_string(req->body, "command", key, sizeof(key));
    }
    inv = (struct bt_inventory *)malloc(sizeof(*inv));
    /* Key names and saved-script tokens are strictly alphanumeric. */
    for (i = 0; key[i]; i++) {
        if (!isalnum((unsigned char)key[i])) {
            key[0] = 0;
            break;
        }
    }
    if (!inv) {
        status = "503 Service Unavailable";
        problem = "not enough memory";
    } else if (!safe_bt_store_id(device_id) || !key[0]) {
        status = "400 Bad Request";
        problem = "body must name a saved Bluetooth device and a key";
    } else {
        load_bt_inventory(inv);
        idx = find_bt_device_index(inv, device_id);
        if (idx < 0 || !inv->devices[idx].harmony) {
            status = "404 Not Found";
            problem = "no Harmony device for this saved Bluetooth device";
        } else if (strncmp(key, "saved", 5) == 0) {
            int syntax_ok = 0;
            saved_cmd = bt_harmony_find_saved_command(&inv->devices[idx], key, &syntax_ok);
            if (!syntax_ok) {
                status = "400 Bad Request";
                problem = "invalid saved Bluetooth command key";
            } else if (!saved_cmd) {
                status = "404 Not Found";
                problem = "saved Bluetooth command was not found";
            } else if (!safe_bt_script_text(saved_cmd->script)) {
                status = "400 Bad Request";
                problem = "saved Bluetooth script is empty or invalid";
            } else {
                dev = &inv->devices[idx];
            }
        } else if (strcasecmp(key, "xgimiwake") == 0) {
            dev = &inv->devices[idx];
        } else if (bt_keyboard_report_hex(key, press, sizeof(press), release,
                       sizeof(release), err, sizeof(err)) != 0) {
            status = "400 Bad Request";
            problem = err;
        } else {
            dev = &inv->devices[idx];
        }
    }
    if (dev) {
        int handoff[2];
        /* Take this script's ticket here, in arrival order, before the
         * worker exists - so the order scripts run in is the order
         * they were posted, never the order detached workers happen
         * to be scheduled in. Every failure below gives the ticket
         * back; on success the worker inherits the ticket fd. */
        if (bt_script_take_ticket(&script_lock, err, sizeof(err)) < 0) {
            status = "503 Service Unavailable";
            problem = err;
        } else if (pipe(handoff) < 0) {
            status = "503 Service Unavailable";
            problem = "failed to prepare Bluetooth worker";
            bt_script_lock_release(&script_lock);
        } else {
            pid = bt_webhook_fork(1);
            if (pid < 0) {
                close(handoff[0]);
                close(handoff[1]);
                status = "503 Service Unavailable";
                problem = "failed to start Bluetooth worker";
                bt_script_lock_release(&script_lock);
            } else if (pid == 0) {
                pid_t worker;
                close(handoff[0]);
                worker = bt_webhook_fork(2);
                if (worker < 0) {
                    char fail_mark = 'E';
                    ssize_t wr = write(handoff[1], &fail_mark, 1);
                    (void)wr;
                    close(handoff[1]);
                    _exit(1);
                }
                if (worker > 0) {
                    char ok_mark = 'K';
                    ssize_t wr = write(handoff[1], &ok_mark, 1);
                    (void)wr;
                    close(handoff[1]);
                    _exit(0);
                }
                close(handoff[1]);
                setsid();
                {
                    int close_fd;
                    /* Keep the ticket fd: it carries this script's
                     * place in the queue across the forks. */
                    for (close_fd = 3; close_fd < 256; close_fd++) {
                        if (close_fd != script_lock.ticket_fd) close(close_fd);
                    }
                }
                bt_webhook_execute(dev, saved_cmd, key, &script_lock);
                free(inv);
                _exit(0);
            } else {
                char mark = 0;
                ssize_t got;
                close(handoff[1]);
                do {
                    got = read(handoff[0], &mark, 1);
                } while (got < 0 && errno == EINTR);
                close(handoff[0]);
                while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
                if (got != 1 || mark != 'K') {
                    status = "503 Service Unavailable";
                    problem = "failed to start Bluetooth worker";
                    bt_script_lock_release(&script_lock);
                } else {
                    /* The detached worker owns the ticket now. Closing
                     * our duplicate fd does not drop its flock (see
                     * the queue note above), and the ticket file must
                     * stay until the worker gives it up. */
                    close(script_lock.ticket_fd);
                    script_lock.ticket_fd = -1;
                }
            }
        }
    }
    f = send_json_start(fd, status);
    if (f) {
        if (problem) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, problem);
            fputs("}\n", f);
        } else {
            fputs("{\"ok\":true,\"queued\":true}\n", f);
        }
        fclose(f);
    }
    free(inv);
}

