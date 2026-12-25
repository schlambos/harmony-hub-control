/*
 * Remote setup diagnostics, the pure part (remote_diag.c): the redactor, the
 * capture filter, the saved-state parsers, the capture scanner and the
 * verdict. The log lines under fixtures/ have the shape a hub's syslog gives
 * them (taken from a 950's setup trace), with every value replaced by a
 * placeholder from the documentation ranges. Nothing touches a hub.
 *
 *   cc ... test_remote_diag.c payload/source/webui/{remote_diag,json,io}.c
 *   FIXTURES=tools/remote-diag-test/fixtures ./test_remote_diag
 */
#include "config_paths.h"
#include "remote_diag.h"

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

static char *slurp(const char *name) {
    char path[512];
    FILE *f;
    char *buf;
    long n;
    const char *dir = getenv("FIXTURES");
    snprintf(path, sizeof(path), "%s/%s", dir ? dir : "tools/remote-diag-test/fixtures", name);
    f = fopen(path, "rb");
    if (!f) {
        printf("FAIL cannot open %s\n", path);
        exit(2);
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = (char *)malloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) exit(2);
    buf[n] = 0;
    fclose(f);
    return buf;
}

/* What a capture writes: each raw line, if wanted, masked. */
static char *capture_of(const char *raw) {
    size_t cap = strlen(raw) * 2 + 64, len = 0;
    char *out = (char *)calloc(1, cap);
    const char *p = raw;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char line[RDIAG_RAW_LINE + 1], red[RDIAG_MAX_LINE + 4];
        if (n > RDIAG_RAW_LINE) n = RDIAG_RAW_LINE;
        memcpy(line, p, n);
        line[n] = 0;
        if (rdiag_line_wanted(line)) {
            size_t r = rdiag_redact(line, red, sizeof(red) - 1);
            memcpy(out + len, red, r);
            len += r;
            out[len++] = '\n';
        }
        p += nl ? (size_t)(nl - p) + 1 : n;
        if (!nl) break;
    }
    return out;
}

static void good_static(struct rdiag_static *s) {
    rdiag_static_init(s);
    s->prefs_read = 1;
    s->mode = RDIAG_MODE_NUMERIC_3;
    s->account_id = RDIAG_YES;
    s->discovery = RDIAG_DISCOVERY_STOCK;
    s->digest_read = 1;
    s->setup_complete = RDIAG_YES;
    s->digest_mode = RDIAG_MODE_NUMERIC_3;
    s->digest_account_id = RDIAG_YES;
    s->digest_discovery = RDIAG_DISCOVERY_STOCK;
    s->context_present = 1;
    s->context_indexed = 1;
    s->setup_session_type0 = RDIAG_YES;
    s->remotes_read = 1;
    s->screen_remotes = 1;
}

static const char *has(const char *hay, const char *needle) {
    return strstr(hay, needle);
}

/* ---------------------------------------------------------------------- */

static void test_redaction_of_real_lines(void) {
    char *raw = slurp("redaction_input.log");
    char out[4096] = "", red[RDIAG_MAX_LINE + 4];
    const char *p = raw;
    static const char *const secrets[] = {
        "02:00:5e:10:20:30", "02-00-5E-10-20-31", "Example Home 5G",
        "person@example.invalid", "hub2@local", "13279029", "20261111",
        "192.0.2.44", "198.51.100.7", "203.0.113.250", "fe80::1c2d",
        "Zt3kQ9mWvXyAbCdEf1234567890", "abcDEF123456", "correct horse battery staple",
        "battery", "eyJhbGci", "20180726200338-002793", "hass.example.invalid", NULL
    };
    int i;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char line[RDIAG_RAW_LINE + 1];
        memcpy(line, p, n);
        line[n] = 0;
        if (n) {
            rdiag_redact(line, red, sizeof(red) - 1);
            strncat(out, red, sizeof(out) - strlen(out) - 2);
            strcat(out, "\n");
        }
        p += n + (nl ? 1 : 0);
        if (!nl) break;
    }
    for (i = 0; secrets[i]; i++) {
        CHECK(!has(out, secrets[i]), "a private value survived the redactor: %s\n%s", secrets[i], out);
    }
    /* What the diagnosis and a human need stays. */
    CHECK(has(out, "127.0.0.1"), "loopback was masked");
    CHECK(has(out, " ::1 "), "::1 was masked");
    CHECK(has(out, "SysBuild=4.15.330"), "a firmware version was masked");
    CHECK(has(out, "1.2.3.4.5"), "a five part version was taken for an address");
    CHECK(has(out, "time 09:14:51.401"), "a timestamp was taken for an address");
    CHECK(has(out, "mode=3 accountId=present discoveryServer=stock isSetupComplete=true replyCode=200"),
        "the hub's own labels were masked:\n%s", out);
    CHECK(has(out, "<mac>") && has(out, "<ssid>") && has(out, "<ip>") && has(out, "<email>") &&
        has(out, "<webhook>") && has(out, "<accountId>") && has(out, "<remoteId>") && has(out, "<serial>") &&
        has(out, "<secret>") && has(out, "<psk>"), "a mask is missing:\n%s", out);
    CHECK(has(out, "processMessage(req): [ transport: ltcp ] [ id: 3 ] [ cmd: setup.account?getProvisionInfo ]"),
        "the request line changed:\n%s", out);
    free(raw);
}

static void test_redaction_cases(void) {
    char out[RDIAG_MAX_LINE + 4], again[RDIAG_MAX_LINE + 4];
    struct { const char *in, *want; } cases[] = {
        {"mail a.b+c@example.invalid now", "mail <email> now"},
        {"mail hub2@local now", "mail <email> now"},
        {"at-sign alone @ and x@ stay", "at-sign alone @ and x@ stay"},
        {"ip 10.0.0.256 and 1.2.3 and 1.2.3.4567", "ip 10.0.0.256 and 1.2.3 and 1.2.3.4567"},
        {"from 10.1.2.3:8088 to 172.16.0.9", "from <ip>:8088 to <ip>"},
        {"loop 127.0.0.1 127.1.2.3", "loop 127.0.0.1 127.1.2.3"},
        {"mac 02:00:5E:10:20:30. next", "mac <mac>. next"},
        {"short 02:00:5e:10:20 stays", "short 02:00:5e:10:20 stays"},
        {"ssid=Example Home 5G, freq=5180", "ssid=<ssid>, freq=5180"},
        {"SSID \"My Net\" up", "SSID \"<ssid>\" up"},
        {"{\"ssid\":\"My Net\",\"x\":1}", "{\"ssid\":\"<ssid>\",\"x\":1}"},
        {"psk=hunter2 next", "psk=<psk> next"},
        {"[ accountId: 13279029 ] [ ok ]", "[ accountId: <accountId> ] [ ok ]"},
        {"accountId=present remoteId=unset", "accountId=present remoteId=unset"},
        {"accountId=", "accountId="},
        {"Authorization: Basic dXNlcjpwYXNzd29yZA==", "Authorization: Basic <secret>"},
        {"unit/ABC123/image", "unit/<serial>/image"},
        {"https://x.example.invalid/api/webhook/abc123 done", "<webhook> done"},
        {"webhook/abc-123 done", "webhook/<webhook> done"},
        {"12345678_5f0dd788-ba13-46ee-87ea-012d9018be0d.png", "<accountId>_5f0dd788-ba13-46ee-87ea-012d9018be0d.png"},
        {"", ""},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        rdiag_redact(cases[i].in, out, sizeof(out));
        CHECK(strcmp(out, cases[i].want) == 0, "redact(%s)\n  want %s\n  got  %s", cases[i].in, cases[i].want, out);
        rdiag_redact(out, again, sizeof(again));
        CHECK(strcmp(out, again) == 0, "redaction is not idempotent for %s: %s then %s", cases[i].in, out, again);
    }
    CHECK(rdiag_redact(NULL, out, sizeof(out)) == 0 && out[0] == 0, "NULL input");
    CHECK(rdiag_redact("x", NULL, 0) == 0, "NULL output");
}

static void test_redaction_bounds(void) {
    char tiny[8], big[4000], out[RDIAG_MAX_LINE + 4];
    size_t n, i;
    for (i = 1; i <= sizeof(tiny); i++) {
        n = rdiag_redact("a@b.invalid 192.0.2.1 02:00:5e:10:20:30 ssid=Home", tiny, i);
        CHECK(n < i && strlen(tiny) == n, "outlen %zu: length %zu", i, n);
    }
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = 0;
    n = rdiag_redact(big, out, sizeof(out));
    CHECK(n == RDIAG_MAX_LINE && strlen(out) == RDIAG_MAX_LINE, "a long line is cut to %d, got %zu", RDIAG_MAX_LINE, n);
    /* Nothing but private values: the expansion of a short match cannot overrun. */
    for (i = 0; i + 4 < sizeof(big); i += 4) memcpy(big + i, "a@b ", 4);
    big[sizeof(big) - 1] = 0;
    n = rdiag_redact(big, out, sizeof(out));
    CHECK(n <= RDIAG_MAX_LINE && out[n] == 0, "expansion overran: %zu", n);
}

static void test_filter(void) {
    struct { const char *line; int want; } cases[] = {
        {"luaworks[326]: codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200", 1},
        {"luaworks[326]: codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=stock isSetupComplete=true replyCode=200", 1},
        {"luaworks[326]: codexactivity: updateSetUpSession isSetupComplete=true", 1},
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 6 ] [ cmd: setup.sync?begin ]", 1},
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 5 ] [ cmd: proxy.resource?get ]", 1},
        {"luaworks[326]: cs.c.engine [33]: processMessage(res): [ transport: ltcp ] [ id: 8 ] [ cmd: setup.firmware?check ] [ errorCode: 500 ]", 1},
        {"luaworks[326]: cs.netservicestarter [33]: codex offline guard served local resource ActivityList", 1},
        {"luaworks[326]: c.utils [N]: File read failure. more info: /data/luaworks/sync/resourcemanager: No such file or directory", 1},
        {"hal[342]: libhal_hbus_command: > [cmd : setup.account?getProvisionInfo] [id : 3]", 1},
        {"hal[342]: libhal_hbus_command: > [cmd : rf.pairing] [id : 7]", 1},
        {"hal[342]: libhal_hbus_command: > [cmd : rf.skinid] [id : 8]", 1},
        {"hal[342]: libhal_rf_host_open_lock: Pairing Completed", 1},
        {"hal[342]: libhal_rf_host: Link Loss", 1},
        {"hal[342]: libhal_rf_host: Link Established", 1},
        /* routine noise */
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: true ] [ cmd: connect.statedigest?get ]", 0},
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: websocket ] [ id: 4 ] [ cmd: connect.statedigest?get ]", 0},
        {"hal[342]: libhal_hbus_command: > [cmd : connect.statedigest?get] [id : 4]", 0},
        {"hal[342]: libhal_hbus_command: > [cmd : rf.info] [id : 1]", 0},
        {"luaworks[326]: hal.c.hbus [11]: [ previous command: <nil> ] [ new command: rf.info ]", 0},
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 12 ] [ cmd: control.button?press ]", 0},
        {"luaworks[326]: cs.c.engine [33]: processMessage(req): [ transport: ltcp ] [ id: 13 ] [ cmd: harmony.automation?getstate ]", 0},
        {"wpa_supplicant[75]: WPA: Group rekeying completed with 02:00:5e:10:20:30 [GTK=CCMP]", 0},
        {"luaworks[326]: w.system [N]: codex time sync: clock within 2 s of pool.ntp.org", 0},
        /* #525: an OOM kill is why a hub restarted, and the capture keeps it. */
        {"kernel: Out of memory: Killed process 469 (lua) total-vm:10432kB, anon-rss:6200kB", 1},
        {"kernel: oom-kill:constraint=CONSTRAINT_NONE,task=lua,pid=469,uid=0", 1},
        {"hal[342]: hot_send_data: HOT >TX sending type=489", 0},
        {"kernel: perf. counters reset", 0},
        {"", 0},
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CHECK(rdiag_line_wanted(cases[i].line) == cases[i].want, "wanted(%s) should be %d", cases[i].line, cases[i].want);
    }
    CHECK(rdiag_line_wanted(NULL) == 0, "NULL line");
}

static void test_saved_state_parsers(void) {
    struct rdiag_static s;
    const char *prefs_ok = "{\"accountId\":\"hub2-local-20261111\",\"authToken\":\"local\",\"configStale\":true,\"mode\":3,"
        "\"name\":\"Hub 2\",\"remoteId\":20261111,\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\","
        "\"discoveryServerUriCF\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"email\":\"hub2@local\"}";
    rdiag_static_init(&s);
    rdiag_prefs_parse(prefs_ok, &s);
    CHECK(s.prefs_read && s.mode == RDIAG_MODE_NUMERIC_3 && s.account_id == RDIAG_YES && s.discovery == RDIAG_DISCOVERY_STOCK,
        "good prefs: %d %d %d %d", s.prefs_read, s.mode, s.account_id, s.discovery);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"accountId\":123456,\"mode\":\"3\",\"discoveryServerUri\":\"https://example.invalid/disco\"}", &s);
    CHECK(s.mode == RDIAG_MODE_STRING_3 && s.account_id == RDIAG_YES && s.discovery == RDIAG_DISCOVERY_CUSTOM,
        "string mode, numeric account, custom discovery: %d %d %d", s.mode, s.account_id, s.discovery);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"accountId\":\"\",\"mode\":0}", &s);
    CHECK(s.mode == RDIAG_MODE_OTHER && s.account_id == RDIAG_NO && s.discovery == RDIAG_DISCOVERY_MISSING,
        "empty account, mode 0, no discovery: %d %d %d", s.mode, s.account_id, s.discovery);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"name\":\"Hub\",\"accountId\":null}", &s);
    CHECK(s.mode == RDIAG_MODE_UNSET && s.account_id == RDIAG_NO, "no mode, null account: %d %d", s.mode, s.account_id);
    rdiag_static_init(&s);
    rdiag_prefs_parse("not json", &s);
    rdiag_prefs_parse(NULL, &s);
    CHECK(!s.prefs_read, "garbage must not count as read");

    rdiag_static_init(&s);
    rdiag_digest_parse("{\"mode\":3,\"accountId\":\"x\",\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"isSetupComplete\":true}", &s);
    CHECK(s.digest_read && s.setup_complete == RDIAG_YES && s.digest_mode == RDIAG_MODE_NUMERIC_3 && s.digest_account_id == RDIAG_YES,
        "good digest");
    rdiag_digest_parse("{\"isSetupComplete\":false}", &s);
    CHECK(s.setup_complete == RDIAG_NO && s.digest_account_id == RDIAG_NO, "incomplete digest");
    rdiag_digest_parse("{\"stateVersion\":1}", &s);
    CHECK(s.setup_complete == RDIAG_UNKNOWN, "a digest with no flag");

    rdiag_static_init(&s);
    rdiag_context_parse("{\"AccountId-\":1,\"SetupSession\":{\"Type\":0,\"Client\":\"melodious-local\",\"IsStale\":false}}", &s);
    CHECK(s.context_present && s.setup_session_type0 == RDIAG_YES, "session type 0");
    rdiag_context_parse("{\"SetupSession\":{\"Type\":2}}", &s);
    CHECK(s.setup_session_type0 == RDIAG_NO, "session type 2");
    rdiag_context_parse("{\"AccountId-\":1}", &s);
    CHECK(s.setup_session_type0 == RDIAG_NO, "no session");
    rdiag_context_parse("{\"SetupSession\":null}", &s);
    CHECK(s.setup_session_type0 == RDIAG_NO, "null session");
    rdiag_context_parse(NULL, &s);
    CHECK(!s.context_present && s.setup_session_type0 == RDIAG_UNKNOWN, "no Context file");

    CHECK(rdiag_index_has_context("{\"DeviceList\":\"x\",\"Context\":\"{}\"}") == 1, "indexed");
    CHECK(rdiag_index_has_context("{\"DeviceList\":\"x\",\"Context2\":\"{}\"}") == 0, "not indexed");
    CHECK(rdiag_index_has_context("{\"Settings\":{\"Context\":1}}") == 0, "only a top level key counts");
    CHECK(rdiag_index_has_context(NULL) == 0, "no index");

    CHECK(rdiag_discovery_kind("https://svcs.myharmony.com/Discovery/Discovery.svc") == RDIAG_DISCOVERY_STOCK, "stock");
    CHECK(rdiag_discovery_kind("https://example.invalid/") == RDIAG_DISCOVERY_CUSTOM, "custom");
    CHECK(rdiag_discovery_kind("") == RDIAG_DISCOVERY_MISSING && rdiag_discovery_kind(NULL) == RDIAG_DISCOVERY_MISSING, "missing");

    CHECK(rdiag_rfinfo_screen_remotes("{\"code\":200,\"data\":{\"Devices\":[{\"DeviceIndex\":\"1\",\"EquadID\":\"16414\",\"RFID\":\"1\",\"SkinId\":\"0\"},"
        "{\"DeviceIndex\":\"2\",\"EquadID\":\"16417\",\"RFID\":\"2\",\"SkinId\":\"112\"}],\"EquadID\":\"16417\",\"RFID\":\"9\"}}") == 1,
        "one screen remote, and the hub's own EquadID is not one");
    CHECK(rdiag_rfinfo_screen_remotes("{\"code\":200,\"data\":{\"Devices\":[{\"DeviceIndex\":\"1\",\"EquadID\":\"16414\"}]}}") == 0, "none");
    CHECK(rdiag_rfinfo_screen_remotes("{\"code\":200,\"data\":{}}") == 0, "no Devices");
    CHECK(rdiag_rfinfo_screen_remotes("{\"code\":500}") == -1, "a failed reply");
    CHECK(rdiag_rfinfo_screen_remotes("") == -1 && rdiag_rfinfo_screen_remotes(NULL) == -1, "no reply");
}

/* ---------------------------------------------------------------------- */

struct scenario {
    const char *file;
    int state;               /* capture state */
    const char *want;        /* verdict code */
    const char *detail;      /* a phrase the detail must hold, or NULL */
};

static void run_scenario(const struct scenario *sc, const struct rdiag_static *st) {
    char *raw = slurp(sc->file);
    char *cap = capture_of(raw);
    struct rdiag_events e, e_raw;
    struct rdiag_verdict v, v_raw;
    rdiag_diagnose_text(cap, st, sc->state, &e, &v);
    CHECK(strcmp(v.code, sc->want) == 0, "%s (state %d): want %s got %s (%s)\ncapture:\n%s", sc->file, sc->state, sc->want, v.code, v.detail, cap);
    if (sc->detail) CHECK(has(v.detail, sc->detail), "%s: detail lacks '%s': %s", sc->file, sc->detail, v.detail);
    CHECK(v.title && v.title[0] && v.detail[0], "%s: empty title or detail", sc->file);
    /* Masking and filtering must not change what the log says. */
    rdiag_diagnose_text(raw, st, sc->state, &e_raw, &v_raw);
    CHECK(strcmp(v.code, v_raw.code) == 0, "%s: the masked capture gives %s but the raw log gives %s", sc->file, v.code, v_raw.code);
    free(cap);
    free(raw);
}

static void test_verdicts_from_logs(void) {
    struct rdiag_static s;
    size_t i;
    static const struct scenario scenarios[] = {
        {"success.log", RDIAG_CAP_DONE, RDIAG_V_COMPLETED, "finished syncing"},
        {"success.log", RDIAG_CAP_RUNNING, RDIAG_V_COMPLETED, NULL},
        {"never_asked.log", RDIAG_CAP_DONE, RDIAG_V_NEVER_ASKED, "2 link losses"},
        {"never_asked.log", RDIAG_CAP_RUNNING, RDIAG_V_WAITING, "15 seconds"},
        {"stopped_before_sync.log", RDIAG_CAP_DONE, RDIAG_V_STOPPED_BEFORE_SYNC, "1 link loss right around then"},
        {"stopped_before_sync.log", RDIAG_CAP_RUNNING, RDIAG_V_WAITING_FOR_SYNC, NULL},
        {"account_conflict_custom_discovery.log", RDIAG_CAP_DONE, RDIAG_V_ACCOUNT_CONFLICT, "discovery server is not the stock address"},
        {"digest_refused_500.log", RDIAG_CAP_DONE, RDIAG_V_HUB_STATE_INVALID, "refused the remote's state request with error 500"},
        {"unchanged_304.log", RDIAG_CAP_DONE, RDIAG_V_UNCHANGED_NO_SYNC, "\"not changed\" (304)"},
        {"unchanged_304.log", RDIAG_CAP_RUNNING, RDIAG_V_WAITING_FOR_SYNC, NULL},
        /* #525 as reported: a 304 must not become an account conflict. */
        {"issue525-first-195914.log", RDIAG_CAP_DONE, RDIAG_V_STOPPED_BEFORE_SYNC, "did not start to sync"},
        {"issue525-post-remote-reboot.log", RDIAG_CAP_DONE, RDIAG_V_NEVER_ASKED, "no request from the remote"},
        {"issue525-post-hub-reboot.log", RDIAG_CAP_DONE, RDIAG_V_STOPPED_BEFORE_SYNC, "did not start to sync"},
        {"issue525-post-all-reboot.log", RDIAG_CAP_DONE, RDIAG_V_UNCHANGED_NO_SYNC, "\"not changed\" (304)"},
        {"account_conflict_mode_account.log", RDIAG_CAP_DONE, RDIAG_V_ACCOUNT_CONFLICT, "no account id"},
        {"account_conflict_mode_account.log", RDIAG_CAP_RUNNING, RDIAG_V_ACCOUNT_CONFLICT, "text \"3\""},
        {"setup_incomplete.log", RDIAG_CAP_DONE, RDIAG_V_HUB_STATE_INVALID, "setup is not complete"},
        {"fetch_failed.log", RDIAG_CAP_DONE, RDIAG_V_FETCH_FAILED, "ContentUser"},
        {"fetch_failed.log", RDIAG_CAP_RUNNING, RDIAG_V_FETCH_FAILED, NULL},
        {"sync_unfinished.log", RDIAG_CAP_DONE, RDIAG_V_SYNC_UNFINISHED, "before it ended the sync"},
        {"sync_unfinished.log", RDIAG_CAP_RUNNING, RDIAG_V_SYNCING, NULL},
        {"known_good_950_first_sync.log", RDIAG_CAP_DONE, RDIAG_V_COMPLETED, "finished syncing"},
        {"reporter_completed_sync.log", RDIAG_CAP_DONE, RDIAG_V_COMPLETED, "finished syncing"},
        {"sync_truncated_after_gettime.log", RDIAG_CAP_DONE, RDIAG_V_SYNC_UNFINISHED, "before it ended the sync"},
        {"sync_truncated_after_gettime.log", RDIAG_CAP_RUNNING, RDIAG_V_SYNCING, NULL},
    };
    good_static(&s);
    for (i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) run_scenario(&scenarios[i], &s);
}

static void classify_static(const struct rdiag_static *s, int state, const char *want, const char *detail, const char *what) {
    struct rdiag_events e;
    struct rdiag_verdict v;
    rdiag_events_init(&e);
    rdiag_classify(s, &e, state, &v);
    CHECK(strcmp(v.code, want) == 0, "%s: want %s got %s (%s)", what, want, v.code, v.detail);
    if (detail) CHECK(has(v.detail, detail), "%s: detail lacks '%s': %s", what, detail, v.detail);
}

static void test_verdicts_from_saved_state(void) {
    struct rdiag_static s;
    good_static(&s);
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_READY, "5 minute check", "a sound hub before any check");

    good_static(&s);
    s.mode = RDIAG_MODE_STRING_3;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "text \"3\"", "mode is the text 3 (#296 shape)");
    good_static(&s);
    s.mode = RDIAG_MODE_UNSET;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "not set", "mode missing");
    good_static(&s);
    s.mode = RDIAG_MODE_OTHER;
    classify_static(&s, RDIAG_CAP_DONE, RDIAG_V_HUB_STATE_INVALID, "not 3", "mode not 3");
    good_static(&s);
    s.setup_complete = RDIAG_NO;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "not complete", "isSetupComplete false");
    good_static(&s);
    s.setup_complete = RDIAG_UNKNOWN;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "no setup complete flag", "isSetupComplete missing");
    good_static(&s);
    s.context_present = 0;
    s.context_indexed = 0;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "Context file is missing", "Context missing");
    good_static(&s);
    s.context_indexed = 0;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "not listed in its resource index", "Context not indexed");
    good_static(&s);
    s.setup_session_type0 = RDIAG_NO;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "setup session", "SetupSession.Type not 0");
    good_static(&s);
    s.mode = RDIAG_MODE_UNSET;
    s.setup_complete = RDIAG_NO;
    s.context_indexed = 0;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "not complete", "several problems at once");

    /* Sprint 3 (matrix on the 2.6.31 hub VM): no account id is a hub fault
       the hub doctor fixes, never an account conflict with factory-reset
       advice; a custom or missing discovery server in the hub's own file
       synced fine (the remote takes the hub's address), so it is no verdict
       by itself. */
    good_static(&s);
    s.account_id = RDIAG_NO;
    s.remote_id = RDIAG_YES;
    s.cloud_blocker = RDIAG_YES;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "no account id", "no accountId in preferences");
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_HUB_STATE_INVALID, "preferences.account.bak", "no accountId: names the copy");
    {
        struct rdiag_events e;
        struct rdiag_verdict v;
        rdiag_events_init(&e);
        rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
        CHECK(v.repair == RDIAG_REPAIR_DOCTOR, "no accountId: Repair hub setup offered (%d)", v.repair);
        CHECK(!has(v.detail, "actory reset"), "no accountId: no factory reset advice: %s", v.detail);
    }
    good_static(&s);
    s.discovery = RDIAG_DISCOVERY_CUSTOM;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_READY, NULL, "custom discoveryServer in preferences alone");
    good_static(&s);
    s.discovery = RDIAG_DISCOVERY_MISSING;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_READY, NULL, "no discoveryServer in preferences alone");

    good_static(&s);
    s.screen_remotes = 0;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_NO_SCREEN_REMOTE, "Pair it from Remotes", "no remote with a screen");
    good_static(&s);
    s.remotes_read = 0;
    s.screen_remotes = 0;
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_READY, NULL, "radio not read must not claim there is no remote");

    /* A hub whose files could not be read says nothing is wrong. */
    rdiag_static_init(&s);
    classify_static(&s, RDIAG_CAP_NONE, RDIAG_V_READY, NULL, "nothing read");
}

/* #278: the hub that Logitech's cloud activated in mode 2. */
static void classify_repair(const struct rdiag_static *s, int want_repair, const char *detail, const char *what) {
    struct rdiag_events e;
    struct rdiag_verdict v;
    rdiag_events_init(&e);
    rdiag_classify(s, &e, RDIAG_CAP_NONE, &v);
    CHECK(strcmp(v.code, RDIAG_V_HUB_STATE_INVALID) == 0 || want_repair == RDIAG_REPAIR_NONE,
        "%s: verdict %s (%s)", what, v.code, v.detail);
    CHECK(v.repair == want_repair, "%s: repair want %d got %d (%s)", what, want_repair, v.repair, v.detail);
    if (detail) CHECK(has(v.detail, detail), "%s: detail lacks '%s': %s", what, detail, v.detail);
}

static void test_mode2_repair(void) {
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;

    /* mode 2 is read as the number 2, and not as any other shape. */
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"accountId\":\"1\",\"mode\":2}", &s);
    CHECK(s.mode == RDIAG_MODE_NUMERIC_2, "number 2: %d", s.mode);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"accountId\":\"1\",\"mode\":\"2\"}", &s);
    CHECK(s.mode == RDIAG_MODE_OTHER, "the text 2 is not the number 2: %d", s.mode);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"mode\":2.5}", &s);
    CHECK(s.mode == RDIAG_MODE_OTHER, "2.5: %d", s.mode);
    CHECK(s.cloud_blocker == RDIAG_UNKNOWN, "the blocker is unknown until the route reads it");

    /* mode 2, cloud blocker on: the repair is offered, and says what it does. */
    good_static(&s);
    s.mode = RDIAG_MODE_NUMERIC_2;
    s.setup_complete = RDIAG_NO;
    s.context_present = 0;
    s.context_indexed = 0;
    s.cloud_blocker = RDIAG_YES;
    classify_repair(&s, RDIAG_REPAIR_MODE2, "Repair hub setup", "mode 2, blocker on");
    classify_repair(&s, RDIAG_REPAIR_MODE2, "preferences.mode2.bak", "mode 2, blocker on: names the copy");
    classify_repair(&s, RDIAG_REPAIR_MODE2, "from 2 to 3", "mode 2, blocker on: names the change");
    classify_repair(&s, RDIAG_REPAIR_MODE2, "restarts the hub", "mode 2, blocker on: names the restart");
    classify_repair(&s, RDIAG_REPAIR_MODE2, "2 (a hub set up as an Extender)", "mode 2, blocker on: says what 2 is");
    rdiag_events_init(&e);
    rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
    CHECK(!has(v.detail, "Attach this report"), "mode 2, blocker on: no 'attach' advice instead of the repair: %s", v.detail);
    CHECK(strlen(v.detail) < sizeof(v.detail) - 1, "mode 2: the detail is not cut off");

    /* mode 2, blocker off: not offered, the instruction names the cloud blocker. */
    s.cloud_blocker = RDIAG_NO;
    classify_repair(&s, RDIAG_REPAIR_MODE2_BLOCKER_OFF, "Turn the cloud blocker on", "mode 2, blocker off");
    rdiag_events_init(&e);
    rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
    CHECK(!has(v.detail, "Repair hub setup saves"), "mode 2, blocker off: no promise of a repair: %s", v.detail);

    /* mode 2, blocker not read: nothing offered, nothing promised. */
    s.cloud_blocker = RDIAG_UNKNOWN;
    classify_repair(&s, RDIAG_REPAIR_NONE, "Attach this report", "mode 2, blocker unknown");

    /* The hub doctor's other modes (Sprint 3): 0, 1, 4, the text "3" and no
       mode get the same boot repair, so the check offers it too. */
    {
        struct { int mode, number; const char *name; } m[] = {
            {RDIAG_MODE_OTHER, 0, "0"}, {RDIAG_MODE_OTHER, 1, "1"}, {RDIAG_MODE_OTHER, 4, "4"},
            {RDIAG_MODE_STRING_3, -1, "text 3"}, {RDIAG_MODE_UNSET, -1, "unset"}};
        for (size_t i = 0; i < sizeof(m) / sizeof(m[0]); i++) {
            good_static(&s);
            s.mode = m[i].mode;
            s.mode_number = m[i].number;
            s.cloud_blocker = RDIAG_YES;
            rdiag_events_init(&e);
            rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
            CHECK(v.repair == RDIAG_REPAIR_DOCTOR && has(v.detail, "sets the mode to the number 3") &&
                !has(v.detail, "Attach this report"), "mode %s: doctor repair offered: %s", m[i].name, v.detail);
            s.cloud_blocker = RDIAG_NO;
            rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
            CHECK(v.repair == RDIAG_REPAIR_DOCTOR_BLOCKER_OFF && has(v.detail, "Turn the cloud blocker on"),
                "mode %s, blocker off: blocker first: %s", m[i].name, v.detail);
        }
        /* A mode no rule knows (7) is still reported, with no promise. */
        good_static(&s);
        s.mode = RDIAG_MODE_OTHER;
        s.mode_number = 7;
        s.cloud_blocker = RDIAG_YES;
        classify_repair(&s, RDIAG_REPAIR_NONE, "Attach this report", "mode 7");
        rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
        CHECK(has(v.detail, "Do not factory reset"), "mode 7: says not to reset the remote: %s", v.detail);
    }
    /* A mode 3 hub with an incomplete flag: the doctor seeds it at boot. */
    good_static(&s);
    s.setup_complete = RDIAG_NO;
    s.cloud_blocker = RDIAG_YES;
    classify_repair(&s, RDIAG_REPAIR_DOCTOR, "adds the setup records", "mode 3 with setup incomplete");
    /* A setup session left open (#matrix context_type1). */
    good_static(&s);
    s.setup_session_type0 = RDIAG_NO;
    s.cloud_blocker = RDIAG_YES;
    classify_repair(&s, RDIAG_REPAIR_DOCTOR, "Context.json.doctor.bak", "SetupSession.Type 1");
    /* Context present but not indexed: no rule reaches it. */
    good_static(&s);
    s.context_indexed = 0;
    s.cloud_blocker = RDIAG_YES;
    classify_repair(&s, RDIAG_REPAIR_NONE, "Attach this report", "Context not indexed");

    /* The rules themselves, as the boot applies them. */
    good_static(&s);
    CHECK(rdiag_doctor_rules(&s) == 0, "a sound hub matches no rule");
    s.account_id = RDIAG_NO;
    s.remote_id = RDIAG_YES;
    s.mode = RDIAG_MODE_OTHER;
    s.mode_number = 0;
    CHECK(rdiag_doctor_rules(&s) == (RDIAG_RULE_ACCOUNT | RDIAG_RULE_MODE), "no account, mode 0: %d",
        rdiag_doctor_rules(&s));
    s.remote_id = RDIAG_NO;
    CHECK(rdiag_doctor_rules(&s) & RDIAG_RULE_UNFIXABLE, "no account and no remote id: unfixable");
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"accountId\":\"\",\"remoteId\":\"20264150\",\"mode\":4}", &s);
    CHECK(s.mode_number == 4 && s.remote_id == RDIAG_YES && s.account_id == RDIAG_NO,
        "parse: mode %d remote %d account %d", s.mode_number, s.remote_id, s.account_id);
    rdiag_static_init(&s);
    rdiag_prefs_parse("{\"remoteId\":0,\"mode\":14}", &s);
    CHECK(s.mode_number == -1 && s.remote_id == RDIAG_NO, "parse: 14 is not a mode number, 0 not an id");
    /* A finished sync outranks the saved state, as before. */
    good_static(&s);
    s.mode = RDIAG_MODE_NUMERIC_2;
    s.cloud_blocker = RDIAG_YES;
    {
        char *log = slurp("success.log");
        rdiag_diagnose_text(log, &s, RDIAG_CAP_DONE, &e, &v);
        CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0 && v.repair == RDIAG_REPAIR_NONE, "a completed sync: %s", v.code);
        free(log);
    }

    /* The hub's own log note "mode=2" is read as 2 in a digest it sent. */
    rdiag_events_init(&e);
    rdiag_scan_capture("<6>Dec 13 10:00:00 hub: codexactivity: getProvisionInfo ltcp mode=2 isSetupComplete=false replyCode=200\n", &e);
    CHECK(e.provision_mode == RDIAG_MODE_NUMERIC_2, "log mode=2: %d", e.provision_mode);
}

/* The doctor's reboot cap: a recent restart record says the repair did not
   stick, hides Repair hub setup and tells the user what to do. */
static void test_doctor_reboot_cap(void) {
    static const char *const msg =
        "The hub tried to repair its setup (mode) and the repair didn't stick, so it stopped restarting. "
        "Restart the hub once by hand; if this message comes back, post the remote setup check's report on GitHub.";
    char rule[16];
    long last_epoch = 0, last_uptime = 0;
    int skips = 0;
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;

    CHECK(rdiag_doctor_reboot_parse("{\"rule\":\"mode\",\"time\":1792850000,\"uptime\":20,\"skips\":2}\n",
        rule, sizeof(rule), &last_epoch, &last_uptime, &skips) == 1 &&
        strcmp(rule, "mode") == 0 && last_epoch == 1792850000L && last_uptime == 20 && skips == 2,
        "parse doctor reboot record: rule '%s' time %ld uptime %ld skips %d",
        rule, last_epoch, last_uptime, skips);
    CHECK(rdiag_doctor_reboot_parse("{\"rule\":\"account\",\"time\":0,\"uptime\":-1}\n",
        rule, sizeof(rule), &last_epoch, &last_uptime, &skips) == 1 &&
        strcmp(rule, "account") == 0 && last_epoch == 0 && last_uptime == -1 && skips == 0,
        "parse unset-clock record: rule '%s' time %ld uptime %ld skips %d",
        rule, last_epoch, last_uptime, skips);
    CHECK(rdiag_doctor_reboot_parse("not json\n", rule, sizeof(rule), &last_epoch, &last_uptime, &skips) == 0,
        "reject unreadable reboot record");
    CHECK(rdiag_doctor_reboot_parse("{\"time\":1,\"uptime\":2}\n", rule, sizeof(rule),
        &last_epoch, &last_uptime, &skips) == 0, "reject record without rule");
    CHECK(rdiag_doctor_reboot_parse("{\"rule\":\"bad rule\",\"time\":1,\"uptime\":2}\n", rule, sizeof(rule),
        &last_epoch, &last_uptime, &skips) == 0, "reject record with unsafe rule");
    CHECK(rdiag_doctor_reboot_parse(NULL, rule, sizeof(rule), &last_epoch, &last_uptime, &skips) == 0,
        "reject null record");

    CHECK(rdiag_doctor_reboot_capped(1792850000L + 59, 1792850000L, 20, 0) == 1, "cap holds inside an hour");
    CHECK(rdiag_doctor_reboot_capped(1792850000L + 3600, 1792850000L, 20, 0) == 0, "cap lifts at an hour");
    CHECK(rdiag_doctor_reboot_capped(1792850000L + 3601, 1792850000L, 20, 0) == 0, "cap lifts past an hour");
    CHECK(rdiag_doctor_reboot_capped(1792850000L + 10, 0, 20, 0) == 1,
        "pre-NTP record with a now-valid clock still holds");
    CHECK(rdiag_doctor_reboot_capped(15, 40, 20, 0) == 1, "unset boot clock holds");
    CHECK(rdiag_doctor_reboot_capped(15, 40, 20, RDIAG_DOCTOR_REBOOT_MAX_UNSET_SKIPS) == 0,
        "unset boot clock retries after the skipped-boot bound");
    CHECK(rdiag_doctor_reboot_capped(15, 40, 700, 0) == 0,
        "record written after ten minutes of uptime is not just-now");
    CHECK(rdiag_doctor_reboot_capped(1792850000L + 10, 1792850000L + 100, 20, 0) == 1,
        "record timestamp ahead of the clock holds");
    CHECK(rdiag_doctor_reboot_capped(1792850000L + 10, 1792850000L + 100, 20,
        RDIAG_DOCTOR_REBOOT_MAX_UNSET_SKIPS) == 0,
        "future record retries after the skipped-boot bound");

    good_static(&s);
    s.mode = RDIAG_MODE_NUMERIC_2;
    s.cloud_blocker = RDIAG_YES;
    s.doctor_reboot_capped = 1;
    snprintf(s.doctor_reboot_rule, sizeof(s.doctor_reboot_rule), "mode");
    rdiag_events_init(&e);
    rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
    CHECK(v.repair == RDIAG_REPAIR_DOCTOR_CAPPED, "capped mode 2: repair %d, want hidden (%d)",
        v.repair, RDIAG_REPAIR_DOCTOR_CAPPED);
    CHECK(has(v.detail, msg), "capped mode 2: message says the repair didn't stick and what to do: %s", v.detail);
    CHECK(has(v.detail, "Repair hub setup is hidden while the restart cap holds"),
        "capped mode 2: says why the button is hidden: %s", v.detail);
    CHECK(!has(v.detail, "Repair hub setup restarts the hub"), "capped mode 2: no repair promise: %s", v.detail);
    CHECK(!has(v.detail, "Repair hub setup saves"), "capped mode 2: no mode2 repair promise: %s", v.detail);

    good_static(&s);
    s.account_id = RDIAG_NO;
    s.remote_id = RDIAG_YES;
    s.cloud_blocker = RDIAG_YES;
    s.doctor_reboot_capped = 1;
    snprintf(s.doctor_reboot_rule, sizeof(s.doctor_reboot_rule), "account");
    rdiag_events_init(&e);
    rdiag_classify(&s, &e, RDIAG_CAP_NONE, &v);
    CHECK(v.repair == RDIAG_REPAIR_DOCTOR_CAPPED &&
        has(v.detail, "The hub tried to repair its setup (account) and the repair didn't stick"),
        "capped account: names the rule and hides the button: %s", v.detail);
}

/* rdiag_prefs_set_mode3: one token changes, every other byte stays. */
static void expect_rewrite(const char *in, const char *want, const char *what) {
    char out[512];
    int rc = rdiag_prefs_set_mode3(in, out, sizeof(out));
    CHECK(rc == 0 && strcmp(out, want) == 0, "%s: rc %d got '%s' want '%s'", what, rc, out, want);
}

static void expect_refused(const char *in, const char *what) {
    char out[512] = "unchanged";
    int rc = rdiag_prefs_set_mode3(in, out, sizeof(out));
    CHECK(rc == -1 && out[0] == 0, "%s: want a refusal and an empty output, got rc %d '%s'", what, rc, out);
}

static void test_prefs_rewrite(void) {
    char out[512], tiny[8];
    const char *real = "{\"accountId\":\"10365807\",\"authToken\":\"tok-1\",\"configStale\":true,"
        "\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"email\":\"owner@example.com\","
        "\"language\":\"en\",\"mode\":2,\"name\":\"Hub\",\"remoteId\":20264150,\"subscriptions\":{},\"susChannel\":\"stable\"}\n";
    const char *want = "{\"accountId\":\"10365807\",\"authToken\":\"tok-1\",\"configStale\":true,"
        "\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"email\":\"owner@example.com\","
        "\"language\":\"en\",\"mode\":3,\"name\":\"Hub\",\"remoteId\":20264150,\"subscriptions\":{},\"susChannel\":\"stable\"}\n";
    size_t i, differing = 0;

    expect_rewrite(real, want, "a hub's real file, mode in the middle");
    for (i = 0; i < strlen(real); i++) if (real[i] != want[i]) differing++;
    CHECK(differing == 1 && strlen(real) == strlen(want), "exactly one byte differs: %zu", differing);
    expect_rewrite("{\"mode\":2}", "{\"mode\":3}", "mode alone");
    expect_rewrite("{\"mode\":2,\"a\":1}", "{\"mode\":3,\"a\":1}", "mode first");
    expect_rewrite("{\"a\":1,\"mode\":2}", "{\"a\":1,\"mode\":3}", "mode last");
    expect_rewrite("{ \"a\" : 1 , \"mode\" : 2 }", "{ \"a\" : 1 , \"mode\" : 3 }", "spaces around everything");
    expect_rewrite("{\n  \"mode\": 2,\n  \"a\": [1, 2]\n}\n", "{\n  \"mode\": 3,\n  \"a\": [1, 2]\n}\n", "pretty printed");
    /* Only the top-level key: a nested or quoted "mode" is left alone. */
    expect_rewrite("{\"sub\":{\"mode\":2},\"mode\":2}", "{\"sub\":{\"mode\":2},\"mode\":3}", "a nested mode before the real one");
    expect_rewrite("{\"note\":\"\\\"mode\\\":2 here\",\"mode\":2}", "{\"note\":\"\\\"mode\\\":2 here\",\"mode\":3}", "mode quoted inside a string value");
    expect_rewrite("{\"list\":[{\"mode\":2}],\"mode\":2,\"x\":\"2\"}", "{\"list\":[{\"mode\":2}],\"mode\":3,\"x\":\"2\"}", "a mode in an array first");

    expect_refused("{\"mode\":3}", "already 3");
    expect_refused("{\"mode\":\"2\"}", "the text 2");
    expect_refused("{\"mode\":\"3\"}", "the text 3");
    expect_refused("{\"mode\":1}", "mode 1");
    expect_refused("{\"mode\":0}", "mode 0");
    expect_refused("{\"mode\":4}", "mode 4");
    expect_refused("{\"mode\":20}", "mode 20");
    expect_refused("{\"mode\":2.0}", "mode 2.0");
    expect_refused("{\"mode\":2e0}", "mode 2e0");
    expect_refused("{\"mode\":-2}", "mode -2");
    expect_refused("{\"mode\":null}", "null mode");
    expect_refused("{\"mode\":[2]}", "an array");
    expect_refused("{\"sub\":{\"mode\":2}}", "mode only nested");
    expect_refused("{\"a\":1}", "no mode");
    expect_refused("[{\"mode\":2}]", "an array at the top");
    expect_refused("\"mode\":2", "not an object");
    expect_refused("not json", "garbage");
    expect_refused("", "empty");

    CHECK(rdiag_prefs_set_mode3(NULL, out, sizeof(out)) == -1 && out[0] == 0, "NULL text");
    CHECK(rdiag_prefs_set_mode3("{\"mode\":2}", NULL, 10) == -1, "NULL out");
    CHECK(rdiag_prefs_set_mode3("{\"mode\":2}", out, 0) == -1, "no room at all");
    CHECK(rdiag_prefs_set_mode3("{\"mode\":2}", tiny, sizeof(tiny)) == -1 && tiny[0] == 0, "an output one byte short");
    {
        char exact[11];
        CHECK(rdiag_prefs_set_mode3("{\"mode\":2}", exact, sizeof(exact)) == 0 && strcmp(exact, "{\"mode\":3}") == 0, "an output of exactly strlen+1");
    }
    /* Run twice: the second time there is no 2 left, so it can never loop. */
    CHECK(rdiag_prefs_set_mode3(real, out, sizeof(out)) == 0, "first");
    {
        char again[512];
        CHECK(rdiag_prefs_set_mode3(out, again, sizeof(again)) == -1, "the rewritten text is refused: nothing left to repair");
    }
}

static void test_precedence(void) {
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;
    char *raw;
    char *cap;

    /* A finished sync outranks a saved state that looks wrong now. */
    good_static(&s);
    s.setup_complete = RDIAG_NO;
    s.context_indexed = 0;
    raw = slurp("success.log");
    cap = capture_of(raw);
    rdiag_diagnose_text(cap, &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0, "a finished sync must win, got %s", v.code);
    free(cap);
    free(raw);

    /* A bad saved state outranks what the capture shows of a half done sync. */
    good_static(&s);
    s.mode = RDIAG_MODE_UNSET;
    raw = slurp("stopped_before_sync.log");
    cap = capture_of(raw);
    rdiag_diagnose_text(cap, &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_HUB_STATE_INVALID) == 0, "a bad hub state must win, got %s", v.code);
    free(cap);
    free(raw);

    /* A remote that clearly synced is not reported as never asking, even if the ask was before the capture. */
    good_static(&s);
    rdiag_events_init(&e);
    rdiag_scan_capture("Dec 11 09:15:03.300 h user.notice luaworks[1]: cs.netservicestarter [3]: codex offline guard served local resource ActivityList\n"
        "Dec 11 09:15:05.001 h user.notice luaworks[1]: cs.netservicestarter [3]: codex offline guard acknowledged local-only sync setup.sync?end\n", &e);
    rdiag_classify(&s, &e, RDIAG_CAP_DONE, &v);
    CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0, "a sync with no ask in the capture: %s", v.code);

    /* The web app's own getProvisionInfo (websocket) is not the remote asking. */
    rdiag_events_init(&e);
    rdiag_scan_capture("luaworks[1]: cs.c.engine [33]: processMessage(req): [ transport: websocket ] [ id: 4 ] [ cmd: setup.account?getProvisionInfo ]\n", &e);
    CHECK(!e.asked, "a websocket request counted as the remote asking");
}

static void test_scanner(void) {
    struct rdiag_events e;
    /* No trailing newline, CRLF, blank lines and a very long line. */
    char *big = (char *)malloc(5000);
    char text[256];
    memset(big, 'a', 4999);
    big[4999] = 0;
    rdiag_events_init(&e);
    rdiag_scan_capture("", &e);
    CHECK(e.lines == 0, "empty capture");
    rdiag_scan_capture(NULL, &e);
    rdiag_scan_capture("\n\n\r\n", &e);
    CHECK(e.lines == 0, "blank and CR only lines are not lines: %d", e.lines);
    rdiag_events_init(&e);
    rdiag_scan_capture(big, &e);
    CHECK(e.lines == 1 && !e.asked, "a long line");
    free(big);
    rdiag_events_init(&e);
    snprintf(text, sizeof(text), "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\r\n"
        "codexactivity: statedigest ltcp mode=\"3\" accountId=present discoveryServer=stock isSetupComplete=false replyCode=200");
    rdiag_scan_capture(text, &e);
    CHECK(e.lines == 2 && e.asked && e.answered && e.provision_mode == RDIAG_MODE_NUMERIC_3, "provision line");
    CHECK(e.digest_seen == 1 && e.digest_mode == RDIAG_MODE_STRING_3 && e.digest_account_id == RDIAG_YES &&
        e.digest_discovery == RDIAG_DISCOVERY_STOCK && e.digest_complete == RDIAG_NO && e.digest_reply == 200, "digest line");
    rdiag_events_init(&e);
    rdiag_scan_capture("codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=none\n", &e);
    CHECK(e.asked && e.answered && e.provision_reply == 0, "a reply with no code was still an answer");
    rdiag_events_init(&e);
    rdiag_scan_capture("codexactivity: getProvisionInfo ltcp mode=invalid isSetupComplete=false replyCode=501\n", &e);
    CHECK(e.asked && !e.answered && e.provision_reply == 501, "an error reply was not");
    rdiag_events_init(&e);
    rdiag_scan_capture("codexactivity: updateSetUpSession isSetupComplete=false; SetupSession.Type is not 0\n", &e);
    CHECK(e.session_seen && e.session_complete == RDIAG_NO && strcmp(e.session_reason, "SetupSession.Type is not 0") == 0,
        "setup session note: %s", e.session_reason);
}

/* #525: a 304 (or any answer with no digest body) is "nothing changed",
   never an account conflict; only a digest actually sent whose fields
   differ is a conflict, and a refusal is a hub fault. */
static void test_digest_verdicts(void) {
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;
    good_static(&s);

    /* A 304 travelling with an earlier good digest: no conflict, and once a
       real digest was sent the "told nothing changed" case no longer holds. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=304\n"
        "codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=stock isSetupComplete=true replyCode=200\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_STOPPED_BEFORE_SYNC) == 0, "304 then a good digest: %s (%s)", v.code, v.detail);
    CHECK(e.digest_present && !e.digest_unchanged && e.digest_reply == 200, "scanner tracks the last answer");

    /* A differing digest actually sent stays a conflict even if a 304 follows. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=custom isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=304\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_ACCOUNT_CONFLICT) == 0, "sent differing digest then 304: %s (%s)", v.code, v.detail);
    CHECK(has(v.detail, "Send hub account to remote"), "account conflict offers the explicit send: %s", v.detail);
    CHECK(e.digest_present && e.digest_unchanged, "both the sent digest and the later 304 are tracked");

    /* No body and no code: still never a conflict. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=none\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_STOPPED_BEFORE_SYNC) == 0, "absent with no code: %s (%s)", v.code, v.detail);

    /* A refused state request is a hub fault, with no reset advice. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=500\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_HUB_STATE_INVALID) == 0, "refused digest: %s (%s)", v.code, v.detail);
    CHECK(!has(v.detail, "Factory reset"), "a refused digest must not advise a factory reset: %s", v.detail);

    /* A 304 followed by a finished sync is a finished sync. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=304\n"
        "codexactivity: statedigest ltcp mode=3 accountId=present discoveryServer=stock isSetupComplete=true replyCode=200\n"
        "codex offline guard served local resource ActivityList\n"
        "codex offline guard acknowledged local-only sync setup.sync?end\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0, "304 then a finished sync: %s (%s)", v.code, v.detail);
}

/* A completed resource pull ends the sync even though a screen remote
   never sends setup.sync?end to the hub; the intentional 506 on a firmware
   check is not a failed fetch; a link loss before the pull (the remote
   asleep) or in a hot_inc_stat dump is not a loss during the sync. */
static void test_completed_pull_verdicts(void) {
    struct rdiag_static s;
    struct rdiag_events e;
    struct rdiag_verdict v;
    char *log;
    good_static(&s);

    /* The verified working 950 first sync (a slice of
       re/two-screen/runs/step1.log): the full pull, a firmware check
       answered 506, hot_inc_stat dumps, and no setup.sync?end anywhere. */
    log = slurp("known_good_950_first_sync.log");
    CHECK(!strstr(log, "setup.sync?end"), "950 fixture must hold no setup.sync?end");
    rdiag_diagnose_text(log, &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0, "950 first sync: want completed got %s (%s)", v.code, v.detail);
    CHECK(e.sync_end, "950 first sync: the completed pull did not end the sync");
    /* One failure only: the hub's "could not serve InstallerInfo" note,
       which the remote skipped. The firmware check 506s are not counted. */
    CHECK(e.fetch_failed == 1 && strcmp(e.failed_what, "InstallerInfo") == 0,
        "950 first sync: want only the skipped InstallerInfo counted, got %d (%s)", e.fetch_failed, e.failed_what);
    CHECK(e.link_loss == 0, "950 first sync: link losses counted: %d", e.link_loss);
    free(log);

    /* Shaped like the reporter's 045858 capture: one pre-sync sleep loss
       (a callback line and its hot_inc_stat dump), the full 9-resource
       pull, then the time and Bluetooth settings calls. */
    log = slurp("reporter_completed_sync.log");
    CHECK(!strstr(log, "setup.sync?end"), "reporter fixture must hold no setup.sync?end");
    rdiag_diagnose_text(log, &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(strcmp(v.code, RDIAG_V_COMPLETED) == 0, "reporter sync: want completed got %s (%s)", v.code, v.detail);
    CHECK(e.fetch_failed == 0, "reporter sync: failed fetches counted: %d", e.fetch_failed);
    CHECK(e.link_loss == 0, "reporter sync: the pre-sync sleep loss counted: %d", e.link_loss);
    free(log);

    /* The intentional 506 on setup.firmware?check alone is no failure. */
    rdiag_diagnose_text(
        "codexactivity: getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200\n"
        "cs.c.engine [33]: processMessage(res): [ transport: ltcp ] [ id: 6 ] [ cmd: setup.firmware?check ] [ errorCode: 506 ] [ errorString: [\"Wi-Fi is not available\"] ]\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(e.fetch_failed == 0, "firmware check 506 counted as a failed fetch: %d", e.fetch_failed);
    CHECK(strcmp(v.code, RDIAG_V_FETCH_FAILED) != 0, "firmware check 506 alone: %s", v.code);

    /* A link loss during the pull still counts, once: the callback line,
       not its hot_inc_stat dump. */
    rdiag_diagnose_text(
        "codex offline guard served local resource ActivityList\n"
        "hal[336]: rf_link_loss_callback: Link Loss Notification Recvd\n"
        "hal[338]: hot_inc_stat: LINK LOSS : 38 <= TIMEOUT : 3\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(e.link_loss == 1, "mid-pull link loss counted once, got %d", e.link_loss);
    CHECK(strcmp(v.code, RDIAG_V_SYNC_UNFINISHED) == 0 && has(v.detail, "1 link loss"),
        "mid-pull loss verdict: %s (%s)", v.code, v.detail);

    /* A capture cut right after getTime (before ContentUser, CD_*,
       contentChanged, getbtsettings or 304) must stay unfinished. */
    log = slurp("sync_truncated_after_gettime.log");
    rdiag_diagnose_text(log, &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(!e.sync_end && strcmp(v.code, RDIAG_V_SYNC_UNFINISHED) == 0,
        "truncated after getTime: want sync_unfinished got %s (%s)", v.code, v.detail);
    free(log);

    /* Cutting mid-content-pull (after ContentUser / CD_*, before
       contentChanged / getbtsettings / 304) also stays unfinished. */
    rdiag_diagnose_text(
        "codex offline guard served local resource CapabilityList\n"
        "codex offline guard answered the time from the hub clock harmony.engine?getTime\n"
        "codex offline guard served local resource ContentUser\n"
        "codex offline guard served local resource CD_81897247\n"
        "codex offline guard served empty device content 91684058\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(!e.sync_end && strcmp(v.code, RDIAG_V_SYNC_UNFINISHED) == 0,
        "truncated mid-content-pull: want sync_unfinished got %s (%s)", v.code, v.detail);

    /* Content pull ending at setup.sync?contentChanged (no getbtsettings/304)
       or a later 304 (no contentChanged/getbtsettings) completes. */
    rdiag_diagnose_text(
        "codex offline guard served local resource CapabilityList\n"
        "codex offline guard answered the time from the hub clock harmony.engine?getTime\n"
        "codex offline guard served local resource ContentUser\n"
        "codex offline guard acknowledged local-only sync setup.sync?contentChanged\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(e.sync_end && strcmp(v.code, RDIAG_V_COMPLETED) == 0,
        "pull ending at contentChanged: want completed got %s (%s)", v.code, v.detail);

    rdiag_diagnose_text(
        "codex offline guard served local resource CapabilityList\n"
        "codex offline guard answered the time from the hub clock harmony.engine?getTime\n"
        "codexactivity: statedigest ltcp digest=absent replyCode=304\n",
        &s, RDIAG_CAP_DONE, &e, &v);
    CHECK(e.sync_end && strcmp(v.code, RDIAG_V_COMPLETED) == 0,
        "pull ending at later 304: want completed got %s (%s)", v.code, v.detail);
}

static void test_hubinfo_parsers(void) {
    struct rdiag_hubinfo h;
    rdiag_hubinfo_init(&h);
    CHECK(h.uptime_seconds == -1 && h.mem_total_kb == -1 && h.mem_free_kb == -1 && h.mem_available_kb == -1,
        "hubinfo starts unknown");
    CHECK(!rdiag_hub_restarted_recently(&h), "unknown uptime is not a recent restart");
    rdiag_uptime_parse("253.45 901.10\n", &h);
    CHECK(h.uptime_seconds == 253, "uptime seconds: %ld", h.uptime_seconds);
    CHECK(rdiag_hub_restarted_recently(&h), "4 minutes up is a recent restart");
    rdiag_uptime_parse("garbage\n", &h);
    CHECK(h.uptime_seconds == 253, "garbage does not clear a known uptime");
    rdiag_uptime_parse("90061.00 1.00\n", &h);
    CHECK(h.uptime_seconds == 90061 && !rdiag_hub_restarted_recently(&h), "a day up is not recent: %ld", h.uptime_seconds);
    rdiag_uptime_parse(NULL, &h);
    CHECK(h.uptime_seconds == 90061, "NULL uptime is ignored");

    rdiag_meminfo_parse("MemTotal:       32768 kB\nMemFree:         9216 kB\nMemAvailable:   12288 kB\nBuffers: 1 kB\n", &h);
    CHECK(h.mem_total_kb == 32768 && h.mem_free_kb == 9216 && h.mem_available_kb == 12288,
        "meminfo: %ld %ld %ld", h.mem_total_kb, h.mem_free_kb, h.mem_available_kb);
    /* An old kernel without MemAvailable leaves it unknown, not zero. */
    rdiag_hubinfo_init(&h);
    rdiag_meminfo_parse("MemTotal: 32768 kB\nMemFree: 9216 kB\n", &h);
    CHECK(h.mem_available_kb == -1 && h.mem_free_kb == 9216, "no MemAvailable stays unknown");
    rdiag_meminfo_parse(NULL, &h);
    rdiag_meminfo_parse("nothing here\n", &h);
    CHECK(h.mem_total_kb == 32768, "garbage meminfo is ignored");
}

static void test_request_parser(void) {
    int action, restart;
    CHECK(rdiag_parse_request("{\"action\":\"start\"}", &action, &restart) == 0 && action == 1 && restart == 0, "start");
    CHECK(rdiag_parse_request("{\"action\":\"start\",\"restart\":true}", &action, &restart) == 0 && action == 1 && restart == 1, "restart");
    CHECK(rdiag_parse_request("{\"action\":\"stop\"}", &action, &restart) == 0 && action == 2, "stop");
    CHECK(rdiag_parse_request("{\"action\":\"repair_hub_setup\",\"confirm\":true}", &action, &restart) == 0 && action == 3 && restart == 0, "repair_hub_setup");
    CHECK(rdiag_parse_request("{\"action\":\"repair_hub_setup\"}", &action, &restart) == 0 && action == 3, "repair_hub_setup without confirm still parses; the route refuses it");
    CHECK(rdiag_parse_request("{\"action\":\"send_hub_account\",\"slot\":2,\"confirm\":true}", &action, &restart) == 0 && action == 4 && restart == 0, "send_hub_account");
    CHECK(rdiag_parse_request("{\"action\":\"send_hub_account\",\"slot\":2}", &action, &restart) == 0 && action == 4, "send_hub_account without confirm still parses; the route refuses it");
    CHECK(rdiag_parse_request("{\"action\":\"repair\"}", &action, &restart) == -1, "a shortened repair action");
    CHECK(rdiag_parse_request("{\"action\":\"restart\"}", &action, &restart) == -1, "an unknown action");
    CHECK(rdiag_parse_request("{\"action\":3}", &action, &restart) == -1, "a number action");
    CHECK(rdiag_parse_request("{}", &action, &restart) == -1, "no action");
    CHECK(rdiag_parse_request("action=start", &action, &restart) == -1, "a form body");
    CHECK(rdiag_parse_request("", &action, &restart) == -1, "an empty body");
    CHECK(rdiag_parse_request(NULL, &action, &restart) == -1, "no body");
    CHECK(rdiag_parse_request("{\"action\":\"startstartstartstartstart\"}", &action, &restart) == -1, "a long action");
}

int main(void) {
    test_redaction_of_real_lines();
    test_redaction_cases();
    test_redaction_bounds();
    test_filter();
    test_saved_state_parsers();
    test_verdicts_from_logs();
    test_verdicts_from_saved_state();
    test_mode2_repair();
    test_doctor_reboot_cap();
    test_prefs_rewrite();
    test_precedence();
    test_scanner();
    test_digest_verdicts();
    test_completed_pull_verdicts();
    test_hubinfo_parsers();
    test_request_parser();
    printf("remote diagnostics logic: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
