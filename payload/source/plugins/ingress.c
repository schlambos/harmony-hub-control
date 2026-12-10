#define _GNU_SOURCE
#include "wire.h"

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

#define MAX_CLIENTS 32
#define HEADER_MAX 1024
#define BODY_MAX 256
#define CLIENT_MS 150
#define MIN_RAM_KIB (48 * 1024)

volatile sig_atomic_t plugin_stopping;

struct client {
    uint64_t expires;
    size_t used;
    size_t sent;
    const char *reply;
    char request[HEADER_MAX + BODY_MAX + 1];
};

static const char ack[] = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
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

static void submit(const char *body, size_t len, int commands, uint64_t now)
{
    struct semantic_json_doc json;
    struct plugin_command cmd = {.deadline = now + PLUGIN_COMMAND_MS};
    if (commands < 0 || !plugin_json(&json, body, len)) return;
    int revision = plugin_field(&json, 0, "revision");
    if (plugin_json_id(&json, plugin_field(&json, 0, "plugin"), cmd.plugin, 1) &&
        plugin_json_id(&json, plugin_field(&json, 0, "device"), cmd.device, 0) &&
        plugin_json_id(&json, plugin_field(&json, 0, "command"), cmd.command, 0) &&
        (revision < 0 || plugin_json_id(&json, revision, cmd.revision, 0))) {
        /* A full supervisor socket drops work, never the ACK. */
        send(commands, &cmd, sizeof(cmd), 0);
    }
    free(json.nodes);
}

static void parse_request(struct client *client, int commands, uint64_t now)
{
    const char *buf = client->request;
    const char *line = strstr(buf, "\r\n");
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
            if (json || next - value != 16 || strncasecmp(value, "application/json", 16)) goto ack_only;
            json = 1;
        }
        line = next + 2;
    }
    if (body - buf > HEADER_MAX || length <= 0 || !json) goto ack_only;
    if (client->used < (size_t)(body - buf) + length) return;
    if (client->used == (size_t)(body - buf) + length)
        submit(body, (size_t)length, commands, now);
ack_only:
    client->reply = ack;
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

static pid_t start_supervisor(struct pollfd *sockets, int *commands, const char *root,
                              const char *status_path)
{
    int pair[2], buffer = 4096;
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
        for (i = 0; i <= MAX_CLIENTS; i++)
            if (sockets[i].fd >= 0) close(sockets[i].fd);
        close(pair[0]);
        plugin_supervise(pair[1], root, status_path);
        _exit(0);
    }
    close(pair[1]);
    if (child > 0) *commands = pair[0];
    else close(pair[0]);
    return child;
}

static void ingress(int listener, const char *root, const char *status_path)
{
    static struct client clients[MAX_CLIENTS];
    struct pollfd sockets[1 + MAX_CLIENTS];
    int i, commands = -1;
    pid_t supervisor = -1;
    uint64_t retry = 0;
    sockets[0] = (struct pollfd){listener, POLLIN, 0};
    for (i = 1; i <= MAX_CLIENTS; i++) sockets[i] = (struct pollfd){-1, 0, 0};

    while (!plugin_stopping) {
        uint64_t now = plugin_now();
        if (supervisor > 0 && waitpid(supervisor, NULL, WNOHANG) == supervisor) {
            close(commands);
            commands = -1;
            supervisor = -1;
        }
        if (supervisor < 0 && now >= retry) {
            supervisor = start_supervisor(sockets, &commands, root, status_path);
            retry = now + 1000;
        }
        if (poll(sockets, 1 + MAX_CLIENTS, 25) < 0) continue;
        now = plugin_now();
        for (i = 1; i <= MAX_CLIENTS; i++) {
            if (sockets[i].fd >= 0 && !service_client(&sockets[i], &clients[i - 1], commands, now)) {
                close(sockets[i].fd);
                sockets[i].fd = -1;
            }
            if (sockets[i].fd < 0 && sockets[0].revents & POLLIN) {
                int fd = accept(listener, NULL, NULL);
                if (fd >= 0 && plugin_nonblock(fd)) {
                    sockets[i] = (struct pollfd){fd, POLLIN, 0};
                    clients[i - 1] = (struct client){.expires = now + CLIENT_MS};
                } else if (fd >= 0) {
                    close(fd);
                }
            }
        }
    }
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
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, halt);
    signal(SIGINT, halt);
    if (argc > 1 && !strncmp(argv[1], "--", 2))
        return plugin_package_main(argc, argv, root, enough_memory());
    /* A separate build for offline fixtures can point at disposable paths. */
#ifdef PLUGIN_TEST
    if (argc == 4) {
        root = argv[1];
        status_path = argv[2];
        port = (unsigned)strtoul(argv[3], NULL, 10);
        if (port == 0 || port > 65535) return 2;
    } else
#endif
    if (argc != 1) {
        fprintf(stderr, "usage: %s\n", argv[0]);
        return 2;
    }
    if (!enough_memory()) return 3;
    int listener = open_listener(port);
    if (listener < 0) return 1;
    ingress(listener, root, status_path);
    close(listener);
    return 0;
}
