/* Host probe for payload/source/http_worker.c. No real network connection is
 * made: connect is replaced with inherited socket pairs, and port 8103 is
 * held in EINPROGRESS while poll hides its events to test the 1 s deadline.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define TEST_HOLD_PORT 8103
#define TEST_REFUSED_PORT 8104
#define TEST_PEERS 64

static int peers[TEST_PEERS];
static int peer_count;
static int next_peer;
static int connect_calls;
static int held_fd = -1;

static int mock_connect(int fd, const struct sockaddr *address, socklen_t size) {
    const struct sockaddr_in *target = (const struct sockaddr_in *)address;
    if (size != sizeof(*target) || target->sin_family != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    connect_calls++;
    held_fd = -1;
    unsigned port = ntohs(target->sin_port);
    if (port == TEST_REFUSED_PORT) {
        errno = ECONNREFUSED;
        return -1;
    }
    if (port == TEST_HOLD_PORT) {
        held_fd = fd;
        errno = EINPROGRESS;
        return -1;
    }
    if (next_peer >= peer_count) {
        errno = ECONNREFUSED;
        return -1;
    }
    int peer = peers[next_peer++];
    if (dup2(peer, fd) < 0) return -1;
    close(peer);
    return fcntl(fd, F_SETFL, O_NONBLOCK);
}

static int mock_poll(struct pollfd *fds, nfds_t count, int timeout) {
    short saved = 0;
    int found = 0;
    if (held_fd >= 0) {
        for (nfds_t i = 0; i < count; i++) {
            if (fds[i].fd != held_fd) continue;
            saved = fds[i].events;
            fds[i].events = 0;
            found = 1;
            break;
        }
    }
    int result = poll(fds, count, timeout);
    if (found) {
        for (nfds_t i = 0; i < count; i++) {
            if (fds[i].fd != held_fd) continue;
            fds[i].events = saved;
            fds[i].revents = 0;
            break;
        }
    }
    return result;
}

#define poll mock_poll
#include "../../payload/source/plugins/sdk/worker_runtime.c"
#undef poll
#define HTTP_CONNECT mock_connect
#define main http_worker_main
#include "../../payload/source/http_worker.c"
#undef main
#undef HTTP_CONNECT

static int self_test(void) {
    struct in_addr address;
    inet_pton(AF_INET, "127.0.0.1", &address);
    if (!hub_address(address)) return 10;
    inet_pton(AF_INET, "10.1.2.3", &address);
    if (!private_destination(address)) return 11;
    inet_pton(AF_INET, "172.16.2.3", &address);
    if (!private_destination(address)) return 12;
    inet_pton(AF_INET, "172.32.2.3", &address);
    if (private_destination(address)) return 13;
    inet_pton(AF_INET, "192.168.2.3", &address);
    if (!private_destination(address)) return 14;
    inet_pton(AF_INET, "8.8.8.8", &address);
    if (private_destination(address)) return 15;
    if (!valid_slot("cmd1") || !valid_slot("cmd30") || valid_slot("cmd31") ||
        valid_slot("cmd01") || !valid_slot("poweron") || !valid_slot("poweroff")) return 16;
    const char *http204 = "HTTP/1.1 204 No Content\r\n\r\n";
    const char *http302 = "HTTP/1.0 302 Found\r\n\r\n";
    const char *invalid = "not HTTP\r\n\r\n";
    if (response_status(http204, strlen(http204)) != 204 ||
        response_status(http302, strlen(http302)) != 302 ||
        response_status(invalid, strlen(invalid)) >= 0) return 17;

    unsigned local_private = 0;
    struct ifaddrs *list = NULL;
    if (getifaddrs(&list) != 0) return 18;
    for (struct ifaddrs *item = list; item; item = item->ifa_next) {
        if (!item->ifa_addr || item->ifa_addr->sa_family != AF_INET) continue;
        struct in_addr local = ((struct sockaddr_in *)item->ifa_addr)->sin_addr;
        if (!private_destination(local)) continue;
        local_private++;
        if (!hub_address(local)) {
            freeifaddrs(list);
            return 19;
        }
    }
    freeifaddrs(list);
    if (!local_private) return 20;
    printf("guard self-test: %u local private interface(s), loopback and public ranges: OK\n",
           local_private);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--self-test")) return self_test();
    if (argc < 2 || argc - 2 > TEST_PEERS) return 2;
    int ipc = atoi(argv[1]);
    if (ipc != IPC_FD && dup2(ipc, IPC_FD) < 0) return 3;
    for (int i = 2; i < argc; i++) peers[peer_count++] = atoi(argv[i]);
    int result = http_worker_main();
    fprintf(stderr, "mock-connects=%d\n", connect_calls);
    return result;
}
