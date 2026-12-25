/* Explicit hub-account send route tests. No hub or remote is contacted. */
#include "config_paths.h"
#include "http.h"
#include "hub_ltcp.h"
#include "json.h"
#include "remote_diag.h"
#include "routes_remote_diag.h"
#include "routes_remotes.h"
#include <sys/mman.h>

static int checks, failures;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { \
        failures++; \
        printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

#define CALLS 4
struct send_stub {
    int hbus_rc, hal_rc;
    int hbus_calls, hal_calls, rf_calls, sequence;
    int hbus_seq[CALLS], hal_seq[CALLS];
    char hbus_command[CALLS][64], hal_command[CALLS][64];
    char hbus_params[CALLS][32], hal_params[CALLS][8192];
    char hbus_reply[8192], hal_reply[8192];
    /* The statedigest follow-up's own answer, so a test can fail it alone. */
    int follow_rc;
    char follow_reply[256];
};

static struct send_stub *stub;
static int stub_rf_rc;
static const char *stub_rf_reply;

static const char DEFAULT_RF[] =
    "{\"code\":200,\"data\":{\"Devices\":["
    "{\"DeviceIndex\":\"1\",\"EquadID\":\"16414\",\"SkinId\":\"0\"},"
    "{\"DeviceIndex\":\"2\",\"EquadID\":\"16417\",\"SkinId\":\"100\"},"
    "{\"DeviceIndex\":\"4\",\"EquadID\":\"16417\",\"SkinId\":\"112\"}"
    "]}}";

static const char GOOD_REPLY[] =
    "{\"id\":\"live\",\"code\":200,\"data\":{"
    "\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\","
    "\"discoveryServerCF\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\","
    "\"accountId\":\"ACCT-LIVE-SECRET\",\"email\":\"person@live.invalid\","
    "\"username\":\"person@live.invalid\",\"activeRemoteId\":90210,\"mode\":3,"
    "\"susChannel\":\"stable\",\"se\":true,\"language\":\"en\","
    "\"authToken\":\"TOKEN-LIVE-SECRET\"}}";

static const char GOOD_PARAMS[] =
    "{\"provisionInfo\":{"
    "\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\","
    "\"discoveryServerCF\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\","
    "\"accountId\":\"ACCT-LIVE-SECRET\",\"email\":\"person@live.invalid\","
    "\"username\":\"person@live.invalid\",\"activeRemoteId\":90210,\"mode\":4,"
    "\"susChannel\":\"stable\",\"se\":true,\"language\":\"en\","
    "\"authToken\":\"TOKEN-LIVE-SECRET\"}}";

static void reset_stub(void) {
    memset(stub, 0, sizeof(*stub));
    snprintf(stub->hbus_reply, sizeof(stub->hbus_reply), "%s", GOOD_REPLY);
    snprintf(stub->hal_reply, sizeof(stub->hal_reply), "%s",
        "{\"id\":1,\"code\":200,\"data\":{\"errorCode\":\"200\"}}");
    snprintf(stub->follow_reply, sizeof(stub->follow_reply), "%s",
        "{\"id\":\"codex-1\",\"cmd\":\"connect.statedigest?update\",\"msg\":\"OK\",\"code\":200}");
    stub_rf_rc = 0;
    stub_rf_reply = DEFAULT_RF;
}

int remotes_snapshot(char *out, size_t outlen) {
    stub->rf_calls++;
    if (stub_rf_rc != 0) {
        if (outlen) out[0] = 0;
        return stub_rf_rc;
    }
    snprintf(out, outlen, "%s", stub_rf_reply);
    return 0;
}

void remotes_multi_remote_state(int *enabled, int *active) {
    *enabled = 0;
    *active = 0;
}

int harmony_hbus_call(const char *command, const char *params, char *reply, size_t reply_len) {
    int i = stub->hbus_calls++;
    if (i < CALLS) {
        stub->hbus_seq[i] = ++stub->sequence;
        snprintf(stub->hbus_command[i], sizeof(stub->hbus_command[i]), "%s", command);
        snprintf(stub->hbus_params[i], sizeof(stub->hbus_params[i]), "%s", params);
    }
    if (strcmp(command, "connect.statedigest?update") == 0) {
        snprintf(reply, reply_len, "%s", stub->follow_reply);
        return stub->follow_rc;
    }
    snprintf(reply, reply_len, "%s", stub->hbus_reply);
    return stub->hbus_rc;
}

int hub_ltcp_once(const char *command, const char *params, int timeout,
        const char *payload_hex, char *reply, size_t reply_len, int bin_hex, long long deadline_ms) {
    int i = stub->hal_calls++;
    (void)timeout;
    (void)payload_hex;
    (void)bin_hex;
    (void)deadline_ms;
    if (i < CALLS) {
        stub->hal_seq[i] = ++stub->sequence;
        snprintf(stub->hal_command[i], sizeof(stub->hal_command[i]), "%s", command);
        snprintf(stub->hal_params[i], sizeof(stub->hal_params[i]), "%s", params);
    }
    snprintf(reply, reply_len, "%s", stub->hal_reply);
    return stub->hal_rc;
}

static char *http_call(const char *body_text, char **headers) {
    int sv[2];
    struct request req;
    pid_t pid;
    char *all = NULL;
    size_t len = 0, cap = 0;
    char buf[8192];
    ssize_t n;
    char *split;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(2);
    memset(&req, 0, sizeof(req));
    snprintf(req.method, sizeof(req.method), "POST");
    snprintf(req.path, sizeof(req.path), "/api/remotes/diagnostics");
    req.body = body_text ? strdup(body_text) : NULL;
    req.body_len = body_text ? strlen(body_text) : 0;
    pid = fork();
    if (pid == 0) {
        close(sv[0]);
        render_remote_diag_set_json(sv[1], &req);
        close(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    while ((n = read(sv[0], buf, sizeof(buf))) > 0) {
        if (len + (size_t)n + 1 > cap) {
            cap = (len + (size_t)n + 1) * 2;
            all = realloc(all, cap);
        }
        memcpy(all + len, buf, (size_t)n);
        len += (size_t)n;
    }
    close(sv[0]);
    waitpid(pid, NULL, 0);
    free(req.body);
    if (!all) all = strdup("");
    all[len] = 0;
    split = strstr(all, "\r\n\r\n");
    if (headers) *headers = strndup(all, split ? (size_t)(split - all) : len);
    {
        char *rest = strdup(split ? split + 4 : all);
        free(all);
        return rest;
    }
}

static void private_free(const char *body, const char *what) {
    CHECK(!strstr(body, "ACCT-LIVE-SECRET") && !strstr(body, "TOKEN-LIVE-SECRET") &&
        !strstr(body, "person@live.invalid") && !strstr(body, "90210") &&
        !strstr(body, "provisionInfo") && !strstr(body, "discoveryServer"),
        "%s exposed live account data: %s", what, body);
}

static void expect_pre_live_refusal(const char *request, const char *status, const char *what) {
    char *body, *hdr;
    reset_stub();
    body = http_call(request, &hdr);
    CHECK(strstr(hdr, status) && strstr(body, "\"ok\":false"), "%s: %s %s", what, hdr, body);
    CHECK(strstr(body, "\"action\":\"send_hub_account\"") && strstr(body, "\"sent\":false"),
        "%s did not identify the refused action: %s", what, body);
    CHECK(!strstr(body, "\"sent\":true"), "%s claimed a send: %s", what, body);
    CHECK(stub->hbus_calls == 0 && stub->hal_calls == 0,
        "%s made engine calls: get %d send %d", what, stub->hbus_calls, stub->hal_calls);
    private_free(body, what);
    free(body);
    free(hdr);
}

static void test_request_refusals(void) {
    static const char *const bad[] = {
        "{\"action\":\"send_hub_account\",\"slot\":2}",
        "{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":false}",
        "{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":\"true\"}",
        "{\"action\":\"send_hub_account\",\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":0,\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":7,\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":-1,\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":2.0,\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":\"2\",\"confirm\":true}",
        "{\"action\":\"send_hub_account\",\"slot\":true,\"confirm\":true}",
    };
    size_t i;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        expect_pre_live_refusal(bad[i], "400 Bad Request", bad[i]);
    expect_pre_live_refusal("{\"action\":\"send_hub_account\",\"slot\":1,\"confirm\":true}",
        "409 Conflict", "non-screen remote");
    expect_pre_live_refusal("{\"action\":\"send_hub_account\",\"slot\":3,\"confirm\":true}",
        "404 Not Found", "unpaired slot");
}

static void test_radio_and_capture_refusals(void) {
    char *body, *hdr;
    int lock;
    reset_stub();
    stub_rf_rc = -1;
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "502 Bad Gateway") && stub->hbus_calls == 0 && stub->hal_calls == 0,
        "unread radio: %s calls %d %d", hdr, stub->hbus_calls, stub->hal_calls);
    free(body);
    free(hdr);

    reset_stub();
    stub_rf_rc = -2;
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "409 Conflict") && stub->hbus_calls == 0 && stub->hal_calls == 0,
        "pairing window: %s calls %d %d", hdr, stub->hbus_calls, stub->hal_calls);
    free(body);
    free(hdr);

    reset_stub();
    stub_rf_reply = "not json";
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "502 Bad Gateway") && stub->hbus_calls == 0 && stub->hal_calls == 0,
        "malformed radio table: %s calls %d %d", hdr, stub->hbus_calls, stub->hal_calls);
    free(body);
    free(hdr);

    /* A running capture is no reason to refuse: the send goes out, and the
       hub asks the remote to sync again. */
    reset_stub();
    lock = open(REMOTE_DIAG_LOCK, O_RDWR | O_CREAT, 0600);
    CHECK(lock >= 0 && flock(lock, LOCK_EX | LOCK_NB) == 0, "hold the capture lock");
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"sent\":true") &&
        strcmp(stub->hal_command[0], "hot.12.setup.account?provision") == 0 &&
        stub->hbus_calls == 2 && stub->hal_calls == 1,
        "running capture: %s %s calls %d %d", hdr, body, stub->hbus_calls, stub->hal_calls);
    private_free(body, "running capture");
    free(body);
    free(hdr);
    if (lock >= 0) {
        flock(lock, LOCK_UN);
        close(lock);
    }
}

static void test_live_answer_refusals(void) {
    static const struct {
        const char *name, *reply, *phrase;
        int rc, status;
    } cases[] = {
        {"transport", "", "could not be read", -1, 502},
        {"unsuccessful", "{\"code\":500,\"data\":{}}", "not successful", 0, 502},
        {"mode", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"activeRemoteId\":90210,\"mode\":2}}", "mode", 0, 409},
        {"string mode", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"activeRemoteId\":90210,\"mode\":\"3\"}}", "mode", 0, 409},
        {"account", "{\"code\":200,\"data\":{\"activeRemoteId\":90210,\"mode\":3}}", "account id", 0, 409},
        {"empty account", "{\"code\":200,\"data\":{\"accountId\":\"\",\"activeRemoteId\":90210,\"mode\":3}}", "account id", 0, 409},
        {"remote", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"mode\":3}}", "remote id", 0, 409},
        {"null remote", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"activeRemoteId\":null,\"mode\":3}}", "remote id", 0, 409},
        {"duplicate mode", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"activeRemoteId\":90210,\"mode\":3,\"mode\":4}}", "mode", 0, 409},
        {"duplicate account", "{\"code\":200,\"data\":{\"accountId\":\"ACCT-LIVE-SECRET\",\"accountId\":\"OTHER\",\"activeRemoteId\":90210,\"mode\":3}}", "account id", 0, 409},
        {"malformed", "not json", "not successful", 0, 502},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *body, *hdr;
        reset_stub();
        stub->hbus_rc = cases[i].rc;
        snprintf(stub->hbus_reply, sizeof(stub->hbus_reply), "%s", cases[i].reply);
        body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
        CHECK(strstr(hdr, cases[i].status == 409 ? "409 Conflict" : "502 Bad Gateway") &&
            strstr(body, cases[i].phrase) && stub->hbus_calls == 1 && stub->hal_calls == 0,
            "%s: %s %s calls %d %d", cases[i].name, hdr, body, stub->hbus_calls, stub->hal_calls);
        CHECK(!strstr(body, "\"sent\":true"), "%s claimed a send", cases[i].name);
        private_free(body, cases[i].name);
        free(body);
        free(hdr);
    }
}

static void test_send_failures(void) {
    static const struct {
        const char *name, *reply, *phrase, *status;
        int rc;
    } cases[] = {
        {"transport", "", "couldn't send", "502 Bad Gateway", -1},
        {"timeout", "timed out", "timed out", "504 Gateway Timeout", HUB_LTCP_TIMED_OUT},
        {"reply code", "{\"code\":500,\"data\":{\"errorCode\":\"500\"}}", "refused", "502 Bad Gateway", 0},
        {"handler code", "{\"code\":200,\"data\":{\"errorCode\":\"505\"}}", "refused", "502 Bad Gateway", 0},
        {"missing handler code", "{\"code\":200,\"data\":{}}", "couldn't confirm", "502 Bad Gateway", 0},
        {"malformed reply", "not json", "couldn't confirm", "502 Bad Gateway", 0},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *body, *hdr;
        reset_stub();
        stub->hal_rc = cases[i].rc;
        snprintf(stub->hal_reply, sizeof(stub->hal_reply), "%s", cases[i].reply);
        body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
        CHECK(strstr(hdr, cases[i].status) && strstr(body, cases[i].phrase) &&
            strstr(body, "\"sent\":false") && !strstr(body, "\"sent\":true") &&
            stub->hbus_calls == 1 && stub->hal_calls == 1,
            "%s: %s %s calls %d %d", cases[i].name, hdr, body, stub->hbus_calls, stub->hal_calls);
        private_free(body, cases[i].name);
        free(body);
        free(hdr);
    }
}

static void test_success_and_exact_send(void) {
    char *body, *hdr;
    reset_stub();
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":4,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"ok\":true") &&
        strstr(body, "\"action\":\"send_hub_account\"") && strstr(body, "\"slot\":4") &&
        strstr(body, "\"sent\":true"), "success: %s %s", hdr, body);
    CHECK(stub->hbus_calls == 2 && stub->hal_calls == 1 && stub->hbus_seq[0] == 1 &&
        stub->hal_seq[0] == 2 && stub->hbus_seq[1] == 3,
        "call order: get %d send %d sequences %d %d %d", stub->hbus_calls, stub->hal_calls,
        stub->hbus_seq[0], stub->hal_seq[0], stub->hbus_seq[1]);
    CHECK(strcmp(stub->hbus_command[0], "setup.account?getProvisionInfo") == 0 &&
        strcmp(stub->hbus_params[0], "{}") == 0, "live get: %s %s",
        stub->hbus_command[0], stub->hbus_params[0]);
    CHECK(strcmp(stub->hal_command[0], "hot.14.setup.account?provision") == 0,
        "chosen slot only: %s", stub->hal_command[0]);
    CHECK(strcmp(stub->hal_params[0], GOOD_PARAMS) == 0, "provision params:\n%s\nwant:\n%s",
        stub->hal_params[0], GOOD_PARAMS);
    /* Only after the remote confirmed the account: the hub's own statedigest
       notify, which is what makes the remote resync without a cradle. */
    CHECK(strcmp(stub->hbus_command[1], "connect.statedigest?update") == 0 &&
        strcmp(stub->hbus_params[1], "{\"digest\":{}}") == 0, "follow-up: %s %s",
        stub->hbus_command[1], stub->hbus_params[1]);
    CHECK(strstr(body, "asked it to sync again") && strstr(body, "restart") &&
        strstr(body, "Conflict"),
        "success tells the user what happens next: %s", body);
    private_free(body, "success");
    free(body);
    free(hdr);

    reset_stub();
    snprintf(stub->hbus_reply, sizeof(stub->hbus_reply), "%s",
        "{\"code\":200,\"data\":{\"errorCode\":\"200\",\"accountId\":\"ACCT-LIVE-SECRET\","
        "\"activeRemoteId\":\"90210\",\"mode\":3,\"email\":\"person@live.invalid\"}}");
    body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
    CHECK(strstr(hdr, "200 OK") && strcmp(stub->hal_command[0], "hot.12.setup.account?provision") == 0 &&
        !strstr(stub->hal_params[0], "errorCode") && strstr(stub->hal_params[0], "\"mode\":4") &&
        strstr(stub->hal_params[0], "\"activeRemoteId\":\"90210\"") &&
        strstr(stub->hal_params[0], "\"accountId\":\"ACCT-LIVE-SECRET\""),
        "auto-provision shape: %s %s params %s", hdr, stub->hal_command[0], stub->hal_params[0]);
    private_free(body, "auto-provision shape");
    free(body);
    free(hdr);
}

/* The account went out and the remote confirmed it; only the hub's ask to
   sync again failed. That is said plainly, and the send is still a send. */
static void test_follow_up_failure(void) {
    static const struct {
        const char *name, *reply;
        int rc;
    } cases[] = {
        {"transport", "", -1},
        {"engine code", "{\"id\":\"codex-1\",\"cmd\":\"connect.statedigest?update\","
            "\"msg\":\"Statedigest Update Insufficient Arguments\",\"code\":504}", 0},
        {"malformed", "not json", 0},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *body, *hdr;
        reset_stub();
        stub->follow_rc = cases[i].rc;
        snprintf(stub->follow_reply, sizeof(stub->follow_reply), "%s", cases[i].reply);
        body = http_call("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &hdr);
        CHECK(strstr(hdr, "200 OK") && strstr(body, "\"sent\":true") &&
            strstr(body, "could not ask it to sync again") && strstr(body, "restart") &&
            !strstr(body, "and the hub asked it to sync again") &&
            stub->hbus_calls == 2 && stub->hal_calls == 1,
            "follow-up %s: %s %s calls %d %d", cases[i].name, hdr, body,
            stub->hbus_calls, stub->hal_calls);
        private_free(body, cases[i].name);
        free(body);
        free(hdr);
    }
}

int main(void) {
    stub = mmap(NULL, sizeof(*stub), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (stub == MAP_FAILED) return 2;
    test_request_refusals();
    test_radio_and_capture_refusals();
    test_live_answer_refusals();
    test_send_failures();
    test_success_and_exact_send();
    test_follow_up_failure();
    printf("remote diagnostics account send: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
