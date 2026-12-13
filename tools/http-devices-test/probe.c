#define HTTP_DEVICES_CONFIG "devices.json"
/* Only the TCP connection is substituted. Python owns the other ends of
   the socket pairs, so even a broken address check cannot reach a LAN. */
#include "config_paths.h"
#include "routes_tv_lan.h"

static int mock_connect(int fd, const struct sockaddr *address, socklen_t size) {
    const struct sockaddr_in *target = (const struct sockaddr_in *)address;
    static int next = 0;
    const char *peer = getenv(next++ ? "SECOND" : "FIRST");
    if (size != sizeof(*target) || ntohs(target->sin_port) != 8081) abort();
    if (!peer) {
        errno = ECONNREFUSED;
        return -1;
    }
    if (dup2(atoi(peer), fd) < 0) abort();
    /* The mock must see EOF when the actual client closes its socket. */
    close(atoi(peer));
    return fcntl(fd, F_SETFL, O_NONBLOCK);
}

#define connect mock_connect
#define HTTP_QUEUE_DIR "."
#include "routes_http_devices.c"

/* This probe never commits a real Harmony device. */
void render_http_devices_save(int fd, const struct request *req) {
    (void)fd;
    (void)req;
    abort();
}

int main(int argc, char **argv) {
    struct request req = {0};
    if (argc != 4) return 2;
    signal(SIGPIPE, SIG_IGN);
    req.body = argv[3];
    if (!strcmp(argv[1], "command")) render_http_command(atoi(argv[2]), &req);
    else render_http_test(atoi(argv[2]), &req);
    return 0;
}
