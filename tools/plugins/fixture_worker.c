/* Offline supervisor fixture. Only the test registry can install it. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

static int transfer(void *data, size_t len, int writing)
{
    while (len) {
        ssize_t count = writing ? write(3, data, len) : read(3, data, len);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        data = (char *)data + count;
        len -= (size_t)count;
    }
    return 1;
}

static int send_frame(const char *text)
{
    size_t len = strlen(text);
    unsigned char header[4] = {0, 0, len >> 8, len};
    /* Fragment the length and payload even on a blocking socket. */
    return transfer(header, 1, 1) && transfer(header + 1, 3, 1) &&
        transfer((void *)text, 3, 1) && transfer((void *)text + 3, len - 3, 1);
}

int main(void)
{
    struct rlimit descriptors;
    if (getuid() < 20000 || getenv("PATH") || getgroups(0, NULL) != 0 ||
        access("/proc/self/fd", F_OK) == 0 || access("/data", F_OK) == 0 ||
        getrlimit(RLIMIT_NOFILE, &descriptors) != 0 || descriptors.rlim_cur != 24 ||
        fcntl(4, F_GETFD) != -1) return 90;
#ifdef FIXTURE_NO_HELLO
    for (;;) pause();
#endif
    for (;;) {
        unsigned char header[4];
        char request[512], response[128];
        unsigned id;
        if (!transfer(header, sizeof(header), 0)) return 0;
        size_t len = (size_t)header[0] << 24 | (size_t)header[1] << 16 |
            (size_t)header[2] << 8 | header[3];
        if (len >= sizeof(request) || !transfer(request, len, 0)) return 91;
        request[len] = '\0';
        if (sscanf(request, "{\"id\":%u,", &id) != 1) return 92;
        const char *result = "{}";
        if (strstr(request, "\"method\":\"hello\"")) {
            result = "{\"major\":1,\"minor\":0}";
        } else if (strstr(request, "\"method\":\"health\"")) {
            result = "{\"ready\":true}";
        } else if (strstr(request, "\"method\":\"send\"")) {
            if (strstr(request, "\"commandId\":\"crash\"")) raise(SIGABRT);
            if (strstr(request, "\"commandId\":\"hang\"")) for (;;) pause();
            if (strstr(request, "\"commandId\":\"malformed\"")) {
                send_frame("{not json}");
                continue;
            }
            if (strstr(request, "\"commandId\":\"oversize\"")) {
                unsigned char oversized[] = {0, 0, 128, 1};
                transfer(oversized, sizeof(oversized), 1);
                continue;
            }
            result = "{\"outcome\":\"sent\"}";
        }
        snprintf(response, sizeof(response), "{\"id\":%u,\"result\":%s}", id, result);
        if (!send_frame(response) || strstr(request, "\"method\":\"stop\"")) return 0;
    }
}
