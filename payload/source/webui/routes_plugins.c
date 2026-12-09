#include "routes_plugins.h"
#include "http.h"
#include "json.h"
#include "proc.h"
#include "routes_plugin_devices.h"
#include "../plugins/package.h"
#include "../plugins/wire.h"

#include <sys/un.h>

#define PLUGIN_TOOL "/data/codex/bin/plugin-service"
#define PLUGIN_SOCKET "/var/volatile/melodious-plugins.sock"
#define PLUGIN_UPLOAD_TYPE "application/octet-stream"

static void failure(int fd, const char *status, const char *code)
{
    FILE *out = send_json_start(fd, status);
    if (!out) return;
    fputs("{\"ok\":false,\"error\":", out);
    json_write_string(out, code);
    fputs("}\n", out);
    fclose(out);
}

static void status_reply(int fd, const char *json)
{
    FILE *out = send_json_start(fd, "200 OK");
    if (!out) return;
    fputs(json, out);
    fclose(out);
}

static void send_result(int fd, const char *command, size_t cap)
{
    char *buf = malloc(cap);
    if (!buf) {
        failure(fd, "503 Service Unavailable", "out_of_memory");
        return;
    }
    int rc = run_cmd_timed(command, buf, cap, 10000);
    size_t len = strlen(buf);
    if (rc < 0 || !len || len == cap - 1 || buf[0] != '{' || buf[len - 1] != '\n') {
        failure(fd, "503 Service Unavailable", "plugin_service_unavailable");
    } else {
        FILE *out = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (out) {
            fputs(buf, out);
            fclose(out);
        }
    }
    free(buf);
}

static void upload(int fd, const struct request *req, int inspect)
{
    if (strcmp(req->content_type, PLUGIN_UPLOAD_TYPE)) {
        failure(fd, "415 Unsupported Media Type", "expected_plugin_package");
        return;
    }
    if (req->body_len > PLUGIN_PACKAGE_MAX) {
        failure(fd, "413 Payload Too Large", "package_too_large");
        return;
    }
    char stage[] = "/var/volatile/melodious-plugin.XXXXXX";
    int temp = mkstemp(stage);
    if (temp < 0) {
        failure(fd, "503 Service Unavailable", "staging_failed");
        return;
    }
    size_t written = 0;
    while (written < req->body_len) {
        ssize_t n = write(temp, req->body + written, req->body_len - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        written += (size_t)n;
    }
    if (close(temp) < 0 || written != req->body_len) {
        failure(fd, "503 Service Unavailable", "staging_failed");
    } else {
        char command[128];
        snprintf(command, sizeof(command), "%s %s %s", PLUGIN_TOOL, inspect ? "--inspect" : "--install", stage);
        send_result(fd, command, PLUGIN_MANIFEST_MAX + 128);
    }
    unlink(stage);
}

static void health(int fd)
{
    struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_path = PLUGIN_SOCKET};
    int socket_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (socket_fd >= 0) {
        struct timeval timeout = {1, 0};
        setsockopt(socket_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(socket_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        if (connect(socket_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            char data[PLUGIN_STATUS_MAX];
            size_t used = 0;
            while (used < sizeof(data) - 1) {
                ssize_t n = recv(socket_fd, data + used, sizeof(data) - 1 - used, 0);
                if (n <= 0) break;
                used += (size_t)n;
                if (data[used - 1] == '\n') {
                    data[used] = '\0';
                    close(socket_fd);
                    status_reply(fd, data);
                    return;
                }
            }
        }
        close(socket_fd);
    }
    failure(fd, "503 Service Unavailable", "plugin_service_unavailable");
}

static void mutate(int fd, const struct request *req, int rollback)
{
    if (!request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    char id[49];
    if (req->body_len > 256 || json_top_string(req->body, "id", id, sizeof(id)) != 1 ||
        !id[0] || strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789_-.") != strlen(id)) {
        failure(fd, "400 Bad Request", "invalid_plugin_id");
        return;
    }
    /* The tool also validates namespacing; quoting prevents option parsing
       and no shell metacharacters from the client reach this command. */
    char command[160];
    snprintf(command, sizeof(command), "%s %s '%s'", PLUGIN_TOOL, rollback ? "--rollback" : "--remove", id);
    send_result(fd, command, 512);
}

void render_plugins(int fd, const struct request *req)
{
    int get = !strcmp(req->method, "GET");
    int post = !strcmp(req->method, "POST");
    if (get && !strcmp(req->path, "/api/plugins/v1")) {
        send_result(fd, PLUGIN_TOOL " --list", 8 * (PLUGIN_MANIFEST_MAX + 64) + 64);
    } else if (get && !strcmp(req->path, "/api/plugins/v1/health")) {
        health(fd);
    } else if (path_is(req->path, "/api/plugins/v1/devices")) {
        render_plugin_devices(fd, req);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/inspect")) {
        upload(fd, req, 1);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/install")) {
        upload(fd, req, 0);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/rollback")) {
        mutate(fd, req, 1);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/remove")) {
        mutate(fd, req, 0);
    } else {
        failure(fd, "404 Not Found", "unknown_plugin_route");
    }
}
