/*
 * /api/device-screen "rows" (#310): the row edits the web app and the Android
 * app post must pass, and everything else must be refused before the offline
 * writer is asked.
 *
 * The bodies below are the ones those clients really send:
 *   tools/webui-sim/public/js/api.js  saveDeviceScreenRows() -> JSON.stringify
 *   Android/.../rest/CodexHubRestClient.kt  saveDeviceScreenRows() -> buildJsonObject
 * (their own tests assert they send these; see
 * tools/webui-sim/test/device-screen-rows.test.mjs and
 * Android/core-protocol/src/test/kotlin/app/melodious/protocol/DeviceScreenRowsTest.kt).
 *
 * Includes the real source, checks the parser and the writer request it
 * builds, and drives handle_client over a socketpair for the refusals, which
 * never reach the offline writer. Nothing touches a hub.
 */
#define main codex_webui_main
#include "../webui_test_unity.c"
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

/* The body the web app and the Android app post: the device, then one entry
   per row they changed. */
static const char *WEB_BODY =
    "{\"deviceId\":\"12345678\",\"rows\":["
    "{\"commandName\":\"PowerOn\",\"text\":\"Lights on\",\"functionId\":195,\"index\":0},"
    "{\"commandName\":\"PowerOff\",\"hidden\":true}]}";
static const char *ANDROID_BODY =
    "{\"deviceId\":\"12345678\",\"rows\":["
    "{\"commandName\":\"PowerOn\",\"text\":\"Lights on\",\"functionId\":195,\"index\":0},"
    "{\"commandName\":\"PowerOff\",\"hidden\":true}]}";

/* What the route accepts: a body whose rows pass the parser. */
static int accepts(const char *body) {
    struct semantic_json_doc doc;
    int root, ok;
    root = semantic_json_parse(&doc, body, strlen(body));
    ok = root >= 0 && rows_list_ok(&doc, rows_member(&doc, root, "rows"));
    free(doc.nodes);
    return ok;
}

static int post(const char *path, const char *body) {
    int sv[2], code = 0;
    char request[4096], buf[512];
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
    char out[1024];
    int written;
    signal(SIGPIPE, SIG_IGN);

    /* == The clients' bodies parse ======================================== */
    check("the web app's body is accepted", accepts(WEB_BODY));
    check("the Android app's body is accepted", accepts(ANDROID_BODY));
    check("a row edit may carry one change only",
        accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"hidden\":false}]}"));
    check("a 64 byte name is accepted",
        accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"text\":"
            "\"0123456789012345678901234567890123456789012345678901234567890123\"}]}"));
    check("a function ID of 300 is accepted",
        accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":300}]}"));
    check("an index of 255 is accepted",
        accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"index\":255}]}"));

    /* == Everything else is refused ======================================= */
    check("rows that are not a list are refused", !accepts("{\"rows\":{}}"));
    check("rows that are a string are refused", !accepts("{\"rows\":\"PowerOn\"}"));
    check("an empty list is refused", !accepts("{\"rows\":[]}"));
    check("a row edit that is not an object is refused", !accepts("{\"rows\":[\"PowerOn\"]}"));
    check("an unexpected field is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"colour\":\"red\"}]}"));
    check("a row edit with no command is refused", !accepts("{\"rows\":[{\"text\":\"Lights\"}]}"));
    check("a row edit that changes nothing is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\"}]}"));
    check("a command name that is not a string is refused",
        !accepts("{\"rows\":[{\"commandName\":7,\"hidden\":true}]}"));
    check("an empty command name is refused",
        !accepts("{\"rows\":[{\"commandName\":\"\",\"hidden\":true}]}"));
    check("a command name longer than 64 bytes is refused",
        !accepts("{\"rows\":[{\"commandName\":"
            "\"01234567890123456789012345678901234567890123456789012345678901234\",\"hidden\":true}]}"));
    check("a command name with a quote is refused",
        !accepts("{\"rows\":[{\"commandName\":\"Pow\\\"erOn\",\"hidden\":true}]}"));
    check("a command name with a backslash is refused",
        !accepts("{\"rows\":[{\"commandName\":\"Pow\\\\erOn\",\"hidden\":true}]}"));
    check("a command name with a newline is refused",
        !accepts("{\"rows\":[{\"commandName\":\"Pow\\nerOn\",\"hidden\":true}]}"));
    check("an empty text is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"text\":\"\"}]}"));
    check("a text longer than 64 bytes is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"text\":"
            "\"01234567890123456789012345678901234567890123456789012345678901234\"}]}"));
    check("a text with an escape is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"text\":\"Lights\\u00e9\"}]}"));
    check("a text that is not a string is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"text\":7}]}"));
    check("a function ID above 300 is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":301}]}"));
    check("a negative function ID is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":-1}]}"));
    check("a function ID with a fraction is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":1.5}]}"));
    check("a function ID in exponent form is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":1e2}]}"));
    check("a function ID that is a string is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":\"195\"}]}"));
    check("an index above 255 is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"index\":256}]}"));
    check("a negative index is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"index\":-1}]}"));
    check("a hidden value that is not a boolean is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"hidden\":\"yes\"}]}"));
    check("a hidden value of null is refused",
        !accepts("{\"rows\":[{\"commandName\":\"PowerOn\",\"hidden\":null}]}"));
    check("a body that is not JSON is refused", !accepts("{\"rows\":[{\"commandName\":"));

    /* == The writer request carries the list as it came in ================ */
    {
        const char *rows = "[{\"commandName\":\"PowerOn\",\"text\":\"Lights on\"}]";
        const char *keys = "{\"Menu\":{\"command\":\"Hdmi1\"}}";
        written = device_screen_request_text(out, sizeof(out), "r1", "12345678", 0, 1, 0,
            NULL, 0, rows, strlen(rows));
        check("a dry run carries the rows and nothing else",
            written > 0 && strcmp(out,
                "{\"id\":\"r1\",\"op\":\"CommitDeviceScreen\",\"deviceId\":\"12345678\",\"remove\":false,"
                "\"dryRun\":true,\"resetKeys\":false,\"rows\":"
                "[{\"commandName\":\"PowerOn\",\"text\":\"Lights on\"}]}") == 0);
        written = device_screen_request_text(out, sizeof(out), "r1", "12345678", 0, 0, 0,
            keys, strlen(keys), rows, strlen(rows));
        check("keys and rows go in one request",
            written > 0 && strstr(out, "\"hardKeys\":{\"Menu\":{\"command\":\"Hdmi1\"}}") != NULL &&
            strstr(out, "\"rows\":[{\"commandName\":\"PowerOn\",\"text\":\"Lights on\"}]") != NULL &&
            strstr(out, "\"dryRun\":false") != NULL);
        written = device_screen_request_text(out, sizeof(out), "r1", "12345678", 1, 0, 1,
            NULL, 0, NULL, 0);
        check("a remove with no list is unchanged",
            written > 0 && strcmp(out,
                "{\"id\":\"r1\",\"op\":\"CommitDeviceScreen\",\"deviceId\":\"12345678\",\"remove\":true,"
                "\"dryRun\":false,\"resetKeys\":true}") == 0);
        written = device_screen_request_text(out, 64, "r1", "12345678", 0, 0, 0,
            NULL, 0, rows, strlen(rows));
        check("a request that does not fit is refused", written < 0);
    }

    /* == The route answers 400 before it reaches the writer ================ */
    check("POST /api/device-screen without a deviceId is 400",
        post("/api/device-screen", "{\"rows\":[{\"commandName\":\"PowerOn\",\"hidden\":true}]}") == 400);
    check("POST /api/device-screen with a bad deviceId is 400",
        post("/api/device-screen", "{\"deviceId\":\"amp\",\"rows\":[{\"commandName\":\"PowerOn\",\"hidden\":true}]}") == 400);
    check("POST /api/device-screen with an unexpected row field is 400",
        post("/api/device-screen", "{\"deviceId\":\"1\",\"rows\":[{\"commandName\":\"PowerOn\",\"colour\":\"red\"}]}") == 400);
    check("POST /api/device-screen with a function ID above 300 is 400",
        post("/api/device-screen", "{\"deviceId\":\"1\",\"rows\":[{\"commandName\":\"PowerOn\",\"functionId\":301}]}") == 400);
    check("POST /api/device-screen with rows that are not a list is 400",
        post("/api/device-screen", "{\"deviceId\":\"1\",\"rows\":{}}") == 400);
    check("POST /api/device-screen with a key patch that is not an object is 400",
        post("/api/device-screen", "{\"deviceId\":\"1\",\"hardKeys\":[]}") == 400);

    if (writer_unavailable()) {
        check("POST /api/device-screen with the clients' body is not refused",
            post("/api/device-screen", "{\"deviceId\":\"12345678\",\"dryRun\":true,\"rows\":["
                "{\"commandName\":\"PowerOn\",\"text\":\"Lights on\",\"functionId\":195,\"index\":0}]}") != 400);
    } else {
        printf("SKIP accepted-body route check: the offline writer's lock file is writable here\n");
    }

    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
