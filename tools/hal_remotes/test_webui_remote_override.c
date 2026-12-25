/*
 * The model picked for a paired remote with a screen (POST /api/remote-model
 * and modelOverrides in GET /api/remotes, routes_remotes.c). Raw HTTP requests
 * go through main.c's handle_client, so the dispatch, the write protections,
 * the handler and the file it keeps are the hub's own; only hal's rf.info and
 * the clock that times it are stand-ins. test_webui_remote_override.py builds
 * this with every path in a temporary directory and runs it twice: "save",
 * then "restart" in a new process, which has nothing but the file.
 */
#include <stdio.h>
#include <string.h>

#define run_hal_json test_run_hal_json
#define hold_now_ms test_now_ms
#define main codex_webui_main
#include "../../payload/source/webui/routes_remotes.c"
#include "../../payload/source/webui/main.c"
#undef main

static int failures, checks;

static void check(const char *what, int ok, const char *got) {
    checks++;
    if (ok) return;
    printf("FAIL %s: %s\n", what, got ? got : "");
    failures++;
}

/* -- hal's radio ----------------------------------------------------------- */

struct paired { int slot; const char *equad, *rfid, *skin; };
static struct paired radio[6];
static int radio_count, radio_down;
static char radio_text[4096];
static char radio_first[4096]; /* the next list, when it isn't radio_text */

/* How long hal takes for a list: about 16 ms on a hub, empty slots included,
 * and 2 seconds more for a slot that doesn't answer, which it leaves out. */
static int radio_ms = 16;
static long long clock_ms;

long long test_now_ms(void) { return clock_ms; }

static void pair_all(const struct paired *list, int count) {
    int i;
    size_t n;
    memcpy(radio, list, sizeof(*list) * (size_t)count);
    radio_count = count;
    /* hal's own shape: the hub's EquadID and RFID beside the list, all text. */
    n = (size_t)snprintf(radio_text, sizeof(radio_text),
        "{\"id\":1,\"data\":{\"EquadID\":\"34827\",\"RFID\":\"900000001\",\"Devices\":[");
    for (i = 0; i < count; i++) {
        n += (size_t)snprintf(radio_text + n, sizeof(radio_text) - n,
            "%s{\"EquadID\":\"%s\",\"SkinId\":\"%s\",\"DeviceIndex\":\"%d\",\"RFID\":\"%s\"}",
            i ? "," : "", list[i].equad, list[i].skin, list[i].slot, list[i].rfid);
    }
    snprintf(radio_text + n, sizeof(radio_text) - n, "],\"DeviceCount\":%d},\"code\":200}", count);
}

int test_run_hal_json(const char *cmd, const char *params, int timeout, char *out, size_t outlen) {
    (void)params; (void)timeout;
    out[0] = 0;
    if (radio_down || strcmp(cmd, "rf.info") != 0) return -1;
    clock_ms += radio_ms;
    snprintf(out, outlen, "%s", radio_first[0] ? radio_first : radio_text);
    radio_first[0] = 0;
    return 0;
}

/* -- requests ---------------------------------------------------------------- */

static char body[8192]; /* the last answer's */

static int http(const char *method, const char *path, const char *headers, const char *json) {
    static char raw[16384];
    char *end;
    int sv[2], code = 0;
    size_t n = 0;
    ssize_t got;
    pid_t pid;
    snprintf(raw, sizeof(raw), "%s %s HTTP/1.1\r\nHost: hub.local:8080\r\n%sContent-Length: %lu\r\n\r\n%s",
        method, path, headers, (unsigned long)strlen(json), json);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(2);
    fflush(stdout);
    pid = fork(); /* the server forks for every request too */
    if (pid == 0) {
        close(sv[1]);
        handle_client(sv[0]);
        _exit(0);
    }
    close(sv[0]);
    send_all(sv[1], raw, strlen(raw));
    while (n < sizeof(raw) - 1 && (got = read(sv[1], raw + n, sizeof(raw) - 1 - n)) > 0) n += (size_t)got;
    raw[n] = 0;
    close(sv[1]);
    waitpid(pid, NULL, 0);
    sscanf(raw, "HTTP/1.%*d %d", &code);
    end = strstr(raw, "\r\n\r\n");
    snprintf(body, sizeof(body), "%s", end ? end + 4 : "");
    return code;
}

#define JSON "Content-Type: application/json\r\n"

static int set_model(const char *rfid, int skin) {
    char json[96];
    snprintf(json, sizeof(json), "{\"rfid\":\"%s\",\"skinId\":%d}", rfid, skin);
    return http("POST", "/api/remote-model", JSON, json);
}

/* -- what is kept and what is shown --------------------------------------------- */

static const char *saved(void) {
    static char text[512];
    read_text(REMOTE_MODELS_CONF, text, sizeof(text));
    return text;
}

static void put(const char *path, const char *text) {
    if (write_file_atomic(path, text, strlen(text)) != 0) exit(2);
}

static void expect_saved(const char *what, const char *want) {
    check(what, strcmp(saved(), want) == 0, saved());
}

/* The last answer holds these picks, and hal's reply exactly as hal gave it. */
static void expect_answer(const char *what, const char *overrides) {
    char want[256], reply[4096];
    snprintf(want, sizeof(want), "\"modelOverrides\":%s,\"reply\":", overrides);
    check(what, strstr(body, want) != NULL, body);
    json_string(body, "reply", reply, sizeof(reply));
    check("hal's rf.info reply is passed on unchanged", strcmp(reply, radio_text) == 0, reply);
}

static void expect_list(const char *what, const char *overrides) {
    int code = http("GET", "/api/remotes", "", "");
    check("GET /api/remotes answers 200", code == 200, body);
    expect_answer(what, overrides);
}

/* The write is refused with this status and the kept file has the same bytes. */
static void refused(const char *what, int want, int code) {
    static char before[512];
    char msg[160];
    if (!what) { /* remember */
        snprintf(before, sizeof(before), "%s", saved());
        return;
    }
    snprintf(msg, sizeof(msg), "%s answers %d", what, want);
    check(msg, code == want, body);
    snprintf(msg, sizeof(msg), "%s changes nothing", what);
    check(msg, strcmp(saved(), before) == 0, saved());
}

#define ELITE "2000000001"
#define NINE50 "3000000001"

static void test_one_remote(void) {
    static const struct paired unread[] = {{1, "16414", "1000000001", ""}, {2, "16417", ELITE, ""}};
    static const struct paired misread[] = {{1, "16414", "1000000001", ""}, {2, "16417", ELITE, "99"}};
    static const struct paired corrected[] = {{1, "16414", "1000000001", ""}, {2, "16417", ELITE, "111"}};
    pair_all(unread, 2);
    expect_list("nothing is picked at first", "{}");
    check("an Elite whose skin was never written can be picked", set_model(ELITE, 111) == 200, body);
    expect_answer("the answer already has it", "{\"" ELITE "\":\"111\"}");
    expect_saved("it is kept by the remote's RFID", ELITE "=111\n");
    expect_list("the list has it", "{\"" ELITE "\":\"111\"}");
    pair_all(misread, 2);
    expect_list("another skin in the radio record doesn't replace it", "{\"" ELITE "\":\"111\"}");
    check("it can be changed", set_model(ELITE, 112) == 200, body);
    expect_saved("and is kept once", ELITE "=112\n");
    pair_all(corrected, 2);
    check("it can be cleared", set_model(ELITE, 0) == 200, body);
    expect_answer("the answer has the radio's latest skin and no pick", "{}");
    expect_saved("and nothing is kept", "");
}

static void test_two_remotes(void) {
    static const struct paired both[] = {{2, "16417", ELITE, ""}, {3, "16417", NINE50, "99"}};
    static const struct paired one_missed[] = {{3, "16417", NINE50, "99"}};
    static const struct paired replaced[] = {{2, "16417", "2000000002", ""}, {3, "16417", NINE50, "99"}};
    pair_all(both, 2);
    set_model(ELITE, 111);
    expect_list("the other remote with a screen keeps its own skin", "{\"" ELITE "\":\"111\"}");
    set_model(NINE50, 112);
    expect_list("each has its own", "{\"" NINE50 "\":\"112\",\"" ELITE "\":\"111\"}");
    set_model(NINE50, 0);
    expect_list("clearing one leaves the other", "{\"" ELITE "\":\"111\"}");
    pair_all(one_missed, 1); /* hal skips a remote when a radio query times out */
    set_model(NINE50, 112);
    expect_saved("a remote hal left out of one list keeps its pick", NINE50 "=112\n" ELITE "=111\n");
    /* Slot 2 has another remote now. */
    pair_all(replaced, 2);
    refused(NULL, 0, 0);
    expect_list("a new remote in the same slot has no pick", "{\"" NINE50 "\":\"112\",\"" ELITE "\":\"111\"}");
    check("its RFID has none", strstr(body, "\"2000000002\":\"") == NULL, body);
    refused("a page that still shows the old remote", 404, set_model(ELITE, 112));
    refused("clearing the old remote", 404, set_model(ELITE, 0));
}

static void test_refused(void) {
    static const struct paired all[] = {
        {1, "16414", "1000000001", ""}, {2, "16417", ELITE, ""}, {3, "16422", "1000000003", ""},
        {4, "16423", "1000000004", ""}, {5, "16420", "1000000005", ""}, {6, "34830", "1000000006", ""},
    };
    static const char *const bad[] = {
        "", "{}", "[]", "{\"skinId\":111}", "{\"rfid\":\"" ELITE "\"}",
        "{\"rfid\":\"" ELITE "\",\"skinId\":\"111\"}", "{\"rfid\":\"" ELITE "\",\"skinId\":111.0}",
        "{\"rfid\":\"" ELITE "\",\"skinId\":1.11e2}", "{\"rfid\":\"" ELITE "\",\"skinId\":null}",
        "{\"rfid\":\"" ELITE "\",\"skinId\":true}", "{\"rfid\":2000000001,\"skinId\":111}",
        "{\"rfid\":\"" ELITE "=112\\n1000000001\",\"skinId\":111}",
        "{\"rfid\":\"20000000012000000001\",\"skinId\":111}", "{\"remote\":{\"rfid\":\"" ELITE "\",\"skinId\":111}}",
    };
    char json[96];
    size_t i;
    int skin, lock;
    pair_all(all, 6);
    set_model(ELITE, 111);
    refused(NULL, 0, 0);
    for (skin = -1; skin <= 130; skin++) {
        if (skin == 0 || skin == 99 || skin == 100 || skin == 102 || skin == 105 || skin == 108 || skin == 111 || skin == 112) continue;
        refused("a skin no remote with a screen has", 400, set_model(ELITE, skin));
    }
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        refused(bad[i], 400, http("POST", "/api/remote-model", JSON, bad[i]));
    for (i = 0; i < 6; i++) {
        if (i == 1) continue;
        snprintf(json, sizeof(json), "a remote without a screen (EquadID %s)", all[i].equad);
        refused(json, 409, set_model(all[i].rfid, 111));
    }
    refused("the hub's own RFID", 404, set_model("900000001", 111));
    refused("a slot number for an RFID", 404, set_model("2", 111));

    snprintf(json, sizeof(json), "{\"rfid\":\"" ELITE "\",\"skinId\":112}");
    refused("a form post", 403, http("POST", "/api/remote-model", "Content-Type: application/x-www-form-urlencoded\r\n", json));
    refused("a post without a type", 403, http("POST", "/api/remote-model", "", json));
    refused("another site's page", 403, http("POST", "/api/remote-model", JSON "Origin: http://evil.example\r\n", json));
    refused("a GET", 404, http("GET", "/api/remote-model", "", ""));
    put(WEBUI_AUTH_CONFIG, "enabled=1\nusername=admin\npassword=secret");
    refused("no sign-in", 401, http("POST", "/api/remote-model", JSON, json));
    unlink(WEBUI_AUTH_CONFIG);

    lock = rf_pair_lock();
    refused("an open pairing window", 409, set_model(ELITE, 112));
    close(lock);

    /* The list hal last gave is cached, and names this very remote. */
    http("GET", "/api/remotes", "", "");
    radio_down = 1;
    check("GET shows the cached list", http("GET", "/api/remotes", "", "") == 200 && strstr(body, "\"cached\":true") != NULL, body);
    check("with what was picked", strstr(body, "\"modelOverrides\":{\"" ELITE "\":\"111\"}") != NULL, body);
    refused("a radio that doesn't answer, cached list or not", 502, set_model(ELITE, 112));
    refused("clearing then", 502, set_model(ELITE, 0));
    radio_down = 0;

    mkdir(REMOTE_MODELS_CONF ".new", 0700); /* the new file can't be written */
    refused("a file that can't be written", 500, set_model(ELITE, 112));
    rmdir(REMOTE_MODELS_CONF ".new");

    check("the same page's own post is taken", http("POST", "/api/remote-model",
        "Content-Type: application/json; charset=utf-8\r\nOrigin: http://hub.local:8080\r\n", json) == 200, body);
    expect_saved("and saved", ELITE "=112\n");
}

static void test_bound(void) {
    struct paired one = {2, "16417", NULL, ""};
    char rfid[16];
    int i;
    for (i = 0; i < 9; i++) {
        snprintf(rfid, sizeof(rfid), "400000000%d", i);
        one.rfid = rfid;
        pair_all(&one, 1);
        set_model(rfid, 111);
    }
    expect_saved("the file never holds more than one line per radio slot, the newest",
        "4000000008=111\n4000000007=111\n4000000006=111\n4000000005=111\n4000000004=111\n4000000003=111\n");
    put(REMOTE_MODELS_CONF, "junk\n=111\n4000000001=5\n-1=111\n4000000002=111");
    expect_list("a line that isn't one is left out", "{\"4000000002\":\"111\"}");
}

/* ELITE is paired in slot 2 all along and was picked first; the others take turns in slot 3. */
static void take_turn(const char *rfid, int elite_listed) {
    struct paired two[] = {{2, "16417", ELITE, ""}, {3, "16417", NULL, ""}};
    two[1].rfid = rfid;
    if (elite_listed) pair_all(two, 2);
    else pair_all(two + 1, 1);
}

static void fill(void) {
    static const char *const turns[] = {"4100000001", "4100000002", "4100000003", "4100000004", "4100000005"};
    size_t i;
    for (i = 0; i < sizeof(turns) / sizeof(turns[0]); i++) {
        take_turn(turns[i], 1);
        if (i == 0) set_model(ELITE, 112);
        set_model(turns[i], 111);
    }
    expect_saved("six remotes have a pick, the paired one's is the oldest",
        "4100000005=111\n4100000004=111\n4100000003=111\n4100000002=111\n4100000001=111\n" ELITE "=112\n");
}

static void test_still_paired(void) {
    fill();
    take_turn("4100000006", 1);
    check("a seventh remote can be picked", set_model("4100000006", 100) == 200, body);
    expect_saved("it replaces the oldest that isn't paired any more, not the one that is",
        "4100000006=100\n4100000005=111\n4100000004=111\n4100000003=111\n4100000002=111\n" ELITE "=112\n");
    expect_list("both paired remotes have theirs when the file is read again", "{\"4100000006\":\"100\",\"4100000005\":\"111\","
        "\"4100000004\":\"111\",\"4100000003\":\"111\",\"4100000002\":\"111\",\"" ELITE "\":\"112\"}");
    take_turn("4100000007", 1);
    set_model("4100000007", 111);
    expect_saved("and so does the next", "4100000007=111\n4100000006=100\n4100000005=111\n4100000004=111\n4100000003=111\n" ELITE "=112\n");
}

static void test_full(void) {
    fill();
    refused(NULL, 0, 0);
    /* The engine lists the slots at the same moment and gets ELITE's answer. */
    take_turn("4100000006", 0);
    memcpy(radio_first, radio_text, sizeof(radio_first));
    take_turn("4100000006", 1);
    refused("a seventh while a list lacks the paired one once", 502, set_model("4100000006", 111));
    check("and says why", strstr(body, "couldn't tell which of them are still paired") != NULL, body);
    radio_first[0] = 0;
    /* ELITE's slot doesn't answer. */
    radio_ms = 2016;
    take_turn("4100000006", 0);
    refused("a seventh while the paired one's slot doesn't answer", 502, set_model("4100000006", 111));
    take_turn("4100000005", 0);
    check("one that has a pick can change it then", set_model("4100000005", 100) == 200, body);
    expect_saved("and no other changes",
        "4100000005=100\n4100000004=111\n4100000003=111\n4100000002=111\n4100000001=111\n" ELITE "=112\n");
    check("or clear it", set_model("4100000005", 0) == 200, body);
    expect_saved("and no other goes", "4100000004=111\n4100000003=111\n4100000002=111\n4100000001=111\n" ELITE "=112\n");
    check("a sixth needs no room made", set_model("4100000005", 111) == 200, body);
    radio_ms = 16;

    take_turn("4100000006", 1);
    mkdir(REMOTE_MODELS_CONF ".new", 0700);
    refused("a seventh that can't be written", 500, set_model("4100000006", 111));
    rmdir(REMOTE_MODELS_CONF ".new");
    refused("automatic for one that has no pick", 200, set_model("4100000006", 0));
    check("the paired one can change its pick", set_model(ELITE, 111) == 200, body);
    expect_saved("and all six stay",
        ELITE "=111\n4100000005=111\n4100000004=111\n4100000003=111\n4100000002=111\n4100000001=111\n");
    check("and clear it", set_model(ELITE, 0) == 200, body);
    expect_saved("and the other five stay",
        "4100000005=111\n4100000004=111\n4100000003=111\n4100000002=111\n4100000001=111\n");
}

int main(int argc, char **argv) {
    static const struct paired both[] = {{2, "16417", ELITE, ""}, {3, "16417", NINE50, "99"}};
    if (argc > 1 && strcmp(argv[1], "restart") == 0) {
        pair_all(both, 2);
        expect_list("a new process shows what the last one saved", "{\"" NINE50 "\":\"112\",\"" ELITE "\":\"111\"}");
    } else {
        void (*const tests[])(void) = {test_one_remote, test_two_remotes, test_refused, test_bound, test_still_paired, test_full};
        size_t i;
        for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
            tests[i]();
            unlink(REMOTE_MODELS_CONF);
        }
        pair_all(both, 2);
        set_model(ELITE, 111);
        set_model(NINE50, 112);
    }
    printf("%d checks, %s\n", checks, failures ? "FAILED" : "webui remote override ok");
    return failures != 0;
}
