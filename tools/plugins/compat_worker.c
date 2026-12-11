/* Offline v1.1 worker fixture for the supervisor's new surfaces: the control
   socket's RPC path, brokered vault/system syscalls, phased sends with lease
   expiry and state events. Only the test registry installs it; it never
   touches a network, a TV or a file outside the brokered vault. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHANNEL 3
#define FRAME_MAX 8192
#define PROBE_VALUE "melodious-vault-probe"

static char pending[FRAME_MAX];
static int have_pending;
static unsigned sends;
static char last_phase[16] = "fire";
static char last_device[64] = "";

static int io_all(void *data, size_t len, int writing)
{
    while (len) {
        ssize_t count = writing ? write(CHANNEL, data, len) : read(CHANNEL, data, len);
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
    unsigned char header[4] = {(unsigned char)(len >> 24), (unsigned char)(len >> 16),
                               (unsigned char)(len >> 8), (unsigned char)len};
    return io_all(header, sizeof(header), 1) && io_all((void *)text, len, 1);
}

static int recv_frame(char *buf, size_t cap)
{
    unsigned char header[4];
    size_t len;
    if (!io_all(header, sizeof(header), 0)) return 0;
    len = (size_t)header[0] << 24 | (size_t)header[1] << 16 | (size_t)header[2] << 8 | header[3];
    if (!len || len >= cap) return 0;
    if (!io_all(buf, len, 0)) return 0;
    buf[len] = '\0';
    return 1;
}

/* The fixture only ever exchanges flat, escape-free JSON of its own making. */
static int json_text(const char *json, const char *key, char *out, size_t cap)
{
    char needle[64];
    const char *p, *end;
    size_t len;
    snprintf(needle, sizeof(needle), "\"%s\":\"", key);
    p = strstr(json, needle);
    if (!p) return 0;
    p += strlen(needle);
    end = strchr(p, '"');
    if (!end) return 0;
    len = (size_t)(end - p);
    if (len >= cap) return 0;
    memcpy(out, p, len);
    out[len] = '\0';
    return 1;
}

static unsigned json_id(const char *json)
{
    const char *p = strstr(json, "\"id\":");
    unsigned value = 0;
    if (!p) return 0;
    p += 5;
    while (*p >= '0' && *p <= '9') value = value * 10 + (unsigned)(*p++ - '0');
    return value;
}

static int reply_result(unsigned id, const char *result)
{
    char frame[2048];
    snprintf(frame, sizeof(frame), "{\"id\":%u,\"result\":%s}", id, result);
    return send_frame(frame);
}

static int reply_error(unsigned id, const char *code)
{
    char frame[256];
    snprintf(frame, sizeof(frame), "{\"id\":%u,\"error\":{\"code\":\"%s\"}}", id, code);
    return send_frame(frame);
}

static int handle_frame(const char *frame);

static int broker_call(const char *method, const char *params, char *out, size_t cap)
{
    static unsigned seq = 500000;
    char request[1024];
    char frame[FRAME_MAX];
    snprintf(request, sizeof(request), "{\"id\":%u,\"method\":\"%s\",\"params\":%s}",
             ++seq, method, params);
    if (!send_frame(request)) return 0;
    have_pending = 0;
    while (!have_pending) {
        if (!recv_frame(frame, sizeof(frame))) return 0;
        if (!handle_frame(frame)) return 0;
    }
    snprintf(out, cap, "%s", pending);
    return 1;
}

static int do_vault(char *detail, size_t cap)
{
    char out[FRAME_MAX], value[128], params[512];
    if (!broker_call("vault.set", "{\"key\":\"probe\",\"data\":\"" PROBE_VALUE "\"}", out, sizeof(out)))
        return 0;
    if (!strstr(out, "\"result\"")) {
        snprintf(detail, cap, "set:%s", strstr(out, "\"code\":\"") ? strstr(out, "\"code\":\"") + 8 : "?");
        return 0;
    }
    if (!broker_call("vault.get", "{\"key\":\"probe\"}", out, sizeof(out))) return 0;
    if (!json_text(out, "data", value, sizeof(value)) || strcmp(value, PROBE_VALUE)) {
        snprintf(detail, cap, "get-mismatch");
        return 0;
    }
    /* Leave a record the test can read straight off the hub's flash. */
    snprintf(params, sizeof(params), "{\"key\":\"probe.last\",\"data\":\"%s\"}", value);
    if (!broker_call("vault.set", params, out, sizeof(out))) return 0;
    if (!broker_call("vault.list", "{\"prefix\":\"probe\"}", out, sizeof(out))) return 0;
    if (!strstr(out, "probe.last")) {
        snprintf(detail, cap, "list-missing");
        return 0;
    }
    if (!broker_call("vault.delete", "{\"key\":\"probe\"}", out, sizeof(out))) return 0;
    snprintf(detail, cap, "ok");
    return 1;
}

static int do_syscall_probe(const char *method, const char *params, const char *field, char *detail, size_t cap)
{
    char out[FRAME_MAX];
    if (!broker_call(method, params, out, sizeof(out))) return 0;
    if (strstr(out, "\"result\"")) {
        snprintf(detail, cap, "ok");
        return 1;
    }
    snprintf(detail, cap, "%s", strstr(out, "\"code\":\"") ? strstr(out, "\"code\":\"") + 8 : "error");
    (void)field;
    return 1;
}

static int handle_send(unsigned id, const char *frame)
{
    char device[64] = "", command[64] = "", phase[16] = "fire", detail[128] = "ok", result[512];
    if (!json_text(frame, "deviceId", device, sizeof(device))) return reply_error(id, "invalid");
    if (!json_text(frame, "commandId", command, sizeof(command))) return reply_error(id, "invalid");
    json_text(frame, "phase", phase, sizeof(phase));
    if (!phase[0]) snprintf(phase, sizeof(phase), "fire");
    snprintf(last_device, sizeof(last_device), "%s", device);
    snprintf(last_phase, sizeof(last_phase), "%s", phase);
    sends++;

    if (!strcmp(command, "vault")) {
        if (!do_vault(detail, sizeof(detail))) {
            snprintf(result, sizeof(result), "{\"outcome\":\"sent\",\"vault\":\"fail:%s\"}", detail);
            return reply_result(id, result);
        }
    } else if (!strcmp(command, "wol")) {
        if (!do_syscall_probe("system.wol", "{\"mac\":\"02:00:5e:00:00:01\"}", "wol", detail, sizeof(detail)))
            return reply_error(id, "failed");
    } else if (!strcmp(command, "arp")) {
        if (!do_syscall_probe("system.arp", "{\"ip\":\"127.0.0.1\"}", "arp", detail, sizeof(detail)))
            return reply_error(id, "failed");
    } else if (!strcmp(command, "hang")) {
        for (;;) pause();
    }

    snprintf(result, sizeof(result), "{\"outcome\":\"sent\",\"detail\":\"%s\"}", detail);
    if (!reply_result(id, result)) return 0;

    char event[512];
    snprintf(event, sizeof(event),
             "{\"event\":\"state.changed\",\"params\":{\"deviceId\":\"%s\",\"reachable\":true,"
             "\"level\":%u,\"input\":\"%s\"}}",
             last_device, sends, last_phase);
    return send_frame(event);
}

static int handle_frame(const char *frame)
{
    unsigned id;
    if (!strstr(frame, "\"method\":")) {
        /* A reply to one of our own brokered syscalls. */
        snprintf(pending, sizeof(pending), "%s", frame);
        have_pending = 1;
        return 1;
    }
    id = json_id(frame);
    if (!id) return 0;
    if (strstr(frame, "\"method\":\"hello\"")) return reply_result(id, "{\"major\":1,\"minor\":1}");
    if (strstr(frame, "\"method\":\"health\"")) return reply_result(id, "{\"ready\":true}");
    if (strstr(frame, "\"method\":\"stop\"")) return reply_result(id, "{}") ? 0 : 0;
    if (strstr(frame, "\"method\":\"send\"")) return handle_send(id, frame);
    if (strstr(frame, "\"method\":\"state.get\"")) {
        char result[256];
        snprintf(result, sizeof(result), "{\"state\":{\"reachable\":true,\"level\":%u,\"input\":\"%s\"}}",
                 sends, last_phase);
        return reply_result(id, result);
    }
    return reply_error(id, "unsupported");
}

int main(void)
{
    char frame[FRAME_MAX];
    while (recv_frame(frame, sizeof(frame))) {
        if (!handle_frame(frame)) break;
    }
    return 0;
}
