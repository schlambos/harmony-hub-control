/* First-party example of the Melodious v1 LAN worker protocol. */
#define _GNU_SOURCE
#include "../../payload/source/plugins/wire.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHANNEL 3
#define DEVICE_PORT 8383

static int full_write(int fd, const void *data, size_t size)
{
    while (size) {
        ssize_t n = send(fd, data, size, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data = (const char *)data + n;
        size -= (size_t)n;
    }
    return 1;
}

static int frame(const char *json)
{
    unsigned char header[4];
    size_t size = strlen(json);
    plugin_put_u32(header, (uint32_t)size);
    return full_write(CHANNEL, header, sizeof(header)) && full_write(CHANNEL, json, size);
}

static int wait_io(int fd, short events, uint64_t deadline)
{
    uint64_t now = plugin_now();
    struct pollfd io = {fd, events, 0};
    return now < deadline && poll(&io, 1, (int)(deadline - now)) > 0 && (io.revents & events);
}

static int read_level(const struct in_addr *ip, const char *path, uint64_t deadline, unsigned *level)
{
    struct sockaddr_in endpoint = {.sin_family = AF_INET, .sin_port = htons(DEVICE_PORT), .sin_addr = *ip};
    int fd = socket(AF_INET, SOCK_STREAM, 0), ok = 0, error = 0;
    socklen_t error_len = sizeof(error);
    if (fd < 0) return 0;
    if (!plugin_nonblock(fd)) goto done;
    if (connect(fd, (struct sockaddr *)&endpoint, sizeof(endpoint)) < 0 &&
        (errno != EINPROGRESS || !wait_io(fd, POLLOUT, deadline) ||
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_len) < 0 || error)) goto done;
    char request[160], answer[512];
    int n = snprintf(request, sizeof(request),
                     "POST %s HTTP/1.0\r\nHost: dimmer\r\nConnection: close\r\nContent-Length: 0\r\n\r\n", path);
    if (!full_write(fd, request, (size_t)n)) goto done;
    size_t used = 0;
    while (used < sizeof(answer) - 1 && wait_io(fd, POLLIN, deadline)) {
        ssize_t count = recv(fd, answer + used, sizeof(answer) - 1 - used, 0);
        if (count < 0 && (errno == EAGAIN || errno == EINTR)) continue;
        if (count <= 0) break;
        used += (size_t)count;
    }
    answer[used] = 0;
    char *body = strstr(answer, "\r\n\r\n");
    if (!body || (strncmp(answer, "HTTP/1.0 200 ", 13) && strncmp(answer, "HTTP/1.1 200 ", 13))) goto done;
    struct semantic_json_doc doc;
    if (!plugin_json(&doc, body + 4, strlen(body + 4))) goto done;
    *level = plugin_json_uint(&doc, plugin_field(&doc, 0, "level"), 101);
    ok = *level <= 100;
    free(doc.nodes);
done:
    close(fd);
    return ok;
}

static int send_command(const struct semantic_json_doc *doc, int params, char *device,
                        unsigned *level)
{
    char command[PLUGIN_ID_SIZE], address[16];
    struct in_addr ip;
    if (!plugin_json_eq(doc, plugin_field(doc, params, "phase"), SEMANTIC_JSON_STRING, "fire") ||
        !plugin_json_id(doc, plugin_field(doc, params, "deviceId"), device, 0) ||
        !plugin_json_id(doc, plugin_field(doc, params, "commandId"), command, 0)) return 0;
    int settings = plugin_field(doc, plugin_field(doc, params, "configuration"), "values");
    int host = plugin_field(doc, settings, "address");
    if (!plugin_json_type(doc, host, SEMANTIC_JSON_STRING)) return 0;
    size_t len = doc->nodes[host].end - doc->nodes[host].start;
    if (!len || len >= sizeof(address)) return 0;
    memcpy(address, doc->text + doc->nodes[host].start, len);
    address[len] = 0;
    if (inet_pton(AF_INET, address, &ip) != 1) return 0;
    const char *path;
    if (!strcmp(command, "toggle")) path = "/toggle";
    else if (!strcmp(command, "raise")) path = "/raise";
    else if (!strcmp(command, "lower")) path = "/lower";
    else return 0;
    unsigned budget = plugin_json_uint(doc, plugin_field(doc, params, "deadlineMs"), 0);
    /* Leave enough time for the worker reply to return before the hub deadline. */
    if (budget <= 20) return 0;
    return read_level(&ip, path, plugin_now() + (budget > 320 ? 300 : budget - 20), level);
}

static int handle(const struct semantic_json_doc *doc, int *ready)
{
    unsigned id = plugin_json_uint(doc, plugin_field(doc, 0, "id"), 0);
    if (!id) return 0;
    int method = plugin_field(doc, 0, "method"), params = plugin_field(doc, 0, "params");
    char response[256], device[PLUGIN_ID_SIZE] = "";
    unsigned level;
    int observed = 0, stop = 0;
    const char *payload = "\"error\":{\"code\":\"unsupported\"}";
    if (!*ready && plugin_json_eq(doc, method, SEMANTIC_JSON_STRING, "hello")) {
        if (plugin_json_uint(doc, plugin_field(doc, params, "major"), 0) == 1 &&
            plugin_json_uint(doc, plugin_field(doc, params, "minMinor"), 1) == 0) {
            payload = "\"result\":{\"major\":1,\"minor\":0}";
            *ready = 1;
        }
    } else if (*ready && plugin_json_eq(doc, method, SEMANTIC_JSON_STRING, "health")) {
        payload = "\"result\":{\"ready\":true}";
    } else if (*ready && plugin_json_eq(doc, method, SEMANTIC_JSON_STRING, "send")) {
        observed = send_command(doc, params, device, &level);
        payload = observed ? "\"result\":{\"outcome\":\"sent\"}" : "\"error\":{\"code\":\"unavailable\"}";
    } else if (*ready && plugin_json_eq(doc, method, SEMANTIC_JSON_STRING, "stop")) {
        payload = "\"result\":{}";
        stop = 1;
    }
    snprintf(response, sizeof(response), "{\"id\":%u,%s}", id, payload);
    if (!frame(response) || stop) return 0;
    if (observed) {
        snprintf(response, sizeof(response),
                 "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":true,"
                 "\"power\":\"%s\",\"level\":%u}}", device, level ? "on" : "off", level);
        if (!frame(response)) return 0;
    }
    return 1;
}

int main(void)
{
    struct plugin_frame input = {0};
    int ready = 0;
    for (;;) {
        int status = plugin_frame_read(CHANNEL, &input);
        if (status < 0) break;
        if (!status) continue;
        struct semantic_json_doc doc;
        if (!plugin_json(&doc, input.text, input.len)) break;
        int keep = handle(&doc, &ready);
        free(doc.nodes);
        plugin_frame_reset(&input);
        if (!keep) break;
    }
    plugin_frame_reset(&input);
    return 0;
}
