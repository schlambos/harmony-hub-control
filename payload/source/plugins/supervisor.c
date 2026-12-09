#define _GNU_SOURCE
#include "wire.h"
#include "store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "supervisor.h"

#define QUEUE_SIZE 8
#define HELLO_MS 1200
#define HEALTH_INTERVAL_MS 1000
#define RESPONSE_MS 450
#define STOP_MS 150
#define STABLE_MS 60000
#define MAX_CRASHES 5
/* A quarantined plugin is retried this often, so a repaired slot recovers
   without a reinstall while a permanently broken one costs one fork a minute. */
#define QUARANTINE_RETRY_MS 60000
#define MAX_CRASH_COUNT 1000
#define FIRST_UID 20000
#define DEVICE_STATES 4
#define STATE_TTL_MS 30000
#define STATE_SIZE 512

enum call { NONE, HELLO, HEALTH, SEND, STOP };

struct device_state {
    char id[PLUGIN_ID_SIZE], revision[PLUGIN_ID_SIZE];
    char snapshot[STATE_SIZE];
    uint64_t time, updated;
    unsigned serial;
    const char *outcome;
};

struct worker {
    char id[PLUGIN_ID_SIZE];
    unsigned generation;
    pid_t pid;
    int fd;
    unsigned seq;
    enum call pending;
    uint64_t started, next_health, due, restart_at;
    unsigned crashes;
    int ready, stopping;
    struct plugin_frame input;
    struct plugin_command queue[QUEUE_SIZE];
    unsigned first, count;
    unsigned sent, dropped, expired, failed;
    size_t offset, len;
    unsigned char output[PLUGIN_SETTINGS_MAX + 512];
    struct device_state state[DEVICE_STATES];
    struct device_state *delivery;
};

static struct device_state *state_of(struct worker *w, const char *id, int create)
{
    struct device_state *victim = NULL;
    for (unsigned i = 0; i < DEVICE_STATES; i++) {
        struct device_state *state = &w->state[i];
        if (!strcmp(state->id, id)) return state;
        if (state != w->delivery && (!victim || state->updated < victim->updated))
            victim = state;
    }
    if (!create || !victim) return NULL;
    memset(victim, 0, sizeof(*victim));
    strcpy(victim->id, id);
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
        if (!*end && fd >= 4 && fd != keep) close((int)fd);
    }
    closedir(dir);
}

static int limit(int resource, rlim_t value)
{
    struct rlimit limits = {value, value};
    return setrlimit(resource, &limits) == 0;
}

static void run_worker(int fd, const char *jail, uid_t uid, pid_t parent)
{
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 ||
        dup2(fd, 3) < 0 || fcntl(3, F_SETFD, 0) < 0) _exit(125);
    close_other_fds();
    if (!limit(RLIMIT_NOFILE, 24) || !limit(RLIMIT_NPROC, 1) ||
        !limit(RLIMIT_AS, 8 * 1024 * 1024) || !limit(RLIMIT_CORE, 0) ||
        !limit(RLIMIT_FSIZE, 0) || chroot(jail) < 0 || chdir("/") < 0 ||
        setgroups(0, NULL) < 0 || setgid(uid) < 0 || setuid(uid) < 0 ||
        prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) < 0 || getppid() != parent) _exit(125);
    char *const argv[] = {"/worker", NULL};
    char *const env[] = {"LANG=C", NULL};
    execve(argv[0], argv, env);
    _exit(126);
}

static void forget_link(struct worker *w)
{
    if (w->fd >= 0) close(w->fd);
    w->fd = -1;
    w->ready = 0;
    w->dropped += w->count;
    w->count = 0;
    w->first = 0;
    if (w->pending == SEND) w->failed++;
    if (w->delivery) w->delivery->outcome = "failed";
    w->delivery = NULL;
    w->pending = NONE;
    w->len = w->offset = 0;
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

static void fail_worker(struct worker *w)
{
    forget_link(w);
    if (w->pid > 0) kill(w->pid, SIGKILL);
}

static int request(struct worker *w, enum call call, const char *method, const char *params,
                   uint64_t deadline)
{
    if (++w->seq == 0) ++w->seq;
    int n = snprintf((char *)w->output + 4, sizeof(w->output) - 4,
                     "{\"id\":%u,\"method\":\"%s\",\"params\":%s}", w->seq, method, params);
    if (n < 0 || (size_t)n >= sizeof(w->output) - 4) return 0;
    plugin_put_u32(w->output, (unsigned)n);
    w->offset = 0;
    w->len = (size_t)n + 4;
    w->pending = call;
    w->due = deadline;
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
    pid_t parent = getpid();
    pid_t child = plugin_nonblock(pair[0]) ? fork() : -1;
    if (child == 0) run_worker(pair[1], jail, FIRST_UID + index, parent);
    close(pair[1]);
    if (child < 0) {
        close(pair[0]);
        return 0;
    }
    w->pid = child;
    w->fd = pair[0];
    w->started = now;
    return request(w, HELLO, "hello", "{\"major\":1,\"minMinor\":0,\"maxMinor\":0}", now + HELLO_MS);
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
    char id[PLUGIN_ID_SIZE], snapshot[STATE_SIZE];
    if (!plugin_json_id(doc, plugin_field(doc, params, "deviceId"), id, 0)) return;
    struct device_state *state = state_of(w, id, 0);
    if (!state || !state->revision[0]) return;
    int reachable = plugin_field(doc, params, "reachable");
    int power = plugin_field(doc, params, "power");
    const char *value = NULL;
    if (plugin_json_eq(doc, power, SEMANTIC_JSON_STRING, "on")) value = "on";
    else if (plugin_json_eq(doc, power, SEMANTIC_JSON_STRING, "standby")) value = "standby";
    else if (plugin_json_eq(doc, power, SEMANTIC_JSON_STRING, "off")) value = "off";
    else if (plugin_json_eq(doc, power, SEMANTIC_JSON_STRING, "unknown")) value = "unknown";
    if (!plugin_json_type(doc, reachable, SEMANTIC_JSON_TRUE) &&
        !plugin_json_type(doc, reachable, SEMANTIC_JSON_FALSE)) return;
    int n = snprintf(snapshot, sizeof(snapshot), "{\"reachable\":%s",
                     plugin_json_type(doc, reachable, SEMANTIC_JSON_TRUE) ? "true" : "false");
    size_t used = (size_t)n;
    if (value) used += (size_t)snprintf(snapshot + used, sizeof(snapshot) - used, ",\"power\":\"%s\"", value);
    /* Optional fields on the v1 stock profile have scalar, bounded values. */
    static const char *const numeric[] = {"volume", "level"};
    for (size_t i = 0; i < sizeof(numeric) / sizeof(*numeric); i++) {
        unsigned percent = plugin_json_uint(doc, plugin_field(doc, params, numeric[i]), 101);
        if (percent <= 100)
            used += (size_t)snprintf(snapshot + used, sizeof(snapshot) - used, ",\"%s\":%u", numeric[i], percent);
    }
    int mute = plugin_field(doc, params, "mute");
    if (plugin_json_type(doc, mute, SEMANTIC_JSON_TRUE) || plugin_json_type(doc, mute, SEMANTIC_JSON_FALSE))
        used += (size_t)snprintf(snapshot + used, sizeof(snapshot) - used, ",\"mute\":%s",
                                plugin_json_type(doc, mute, SEMANTIC_JSON_TRUE) ? "true" : "false");
    for (size_t i = 0; i < 2; i++) {
        const char *field = i == 0 ? "input" : "app";
        if (plugin_json_id(doc, plugin_field(doc, params, field), id, 0))
            used += (size_t)snprintf(snapshot + used, sizeof(snapshot) - used, ",\"%s\":\"%s\"", field, id);
    }
    memcpy(snapshot + used, "}", 2);
    strcpy(state->snapshot, snapshot);
    state->time = state->updated = now;
    ++state->serial;
    state->outcome = "observed";
}

static int reply(struct worker *w, uint64_t now)
{
    struct semantic_json_doc doc;
    char code[PLUGIN_ID_SIZE];
    if (!plugin_json(&doc, w->input.text, w->input.len)) return 0;
    int id = plugin_field(&doc, 0, "id");
    int result = plugin_field(&doc, 0, "result");
    int error = plugin_field(&doc, 0, "error");
    int event = plugin_field(&doc, 0, "event");
    int ok = 0;
    if (event >= 0) {
        /* Events never satisfy pending requests or extend response deadlines. */
        ok = w->ready && id < 0 && result < 0 && error < 0 &&
            (plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "state.changed") ||
             plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "command.outcome")) &&
            plugin_json_type(&doc, plugin_field(&doc, 0, "params"), SEMANTIC_JSON_OBJECT);
        if (ok && plugin_json_eq(&doc, event, SEMANTIC_JSON_STRING, "state.changed"))
            record_state(w, &doc, plugin_field(&doc, 0, "params"), now);
        goto done;
    }
    if (w->pending == NONE || w->offset != w->len || now >= w->due ||
        ((result < 0) == (error < 0)) || plugin_json_uint(&doc, id, 0) != w->seq) goto done;
    if (result >= 0 && !plugin_json_type(&doc, result, SEMANTIC_JSON_OBJECT)) goto done;
    if (error >= 0 && !plugin_json_id(&doc, plugin_field(&doc, error, "code"), code, 0)) goto done;
    switch (w->pending) {
    case HELLO:
        ok = plugin_json_uint(&doc, plugin_field(&doc, result, "major"), 0) == 1 &&
             plugin_json_uint(&doc, plugin_field(&doc, result, "minor"), 1) == 0;
        w->next_health = now;
        break;
    case HEALTH:
        ok = plugin_json_type(&doc, plugin_field(&doc, result, "ready"), SEMANTIC_JSON_TRUE);
        w->ready = ok && !w->stopping;
        w->next_health = now + HEALTH_INTERVAL_MS;
        break;
    case SEND:
        ok = error >= 0 || plugin_json_eq(&doc, plugin_field(&doc, result, "outcome"),
                                          SEMANTIC_JSON_STRING, "sent");
        if (!ok) break;
        if (error >= 0) w->failed++;
        else w->sent++;
        if (w->delivery) w->delivery->outcome = error >= 0 ? "failed" : "sent";
        w->delivery = NULL;
        break;
    case STOP:
        ok = 1;
        break;
    case NONE:
        break;
    }
    if (ok) w->pending = NONE;
done:
    free(doc.nodes);
    return ok;
}

static void exchange(struct worker *w, short events, uint64_t now)
{
    if (events & POLLOUT && w->offset < w->len) {
        ssize_t n = send(w->fd, w->output + w->offset, w->len - w->offset, 0);
        if (n > 0) w->offset += (size_t)n;
        else if (n == 0 || (errno != EAGAIN && errno != EINTR)) goto bad;
    }
    if (events & POLLIN) {
        int rc = plugin_frame_read(w->fd, &w->input);
        if (rc < 0 || (rc > 0 && !reply(w, now))) goto bad;
        if (rc > 0) plugin_frame_reset(&w->input);
    }
    if (!(events & (POLLHUP | POLLERR | POLLNVAL))) return;
bad:
    fail_worker(w);
}

static void schedule(struct worker *w, const char *root, uint64_t now)
{
    if (w->fd < 0) return;
    if (w->pending != NONE) {
        if (now >= w->due) fail_worker(w);
        return;
    }
    if (w->stopping) return;
    if (now >= w->next_health) {
        request(w, HEALTH, "health", "{}", now + RESPONSE_MS);
        return;
    }
    while (w->count) {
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
        if (state && strcmp(state->revision, cmd->revision)) {
            state->snapshot[0] = '\0';
            strcpy(state->revision, cmd->revision);
        }
        if (state) {
            state->updated = now;
            state->outcome = "queued";
        }
        w->delivery = state;
        char params[PLUGIN_SETTINGS_MAX + 256];
        snprintf(params, sizeof(params),
                 "{\"deviceId\":\"%s\",\"commandId\":\"%s\",\"phase\":\"fire\",\"deadlineMs\":%u,"
                 "\"configuration\":%s}",
                 cmd->device, cmd->command, (unsigned)(cmd->deadline - now), settings);
        request(w, SEND, "send", params, cmd->deadline);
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

static void worker_tick(struct worker *w, unsigned index, const char *root, int refresh, uint64_t now)
{
    if (w->pid > 0 && waitpid(w->pid, NULL, WNOHANG) == w->pid) {
        w->pid = 0;
        forget_link(w);
        if (!w->stopping) retry_worker(w, now);
    }
    if (w->ready && now - w->started >= STABLE_MS) w->crashes = 0;
    if (refresh) {
        char id[PLUGIN_ID_SIZE];
        unsigned generation, previous;
        plugin_read_record(root, index, id, &generation, &previous);
        if (strcmp(w->id, id) || w->generation != generation) {
            if (w->pid > 0) {
                w->stopping = 1;
                fail_worker(w);
                return;
            }
            *w = (struct worker){.fd = -1, .generation = generation};
            strcpy(w->id, id);
        }
    }
    if (w->id[0] && !w->pid && !w->stopping && now >= w->restart_at &&
        !start_worker(w, index, root, now)) retry_worker(w, now);
    schedule(w, root, now);
}

static int status_listener(const char *path)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof(addr.sun_path)) return -1;
    strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    mode_t old = umask(0177);
    unlink(path);
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    umask(old);
    if (rc == 0 && plugin_nonblock(fd) && listen(fd, 4) == 0) return fd;
    close(fd);
    return -1;
}

static void serve_status(int fd, struct worker *workers, uint64_t now)
{
    int peer = accept(fd, NULL, NULL);
    if (peer < 0) return;
    struct ucred credentials;
    socklen_t len = sizeof(credentials);
    if (plugin_nonblock(peer) &&
        getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &credentials, &len) == 0 && credentials.uid == 0) {
        char buf[PLUGIN_STATUS_MAX];
        size_t used = (size_t)snprintf(buf, sizeof(buf), "{\"workers\":[");
        const char *comma = "";
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            const struct worker *w = &workers[i];
            if (!w->id[0]) continue;
            const char *health = (w->crashes >= MAX_CRASHES && !w->ready) ? "quarantined" :
                w->stopping ? "stopping" : w->ready ? "ready" : w->pid > 0 ? "starting" : "backoff";
            int n = snprintf(buf + used, sizeof(buf) - used,
                             "%s{\"id\":\"%s\",\"generation\":%u,\"health\":\"%s\",\"pid\":%ld,"
                             "\"sent\":%u,\"dropped\":%u,\"expired\":%u,\"failed\":%u,\"devices\":[",
                             comma, w->id, w->generation, health, (long)w->pid,
                             w->sent, w->dropped, w->expired, w->failed);
            if (n < 0 || (size_t)n >= sizeof(buf) - used - 5) break;
            used += (size_t)n;
            const char *device_comma = "";
            for (unsigned j = 0; j < DEVICE_STATES; j++) {
                const struct device_state *state = &w->state[j];
                if (!state->id[0]) continue;
                int stale = !state->snapshot[0] || !w->ready || now - state->time > STATE_TTL_MS;
                n = snprintf(buf + used, sizeof(buf) - used,
                             "%s{\"id\":\"%s\",\"settingsRevision\":\"%s\",\"revision\":%u,"
                             "\"outcome\":\"%s\",\"stale\":%s,\"state\":%s}",
                             device_comma, state->id, state->revision, state->serial,
                             state->outcome ? state->outcome : "unknown", stale ? "true" : "false",
                             state->snapshot[0] ? state->snapshot : "null");
                if (n < 0 || (size_t)n >= sizeof(buf) - used - 5) break;
                used += (size_t)n;
                device_comma = ",";
            }
            memcpy(buf + used, "]}", 2);
            used += 2;
            comma = ",";
        }
        memcpy(buf + used, "]}\n", 3);
        send(peer, buf, used + 3, 0);
    }
    close(peer);
}

static void stop_workers(struct worker *workers)
{
    uint64_t deadline = plugin_now() + STOP_MS;
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        struct worker *w = &workers[i];
        if (w->fd >= 0 && w->pending == NONE && w->ready) {
            request(w, STOP, "stop", "{}", deadline);
            exchange(w, POLLOUT, plugin_now());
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
            fail_worker(w);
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
        schedule(&candidate, NULL, now);
        if (candidate.fd < 0) break;
        struct pollfd io = {candidate.fd, POLLIN, 0};
        if (candidate.offset < candidate.len) io.events |= POLLOUT;
        if (poll(&io, 1, 25) > 0) exchange(&candidate, io.revents, plugin_now());
        now = plugin_now();
    }
    int ready = candidate.ready && !plugin_stopping;
    fail_worker(&candidate);
    while (waitpid(candidate.pid, NULL, 0) < 0 && errno == EINTR) {}
    return ready;
}

void plugin_supervise(int commands, const char *root, const char *status_path)
{
    struct worker workers[PLUGIN_WORKERS] = {0};
    struct pollfd sockets[2 + PLUGIN_WORKERS];
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) workers[i].fd = -1;
    int status = status_listener(status_path);
    uint64_t next_refresh = 0;
    sockets[0] = (struct pollfd){commands, POLLIN, 0};
    sockets[1] = (struct pollfd){status, POLLIN, 0};
    while (!plugin_stopping) {
        uint64_t now = plugin_now();
        int refresh = now >= next_refresh;
        if (refresh) next_refresh = now + 500;
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            struct worker *w = &workers[i];
            worker_tick(w, i, root, refresh, now);
            sockets[i + 2] = (struct pollfd){w->fd, POLLIN, 0};
            if (w->offset < w->len) sockets[i + 2].events |= POLLOUT;
        }
        if (poll(sockets, 2 + PLUGIN_WORKERS, 25) < 0) continue;
        now = plugin_now();
        if (sockets[0].revents & POLLIN) enqueue(workers, commands, now);
        if (sockets[1].revents & POLLIN) serve_status(status, workers, now);
        for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
            if (sockets[i + 2].revents)
                exchange(&workers[i], sockets[i + 2].revents, now);
        }
    }
    stop_workers(workers);
    if (status >= 0) {
        close(status);
        unlink(status_path);
    }
}
