/*
 * /api/device-state (#307): the hub must parse exactly what the web app and the
 * Android app post, and refuse everything else.
 *
 * The bodies below are the ones those clients really send:
 *   tools/webui-sim/public/js/api.js  setDeviceState()  -> JSON.stringify
 *   Android/.../rest/CodexHubRestClient.kt  setTrackedState() -> buildJsonObject
 * (their own tests assert they send these; see
 * tools/webui-sim/test/device-state.test.mjs and
 * Android/core-protocol/src/test/kotlin/app/melodious/protocol/DeviceStateRequestParityTest.kt).
 *
 * Includes the real source and drives handle_client over a socketpair for the
 * refusals, which never reach the offline writer. Nothing touches a hub.
 */
#define main codex_webui_main
#include "../../payload/source/codex_webui.c"
#undef main

static int failures, checks;

static void check(const char *name, int ok) {
    checks++;
    if (ok) {
        printf("PASS %s\n", name);
    } else {
        printf("FAIL %s\n", name);
        failures++;
    }
}

/* The body the web app posts. */
static const char *WEB_BODY =
    "{\"deviceId\":\"12345678\",\"state\":\"Input\",\"value\":\"HDMI 2\"}";
/* The body the Android app posts (same three fields, same names). */
static const char *ANDROID_BODY =
    "{\"deviceId\":\"12345678\",\"state\":\"Input\",\"value\":\"HDMI 2\"}";

/* What the route accepts: three top-level plain strings, a numeric device id,
   the Input state and an input name that can go into the writer request. */
static int accepts(const char *body) {
    char device_id[32], state_name[32], value[96];
    if (json_top_string(body, "deviceId", device_id, sizeof(device_id)) != 1) return 0;
    if (json_top_string(body, "state", state_name, sizeof(state_name)) != 1) return 0;
    if (json_top_string(body, "value", value, sizeof(value)) != 1) return 0;
    if (!safe_device_id(device_id)) return 0;
    if (strcmp(state_name, "Input") != 0) return 0;
    return safe_input_name(value);
}

static int post(const char *path, const char *body) {
    int sv[2], code = 0;
    char request[1024], buf[512];
    ssize_t got;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    snprintf(request, sizeof(request),
        "POST %s HTTP/1.1\r\nHost: hub.local:8080\r\nContent-Type: application/json\r\n"
        "Content-Length: %lu\r\n\r\n%s",
        path, (unsigned long)strlen(body), body);
    send_all(sv[1], request, strlen(request));
    shutdown(sv[1], SHUT_WR);
    handle_client(sv[0]);
    close(sv[0]);
    got = read(sv[1], buf, sizeof(buf) - 1);
    close(sv[1]);
    buf[got > 0 ? got : 0] = 0;
    sscanf(buf, "HTTP/1.%*d %d", &code);
    return code;
}

/* True when the offline writer cannot even take its lock here, so an accepted
   request answers at once instead of waiting for a plugin that isn't running. */
static int writer_unavailable(void) {
    int fd = open(ACTIVITY_LOCK_FILE, O_RDWR | O_CREAT, 0600);
    if (fd < 0) return 1;
    close(fd);
    return 0;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    /* == The clients' bodies parse ======================================== */
    check("the web app's body is accepted", accepts(WEB_BODY));
    check("the Android app's body is accepted", accepts(ANDROID_BODY));
    {
        char device_id[32], state_name[32], value[96];
        json_top_string(WEB_BODY, "deviceId", device_id, sizeof(device_id));
        json_top_string(WEB_BODY, "state", state_name, sizeof(state_name));
        json_top_string(WEB_BODY, "value", value, sizeof(value));
        check("the three fields come out as sent",
            strcmp(device_id, "12345678") == 0 && strcmp(state_name, "Input") == 0 &&
            strcmp(value, "HDMI 2") == 0);
    }

    /* == Everything else is refused ======================================= */
    check("a missing deviceId is refused", !accepts("{\"state\":\"Input\",\"value\":\"HDMI 2\"}"));
    check("a missing state is refused", !accepts("{\"deviceId\":\"1\",\"value\":\"HDMI 2\"}"));
    check("a missing value is refused", !accepts("{\"deviceId\":\"1\",\"state\":\"Input\"}"));
    check("a deviceId that is not a number is refused",
        !accepts("{\"deviceId\":\"amp\",\"state\":\"Input\",\"value\":\"HDMI 2\"}"));
    check("a deviceId with a sign or a fraction is refused",
        !accepts("{\"deviceId\":\"-1\",\"state\":\"Input\",\"value\":\"HDMI 2\"}"));
    check("a state other than Input is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Power\",\"value\":\"On\"}"));
    check("an empty value is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":\"\"}"));
    check("a value with a quote is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":\"HD\\\"MI\"}"));
    check("a value with a backslash is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":\"HD\\\\MI\"}"));
    check("a value with a newline is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":\"HD\\nMI\"}"));
    check("a value that is not a string is refused",
        !accepts("{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":2}"));
    check("a value longer than 64 bytes is refused", !safe_input_name(
        "0123456789012345678901234567890123456789012345678901234567890123456789"));
    check("a 64 byte value is accepted", safe_input_name(
        "0123456789012345678901234567890123456789012345678901234567890123"));
    {
        /* A nested object of the same name must not be mistaken for the field. */
        const char *body = "{\"device\":{\"value\":\"SCART\"},\"deviceId\":\"1\","
                           "\"state\":\"Input\",\"value\":\"HDMI 2\"}";
        char value[96];
        json_top_string(body, "value", value, sizeof(value));
        check("a nested member of the same name is not read", strcmp(value, "HDMI 2") == 0);
    }

    /* == The route answers 400 before it reaches the writer ================ */
    check("POST /api/device-state without a body is 400", post("/api/device-state", "") == 400);
    check("POST /api/device-state with a bad deviceId is 400",
        post("/api/device-state", "{\"deviceId\":\"amp\",\"state\":\"Input\",\"value\":\"HDMI 2\"}") == 400);
    check("POST /api/device-state with a state other than Input is 400",
        post("/api/device-state", "{\"deviceId\":\"1\",\"state\":\"Power\",\"value\":\"On\"}") == 400);
    check("POST /api/device-state with a quoted value is 400",
        post("/api/device-state", "{\"deviceId\":\"1\",\"state\":\"Input\",\"value\":\"HD\\\"MI\"}") == 400);

    if (writer_unavailable()) {
        check("POST /api/device-state with the clients' body is not refused",
            post("/api/device-state", WEB_BODY) != 400);
    } else {
        printf("SKIP accepted-body route check: the offline writer's lock file is writable here\n");
    }

    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
