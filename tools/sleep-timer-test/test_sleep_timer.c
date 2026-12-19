/*
 * GET, POST and DELETE /api/sleep-timer: the browser's way to the stock sleep
 * timer (the engine's :8088 socket wants an Origin header a browser can't
 * send). The engine here is a fake codex_hbus (run.sh) that keeps the timer in
 * files: harmony.engine?setsleeptimer sets, replaces and cancels it, and the
 * state digest carries sleepTimerId, sleepTimerValue (the end, on the hub's
 * clock) and time (the hub's clock). Includes the real source and drives
 * handle_client over a socketpair; nothing touches a hub or the network.
 */
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void check(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s\n  %s\n", name, detail ? detail : "");
        failures++;
    }
}

static void put(const char *name, const char *text) {
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    f = fopen(path, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", path);
        exit(1);
    }
    fputs(text, f);
    fclose(f);
}

static void drop(const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    unlink(path);
}

static char *get(const char *name) {
    static char buf[16384];
    char path[512];
    FILE *f;
    size_t n;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    buf[0] = 0;
    f = fopen(path, "r");
    if (!f) return buf;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

/* How many times the engine was sent this command. */
static int sent(const char *cmd) {
    const char *p = get("hbus.log");
    int n = 0;
    while ((p = strstr(p, cmd)) != NULL) {
        n++;
        p += strlen(cmd);
    }
    return n;
}

/* The hub's state: which activity runs, its clock, and the timer. */
static void hub(const char *activity, long now, long timer_id, long timer_end) {
    char text[32];
    put("activity", activity);
    snprintf(text, sizeof(text), "%ld", now);
    put("now", text);
    snprintf(text, sizeof(text), "%ld", timer_id);
    put("timer_id", text);
    snprintf(text, sizeof(text), "%ld", timer_end);
    put("timer_end", text);
    drop("style");
    drop("engine-down");
    drop("engine-unknown");
    drop("digest-bad");
    drop("digest-bad-after-set");
    drop("digest-stale");
    drop("hbus.log");
    drop("webui_auth.conf");
    put("hub_id", "12345678\n");
}

static char body[8192];

/* One request through handle_client: the status, with the body in `body`. */
static int call(const char *method, const char *extra_headers, const char *payload) {
    int sv[2], code = 0;
    char request[2048], buf[8192];
    size_t total = 0, plen = payload ? strlen(payload) : 0;
    ssize_t got;
    char *split;
    body[0] = 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1;
    snprintf(request, sizeof(request),
        "%s /api/sleep-timer HTTP/1.1\r\nHost: hub.local:8080\r\n%sContent-Length: %lu\r\n\r\n%s",
        method, extra_headers, (unsigned long)plen, payload ? payload : "");
    send_all(sv[1], request, strlen(request));
    shutdown(sv[1], SHUT_WR);
    handle_client(sv[0]);
    close(sv[0]);
    while (total + 1 < sizeof(buf) && (got = read(sv[1], buf + total, sizeof(buf) - 1 - total)) > 0) total += (size_t)got;
    close(sv[1]);
    buf[total] = 0;
    sscanf(buf, "HTTP/1.%*d %d", &code);
    split = strstr(buf, "\r\n\r\n");
    if (split) snprintf(body, sizeof(body), "%s", split + 4);
    return code;
}

#define JSON "Content-Type: application/json\r\n"

static int has(const char *text) { return strstr(body, text) != NULL; }
static long num(const char *key) { return json_top_int(body, key, -999999); }
static int state_is(const char *want) {
    char s[32];
    return json_top_string(body, "state", s, sizeof(s)) == 1 && strcmp(s, want) == 0;
}

int main(void) {
    int code;
    signal(SIGPIPE, SIG_IGN);

    /* == Sign-in and same-origin ======================================== */
    hub("7", 1000, 1, 2800);
    put("webui_auth.conf", "enabled=1\nusername=admin\npassword=secret\n");
    code = call("GET", "", NULL);
    check("sign-in on: GET without credentials is 401", code == 401, body);
    code = call("POST", JSON, "{\"minutes\":30}");
    check("sign-in on: POST without credentials is 401", code == 401, body);
    code = call("DELETE", JSON, NULL);
    check("sign-in on: DELETE without credentials is 401", code == 401, body);
    check("sign-in on: nothing reached the engine", get("hbus.log")[0] == 0, get("hbus.log"));
    {
        char b64[128], hdr[256];
        base64_encode_text("admin:secret", b64, sizeof(b64));
        snprintf(hdr, sizeof(hdr), "Authorization: Basic %s\r\n", b64);
        code = call("GET", hdr, NULL);
        check("sign-in on: GET with the right credentials is 200", code == 200 && state_is("on"), body);
    }

    hub("7", 1000, -1, 0);
    code = call("POST", "", "{\"minutes\":30}");
    check("POST without a JSON content type is refused", code == 403, body);
    code = call("DELETE", "", NULL);
    check("DELETE without a JSON content type is refused", code == 403, body);
    code = call("POST", JSON "Origin: http://evil.example\r\n", "{\"minutes\":30}");
    check("POST from another site is refused", code == 403, body);
    code = call("DELETE", JSON "Origin: http://evil.example\r\n", NULL);
    check("DELETE from another site is refused", code == 403, body);
    check("a refused request never reached the engine", sent("setsleeptimer") == 0, get("hbus.log"));
    code = call("POST", JSON "Origin: http://hub.local:8080\r\n", "{\"minutes\":30}");
    check("POST from the hub's own page is accepted", code == 200, body);
    code = call("PUT", JSON, "{\"minutes\":30}");
    check("another method is not a route", code != 200, body);

    /* == Reading the timer ============================================== */
    hub("7", 1000, -1, 0);
    code = call("GET", "", NULL);
    check("no timer reads as off", code == 200 && state_is("off") && !has("remainingSeconds"), body);
    check("a read never sets anything", sent("setsleeptimer") == 0 && sent("connect.statedigest?get") == 1, get("hbus.log"));

    hub("7", 1000, 3, 2800);
    code = call("GET", "", NULL);
    check("a running timer reads its remaining seconds", code == 200 && state_is("on") && num("remainingSeconds") == 1800 && num("timerId") == 3, body);

    hub("7", 1000, 3, 2800);
    put("style", "strings");
    code = call("GET", "", NULL);
    check("the end time as a string reads the same", code == 200 && state_is("on") && num("remainingSeconds") == 1800, body);

    hub("7", 1000, 3, 2800);
    put("style", "float");
    code = call("GET", "", NULL);
    check("the end time as 2800.0 reads the same", code == 200 && state_is("on") && num("remainingSeconds") == 1800, body);

    hub("7", 1000, 3, 1000);
    code = call("GET", "", NULL);
    check("an end time equal to the hub's clock is off", code == 200 && state_is("off"), body);
    hub("7", 1000, 3, 900);
    code = call("GET", "", NULL);
    check("an end time already past is off, not negative", code == 200 && state_is("off") && !has("remainingSeconds"), body);

    hub("7", 1000000, 3, 1000090);
    code = call("GET", "", NULL);
    check("remaining is the end minus the digest's own time, not this machine's clock",
        code == 200 && state_is("on") && num("remainingSeconds") == 90, body);

    hub("-1", 1000, 3, 2800);
    code = call("GET", "", NULL);
    check("a timer left in a digest with no activity is off", code == 200 && state_is("off"), body);

    hub("7", 1000, 3, 2800);
    put("style", "noend");
    code = call("GET", "", NULL);
    check("a timer id with no end time is unknown, never off", code == 200 && state_is("unknown") && !has("remainingSeconds"), body);
    hub("7", 1000, 3, 2800);
    put("style", "noid");
    code = call("GET", "", NULL);
    check("a digest with no timer id is unknown, never off", code == 200 && state_is("unknown"), body);

    hub("7", 1000, 3, 2800);
    put("digest-bad", "1");
    code = call("GET", "", NULL);
    check("a digest that is not a 200 is a 502", code == 502 && has("\"ok\":false"), body);

    hub("7", 1000, 3, 2800);
    put("engine-down", "1");
    code = call("GET", "", NULL);
    check("engine unavailable on a read is a 502 that says so", code == 502 && has("isn't answering"), body);
    hub("7", 1000, 3, 2800);
    put("engine-unknown", "1");
    code = call("GET", "", NULL);
    check("a read that got no answer is a 502", code == 502 && has("didn't answer"), body);
    hub("7", 1000, 3, 2800);
    drop("hub_id");
    code = call("GET", "", NULL);
    check("a hub with no hub id is a 502", code == 502, body);

    /* == Setting the timer ============================================== */
    hub("7", 1000, -1, 0);
    code = call("POST", JSON, "{\"minutes\":30}");
    check("set 30 minutes answers on, 1800 s, with the engine's timer id",
        code == 200 && state_is("on") && num("remainingSeconds") == 1800 && num("timerId") == 1, body);
    check("the engine got interval 1800 once",
        sent("setsleeptimer {\"interval\":1800}") == 1 && sent("setsleeptimer") == 1, get("hbus.log"));
    check("the state came from the digest read back", sent("connect.statedigest?get") == 1, get("hbus.log"));
    code = call("GET", "", NULL);
    check("a later read agrees", code == 200 && state_is("on") && num("remainingSeconds") == 1800, body);

    hub("7", 1000, 1, 1900);
    code = call("POST", JSON, "{\"minutes\":60}");
    check("a second set replaces the first (new timer id, new end)",
        code == 200 && state_is("on") && num("remainingSeconds") == 3600 && num("timerId") == 3, body);
    check("a replacement sends one set", sent("setsleeptimer") == 1, get("hbus.log"));

    hub("7", 1000, -1, 0);
    code = call("POST", JSON, "{\"minutes\":1}");
    check("1 minute is the lowest", code == 200 && num("remainingSeconds") == 60, body);
    hub("7", 1000, -1, 0);
    code = call("POST", JSON, "{\"minutes\":240}");
    check("240 minutes is the highest", code == 200 && num("remainingSeconds") == 14400, body);

    {
        const char *bad[] = {"{\"minutes\":0}", "{\"minutes\":241}", "{\"minutes\":-1}", "{\"minutes\":1.5}",
            "{\"minutes\":\"30\"}", "{\"minutes\":null}", "{\"seconds\":1800}", "{}", "not json", ""};
        size_t i;
        hub("7", 1000, -1, 0);
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            code = call("POST", JSON, bad[i]);
            check(bad[i][0] ? bad[i] : "an empty body", code == 400 && has("1 to 240"), body);
        }
        code = call("POST", JSON, NULL);
        check("no body is refused", code == 400, body);
        check("refused bodies never reached the engine", get("hbus.log")[0] == 0, get("hbus.log"));
    }

    hub("-1", 1000, -1, 0);
    code = call("POST", JSON, "{\"minutes\":30}");
    check("no running activity: the engine's refusal comes back as a 409", code == 409 && has("Activity is not running."), body);
    check("the refused set changed nothing", strcmp(get("timer_id"), "-1") == 0, get("timer_id"));
    check("a refused set does not read the digest back", sent("connect.statedigest?get") == 0, get("hbus.log"));

    /* == Cancelling ===================================================== */
    hub("7", 1000, 3, 2800);
    code = call("DELETE", JSON, NULL);
    check("DELETE turns a running timer off", code == 200 && state_is("off"), body);
    check("DELETE sends interval -1 once", sent("setsleeptimer {\"interval\":-1}") == 1 && sent("setsleeptimer") == 1, get("hbus.log"));
    code = call("GET", "", NULL);
    check("a read after DELETE says off", code == 200 && state_is("off"), body);
    code = call("DELETE", JSON, NULL);
    check("DELETE with no timer is the engine's refusal, a 409", code == 409 && has("Timer is not set."), body);

    hub("-1", 1000, -1, 0);
    code = call("DELETE", JSON, NULL);
    check("DELETE with no running activity is a 409", code == 409 && has("Activity is not running."), body);

    /* == Requested and published state disagree ========================= */
    hub("7", 1000, -1, 0);
    put("digest-stale", "1");
    code = call("POST", JSON, "{\"minutes\":30}");
    check("a set the digest doesn't show is a 502, not a success",
        code == 502 && has("doesn't match") && !has("\"state\":\"on\""), body);
    hub("7", 1000, 3, 2800);
    put("digest-stale", "1");
    code = call("DELETE", JSON, NULL);
    check("a cancel the digest doesn't show is a 502, not a success", code == 502 && has("doesn't match"), body);

    hub("7", 1000, -1, 0);
    put("digest-bad-after-set", "1");
    code = call("POST", JSON, "{\"minutes\":30}");
    check("a set whose digest can't be read back answers unknown", code == 200 && state_is("unknown") && !has("remainingSeconds"), body);

    /* == The engine is not there ======================================== */
    hub("7", 1000, -1, 0);
    put("engine-down", "1");
    code = call("POST", JSON, "{\"minutes\":30}");
    check("engine unavailable on a set is a 502 that says so", code == 502 && has("isn't answering"), body);
    code = call("DELETE", JSON, NULL);
    check("engine unavailable on a cancel is a 502", code == 502 && has("isn't answering"), body);

    hub("7", 1000, -1, 0);
    put("engine-unknown", "1");
    code = call("POST", JSON, "{\"minutes\":30}");
    check("a set that got no answer says it may have changed",
        code == 502 && has("may or may not have changed"), body);
    check("a set that got no answer is sent once, never again", sent("setsleeptimer") == 1, get("hbus.log"));
    code = call("DELETE", JSON, NULL);
    check("a cancel that got no answer says it may have changed", code == 502 && has("may or may not have changed"), body);

    if (failures) {
        printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("ok: %d checks (sleep timer API)\n", checks);
    return 0;
}
