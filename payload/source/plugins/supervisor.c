#define _GNU_SOURCE
#include "wire.h"
#include "proto.h"
#include "package.h"
#include "store.h"
#include "vault.h"
#include "broker.h"
#include "supervisor.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define QUEUE_SIZE 12
#define MAX_INFLIGHT 8
#define MAX_TX_FRAMES 16
#define MAX_CTL_CLIENTS 16
#define MAX_HOLDS 4
#define HELLO_MS 1200
#define HEALTH_INTERVAL_MS 1000
#define RESPONSE_MS 450
#define CTL_DEFAULT_MS 2500
#define STOP_MS 150
#define STABLE_MS 60000
#define MAX_CRASHES 5
/* A quarantined plugin is retried this often, so a repaired slot recovers
   without a reinstall while a permanently broken one costs one fork a minute. */
#define QUARANTINE_RETRY_MS 60000
#define MAX_CRASH_COUNT 1000
#define FIRST_UID 20000
#define DEVICE_STATES 12
#define STATE_TTL_MS 30000
#define STATE_SIZE 1024

#ifndef PR_CAP_AMBIENT
#define PR_CAP_AMBIENT 47
#define PR_CAP_AMBIENT_IS_SET 1
#define PR_CAP_AMBIENT_RAISE 2
#endif

enum call { NONE = 0, HELLO, HEALTH, SEND, CTL, STOP };

struct device_state {
    char id[PLUGIN_ID_SIZE], revision[PLUGIN_ID_SIZE];
    char snapshot[STATE_SIZE];
    uint64_t time, updated;
    unsigned serial;
    const char *outcome;
};

struct rpc_slot {
    unsigned seq;
    enum call kind;
    uint64_t due;
    int ctl_idx;
    struct device_state *delivery;
};

struct tx_msg {
    size_t off, len;
    char *data;
};

struct hold_lease {
    char device[PLUGIN_ID_SIZE];
    char command[PLUGIN_COMMAND_SIZE];
    uint64_t expires_at;
};

struct worker {
    char id[PLUGIN_ID_SIZE];
    unsigned generation;
    unsigned minor;
    int radio;
    pid_t pid;
    int fd;
    unsigned seq;
    uint64_t started, next_health, restart_at;
    unsigned crashes;
    int ready, stopping, migrated_checked;
    struct plugin_frame input;
    struct plugin_command queue[QUEUE_SIZE];
    unsigned first, count;
    unsigned sent, dropped, expired, failed;
    struct tx_msg tx[MAX_TX_FRAMES];
    unsigned tx_head, tx_count;
    struct rpc_slot inflight[MAX_INFLIGHT];
    struct device_state state[DEVICE_STATES];
    struct hold_lease holds[MAX_HOLDS];
    struct plugin_wol_limiter wol_lim;
};

struct ctl_client {
    int fd;
    uint64_t expires;
    struct plugin_frame input;
    char *out;
    size_t out_off, out_len;
    int waiting;
    unsigned worker_idx;
    unsigned seq;
};

static struct device_state *state_of(struct worker *w, const char *id, int create)
{
    struct device_state *victim = NULL;
    for (unsigned i = 0; i < DEVICE_STATES; i++) {
        struct device_state *state = &w->state[i];
        if (!strcmp(state->id, id)) return state;
        if (!state->id[0]) {
            victim = state;
            break;
        }
        if (!victim || state->updated < victim->updated) victim = state;
    }
    if (!create || !victim) return NULL;
    if (strcmp(victim->id, id) != 0) memset(victim, 0, sizeof(*victim));
    snprintf(victim->id, sizeof(victim->id), "%s", id);
    return victim;
}

static int runtime_executable(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0 && S_ISREG(st.st_mode) &&
        st.st_uid == 0 && (st.st_mode & 07777) == 0555 && st.st_nlink == 1;
}

static void close_other_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) _exit(125);
    int keep = dirfd(dir);
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        char *end;
        long fd = strtol(entry->d_name, &end, 10);
        if (entry->d_name[0] && !*end && fd > 3 && fd != keep) close((int)fd);
    }
    closedir(dir);
}

static int limit(int resource, rlim_t value)
{
    struct rlimit cap = {value, value};
    return setrlimit(resource, &cap) == 0;
}

static int manifest_capability(const char *jail, const char *wanted)
{
    char path[320];
    if (snprintf(path, sizeof(path), "%s/manifest.json", jail) >= (int)sizeof(path)) return 0;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    unsigned char *text = malloc(PLUGIN_MANIFEST_MAX + 1);
    size_t used = 0;
    if (text) {
        while (used < PLUGIN_MANIFEST_MAX) {
            ssize_t got = read(fd, text + used, PLUGIN_MANIFEST_MAX - used);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) break;
            used += (size_t)got;
        }
    }
    close(fd);
    int found = 0;
    struct semantic_json_doc doc;
    if (text && used > 0 && used <= PLUGIN_MANIFEST_MAX && plugin_json(&doc, (const char *)text, used)) {
        int caps = plugin_field(&doc, 0, "capabilities");
        if (plugin_json_type(&doc, caps, SEMANTIC_JSON_ARRAY)) {
            for (int cap = doc.nodes[caps].first_child; cap >= 0; cap = doc.nodes[cap].next_sibling) {
                if (plugin_json_eq(&doc, cap, SEMANTIC_JSON_STRING, wanted)) {
                    found = 1;
                    break;
                }
            }
        }
        free(doc.nodes);
    }
    free(text);
    return found;
}

static int apply_radio_capability(int radio)
{
    if (!radio) return 1;
    struct __user_cap_header_struct header;
    struct __user_cap_data_struct data[2];
    memset(&header, 0, sizeof(header));
    memset(data, 0, sizeof(data));
    header.version = _LINUX_CAPABILITY_VERSION_3;
    unsigned word = CAP_NET_RAW / 32;
    uint32_t mask = (uint32_t)1U << (CAP_NET_RAW % 32);
    data[word].effective = mask;
    data[word].permitted = mask;
    data[word].inheritable = mask;
    if (syscall(SYS_capset, &header, data) < 0) return 0;
    return prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_NET_RAW, 0, 0) == 0;
}

#ifndef PLUGIN_TEST_NO_CHROOT
static int prepare_radio_mount(const char *jail)
{
    struct stat st;
    if (lstat("/var/run/sdp", &st) < 0) return errno == ENOENT ? 0 : -1;
    if (!S_ISSOCK(st.st_mode)) return -1;
    char target[320];
    if (snprintf(target, sizeof(target), "%s/var/run/sdp", jail) >= (int)sizeof(target) ||
        lstat(target, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022)) return -1;
    if (unshare(CLONE_NEWNS) < 0 || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0 ||
        mount("/var/run/sdp", target, NULL, MS_BIND, NULL) < 0 ||
        mount(NULL, target, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY, NULL) < 0) return -1;
    return 0;
}
#endif

#ifdef PLUGIN_TEST_NO_CHROOT
/* TEST BUILDS ONLY, and only ever compiled by tools/hub-emu (see
 * tools/plugins/build_test_service.sh). qemu-user cannot execve a MIPS program
 * from inside a chroot (it re-executes its own binary by path, and /proc, both
 * gone there), and its address space limit would apply to the emulator itself.
 * So this build starts the worker in the same root, as the same user, without
 * the limits. Everything else, the sockets, the descriptors, the registry and
 * the IPC, is the production code. The shipped plugin-service never defines
 * this macro: tools/plugins/test_no_test_switch.py proves it from the binary,
 * by looking for this marker string. */
 /* The worker sees it too, so a test can tell which service started it. */
static char test_switch_marker[] = "MELODIOUS_TEST_ONLY=PLUGIN_TEST_NO_CHROOT";

static void run_worker(int fd, const char *jail, uid_t uid, pid_t parent, int radio)
{
    char path[320];
    (void)uid;
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 ||
        dup2(fd, 3) < 0 || fcntl(3, F_SETFD, 0) < 0 ||
        snprintf(path, sizeof(path), "%s/worker", jail) >= (int)sizeof(path)) _exit(125);
    close_other_fds();
    if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) < 0 || getppid() != parent ||
        !apply_radio_capability(radio)) _exit(125);
    char *const env[] = {"LANG=C", test_switch_marker, NULL};
    /* qemu-user runs a foreign binary only through binfmt_misc, which a plain
     * container does not have. Name the emulator and run the worker under it. */
    const char *emulator = getenv("MELODIOUS_TEST_EXEC_WRAPPER");
    if (emulator && emulator[0]) {
        char *const wrapped[] = {(char *)emulator, path, NULL};
        execve(emulator, wrapped, env);
    } else {
        char *const argv[] = {path, NULL};
        execve(path, argv, env);
    }
    _exit(126);
}
#else
static void run_worker(int fd, const char *jail, uid_t uid, pid_t parent, int radio)
{
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 ||
        dup2(fd, 3) < 0 || fcntl(3, F_SETFD, 0) < 0) _exit(125);
    close_other_fds();
    if ((radio && prepare_radio_mount(jail) < 0) ||
        !limit(RLIMIT_NOFILE, 24) || !limit(RLIMIT_NPROC, 1) ||
        !limit(RLIMIT_AS, 8 * 1024 * 1024) || !limit(RLIMIT_CORE, 0) ||
        !limit(RLIMIT_FSIZE, 0) || chroot(jail) < 0 || chdir("/") < 0 ||
        setgroups(0, NULL) < 0 || setgid(uid) < 0 ||
        (radio && prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0) || setuid(uid) < 0 ||
        !apply_radio_capability(radio) ||
        prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) < 0 || getppid() != parent) _exit(125);
    char *const argv[] = {"/worker", NULL};
    char *const env[] = {"LANG=C", NULL};
    execve(argv[0], argv, env);
    _exit(126);
}
#endif

static void free_ctl_client(struct ctl_client *c)
{
    if (!c) return;
    if (c->fd >= 0) close(c->fd);
    free(c->out);
    *c = (struct ctl_client){.fd = -1};
}

static int ctl_queue_reply(struct ctl_client *c, const char *json, size_t len)
{
    if (!c || c->fd < 0 || len >= PLUGIN_FRAME_MAX) return 0;
    free(c->out);
    c->out = malloc(4 + len);
    if (!c->out) return 0;
    plugin_put_u32((unsigned char *)c->out, (unsigned)len);
    memcpy(c->out + 4, json, len);
    c->out_off = 0;
    c->out_len = 4 + len;
    c->waiting = 0;
    return 1;
}

static int queue_tx_frame(struct worker *w, const char *json, size_t len)
{
    if (!w || w->fd < 0 || len == 0 || len >= PLUGIN_FRAME_MAX || w->tx_count >= MAX_TX_FRAMES) return 0;
    char *buf = malloc(4 + len);
    if (!buf) return 0;
    plugin_put_u32((unsigned char *)buf, (unsigned)len);
    memcpy(buf + 4, json, len);
    unsigned idx = (w->tx_head + w->tx_count) % MAX_TX_FRAMES;
    w->tx[idx] = (struct tx_msg){.off = 0, .len = 4 + len, .data = buf};
    w->tx_count++;
    return 1;
}

static struct rpc_slot *find_pending_kind(struct worker *w, enum call kind)
{
    for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
        if (w->inflight[i].kind == kind) return &w->inflight[i];
    }
    return NULL;
}

static struct rpc_slot *alloc_slot(struct worker *w)
{
    for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
        if (w->inflight[i].kind == NONE) return &w->inflight[i];
    }
    return NULL;
}

static int has_any_pending(const struct worker *w)
{
    for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
        if (w->inflight[i].kind != NONE) return 1;
    }
    return 0;
}

static void forget_link(struct worker *w, struct ctl_client *ctls)
{
    if (w->fd >= 0) close(w->fd);
    w->fd = -1;
    w->ready = 0;
    w->minor = 0;
    w->dropped += w->count;
    w->count = 0;
    w->first = 0;
    while (w->tx_count > 0) {
        free(w->tx[w->tx_head].data);
        w->tx[w->tx_head] = (struct tx_msg){0};
        w->tx_head = (w->tx_head + 1) % MAX_TX_FRAMES;
        w->tx_count--;
    }
    for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
        struct rpc_slot *s = &w->inflight[i];
        if (s->kind == SEND) w->failed++;
        if (s->delivery) s->delivery->outcome = "failed";
        if (s->kind == CTL && ctls && s->ctl_idx >= 0 && s->ctl_idx < MAX_CTL_CLIENTS) {
            struct ctl_client *c = &ctls[s->ctl_idx];
            if (c->fd >= 0 && c->waiting && c->seq == s->seq) {
                const char err[] = "{\"ok\":false,\"error\":{\"code\":\"worker_failed\"}}";
                ctl_queue_reply(c, err, sizeof(err) - 1);
            }
        }
        *s = (struct rpc_slot){0};
    }
    memset(w->holds, 0, sizeof(w->holds));
    plugin_frame_reset(&w->input);
}

static void retry_worker(struct worker *w, uint64_t now)
{
    if (w->crashes < MAX_CRASH_COUNT) w->crashes++;
    if (w->crashes < MAX_CRASHES)
        w->restart_at = now + (250U << (w->crashes - 1));
    else
        w->restart_at = now + QUARANTINE_RETRY_MS;
}

static void fail_worker(struct worker *w, struct ctl_client *ctls)
{
    forget_link(w, ctls);
    if (w->pid > 0) kill(w->pid, SIGKILL);
}

static int request(struct worker *w, enum call call, const char *method, const char *params,
                   uint64_t deadline, int ctl_idx, struct device_state *delivery, unsigned *seq_out)
{
    struct rpc_slot *slot = alloc_slot(w);
    if (!slot) return 0;
    if (++w->seq == 0) ++w->seq;
    size_t plen = params ? strlen(params) : 2;
    size_t cap = strlen(method) + plen + 64;
    char *frame = malloc(cap);
    if (!frame) return 0;
    int n = snprintf(frame, cap, "{\"id\":%u,\"method\":\"%s\",\"params\":%s}",
                     w->seq, method, params ? params : "{}");
    int ok = n > 0 && (size_t)n < cap && queue_tx_frame(w, frame, (size_t)n);
    free(frame);
    if (!ok) return 0;
    *slot = (struct rpc_slot){
        .seq = w->seq,
        .kind = call,
        .due = deadline,
        .ctl_idx = ctl_idx,
        .delivery = delivery,
    };
    if (seq_out) *seq_out = w->seq;
    return 1;
}

static int launch_worker(struct worker *w, unsigned index, const char *jail, uint64_t now)
{
    char path[256];
    if (snprintf(path, sizeof(path), "%s/worker", jail) >= (int)sizeof(path) ||
        !plugin_runtime_dir(jail) ||
        !runtime_executable(path)) return 0;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) return 0;
    w->radio = manifest_capability(jail, "radio");
    pid_t parent = getpid();
    pid_t child = plugin_nonblock(pair[0]) ? fork() : -1;
    if (child == 0) run_worker(pair[1], jail, FIRST_UID + index, parent, w->radio);
    close(pair[1]);
    if (child < 0) {
        close(pair[0]);
        return 0;
    }
    w->pid = child;
    w->fd = pair[0];
    w->started = now;
    char entropy[65], params[256];
    plugin_entropy_hex(entropy);
    snprintf(params, sizeof(params),
             "{\"major\":1,\"minMinor\":0,\"maxMinor\":%u,\"entropy\":\"%s\"}",
             PLUGIN_PROTOCOL_MAX_MINOR, entropy);
    return request(w, HELLO, "hello", params, now + HELLO_MS, -1, NULL, NULL);
}

static int start_worker(struct worker *w, unsigned index, const char *root, uint64_t now)
{
    char slots[256], owner[256], jail[256];
    return snprintf(slots, sizeof(slots), "%s/slots", root) < (int)sizeof(slots) &&
        snprintf(owner, sizeof(owner), "%s/%s", slots, w->id) < (int)sizeof(owner) &&
        snprintf(jail, sizeof(jail), "%s/%u", owner, w->generation) < (int)sizeof(jail) &&
        plugin_runtime_dir(root) && plugin_runtime_dir(slots) && plugin_runtime_dir(owner) &&
        launch_worker(w, index, jail, now);
}

static void record_state(struct worker *w, const struct semantic_json_doc *doc, int params, uint64_t now)
{
    char id[PLUGIN_ID_SIZE], snapshot[STATE_SIZE], txt[128];
    if (!plugin_json_id(doc, plugin_field(doc, params, "deviceId"), id, 0)) return;
    struct device_state *state = state_of(w, id, 1);
    if (!state) return;
    int reachable = plugin_field(doc, params, "reachable");
    if (!plugin_json_type(doc, reachable, SEMANTIC_JSON_TRUE) &&
        !plugin_json_type(doc, reachable, SEMANTIC_JSON_FALSE)) return;
    size_t used = 0;
    int is_reach = plugin_json_type(doc, reachable, SEMANTIC_JSON_TRUE);
    if (plugin_buf_printf(snapshot, sizeof(snapshot), &used, "{\"reachable\":%s",
                          is_reach ? "true" : "false") != 0) return;

    int fresh_node = plugin_field(doc, params, "fresh");
    if (plugin_json_type(doc, fresh_node, SEMANTIC_JSON_TRUE) ||
        plugin_json_type(doc, fresh_node, SEMANTIC_JSON_FALSE)) {
        plugin_buf_printf(snapshot, sizeof(snapshot), &used, ",\"fresh\":%s",
                          plugin_json_type(doc, fresh_node, SEMANTIC_JSON_TRUE) ? "true" : "false");
    } else {
        plugin_buf_printf(snapshot, sizeof(snapshot), &used, ",\"fresh\":%s",
                          is_reach ? "true" : "false");
    }

    /* Both spellings: workers built before the lowercase-ID rule send camelCase. */
    static const char *const bool_fields[] = {"on", "mute", "muted", "paired", "connected", "quickStart", "appLinks", "app_links"};
    for (size_t i = 0; i < sizeof(bool_fields) / sizeof(*bool_fields); i++) {
        int node = plugin_field(doc, params, bool_fields[i]);
        if (plugin_json_type(doc, node, SEMANTIC_JSON_TRUE) ||
            plugin_json_type(doc, node, SEMANTIC_JSON_FALSE)) {
            plugin_buf_printf(snapshot, sizeof(snapshot), &used, ",\"%s\":%s", bool_fields[i],
                              plugin_json_type(doc, node, SEMANTIC_JSON_TRUE) ? "true" : "false");
        }
    }

    static const char *const num_fields[] = {"volume", "volume_max", "volumeMax", "level", "appCount", "keys_sent", "keysSent", "connects"};
    for (size_t i = 0; i < sizeof(num_fields) / sizeof(*num_fields); i++) {
        unsigned v = plugin_json_uint(doc, plugin_field(doc, params, num_fields[i]), 1000000U);
        if (v < 1000000U) {
            plugin_buf_printf(snapshot, sizeof(snapshot), &used, ",\"%s\":%u", num_fields[i], v);
        }
    }

    static const char *const str_fields[] = {"power", "input", "app", "vendor", "model", "host", "mac", "proto", "error", "name"};
    const char *p_raw = NULL;
    size_t plen = 0;
    if (plugin_json_raw_field(doc->text, doc->len, "params", &p_raw, &plen) == 0) {
        for (size_t i = 0; i < sizeof(str_fields) / sizeof(*str_fields); i++) {
            if (plugin_json_text(p_raw, plen, str_fields[i], txt, sizeof(txt)) == 0) {
                plugin_buf_printf(snapshot, sizeof(snapshot), &used, ",\"%s\":", str_fields[i]);
                plugin_json_append_str(snapshot, sizeof(snapshot), &used, txt);
            }
        }
    }

    if (plugin_buf_printf(snapshot, sizeof(snapshot), &used, "}") != 0) return;
    snprintf(state->snapshot, sizeof(state->snapshot), "%s", snapshot);
    state->time = state->updated = now;
    ++state->serial;
    state->outcome = "observed";
}

static void update_hold_lease(struct worker *w, const char *device, const char *command,
                              const char *phase, uint32_t lease_ms, uint64_t now)
{
    if (!device || !device[0] || !command || !command[0]) return;
    int free_i = -1, match_i = -1;
    for (int i = 0; i < MAX_HOLDS; i++) {
        if (!w->holds[i].device[0]) {
            if (free_i < 0) free_i = i;
        } else if (strcmp(w->holds[i].device, device) == 0 &&
                   strcmp(w->holds[i].command, command) == 0) {
            match_i = i;
            break;
        }
    }
    if (!phase || !phase[0] || strcmp(phase, "fire") == 0 || strcmp(phase, "release") == 0) {
        if (match_i >= 0) memset(&w->holds[match_i], 0, sizeof(w->holds[match_i]));
        return;
    }
    if (strcmp(phase, "press") == 0 || strcmp(phase, "hold") == 0) {
        int slot = match_i >= 0 ? match_i : free_i;
        if (slot < 0) slot = 0;
        uint32_t effective = lease_ms ? lease_ms : 1200;
        if (effective < 250) effective = 250;
        if (effective > 3000) effective = 3000;
        snprintf(w->holds[slot].device, sizeof(w->holds[slot].device), "%s", device);
        snprintf(w->holds[slot].command, sizeof(w->holds[slot].command), "%s", command);
        w->holds[slot].expires_at = now + effective + 250;
    }
}

static int reply_syscall_err(struct worker *w, const char *id_raw, size_t id_len, const char *code)
{
    char resp[512];
    int n = snprintf(resp, sizeof(resp), "{\"id\":%.*s,\"error\":{\"code\":\"%s\"}}",
                     (int)id_len, id_raw, code);
    return n > 0 && (size_t)n < sizeof(resp) && queue_tx_frame(w, resp, (size_t)n);
}

static int reply_syscall_ok(struct worker *w, const char *id_raw, size_t id_len, const char *result_json)
{
    size_t cap = id_len + strlen(result_json) + 32;
    char *resp = malloc(cap);
    if (!resp) return 0;
    int n = snprintf(resp, cap, "{\"id\":%.*s,\"result\":%s}", (int)id_len, id_raw, result_json);
    int ok = n > 0 && (size_t)n < cap && queue_tx_frame(w, resp, (size_t)n);
    free(resp);
    return ok;
}

static int handle_syscall(struct worker *w, const char *root, int read_only, uint64_t now)
{
    const char *id_raw = NULL, *params_raw = NULL;
    size_t id_len = 0, params_len = 0;
    char method[48];
    if (plugin_json_raw_field(w->input.text, w->input.len, "id", &id_raw, &id_len) != 0 ||
        id_len == 0 || id_len > 64 ||
        plugin_json_text(w->input.text, w->input.len, "method", method, sizeof(method)) != 0) {
        return 0;
    }
    if (plugin_json_raw_field(w->input.text, w->input.len, "params", &params_raw, &params_len) != 0) {
        params_raw = "{}";
        params_len = 2;
    }

    if (strcmp(method, "vault.get") == 0) {
        char key[80], enc[16] = "";
        if (plugin_json_text(params_raw, params_len, "key", key, sizeof(key)) != 0 ||
            !plugin_vault_key_valid(key)) {
            return reply_syscall_err(w, id_raw, id_len, "invalid_params");
        }
        (void)plugin_json_text(params_raw, params_len, "encoding", enc, sizeof(enc));
        if (!root || !w->id[0]) return reply_syscall_ok(w, id_raw, id_len, "{\"found\":false}");
        unsigned char *raw = malloc(PLUGIN_VAULT_RECORD_MAX + 1);
        if (!raw) return reply_syscall_err(w, id_raw, id_len, "internal_error");
        size_t rlen = 0;
        int rc = plugin_vault_get(root, w->id, key, raw, PLUGIN_VAULT_RECORD_MAX, &rlen);
        if (rc == -ENOENT) {
            free(raw);
            return reply_syscall_ok(w, id_raw, id_len, "{\"found\":false}");
        }
        if (rc != 0) {
            free(raw);
            return reply_syscall_err(w, id_raw, id_len, "storage_error");
        }
        raw[rlen] = '\0';
        int force_b64 = strcmp(enc, "base64") == 0 || memchr(raw, '\0', rlen) != NULL;
        if (!force_b64) {
            for (size_t i = 0; i < rlen; i++) {
                if (raw[i] < 0x20 && raw[i] != '\n' && raw[i] != '\r' && raw[i] != '\t') {
                    force_b64 = 1;
                    break;
                }
            }
        }
        size_t res_cap = rlen * 2 + 128;
        char *res = malloc(res_cap);
        if (!res) {
            free(raw);
            return reply_syscall_err(w, id_raw, id_len, "internal_error");
        }
        size_t pos = 0;
        int ok = 0;
        if (force_b64) {
            size_t bcap = ((rlen + 2) / 3) * 4 + 4;
            char *b64 = malloc(bcap);
            if (b64 && plugin_base64_encode(raw, rlen, b64, bcap) == 0) {
                ok = plugin_buf_printf(res, res_cap, &pos,
                                       "{\"found\":true,\"encoding\":\"base64\",\"data\":\"%s\"}", b64) == 0;
            }
            free(b64);
        } else {
            ok = plugin_buf_printf(res, res_cap, &pos, "{\"found\":true,\"encoding\":\"utf8\",\"data\":") == 0 &&
                 plugin_json_append_str(res, res_cap, &pos, (const char *)raw) == 0 &&
                 plugin_buf_printf(res, res_cap, &pos, "}") == 0;
        }
        free(raw);
        int sent = ok ? reply_syscall_ok(w, id_raw, id_len, res)
                      : reply_syscall_err(w, id_raw, id_len, "too_large");
        free(res);
        return sent;
    }

    if (strcmp(method, "vault.set") == 0) {
        if (read_only) return reply_syscall_err(w, id_raw, id_len, "read_only");
        char key[80], enc[16] = "utf8";
        const char *data_raw = NULL;
        size_t data_len = 0;
        if (plugin_json_text(params_raw, params_len, "key", key, sizeof(key)) != 0 ||
            !plugin_vault_key_valid(key) ||
            plugin_json_raw_field(params_raw, params_len, "data", &data_raw, &data_len) != 0) {
            return reply_syscall_err(w, id_raw, id_len, "invalid_params");
        }
        (void)plugin_json_text(params_raw, params_len, "encoding", enc, sizeof(enc));
        char *text = malloc(PLUGIN_FRAME_MAX + 1);
        if (!text) return reply_syscall_err(w, id_raw, id_len, "internal_error");
        if (plugin_json_text(params_raw, params_len, "data", text, PLUGIN_FRAME_MAX + 1) != 0) {
            free(text);
            return reply_syscall_err(w, id_raw, id_len, "invalid_params");
        }
        int rc;
        if (strcmp(enc, "base64") == 0) {
            unsigned char *bin = malloc(PLUGIN_VAULT_RECORD_MAX + 1);
            size_t blen = 0;
            if (!bin || plugin_base64_decode(text, strlen(text), bin, PLUGIN_VAULT_RECORD_MAX, &blen) != 0) {
                free(bin);
                free(text);
                return reply_syscall_err(w, id_raw, id_len, "invalid_params");
            }
            rc = plugin_vault_set(root, w->id, key, bin, blen);
            free(bin);
        } else {
            rc = plugin_vault_set(root, w->id, key, (const unsigned char *)text, strlen(text));
        }
        free(text);
        if (rc == 0) return reply_syscall_ok(w, id_raw, id_len, "{\"ok\":true}");
        if (rc == -ENOSPC) return reply_syscall_err(w, id_raw, id_len, "low_flash");
        if (rc == -EFBIG) return reply_syscall_err(w, id_raw, id_len, "quota_exceeded");
        return reply_syscall_err(w, id_raw, id_len, "storage_error");
    }

    if (strcmp(method, "vault.delete") == 0) {
        if (read_only) return reply_syscall_err(w, id_raw, id_len, "read_only");
        char key[80];
        if (plugin_json_text(params_raw, params_len, "key", key, sizeof(key)) != 0 ||
            !plugin_vault_key_valid(key)) {
            return reply_syscall_err(w, id_raw, id_len, "invalid_params");
        }
        int rc = plugin_vault_delete(root, w->id, key);
        if (rc == 0 || rc == -ENOENT) return reply_syscall_ok(w, id_raw, id_len, "{\"ok\":true}");
        return reply_syscall_err(w, id_raw, id_len, "storage_error");
    }

    if (strcmp(method, "vault.list") == 0) {
        char prefix[80] = "", arr[2048], res[2100];
        (void)plugin_json_text(params_raw, params_len, "prefix", prefix, sizeof(prefix));
        if (!root || !w->id[0]) return reply_syscall_ok(w, id_raw, id_len, "{\"keys\":[]}");
        if (plugin_vault_list(root, w->id, prefix, arr, sizeof(arr)) != 0) {
            return reply_syscall_err(w, id_raw, id_len, "too_large");
        }
        snprintf(res, sizeof(res), "{\"keys\":%s}", arr);
        return reply_syscall_ok(w, id_raw, id_len, res);
    }

    if (strcmp(method, "system.arp") == 0) {
        char ip[64], mac[18], res[96];
        if (plugin_json_text(params_raw, params_len, "ip", ip, sizeof(ip)) != 0) {
            return reply_syscall_err(w, id_raw, id_len, "invalid_params");
        }
        if (plugin_arp_lookup(ip, mac) == 0) {
            snprintf(res, sizeof(res), "{\"found\":true,\"mac\":\"%s\"}", mac);
            return reply_syscall_ok(w, id_raw, id_len, res);
        }
        return reply_syscall_ok(w, id_raw, id_len, "{\"found\":false}");
    }

    if (strcmp(method, "system.wol") == 0) {
        char mac_str[32], res[64];
        unsigned char mac[6];
        if (plugin_json_text(params_raw, params_len, "mac", mac_str, sizeof(mac_str)) != 0 ||
            plugin_parse_mac(mac_str, mac) != 0) {
            return reply_syscall_err(w, id_raw, id_len, "invalid_mac");
        }
        int sent = plugin_wol_send(&w->wol_lim, now, mac);
        if (sent == -EAGAIN) return reply_syscall_err(w, id_raw, id_len, "rate_limited");
        if (sent < 0) return reply_syscall_err(w, id_raw, id_len, "wol_failed");
        snprintf(res, sizeof(res), "{\"ok\":true,\"sent\":%d}", sent);
        return reply_syscall_ok(w, id_raw, id_len, res);
    }

    return reply_syscall_err(w, id_raw, id_len, "unsupported_method");
}

static int reply(struct worker *w, const char *root, struct ctl_client *ctls, int read_only, uint64_t now)
{
    struct semantic_json_doc doc;
    char code[PLUGIN_ID_SIZE];
    if (!plugin_json(&doc, w->input.text, w->input.len)) return 0;
    int id = plugin_field(&doc, 0, "id");
    int method = plugin_field(&doc, 0, "method");
    int result = plugin_field(&doc, 0, "result");
    int error = plugin_field(&doc, 0, "error");
    int event = plugin_field(&doc, 0, "event");
    int ok = 0;
    if (method >= 0) {
        ok = id >= 0 && result < 0 && error < 0 && event < 0;
        free(doc.nodes);
        return ok ? handle_syscall(w, root, read_only, now) : 0;
    }
    if (event >= 0) {
        /* Events never satisfy pending requests or extend response deadlines. */
        ok = w->ready && id < 0 && result < 0 && error < 0 &&
            (plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "state.changed") ||
             plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "command.outcome")) &&
            plugin_json_type(&doc, plugin_field(&doc, 0, "params"), SEMANTIC_JSON_OBJECT);
        if (ok && plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "state.changed"))
            record_state(w, &doc, plugin_field(&doc, 0, "params"), now);
        free(doc.nodes);
        return ok;
    }
    unsigned req_id = plugin_json_uint(&doc, id, 0);
    struct rpc_slot *slot = NULL;
    if (req_id > 0 && ((result < 0) != (error < 0))) {
        for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
            if (w->inflight[i].kind != NONE && w->inflight[i].seq == req_id) {
                slot = &w->inflight[i];
                break;
            }
        }
    }
    if (!slot || now >= slot->due) goto done;
    if (result >= 0 && !plugin_json_type(&doc, result, SEMANTIC_JSON_OBJECT)) goto done;
    if (error >= 0 && !plugin_json_id(&doc, plugin_field(&doc, error, "code"), code, 0)) goto done;
    switch (slot->kind) {
    case HELLO: {
        unsigned minor = plugin_json_uint(&doc, plugin_field(&doc, result, "minor"), 99);
        ok = error < 0 && plugin_json_uint(&doc, plugin_field(&doc, result, "major"), 0) == 1 &&
            minor <= PLUGIN_PROTOCOL_MAX_MINOR;
        if (ok) {
            w->minor = minor;
            w->next_health = now;
        }
        break;
    }
    case HEALTH:
        ok = error < 0 && plugin_json_type(&doc, plugin_field(&doc, result, "ready"), SEMANTIC_JSON_TRUE);
        w->ready = ok && !w->stopping;
        w->next_health = now + HEALTH_INTERVAL_MS;
        if (w->ready && !read_only && !w->migrated_checked && root) {
            w->migrated_checked = 1;
            if ((strcmp(w->id, "com.melodious.webos") == 0 ||
                 strcmp(w->id, "com.melodious.androidtv") == 0) &&
                !plugin_migration_committed(root, w->id)) {
                (void)plugin_migration_commit(root, w->id);
            }
        }
        break;
    case SEND:
        ok = error >= 0 ||
             plugin_json_eq(&doc, plugin_field(&doc, result, "outcome"), SEMANTIC_JSON_STRING, "sent") ||
             plugin_json_eq(&doc, plugin_field(&doc, result, "outcome"), SEMANTIC_JSON_STRING, "queued");
        if (!ok) break;
        if (error >= 0) w->failed++;
        else w->sent++;
        if (slot->delivery) slot->delivery->outcome = error >= 0 ? "failed" : "sent";
        break;
    case CTL:
        ok = 1;
        if (ctls && slot->ctl_idx >= 0 && slot->ctl_idx < MAX_CTL_CLIENTS) {
            struct ctl_client *c = &ctls[slot->ctl_idx];
            if (c->fd >= 0 && c->waiting && c->seq == slot->seq) {
                const char *raw_res = NULL, *raw_err = NULL;
                size_t raw_len = 0;
                if (result >= 0 &&
                    plugin_json_raw_field(w->input.text, w->input.len, "result", &raw_res, &raw_len) == 0) {
                    char *msg = malloc(raw_len + 32);
                    if (msg) {
                        int n = snprintf(msg, raw_len + 32, "{\"ok\":true,\"result\":%.*s}", (int)raw_len, raw_res);
                        if (n > 0) ctl_queue_reply(c, msg, (size_t)n);
                        free(msg);
                    }
                } else if (error >= 0 &&
                           plugin_json_raw_field(w->input.text, w->input.len, "error", &raw_err, &raw_len) == 0) {
                    char *msg = malloc(raw_len + 32);
                    if (msg) {
                        int n = snprintf(msg, raw_len + 32, "{\"ok\":false,\"error\":%.*s}", (int)raw_len, raw_err);
                        if (n > 0) ctl_queue_reply(c, msg, (size_t)n);
                        free(msg);
                    }
                }
            }
        }
        break;
    case STOP:
        ok = 1;
        break;
    case NONE:
        break;
    }
    if (ok) *slot = (struct rpc_slot){0};
done:
    free(doc.nodes);
    return ok;
}

static void exchange(struct worker *w, const char *root, struct ctl_client *ctls,
                     int read_only, short events, uint64_t now)
{
    if ((events & POLLOUT) && w->tx_count > 0) {
        struct tx_msg *msg = &w->tx[w->tx_head];
        ssize_t n = send(w->fd, msg->data + msg->off, msg->len - msg->off, 0);
        if (n > 0) {
            msg->off += (size_t)n;
            if (msg->off == msg->len) {
                free(msg->data);
                *msg = (struct tx_msg){0};
                w->tx_head = (w->tx_head + 1) % MAX_TX_FRAMES;
                w->tx_count--;
            }
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
            goto bad;
        }
    }
    if (events & POLLIN) {
        for (;;) {
            int rc = plugin_frame_read(w->fd, &w->input);
            if (rc < 0) goto bad;
            if (rc == 0) break;
            int ok = reply(w, root, ctls, read_only, now);
            plugin_frame_reset(&w->input);
            if (!ok) goto bad;
        }
    }
    if (!(events & (POLLHUP | POLLERR | POLLNVAL))) return;
bad:
    fail_worker(w, ctls);
}

static void schedule(struct worker *w, const char *root, struct ctl_client *ctls, uint64_t now)
{
    if (w->fd < 0) return;
    for (unsigned i = 0; i < MAX_INFLIGHT; i++) {
        if (w->inflight[i].kind != NONE && now >= w->inflight[i].due) {
            fail_worker(w, ctls);
            return;
        }
    }
    if (w->stopping) return;

    if (!find_pending_kind(w, HELLO) && now >= w->next_health && !find_pending_kind(w, HEALTH)) {
        (void)request(w, HEALTH, "health", "{}", now + RESPONSE_MS, -1, NULL, NULL);
        if (!w->ready) return;
    }
    if (!w->ready) return;

    for (unsigned i = 0; i < MAX_HOLDS; i++) {
        if (w->holds[i].device[0] && now >= w->holds[i].expires_at && !find_pending_kind(w, SEND)) {
            char params[512];
            size_t pos = 0;
            if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":\"%s\",\"commandId\":",
                                  w->holds[i].device) == 0 &&
                plugin_json_append_str(params, sizeof(params), &pos, w->holds[i].command) == 0 &&
                plugin_buf_printf(params, sizeof(params), &pos, ",\"phase\":\"release\",\"deadlineMs\":%u,\"configuration\":{}}",
                                  PLUGIN_COMMAND_MS) == 0) {
                (void)request(w, SEND, "send", params, now + RESPONSE_MS, -1, NULL, NULL);
            }
            memset(&w->holds[i], 0, sizeof(w->holds[i]));
            break;
        }
    }

    while (w->count && !find_pending_kind(w, SEND)) {
        struct plugin_command *cmd = &w->queue[w->first];
        w->first = (w->first + 1) % QUEUE_SIZE;
        w->count--;
        if (now >= cmd->deadline) {
            struct device_state *state = state_of(w, cmd->device, 0);
            if (state) state->outcome = "expired";
            w->expired++;
            continue;
        }
        char settings[PLUGIN_SETTINGS_MAX + 1] = "{}";
        if (cmd->revision[0] && !plugin_read_settings(root, w->id, cmd->device, cmd->revision, settings)) {
            w->failed++;
            continue;
        }
        struct device_state *state = state_of(w, cmd->device, 1);
        if (state && strcmp(state->revision, cmd->revision) != 0) {
            state->snapshot[0] = '\0';
            snprintf(state->revision, sizeof(state->revision), "%s", cmd->revision);
        }
        if (state) {
            state->updated = now;
            state->outcome = "queued";
        }
        const char *phase = cmd->phase[0] ? cmd->phase : "fire";
        char params[PLUGIN_SETTINGS_MAX + 512];
        size_t pos = 0;
        if (plugin_buf_printf(params, sizeof(params), &pos, "{\"deviceId\":\"%s\",\"commandId\":", cmd->device) == 0 &&
            plugin_json_append_str(params, sizeof(params), &pos, cmd->command) == 0 &&
            plugin_buf_printf(params, sizeof(params), &pos, ",\"phase\":\"%s\"", phase) == 0 &&
            (!cmd->lease_ms || plugin_buf_printf(params, sizeof(params), &pos, ",\"leaseMs\":%u", (unsigned)cmd->lease_ms) == 0) &&
            plugin_buf_printf(params, sizeof(params), &pos, ",\"deadlineMs\":%u,\"configuration\":%s}",
                              (unsigned)(cmd->deadline - now), settings) == 0) {
            if (request(w, SEND, "send", params, cmd->deadline, -1, state, NULL)) {
                update_hold_lease(w, cmd->device, cmd->command, phase, cmd->lease_ms, now);
            }
        }
        break;
    }
}

static void enqueue(struct worker *workers, int fd, uint64_t now)
{
    /* Limit work in a round so a full ingress mailbox cannot starve IPC. */
    for (unsigned count = 0; count < 16; count++) {
        struct plugin_command cmd;
        if (recv(fd, &cmd, sizeof(cmd), 0) != sizeof(cmd)) break;
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            struct worker *w = &workers[i];
            if (strcmp(w->id, cmd.plugin)) continue;
            if (now >= cmd.deadline) w->expired++;
            else if (!w->ready || w->count == QUEUE_SIZE) w->dropped++;
            else {
                w->queue[(w->first + w->count) % QUEUE_SIZE] = cmd;
                w->count++;
            }
            break;
        }
    }
}

static int worker_tick(struct worker *w, unsigned index, const char *root,
                       struct ctl_client *ctls, int refresh, uint64_t now)
{
    int changed = 0;
    if (w->pid > 0 && waitpid(w->pid, NULL, WNOHANG) == w->pid) {
        w->pid = 0;
        forget_link(w, ctls);
        if (!w->stopping) retry_worker(w, now);
    }
    if (w->ready && now - w->started >= STABLE_MS) w->crashes = 0;
    if (refresh) {
        char id[PLUGIN_ID_SIZE] = "";
        unsigned generation = 0, previous = 0;
        plugin_read_record(root, index, id, &generation, &previous);
        if (strcmp(w->id, id) || w->generation != generation) {
            changed = 1;
            if (w->pid > 0) {
                w->stopping = 1;
                fail_worker(w, ctls);
                return changed;
            }
            *w = (struct worker){.fd = -1, .generation = generation};
            snprintf(w->id, sizeof(w->id), "%s", id);
        } else if (!w->pid && w->stopping) {
            /* A stop an earlier refresh asked for is complete (the worker is reaped), and this
               refresh finds the very same plugin installed again: it was removed and put back at
               the same generation between two refreshes, so there is no change to act on. A flag
               left set would keep it stopped for good. Only the refresh may decide this: a stop
               must hold until the registry has been read again, or a removed plugin's worker
               would be started once more before the removal is noticed. */
            w->stopping = 0;
            w->restart_at = now;
        }
    }
    if (w->id[0] && !w->pid && !w->stopping && now >= w->restart_at &&
        !start_worker(w, index, root, now)) retry_worker(w, now);
    schedule(w, root, ctls, now);
    return changed;
}

static int unix_listener(const char *path, int backlog)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (!path || strlen(path) >= sizeof(addr.sun_path)) return -1;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    mode_t old = umask(0177);
    unlink(path);
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    umask(old);
    if (rc == 0 && plugin_nonblock(fd) && listen(fd, backlog) == 0) return fd;
    close(fd);
    return -1;
}

static size_t format_status_json(char *buf, size_t cap, struct worker *workers, uint64_t now, const char *prefix)
{
    size_t used = 0;
    if (plugin_buf_printf(buf, cap, &used, "%s\"workers\":[", prefix) != 0) return 0;
    const char *comma = "";
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        const struct worker *w = &workers[i];
        if (!w->id[0]) continue;
        const char *health = (w->crashes >= MAX_CRASHES && !w->ready) ? "quarantined" :
            w->stopping ? "stopping" : w->ready ? "ready" : w->pid > 0 ? "starting" : "backoff";
        if (plugin_buf_printf(buf, cap, &used,
                              "%s{\"id\":\"%s\",\"generation\":%u,\"minor\":%u,\"radio\":%s,\"health\":\"%s\",\"pid\":%ld,"
                              "\"sent\":%u,\"dropped\":%u,\"expired\":%u,\"failed\":%u,\"devices\":[",
                              comma, w->id, w->generation, w->minor, w->radio ? "true" : "false", health, (long)w->pid,
                              w->sent, w->dropped, w->expired, w->failed) != 0) break;
        const char *device_comma = "";
        for (unsigned j = 0; j < DEVICE_STATES; j++) {
            const struct device_state *state = &w->state[j];
            if (!state->id[0]) continue;
            int stale = !state->snapshot[0] || !w->ready || now - state->time > STATE_TTL_MS;
            uint64_t age_ms = state->snapshot[0] && now >= state->time ? now - state->time : 0;
            if (used + strlen(state->snapshot) + 192 >= cap) break;
            plugin_buf_printf(buf, cap, &used,
                              "%s{\"id\":\"%s\",\"settingsRevision\":\"%s\",\"revision\":%u,"
                              "\"outcome\":\"%s\",\"stale\":%s,\"ageMs\":%llu,\"state\":%s}",
                              device_comma, state->id, state->revision, state->serial,
                              state->outcome ? state->outcome : "unknown", stale ? "true" : "false",
                              (unsigned long long)age_ms, state->snapshot[0] ? state->snapshot : "null");
            device_comma = ",";
        }
        if (plugin_buf_printf(buf, cap, &used, "]}") != 0) break;
        comma = ",";
    }
    if (plugin_buf_printf(buf, cap, &used, "]}\n") != 0) return 0;
    return used;
}

static int peer_authorized(int peer)
{
    struct ucred credentials;
    socklen_t len = sizeof(credentials);
    if (getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &len) != 0) return 0;
    return credentials.uid == 0 || credentials.uid == geteuid();
}

static void serve_status(int fd, struct worker *workers, uint64_t now)
{
    int peer = accept(fd, NULL, NULL);
    if (peer < 0) return;
    if (plugin_nonblock(peer) && peer_authorized(peer)) {
        char buf[PLUGIN_STATUS_MAX];
        size_t len = format_status_json(buf, sizeof(buf), workers, now, "{");
        if (len > 0) send(peer, buf, len, 0);
    }
    close(peer);
}

static int rpc_method_allowed(const char *method)
{
    static const char *const allowed[] = {
        "discover.start", "discover.status", "discover.cancel",
        "pair.start", "pair.status", "pair.submit", "pair.cancel",
        "settings.get", "settings.validate", "settings.apply",
        "action", "unpair", "state.get", "send"
    };
    for (size_t i = 0; i < sizeof(allowed) / sizeof(*allowed); i++) {
        if (strcmp(method, allowed[i]) == 0) return 1;
    }
    return 0;
}

static void handle_ctl_request(struct ctl_client *c, int ci, struct worker *workers,
                               const char *root, int notify_fd, uint64_t now, int *want_refresh)
{
    char op[24], plugin[PLUGIN_ID_SIZE], method[48];
    const char *params_raw = "{}";
    size_t params_len = 2;
    if (plugin_json_text(c->input.text, c->input.len, "op", op, sizeof(op)) != 0) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"invalid_op\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    if (strcmp(op, "reload") == 0) {
        *want_refresh = 1;
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            (void)worker_tick(&workers[i], i, root, NULL, 1, now);
        }
        if (notify_fd >= 0) {
            char b = 'R';
            (void)write(notify_fd, &b, 1);
        }
        const char ok[] = "{\"ok\":true}";
        ctl_queue_reply(c, ok, sizeof(ok) - 1);
        return;
    }
    if (strcmp(op, "state") == 0) {
        char *buf = malloc(PLUGIN_FRAME_MAX);
        if (!buf) {
            const char err[] = "{\"ok\":false,\"error\":{\"code\":\"out_of_memory\"}}";
            ctl_queue_reply(c, err, sizeof(err) - 1);
            return;
        }
        size_t len = format_status_json(buf, PLUGIN_FRAME_MAX, workers, now, "{\"ok\":true,");
        if (len > 1) {
            if (buf[len - 1] == '\n') len--;
            ctl_queue_reply(c, buf, len);
        } else {
            const char err[] = "{\"ok\":false,\"error\":{\"code\":\"too_large\"}}";
            ctl_queue_reply(c, err, sizeof(err) - 1);
        }
        free(buf);
        return;
    }
    if (strcmp(op, "rpc") != 0 ||
        plugin_json_text(c->input.text, c->input.len, "plugin", plugin, sizeof(plugin)) != 0 ||
        plugin_json_text(c->input.text, c->input.len, "method", method, sizeof(method)) != 0 ||
        !rpc_method_allowed(method)) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"invalid_request\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    if (plugin_json_raw_field(c->input.text, c->input.len, "params", &params_raw, &params_len) != 0) {
        params_raw = "{}";
        params_len = 2;
    } else if (params_raw[0] != '{' || params_len > PLUGIN_FRAME_MAX - 256) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"invalid_params\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    struct semantic_json_doc doc;
    unsigned timeout_ms = CTL_DEFAULT_MS;
    if (plugin_json(&doc, c->input.text, c->input.len)) {
        unsigned t = plugin_json_uint(&doc, plugin_field(&doc, 0, "timeoutMs"), CTL_DEFAULT_MS);
        if (t >= 100 && t <= 5000) timeout_ms = t;
        free(doc.nodes);
    }

    int target = -1;
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        if (strcmp(workers[i].id, plugin) == 0) {
            target = (int)i;
            break;
        }
    }
    if (target < 0 || !workers[target].ready || workers[target].stopping) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"worker_unavailable\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    struct worker *w = &workers[target];
    char *p_copy = malloc(params_len + 1);
    if (!p_copy) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"out_of_memory\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    memcpy(p_copy, params_raw, params_len);
    p_copy[params_len] = '\0';

    unsigned seq = 0;
    int queued = request(w, CTL, method, p_copy, now + timeout_ms, ci, NULL, &seq);
    if (queued && strcmp(method, "send") == 0) {
        char dev[PLUGIN_ID_SIZE] = "", cmd[PLUGIN_COMMAND_SIZE] = "", phase[PLUGIN_PHASE_SIZE] = "";
        (void)plugin_json_text(p_copy, params_len, "deviceId", dev, sizeof(dev));
        (void)plugin_json_text(p_copy, params_len, "commandId", cmd, sizeof(cmd));
        (void)plugin_json_text(p_copy, params_len, "phase", phase, sizeof(phase));
        update_hold_lease(w, dev, cmd, phase, 0, now);
    }
    free(p_copy);
    if (!queued) {
        const char err[] = "{\"ok\":false,\"error\":{\"code\":\"worker_busy\"}}";
        ctl_queue_reply(c, err, sizeof(err) - 1);
        return;
    }
    c->waiting = 1;
    c->worker_idx = (unsigned)target;
    c->seq = seq;
    c->expires = now + timeout_ms + 500;
}

static void ctl_exchange(struct ctl_client *c, int ci, struct worker *workers,
                         const char *root, int notify_fd, short events, uint64_t now, int *want_refresh)
{
    if (now >= c->expires || (events & (POLLHUP | POLLERR | POLLNVAL))) {
        free_ctl_client(c);
        return;
    }
    if (!c->out && !c->waiting && (events & POLLIN)) {
        int rc = plugin_frame_read(c->fd, &c->input);
        if (rc < 0) {
            free_ctl_client(c);
            return;
        }
        if (rc > 0) {
            handle_ctl_request(c, ci, workers, root, notify_fd, now, want_refresh);
            plugin_frame_reset(&c->input);
        }
    }
    if (c->out && (events & POLLOUT)) {
        ssize_t n = send(c->fd, c->out + c->out_off, c->out_len - c->out_off, 0);
        if (n > 0) {
            c->out_off += (size_t)n;
            if (c->out_off == c->out_len) free_ctl_client(c);
        } else if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
            free_ctl_client(c);
        }
    }
}

static void stop_workers(struct worker *workers, struct ctl_client *ctls)
{
    uint64_t deadline = plugin_now() + STOP_MS;
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        struct worker *w = &workers[i];
        if (w->fd >= 0 && !has_any_pending(w) && w->ready) {
            (void)request(w, STOP, "stop", "{}", deadline, -1, NULL, NULL);
            exchange(w, NULL, ctls, 1, POLLOUT, plugin_now());
        }
    }
    while (plugin_now() < deadline) {
        if (waitpid(-1, NULL, WNOHANG) < 0 && errno == ECHILD) break;
        poll(NULL, 0, 10);
    }
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        struct worker *w = &workers[i];
        /* Reap was allowed above; only signal this PID if still our child. */
        if (w->pid > 0 && waitpid(w->pid, NULL, WNOHANG) == 0) {
            fail_worker(w, ctls);
            while (waitpid(w->pid, NULL, 0) < 0 && errno == EINTR) {}
        }
    }
}

int plugin_probe(const char *jail)
{
    struct worker candidate = {.fd = -1};
    uint64_t now = plugin_now(), limit = now + HELLO_MS + RESPONSE_MS;
    if (!launch_worker(&candidate, PLUGIN_WORKERS, jail, now)) return 0;
    while (candidate.fd >= 0 && !candidate.ready && now < limit && !plugin_stopping) {
        schedule(&candidate, NULL, NULL, now);
        if (candidate.fd < 0) break;
        struct pollfd io = {candidate.fd, POLLIN, 0};
        if (candidate.tx_count > 0) io.events |= POLLOUT;
        if (poll(&io, 1, 25) > 0) exchange(&candidate, NULL, NULL, 1, io.revents, plugin_now());
        now = plugin_now();
    }
    int ready = candidate.ready && !plugin_stopping;
    fail_worker(&candidate, NULL);
    while (waitpid(candidate.pid, NULL, 0) < 0 && errno == EINTR) {}
    return ready;
}

void plugin_supervise_ex(int commands, const char *root, const char *status_path, int notify_fd)
{
    struct worker *workers = calloc(PLUGIN_WORKERS, sizeof(*workers));
    struct ctl_client *ctls = calloc(MAX_CTL_CLIENTS, sizeof(*ctls));
    if (!workers || !ctls) {
        free(workers);
        free(ctls);
        return;
    }
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) workers[i].fd = -1;
    for (unsigned i = 0; i < MAX_CTL_CLIENTS; i++) ctls[i].fd = -1;

    char ctl_path[256];
    plugin_control_socket_path(status_path, ctl_path, sizeof(ctl_path));
    int status = unix_listener(status_path, 4);
    int ctl = unix_listener(ctl_path, 8);
    struct pollfd sockets[3 + PLUGIN_WORKERS + MAX_CTL_CLIENTS];
    uint64_t next_refresh = 0;

    while (!plugin_stopping) {
        uint64_t now = plugin_now();
        int refresh = now >= next_refresh;
        int changed = 0;
        if (refresh) next_refresh = now + 500;
        sockets[0] = (struct pollfd){commands, POLLIN, 0};
        sockets[1] = (struct pollfd){status, POLLIN, 0};
        sockets[2] = (struct pollfd){ctl, POLLIN, 0};
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            struct worker *w = &workers[i];
            if (worker_tick(w, i, root, ctls, refresh, now)) changed = 1;
            sockets[3 + i] = (struct pollfd){w->fd, POLLIN, 0};
            if (w->tx_count > 0) sockets[3 + i].events |= POLLOUT;
        }
        if (changed && notify_fd >= 0) {
            char b = 'R';
            (void)write(notify_fd, &b, 1);
        }
        for (unsigned i = 0; i < MAX_CTL_CLIENTS; i++) {
            struct ctl_client *c = &ctls[i];
            if (c->fd >= 0 && now >= c->expires) free_ctl_client(c);
            short ev = 0;
            if (c->fd >= 0) ev = c->out ? POLLOUT : (!c->waiting ? POLLIN : 0);
            sockets[3 + PLUGIN_WORKERS + i] = (struct pollfd){c->fd, ev, 0};
        }
        if (poll(sockets, 3 + PLUGIN_WORKERS + MAX_CTL_CLIENTS, 25) < 0) continue;
        now = plugin_now();
        if (sockets[0].revents & POLLIN) enqueue(workers, commands, now);
        if (sockets[1].revents & POLLIN) serve_status(status, workers, now);
        if (sockets[2].revents & POLLIN) {
            for (;;) {
                int slot = -1;
                for (int i = 0; i < MAX_CTL_CLIENTS; i++) {
                    if (ctls[i].fd < 0) {
                        slot = i;
                        break;
                    }
                }
                int peer = accept(ctl, NULL, NULL);
                if (peer < 0) break;
                if (slot >= 0 && plugin_nonblock(peer) && peer_authorized(peer)) {
                    ctls[slot] = (struct ctl_client){.fd = peer, .expires = now + 4000};
                } else {
                    close(peer);
                }
            }
        }
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            if (sockets[3 + i].revents) {
                exchange(&workers[i], root, ctls, 0, sockets[3 + i].revents, now);
            }
        }
        int forced_refresh = 0;
        for (unsigned i = 0; i < MAX_CTL_CLIENTS; i++) {
            if (ctls[i].fd >= 0 && sockets[3 + PLUGIN_WORKERS + i].revents) {
                ctl_exchange(&ctls[i], (int)i, workers, root, notify_fd,
                             sockets[3 + PLUGIN_WORKERS + i].revents, now, &forced_refresh);
            }
        }
        if (forced_refresh) next_refresh = now + 500;
    }
    stop_workers(workers, ctls);
    for (unsigned i = 0; i < MAX_CTL_CLIENTS; i++) free_ctl_client(&ctls[i]);
    if (status >= 0) {
        close(status);
        unlink(status_path);
    }
    if (ctl >= 0) {
        close(ctl);
        unlink(ctl_path);
    }
    free(ctls);
    free(workers);
}

void plugin_supervise(int commands, const char *root, const char *status_path)
{
    plugin_supervise_ex(commands, root, status_path, -1);
}
