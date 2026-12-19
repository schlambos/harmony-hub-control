#define _GNU_SOURCE
#include "wire.h"
#include "proto.h"

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "supervisor.h"
#include "package.h"
#include "fetch.h"

#define MAX_CLIENTS 32
#define LISTENER_SLOTS 3
#define NOTIFY_SLOT 3
#define CLIENT_OFFSET 4
#define HEADER_MAX 1024
#define BODY_MAX 768
#define CLIENT_MS 150
#define MIN_RAM_KIB (48 * 1024)

volatile sig_atomic_t plugin_stopping;

struct listener_slot {
    int fd;
    unsigned port;
    const char *compat_plugin;
};

struct client {
    uint64_t expires;
    size_t used;
    size_t sent;
    const char *reply;
    const char *compat_plugin;
    char request[HEADER_MAX + BODY_MAX + 1];
};

static const char ack[] = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
static const char compat_ack[] =
    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
    "Connection: close\r\nContent-Length: 11\r\n\r\n{\"ok\":true}";
static const char missing[] = "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";

static void halt(int signal)
{
    (void)signal;
    plugin_stopping = 1;
}

static int open_listener(unsigned port)
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(port),
                               .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (plugin_nonblock(fd) && bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        listen(fd, 64) == 0) return fd;
    close(fd);
    return -1;
}

static int valid_simple_id(const char *s, int namespaced)
{
    size_t i, n;
    int has_sep = 0;
    if (!s || !s[0]) return 0;
    n = strlen(s);
    if (n >= PLUGIN_ID_SIZE) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (i == 0 && !alnum) return 0;
        if (alnum || c == '_' || c == '-') continue;
        if (namespaced && c == '.') {
            has_sep = 1;
            continue;
        }
        return 0;
    }
    return !namespaced || has_sep;
}

static void submit(const char *body, size_t len, const char *compat_plugin, int commands, uint64_t now)
{
    struct semantic_json_doc json;
    struct plugin_command cmd = {.deadline = now + PLUGIN_COMMAND_MS};
    if (commands < 0 || !plugin_json(&json, body, len)) return;
    if (compat_plugin && compat_plugin[0]) {
        snprintf(cmd.plugin, sizeof(cmd.plugin), "%s", compat_plugin);
        if (plugin_json_id(&json, plugin_field(&json, 0, "device"), cmd.device, 0) &&
            plugin_json_text(body, len, "command", cmd.command, sizeof(cmd.command)) == 0 &&
            cmd.command[0] != '\0') {
            (void)plugin_json_text(body, len, "phase", cmd.phase, sizeof(cmd.phase));
            if (!plugin_phase_valid(cmd.phase)) cmd.phase[0] = '\0';
            cmd.lease_ms = plugin_json_uint(&json, plugin_field(&json, 0, "leaseMs"), 0);
            send(commands, &cmd, sizeof(cmd), 0);
        }
    } else {
        int revision = plugin_field(&json, 0, "revision");
        int plugin_ok = plugin_json_id(&json, plugin_field(&json, 0, "plugin"), cmd.plugin, 1);
        int dev_ok = plugin_json_id(&json, plugin_field(&json, 0, "device"), cmd.device, 0);
        int rev_ok = (revision < 0 || plugin_json_id(&json, revision, cmd.revision, 0));
        int cmd_ok = (plugin_json_id(&json, plugin_field(&json, 0, "command"), cmd.command, 0) ||
                      (plugin_json_text(body, len, "command", cmd.command, sizeof(cmd.command)) == 0 &&
                       cmd.command[0] != '\0'));
        (void)plugin_json_text(body, len, "phase", cmd.phase, sizeof(cmd.phase));
        if (plugin_ok && dev_ok && cmd_ok && rev_ok && valid_simple_id(cmd.plugin, 1) &&
            plugin_phase_valid(cmd.phase)) {
            cmd.lease_ms = plugin_json_uint(&json, plugin_field(&json, 0, "leaseMs"), 0);
            /* A full supervisor socket drops work, never the ACK. */
            send(commands, &cmd, sizeof(cmd), 0);
        }
    }
    free(json.nodes);
}

static void parse_request(struct client *client, int commands, uint64_t now)
{
    const char *buf = client->request;
    const char *line = strstr(buf, "\r\n");
    const char *ok_reply = (client->compat_plugin && client->compat_plugin[0]) ? compat_ack : ack;
    if (!line) return;
    if (line - buf != 18 ||
        (memcmp(buf, "POST /cmd HTTP/1.0", 18) && memcmp(buf, "POST /cmd HTTP/1.1", 18))) {
        client->reply = missing;
        return;
    }
    const char *end = strstr(line, "\r\n\r\n");
    if (!end) return;
    const char *body = end + 4;
    int length = -1, json = 0;
    /* Loopback only, but still reject browser requests and ambiguous framing. */
    for (line += 2; line < end; ) {
        const char *next = strstr(line, "\r\n");
        const char *colon = memchr(line, ':', next - line);
        if (!colon || colon == line || *line == ' ' || *line == '\t') goto ack_only;
        size_t key = colon - line;
        const char *value = colon + 1;
        while (value < next && (*value == ' ' || *value == '\t')) value++;
        if ((key == 6 && !strncasecmp(line, "Origin", key)) ||
            (key == 17 && !strncasecmp(line, "Transfer-Encoding", key))) goto ack_only;
        if (key == 14 && !strncasecmp(line, "Content-Length", key)) {
            if (length != -1 || value == next) goto ack_only;
            length = 0;
            while (value < next && *value >= '0' && *value <= '9') {
                length = length * 10 + *value++ - '0';
                if (length > BODY_MAX) goto ack_only;
            }
            if (value != next) goto ack_only;
        }
        if (key == 12 && !strncasecmp(line, "Content-Type", key)) {
            if (json || next - value < 16 || strncasecmp(value, "application/json", 16) ||
                (next - value > 16 && value[16] != ';' && value[16] != ' ' && value[16] != '\t')) goto ack_only;
            json = 1;
        }
        line = next + 2;
    }
    if (body - buf > HEADER_MAX || length <= 0 || !json) goto ack_only;
    if (client->used < (size_t)(body - buf) + length) return;
    if (client->used == (size_t)(body - buf) + length)
        submit(body, (size_t)length, client->compat_plugin, commands, now);
ack_only:
    client->reply = ok_reply;
}

static int service_client(struct pollfd *pollfd, struct client *client, int commands, uint64_t now)
{
    if (now >= client->expires || pollfd->revents & (POLLERR | POLLNVAL)) return 0;
    if (!client->reply && (pollfd->revents & (POLLIN | POLLHUP))) {
        size_t left = sizeof(client->request) - client->used - 1;
        ssize_t got = recv(pollfd->fd, client->request + client->used, left, 0);
        if (got <= 0) return got < 0 && (errno == EAGAIN || errno == EINTR);
        if (memchr(client->request + client->used, '\0', (size_t)got)) return 0;
        client->used += (size_t)got;
        client->request[client->used] = '\0';
        parse_request(client, commands, now);
        if (!client->reply && client->used == sizeof(client->request) - 1) return 0;
    }
    if (client->reply) {
        size_t left = strlen(client->reply) - client->sent;
        ssize_t sent = send(pollfd->fd, client->reply + client->sent, left, 0);
        if (sent < 0) return errno == EAGAIN || errno == EINTR;
        client->sent += (size_t)sent;
        if ((size_t)sent == left) return 0;
        pollfd->events = POLLOUT;
    }
    return 1;
}

static pid_t start_supervisor(struct pollfd *sockets, int notify_wr, int *commands, const char *root,
                              const char *status_path)
{
    int pair[2], buffer = 8192;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) != 0) return -1;
    pid_t child = -1;
    if (plugin_nonblock(pair[0]) && plugin_nonblock(pair[1])) {
        setsockopt(pair[0], SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
        pid_t parent = getpid();
        child = fork();
        if (child == 0 && (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) < 0 || getppid() != parent))
            _exit(125);
    }
    if (child == 0) {
        int i;
        for (i = 0; i < CLIENT_OFFSET + MAX_CLIENTS; i++)
            if (sockets[i].fd >= 0) close(sockets[i].fd);
        close(pair[0]);
        plugin_supervise_ex(pair[1], root, status_path, notify_wr);
        _exit(0);
    }
    close(pair[1]);
    if (child > 0) *commands = pair[0];
    else close(pair[0]);
    return child;
}

static unsigned env_port_or(const char *env_name, unsigned def_port)
{
    const char *v = getenv(env_name);
    if (v && v[0]) {
        unsigned long p = strtoul(v, NULL, 10);
        if (p > 0 && p <= 65535) return (unsigned)p;
    }
    return def_port;
}

static void sync_compat_listeners(struct listener_slot listeners[LISTENER_SLOTS],
                                  struct pollfd *sockets, const char *root)
{
    for (int i = 1; i < LISTENER_SLOTS; i++) {
        int need = plugin_package_installed(root, listeners[i].compat_plugin);
        if (need && listeners[i].fd < 0 && listeners[i].port > 0) {
            int fd = open_listener(listeners[i].port);
            if (fd >= 0) {
                listeners[i].fd = fd;
                sockets[i] = (struct pollfd){fd, POLLIN, 0};
            }
        } else if (!need && listeners[i].fd >= 0) {
            close(listeners[i].fd);
            listeners[i].fd = -1;
            sockets[i] = (struct pollfd){-1, 0, 0};
        }
    }
}

static void ingress(int listener, const char *root, const char *status_path, int enable_compat)
{
    static struct client clients[MAX_CLIENTS];
    struct listener_slot listeners[LISTENER_SLOTS] = {
        {listener, 0, NULL},
        {-1, enable_compat ? env_port_or("MELODIOUS_WEBOS_PORT", PLUGIN_WEBOS_PORT) : 0, "com.melodious.webos"},
        {-1, enable_compat ? env_port_or("MELODIOUS_ANDROIDTV_PORT", PLUGIN_ANDROIDTV_PORT) : 0, "com.melodious.androidtv"},
    };
    struct pollfd sockets[CLIENT_OFFSET + MAX_CLIENTS];
    int notify[2] = {-1, -1};
    int i, commands = -1;
    pid_t supervisor = -1;
    uint64_t retry = 0, next_sync = 0;
    /* Some emulation layers return the read descriptor from pipe() instead of
       zero, so trust the descriptors, never the return value. */
    (void)pipe(notify);
    if (notify[0] >= 0) {
        (void)plugin_nonblock(notify[0]);
        (void)plugin_nonblock(notify[1]);
    } else {
        notify[1] = -1;
    }
    sockets[0] = (struct pollfd){listener, POLLIN, 0};
    sockets[1] = (struct pollfd){-1, 0, 0};
    sockets[2] = (struct pollfd){-1, 0, 0};
    sockets[NOTIFY_SLOT] = (struct pollfd){notify[0], notify[0] >= 0 ? POLLIN : 0, 0};
    for (i = 0; i < MAX_CLIENTS; i++) sockets[CLIENT_OFFSET + i] = (struct pollfd){-1, 0, 0};

    while (!plugin_stopping) {
        uint64_t now = plugin_now();
        if (supervisor > 0 && waitpid(supervisor, NULL, WNOHANG) == supervisor) {
            close(commands);
            commands = -1;
            supervisor = -1;
        }
        if (enable_compat && now >= next_sync) {
            sync_compat_listeners(listeners, sockets, root);
            next_sync = now + 500;
        }
        if (supervisor < 0 && now >= retry) {
            supervisor = start_supervisor(sockets, notify[1], &commands, root, status_path);
            retry = now + 1000;
        }
        if (poll(sockets, CLIENT_OFFSET + MAX_CLIENTS, 25) < 0) continue;
        now = plugin_now();
        if (notify[0] >= 0 && (sockets[NOTIFY_SLOT].revents & POLLIN)) {
            char drain[64];
            /* A wake-up hint only: never let a chatty writer wedge the loop. */
            for (int spins = 0; spins < 32 && read(notify[0], drain, sizeof(drain)) > 0; spins++) {}
            if (enable_compat) sync_compat_listeners(listeners, sockets, root);
        }
        for (i = 0; i < MAX_CLIENTS; i++) {
            struct pollfd *sp = &sockets[CLIENT_OFFSET + i];
            if (sp->fd >= 0 && !service_client(sp, &clients[i], commands, now)) {
                close(sp->fd);
                sp->fd = -1;
            }
        }
        for (int li = 0; li < LISTENER_SLOTS; li++) {
            if (listeners[li].fd < 0 || !(sockets[li].revents & POLLIN)) continue;
            for (;;) {
                int slot = -1;
                for (i = 0; i < MAX_CLIENTS; i++) {
                    if (sockets[CLIENT_OFFSET + i].fd < 0) {
                        slot = i;
                        break;
                    }
                }
                int fd = accept(listeners[li].fd, NULL, NULL);
                if (fd < 0) break;
                if (slot >= 0 && plugin_nonblock(fd)) {
                    sockets[CLIENT_OFFSET + slot] = (struct pollfd){fd, POLLIN, 0};
                    clients[slot] = (struct client){
                        .expires = now + CLIENT_MS,
                        .compat_plugin = listeners[li].compat_plugin,
                    };
                } else {
                    close(fd);
                }
            }
        }
    }
    for (int li = 1; li < LISTENER_SLOTS; li++) {
        if (listeners[li].fd >= 0) close(listeners[li].fd);
    }
    if (notify[0] >= 0) close(notify[0]);
    if (notify[1] >= 0) close(notify[1]);
    if (supervisor > 0) {
        kill(supervisor, SIGTERM);
        uint64_t deadline = plugin_now() + 500;
        while (plugin_now() < deadline) {
            if (waitpid(supervisor, NULL, WNOHANG) == supervisor) return;
            poll(NULL, 0, 10);
        }
        kill(supervisor, SIGKILL);
        while (waitpid(supervisor, NULL, 0) < 0 && errno == EINTR) {}
    }
}

static int enough_memory(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    unsigned long kib = 0;
    if (f) {
        if (fscanf(f, "MemTotal: %lu kB", &kib) != 1) kib = 0;
        fclose(f);
    }
    return kib >= MIN_RAM_KIB;
}

int main(int argc, char **argv)
{
    const char *root = PLUGIN_ROOT, *status_path = PLUGIN_STATUS_SOCKET;
    unsigned port = PLUGIN_PORT;
    int enable_compat = 1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, halt);
    signal(SIGINT, halt);
    while (argc >= 3 && !strcmp(argv[1], "--legacy-dir")) {
        plugin_package_set_legacy_dir(argv[2]);
        argv += 2;
        argc -= 2;
    }
    if (argc == 2 && !strcmp(argv[1], "--reload")) {
        char reply[256];
        const char req[] = "{\"op\":\"reload\"}";
        if (plugin_ctl_call(PLUGIN_CONTROL_SOCKET, req, sizeof(req) - 1, reply, sizeof(reply), NULL, 1000) == 0) {
            puts(reply);
            return 0;
        }
        puts("{\"ok\":false,\"error\":\"daemon_unavailable\"}");
        return 1;
    }
    if (argc > 1 && !strcmp(argv[1], "--fetch"))
        return plugin_fetch_main(argc, argv, root, enough_memory());
    if (argc > 1 && !strncmp(argv[1], "--", 2))
        return plugin_package_main(argc, argv, root, enough_memory());
    /* A separate build for offline fixtures can point at disposable paths. */
#ifdef PLUGIN_TEST
    if (argc == 4) {
        root = argv[1];
        status_path = argv[2];
        port = (unsigned)strtoul(argv[3], NULL, 10);
        if (port == 0 || port > 65535) return 2;
        enable_compat = getenv("MELODIOUS_WEBOS_PORT") != NULL || getenv("MELODIOUS_ANDROIDTV_PORT") != NULL;
    } else
#endif
    if (argc != 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    if (!enough_memory()) return 3;
    int listener = open_listener(port);
    if (listener < 0) return 1;
    ingress(listener, root, status_path, enable_compat);
    close(listener);
    return 0;
}
