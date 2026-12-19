#include "routes_plugins.h"
#include "http.h"
#include "json.h"
#include "proc.h"
#include "routes_plugin_devices.h"
#include "../plugins/package.h"
#include "../plugins/proto.h"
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

static void send_result_timed(int fd, const char *command, size_t cap, int timeout_ms)
{
    char *buf = malloc(cap);
    if (!buf) {
        failure(fd, "503 Service Unavailable", "out_of_memory");
        return;
    }
    int rc = run_cmd_timed(command, buf, cap, timeout_ms);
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

static void send_result(int fd, const char *command, size_t cap)
{
    send_result_timed(fd, command, cap, 10000);
}

/* A successful user install also finishes any pending legacy TV conversion.
 * The script retires only daemons whose plugins are actually installed. Keep
 * the install's JSON and exit status; retirement output stays out of the reply. */
static void send_user_install_result(int fd, const char *command, size_t cap, int timeout_ms)
{
    static const char suffix[] =
        "; rc=$?; if [ \"$rc\" -eq 0 ]; then "
        "sh /data/codex/bundled_plugins.sh retire >/dev/null 2>&1; fi; exit \"$rc\"";
    size_t size = strlen(command) + sizeof(suffix);
    char *wrapped = malloc(size);
    if (!wrapped) {
        failure(fd, "503 Service Unavailable", "out_of_memory");
        return;
    }
    snprintf(wrapped, size, "%s%s", command, suffix);
    send_result_timed(fd, wrapped, cap, timeout_ms);
    free(wrapped);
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
        if (inspect) send_result(fd, command, PLUGIN_MANIFEST_MAX + 128);
        else send_user_install_result(fd, command, PLUGIN_MANIFEST_MAX + 128, 10000);
    }
    unlink(stage);
}

/* The app fetched index.json and posts one entry; the hub downloads the package
 * itself (plugin-service --fetch) and checks size and SHA-256 before it installs.
 * Fields beyond url, sha256 and size are ignored. */
static void install_from_repo(int fd, const struct request *req)
{
    if (!request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    char url[2048], sha256[65];
    int size = req->body_len <= 4096 ? json_top_int(req->body, "size", -1) : -1;
    if (req->body_len > 4096 || json_top_string(req->body, "url", url, sizeof(url)) != 1 ||
        json_top_string(req->body, "sha256", sha256, sizeof(sha256)) != 1 ||
        strlen(sha256) != 64 || strspn(sha256, "0123456789abcdefABCDEF") != 64 ||
        size < 8 || size > PLUGIN_PACKAGE_MAX ||
        !url[0] || strspn(url, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~:/?&=%+") != strlen(url)) {
        failure(fd, "400 Bad Request", "invalid_repository_entry");
        return;
    }
    /* The tool validates the host and path again; quoting keeps the values
       from the client out of the shell's grammar. */
    char command[2048 + 256];
    snprintf(command, sizeof(command), "%s --fetch '%s' '%s' %d", PLUGIN_TOOL, url, sha256, size);
    send_user_install_result(fd, command, PLUGIN_MANIFEST_MAX + 128, 75000);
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

static void plugin_pairing_request(int fd, const struct request *req)
{
    if (!request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    struct semantic_json_doc doc = {0};
    char id[PLUGIN_ID_SIZE], action[16];
    const char *params = "{}", *params_raw = NULL;
    size_t params_len = 2, raw_len = 0;
    int valid = req->body_len <= PLUGIN_FRAME_MAX - 512 && plugin_json(&doc, req->body, req->body_len);
    if (valid) {
        valid = plugin_json_id(&doc, plugin_field(&doc, 0, "id"), id, 1) &&
            plugin_json_text(req->body, req->body_len, "action", action, sizeof(action)) == 0 &&
            (!strcmp(action, "start") || !strcmp(action, "status") ||
             !strcmp(action, "submit") || !strcmp(action, "cancel"));
        free(doc.nodes);
    }
    if (!valid) {
        failure(fd, "422 Unprocessable Entity", "invalid_pairing_request");
        return;
    }
    if (plugin_json_raw_field(req->body, req->body_len, "params", &params_raw, &raw_len) == 0) {
        params = params_raw;
        params_len = raw_len;
    }
    if (params_len < 2 || params[0] != '{' || params_len > PLUGIN_FRAME_MAX - 512) {
        failure(fd, "422 Unprocessable Entity", "invalid_pairing_params");
        return;
    }
    size_t control_cap = params_len + 256;
    char *control = malloc(control_cap);
    char *reply = malloc(PLUGIN_FRAME_MAX);
    if (!control || !reply) {
        free(control);
        free(reply);
        failure(fd, "503 Service Unavailable", "out_of_memory");
        return;
    }
    int n = snprintf(control, control_cap,
                     "{\"op\":\"rpc\",\"plugin\":\"%s\",\"method\":\"pair.%s\",\"params\":%.*s,\"timeoutMs\":5000}",
                     id, action, (int)params_len, params);
    size_t reply_len = 0;
    int rc = n > 0 && (size_t)n < control_cap ?
        plugin_ctl_call(PLUGIN_CONTROL_SOCKET, control, (size_t)n, reply, PLUGIN_FRAME_MAX, &reply_len, 5500) : -1;
    if (rc < 0 || !reply_len || reply_len >= PLUGIN_FRAME_MAX || reply[0] != '{') {
        failure(fd, "503 Service Unavailable", "plugin_service_unavailable");
    } else {
        int ok = json_bool(reply, "ok", 0);
        FILE *out = send_json_start(fd, ok ? "200 OK" : "409 Conflict");
        if (out) {
            fwrite(reply, 1, reply_len, out);
            fputc('\n', out);
            fclose(out);
        }
    }
    free(control);
    free(reply);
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
    } else if (post && !strcmp(req->path, "/api/plugins/v1/pair")) {
        plugin_pairing_request(fd, req);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/inspect")) {
        upload(fd, req, 1);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/install")) {
        upload(fd, req, 0);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/install-from-repo")) {
        install_from_repo(fd, req);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/rollback")) {
        mutate(fd, req, 1);
    } else if (post && !strcmp(req->path, "/api/plugins/v1/remove")) {
        mutate(fd, req, 0);
    } else {
        failure(fd, "404 Not Found", "unknown_plugin_route");
    }
}
