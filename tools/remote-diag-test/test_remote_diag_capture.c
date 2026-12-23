/*
 * Remote setup diagnostics, the capture and the route (routes_remote_diag.c):
 * the start / status / stop lifecycle, one instance at a time, the timeout,
 * the 64 KiB cap, no logread left behind, and the answer GET and POST give.
 * run.sh builds this with every path pointed into a temporary directory, a
 * short timeout and fake_logread.sh in place of logread. No hub is touched.
 */
#include "config_paths.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "remote_diag.h"
#include "routes_remote_diag.h"
#include "routes_remotes.h"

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

/* The radio's slot table, as the route reads it from routes_remotes.c. */
static int stub_rf_rc = 0;
int remotes_snapshot(char *out, size_t outlen) {
    if (stub_rf_rc != 0) {
        if (outlen) out[0] = 0;
        return stub_rf_rc;
    }
    /* RFIDs as long as real ones: a short one can turn up in the host's own memory figures. */
    snprintf(out, outlen, "{\"code\":200,\"data\":{\"Devices\":[{\"DeviceIndex\":\"1\",\"EquadID\":\"16414\",\"RFID\":\"1048276153\",\"SkinId\":\"0\"},"
        "{\"DeviceIndex\":\"2\",\"EquadID\":\"16417\",\"RFID\":\"1173905867\",\"SkinId\":\"112\"}],\"EquadID\":\"16419\",\"RFID\":\"1295481739\"}}");
    return 0;
}
void remotes_multi_remote_state(int *enabled, int *active) {
    *enabled = 0;
    *active = 0;
}

/* The cloud blocker, as the route reads it (sysconfig.c is not linked here). */
static int stub_blocker = 1;
int load_cloud_blocker(void) {
    return stub_blocker;
}

static void msleep(int ms) {
    usleep((useconds_t)ms * 1000);
}

static long file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static char *slurp(const char *path) {
    size_t n;
    char *t = read_file_alloc(path, 4 * 1024 * 1024, &n);
    return t ? t : strdup("");
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", path);
        exit(2);
    }
    fputs(text, f);
    fclose(f);
}

static pid_t read_pid_file(const char *path) {
    char text[32];
    if (read_text(path, text, sizeof(text)) <= 0) return 0;
    return (pid_t)atol(text);
}

static int alive(pid_t pid) {
    return pid > 0 && kill(pid, 0) == 0;
}

/* Waits for the capture to be over: the lock is free. */
static int wait_idle(int ms) {
    struct remote_diag_capture c;
    int waited = 0;
    for (;;) {
        remote_diag_capture_status(&c);
        if (!c.running) return 1;
        if (waited >= ms) return 0;
        msleep(50);
        waited += 50;
    }
}

static int wait_bytes(long at_least, int ms) {
    int waited = 0;
    while (file_size(REMOTE_DIAG_LOG) < at_least) {
        if (waited >= ms) return 0;
        msleep(50);
        waited += 50;
    }
    return 1;
}

static int wait_dead(pid_t pid, int ms) {
    int waited = 0;
    while (alive(pid)) {
        if (waited >= ms) return 0;
        msleep(50);
        waited += 50;
    }
    return 1;
}

static const char *fake_pid_file(void) {
    return getenv("FAKE_LOGREAD_PID");
}

static void forget_run(void) {
    unlink(fake_pid_file());
    unlink(REMOTE_DIAG_LOG);
    unlink(REMOTE_DIAG_STATE);
}

/* ---------------------------------------------------------------------- */

static void test_lifecycle(void) {
    struct remote_diag_capture c;
    pid_t fake;
    char *log;
    setenv("FAKE_LOGREAD_MODE", "normal", 1);
    forget_run();
    remote_diag_capture_status(&c);
    CHECK(!c.running && strcmp(c.result, "idle") == 0, "before any capture: %s", c.result);

    CHECK(remote_diag_capture_start(0) == 0, "start");
    remote_diag_capture_status(&c);
    CHECK(c.running && strcmp(c.result, "running") == 0, "status right after start: %d %s", c.running, c.result);
    CHECK(c.started > 0, "started stamp");
    CHECK(wait_bytes(300, 3000), "the live lines never reached the file (%ld bytes)", file_size(REMOTE_DIAG_LOG));
    msleep(300);
    remote_diag_capture_status(&c);
    CHECK(c.running && c.marker == 1, "the capture found its own marker, and says so while it runs (running %d marker %d)", c.running, c.marker);
    fake = read_pid_file(fake_pid_file());
    CHECK(alive(fake), "logread is not running during the capture");
    CHECK(alive(read_pid_file(REMOTE_DIAG_PID)), "the capture's pid file");

    CHECK(remote_diag_capture_stop() == 0, "stop");
    remote_diag_capture_status(&c);
    CHECK(!c.running && strcmp(c.result, "stopped") == 0, "after stop: running %d result %s", c.running, c.result);
    CHECK(c.marker == 1, "the capture should have found its own marker");
    CHECK(wait_dead(fake, 2000), "logread %ld is still running after stop", (long)fake);
    CHECK(access(REMOTE_DIAG_PID, F_OK) != 0, "the pid file was left behind");
    CHECK(remote_diag_capture_stop() == 0, "stopping when nothing runs");

    log = slurp(REMOTE_DIAG_LOG);
    CHECK(strstr(log, "getProvisionInfo ltcp mode=3 isSetupComplete=true replyCode=200"), "the hub's own line is missing:\n%s", log);
    CHECK(strstr(log, "setup.sync?begin"), "the start of the sync is missing");
    CHECK(!strstr(log, "STALEHISTORY") && !strstr(log, "08:40"), "lines older than the capture's marker were kept:\n%s", log);
    CHECK(!strstr(log, "connect.statedigest?get") && !strstr(log, "control.button") && !strstr(log, "rekeying"), "routine noise was kept");
    CHECK(!strstr(log, "remote setup check begin"), "the marker line itself was kept");
    CHECK(!strstr(log, "person@example.invalid") && !strstr(log, "Example Home 5G") && !strstr(log, "13279029") &&
        !strstr(log, "20261111") && !strstr(log, "Zt3kQ9mW") && !strstr(log, "02:00:5e") && !strstr(log, "192.0.2.44") &&
        !strstr(log, "correct horse"), "a private value reached the capture file:\n%s", log);
    CHECK(strstr(log, "<accountId>") && strstr(log, "<ssid>"), "the file should show what was masked:\n%s", log);
    CHECK(file_size(REMOTE_DIAG_LOG) <= REMOTE_DIAG_MAX_BYTES, "over the cap");
    free(log);
}

static void test_single_instance_and_restart(void) {
    struct remote_diag_capture c;
    pid_t first, second, daemon1, daemon2;
    FILE *f;
    char *log;
    setenv("FAKE_LOGREAD_MODE", "normal", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "first start");
    CHECK(wait_bytes(300, 3000), "first capture wrote nothing");
    first = read_pid_file(fake_pid_file());
    daemon1 = read_pid_file(REMOTE_DIAG_PID);
    CHECK(alive(first) && alive(daemon1), "first capture is not running");

    CHECK(remote_diag_capture_start(0) == 1, "a second start while one runs must say it is already running");
    msleep(300);
    CHECK(read_pid_file(fake_pid_file()) == first && read_pid_file(REMOTE_DIAG_PID) == daemon1,
        "a second start must not start another capture");

    /* A concurrent start with no restart from another process: still one. */
    {
        pid_t racer = fork();
        if (racer == 0) _exit(remote_diag_capture_start(0) == 1 ? 0 : 1);
        int status = 0;
        waitpid(racer, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, "a start from another process did not see the lock");
    }

    /* Overwrite: the old capture is stopped cleanly, its file replaced. */
    f = fopen(REMOTE_DIAG_LOG, "a");
    fputs("STALE LINE FROM THE FIRST CAPTURE\n", f);
    fclose(f);
    CHECK(remote_diag_capture_start(1) == 0, "restart");
    CHECK(wait_dead(first, 2000), "the first logread was not stopped by the restart");
    CHECK(wait_bytes(300, 3000), "the restarted capture wrote nothing");
    second = read_pid_file(fake_pid_file());
    daemon2 = read_pid_file(REMOTE_DIAG_PID);
    CHECK(alive(second) && second != first, "a new logread should be running");
    CHECK(daemon2 != daemon1 && alive(daemon2), "a new capture process should be running");
    CHECK(wait_dead(daemon1, 2000), "the first capture process outlived the restart");
    log = slurp(REMOTE_DIAG_LOG);
    CHECK(!strstr(log, "STALE LINE"), "the old capture's file was not replaced");
    free(log);
    remote_diag_capture_status(&c);
    CHECK(c.running, "the restarted capture should be running");

    CHECK(remote_diag_capture_stop() == 0, "stop");
    CHECK(wait_dead(second, 2000), "the second logread outlived stop");
    CHECK(wait_idle(2000), "still locked after stop");
}

static void test_timeout(void) {
    struct remote_diag_capture c;
    pid_t fake;
    time_t t0 = time(NULL);
    /* A web app's own setup.sync?end is not the remote ending its sync: only the time limit ends this. */
    setenv("FAKE_LOGREAD_MODE", "ws_end", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "start");
    msleep(300);
    fake = read_pid_file(fake_pid_file());
    CHECK(alive(fake), "logread is not running");
    CHECK(wait_idle((REMOTE_DIAG_MAX_SECONDS + 4) * 1000), "the capture did not stop by itself");
    remote_diag_capture_status(&c);
    CHECK(strcmp(c.result, "timeout") == 0, "result after the time limit (a web app's sync end must not end it early): %s", c.result);
    CHECK(time(NULL) - t0 >= REMOTE_DIAG_MAX_SECONDS - 1 && time(NULL) - t0 <= REMOTE_DIAG_MAX_SECONDS + 4,
        "it stopped after %ld s, limit %d", (long)(time(NULL) - t0), REMOTE_DIAG_MAX_SECONDS);
    CHECK(wait_dead(fake, 2000), "logread outlived the timeout");
    CHECK(access(REMOTE_DIAG_PID, F_OK) != 0, "pid file left behind after a timeout");
}

static void test_ends_itself_when_the_remote_finishes(void) {
    struct remote_diag_capture c;
    pid_t fake;
    char *log;
    time_t t0 = time(NULL);
    setenv("FAKE_LOGREAD_MODE", "done", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "start");
    CHECK(wait_idle((REMOTE_DIAG_MAX_SECONDS - 1) * 1000), "the capture did not end after the remote's sync ended");
    remote_diag_capture_status(&c);
    CHECK(strcmp(c.result, "done") == 0, "result when the sync ended: %s", c.result);
    CHECK(time(NULL) - t0 < REMOTE_DIAG_MAX_SECONDS, "it ran to the time limit instead of ending early (%ld s)", (long)(time(NULL) - t0));
    log = slurp(REMOTE_DIAG_LOG);
    CHECK(strstr(log, "setup.sync?end"), "the end of the sync is missing:\n%s", log);
    free(log);
    fake = read_pid_file(fake_pid_file());
    CHECK(wait_dead(fake, 2000), "logread outlived an early end");
    CHECK(access(REMOTE_DIAG_PID, F_OK) != 0, "pid file left behind after an early end");
}

static void test_size_cap(void) {
    struct remote_diag_capture c;
    pid_t fake;
    char *log;
    size_t n;
    setenv("FAKE_LOGREAD_MODE", "flood", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "start");
    CHECK(wait_idle(8000), "a flooded capture did not stop");
    remote_diag_capture_status(&c);
    CHECK(strcmp(c.result, "capped") == 0, "result when the file fills: %s", c.result);
    CHECK(c.bytes <= REMOTE_DIAG_MAX_BYTES && c.bytes > REMOTE_DIAG_MAX_BYTES - 1024, "file is %ld bytes, cap %d", c.bytes, REMOTE_DIAG_MAX_BYTES);
    log = slurp(REMOTE_DIAG_LOG);
    n = strlen(log);
    CHECK(n > 2 && strstr(log, "-- capture full --"), "the file should end with a note that it filled up");
    CHECK(!strstr(log, "192.0.2."), "an address reached the file");
    free(log);
    fake = read_pid_file(fake_pid_file());
    CHECK(wait_dead(fake, 2000), "logread outlived a full capture");
}

static void test_stale_state(void) {
    struct remote_diag_capture c;
    forget_run();
    put(REMOTE_DIAG_STATE, "started=1\nended=0\nresult=running\nmarker=1\n");
    remote_diag_capture_status(&c);
    CHECK(!c.running && strcmp(c.result, "error") == 0, "a capture that vanished: running %d result %s", c.running, c.result);
}

#ifdef __linux__
static void test_killed_capture_takes_logread_with_it(void) {
    pid_t fake, daemon;
    struct remote_diag_capture c;
    setenv("FAKE_LOGREAD_MODE", "silent", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "start");
    msleep(400);
    fake = read_pid_file(fake_pid_file());
    daemon = read_pid_file(REMOTE_DIAG_PID);
    CHECK(alive(fake) && alive(daemon), "capture not running");
    kill(daemon, SIGKILL);
    CHECK(wait_dead(fake, 3000), "logread survived the capture being killed");
    CHECK(wait_idle(2000), "lock still held after the capture was killed");
    remote_diag_capture_status(&c);
    CHECK(strcmp(c.result, "error") == 0, "a killed capture reads as %s", c.result);
    /* A stop with nothing alive (stale pid file) must not signal a stranger. */
    CHECK(remote_diag_capture_stop() == 0, "stop after a kill");
    unlink(REMOTE_DIAG_PID);
}
#endif

/* A daemon that cannot act on SIGTERM (here: stopped, so the signal stays
 * pending) must still be force-stopped: no daemon, no logread, lock free,
 * state at error. */
static void test_forced_stop_kills_a_stuck_capture(void) {
    struct remote_diag_capture c;
    pid_t fake, daemon;
    setenv("FAKE_LOGREAD_MODE", "silent", 1);
    forget_run();
    CHECK(remote_diag_capture_start(0) == 0, "start (forced-stop test)");
    msleep(500);
    fake = read_pid_file(fake_pid_file());
    daemon = read_pid_file(REMOTE_DIAG_PID);
    CHECK(alive(fake) && alive(daemon), "capture not running (forced-stop test)");
    kill(daemon, SIGSTOP);
    CHECK(remote_diag_capture_stop() == 0, "a stuck capture must be force-stopped");
    CHECK(wait_dead(daemon, 3000), "the stuck capture is still running after a forced stop");
    CHECK(wait_dead(fake, 3000), "logread is still running after a forced stop");
    remote_diag_capture_status(&c);
    CHECK(!c.running && strcmp(c.result, "error") == 0, "after a forced stop: running %d result %s", c.running, c.result);
    CHECK(access(REMOTE_DIAG_PID, F_OK) != 0, "the pid file was left behind after a forced stop");
    CHECK(wait_idle(1000), "the lock is still held after a forced stop");
    /* Clean up after a failure above, so later tests start from nothing. */
    if (alive(daemon)) {
        kill(-daemon, SIGKILL);
        kill(daemon, SIGCONT);
        kill(daemon, SIGKILL);
        wait_dead(daemon, 2000);
    }
    if (alive(fake)) {
        kill(fake, SIGKILL);
        wait_dead(fake, 2000);
    }
    unlink(REMOTE_DIAG_PID);
}

/* ---------------------------------------------------------------------- */
/* The route                                                               */
/* ---------------------------------------------------------------------- */

/* Runs a handler in a child with a socket for its client and returns what it sent. */
typedef void (*handler_fn)(int, const struct request *);
static char *http_call(handler_fn fn, const char *method, const char *path, const char *body, char **headers) {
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
    snprintf(req.method, sizeof(req.method), "%s", method);
    snprintf(req.path, sizeof(req.path), "%s", path);
    req.body = body ? strdup(body) : NULL;
    req.body_len = body ? strlen(body) : 0;
    pid = fork();
    if (pid == 0) {
        close(sv[0]);
        fn(sv[1], &req);
        close(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    while ((n = read(sv[0], buf, sizeof(buf))) > 0) {
        if (len + (size_t)n + 1 > cap) {
            cap = (len + (size_t)n + 1) * 2;
            all = (char *)realloc(all, cap);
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

static void get_diag(const char *query, char **body, char **hdr) {
    char path[160];
    snprintf(path, sizeof(path), "/api/remotes/diagnostics%s", query);
    *body = http_call(render_remote_diag_json, "GET", path, NULL, hdr);
}

static void post_diag(const char *json, char **body, char **hdr) {
    *body = http_call(render_remote_diag_set_json, "POST", "/api/remotes/diagnostics", json, hdr);
}

static void write_good_state(void) {
    put(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"ACCT-SECRET-123\",\"authToken\":\"authToken-secret\",\"mode\":3,\"remoteId\":20261111,"
        "\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"email\":\"person@example.invalid\"}");
    put(ACCOUNT_STATEDIGEST_FILE, "{\"mode\":3,\"accountId\":\"ACCT-SECRET-123\",\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"isSetupComplete\":true}");
    put(RESOURCES_DIR "/Context.json", "{\"AccountId-\":13279029,\"SetupSession\":{\"Type\":0,\"Client\":\"melodious-local\"}}");
    put(RESOURCES_DIR "/index.json", "{\"DeviceList\":\"x\",\"Context\":\"y\"}");
    put(BACKUP_TWO_SCREEN_CONF, "1\n");
}

static void test_route_idle(void) {
    char *body, *hdr;
    forget_run();
    write_good_state();
    stub_rf_rc = 0;
    get_diag("", &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(hdr, "application/json"), "headers: %s", hdr);
    CHECK(strstr(body, "\"ok\":true"), "body: %s", body);
    CHECK(strstr(body, "\"melodious\":\"" MELODIOUS_VERSION "\""), "the Melodious version: %s", body);
    CHECK(strstr(body, "\"firmware\":"), "firmware");
    CHECK(strstr(body, "\"preferences\":{\"read\":true,\"mode\":\"number3\",\"accountId\":\"present\",\"discoveryServer\":\"stock\"}"), "preferences: %s", body);
    CHECK(strstr(body, "\"statedigest\":{\"read\":true,\"isSetupComplete\":\"true\""), "statedigest: %s", body);
    CHECK(strstr(body, "\"context\":{\"present\":true,\"indexed\":true,\"setupSessionType0\":\"yes\"}"), "context: %s", body);
    CHECK(strstr(body, "\"twoScreen\":\"on\"") && strstr(body, "\"multiRemote\":{\"enabled\":false,\"active\":false}"), "two screen / multi remote: %s", body);
    CHECK(strstr(body, "\"paired\":[{\"slot\":1,\"equadId\":\"16414\",\"skinId\":\"0\"},{\"slot\":2,\"equadId\":\"16417\",\"skinId\":\"112\"}]") &&
        strstr(body, "\"screenRemotes\":1"), "remotes: %s", body);
    CHECK(strstr(body, "\"capture\":{\"state\":\"idle\"") && strstr(body, "\"maxBytes\":65536"), "capture: %s", body);
    CHECK(strstr(body, "\"verdict\":{\"code\":\"ready\""), "verdict: %s", body);
    CHECK(!strstr(body, "\"lines\":["), "lines only come with ?lines=1");
    /* Never a credential or an id, and never a radio id. */
    CHECK(!strstr(body, "ACCT-SECRET-123") && !strstr(body, "authToken-secret") && !strstr(body, "person@example.invalid") &&
        !strstr(body, "20261111") && !strstr(body, "13279029") && !strstr(body, "svcs.myharmony.com") &&
        !strstr(body, "1048276153") && !strstr(body, "1173905867") && !strstr(body, "1295481739"), "the answer exposes a value: %s", body);
    free(body);
    free(hdr);

    /* The radio does not answer; a pairing window is open. */
    stub_rf_rc = -1;
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"remotes\":{\"read\":false,\"pairingOpen\":false}"), "radio down: %s", body);
    CHECK(strstr(body, "\"verdict\":{\"code\":\"ready\""), "an unread radio must not change the verdict: %s", body);
    free(body);
    free(hdr);
    stub_rf_rc = -2;
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"remotes\":{\"read\":false,\"pairingOpen\":true}"), "pairing window: %s", body);
    free(body);
    free(hdr);
    stub_rf_rc = 0;
}

static void test_route_states(void) {
    char *body, *hdr;
    write_good_state();
    put(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"ACCT-SECRET-123\",\"mode\":\"3\",\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\"}");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"mode\":\"string3\"") && strstr(body, "\"verdict\":{\"code\":\"hub_state_invalid\""), "string mode: %s", body);
    free(body);
    free(hdr);
    write_good_state();
    put(ACCOUNT_STATEDIGEST_FILE, "{\"mode\":3,\"isSetupComplete\":false}");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"isSetupComplete\":\"false\"") && strstr(body, "\"code\":\"hub_state_invalid\""), "setup incomplete: %s", body);
    free(body);
    free(hdr);
    write_good_state();
    put(RESOURCES_DIR "/index.json", "{\"DeviceList\":\"x\"}");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"indexed\":false") && strstr(body, "\"code\":\"hub_state_invalid\""), "Context not indexed: %s", body);
    free(body);
    free(hdr);
    write_good_state();
    unlink(RESOURCES_DIR "/Context.json");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"present\":false") && strstr(body, "\"code\":\"hub_state_invalid\""), "Context missing: %s", body);
    free(body);
    free(hdr);
    write_good_state();
    put(ACCOUNT_PREFERENCES_FILE, "{\"mode\":3,\"discoveryServerUri\":\"https://example.invalid/d\"}");
    get_diag("", &body, &hdr);
    /* No remoteId either, so no doctor rule reaches it: a hub fault, said
       plainly, never factory-reset advice for the remote (Sprint 3). */
    CHECK(strstr(body, "\"accountId\":\"missing\"") && strstr(body, "\"discoveryServer\":\"custom\"") &&
        strstr(body, "\"code\":\"hub_state_invalid\"") && strstr(body, "Do not factory reset"),
        "no account, custom discovery: %s", body);
    free(body);
    free(hdr);
    write_good_state();
    unlink(ACCOUNT_PREFERENCES_FILE);
    unlink(ACCOUNT_STATEDIGEST_FILE);
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"preferences\":{\"read\":false") && strstr(body, "\"code\":\"ready\""), "no files at all: %s", body);
    free(body);
    free(hdr);
    write_good_state();
}

static void test_route_capture_roundtrip(void) {
    char *body, *hdr;
    int tries;
    /* A remote that syncs but never ends it: running, then stopped by hand. */
    setenv("FAKE_LOGREAD_MODE", "normal", 1);
    forget_run();
    write_good_state();

    post_diag("{\"action\":\"start\"}", &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"action\":\"start\",\"started\":true,\"alreadyRunning\":false"), "start: %s %s", hdr, body);
    CHECK(strstr(body, "\"state\":\"running\"") && strstr(body, "\"maxBytes\":65536"), "running state: %s", body);
    free(body);
    free(hdr);
    CHECK(wait_bytes(300, 3000), "route capture wrote nothing");
    msleep(300);

    post_diag("{\"action\":\"start\"}", &body, &hdr);
    CHECK(strstr(body, "\"started\":false,\"alreadyRunning\":true"), "second start: %s", body);
    free(body);
    free(hdr);

    body = hdr = NULL;
    for (tries = 0; tries < 20; tries++) {
        get_diag("", &body, &hdr);
        if (strstr(body, "\"code\":\"syncing\"")) break;
        free(body);
        free(hdr);
        body = hdr = NULL;
        msleep(150);
    }
    CHECK(body && strstr(body, "\"code\":\"syncing\""), "the verdict while the capture runs: %s", body ? body : "");
    CHECK(body && strstr(body, "\"events\":{\"asked\":true,\"answered\":true,\"syncStarted\":true,\"syncEnded\":false"), "events: %s", body ? body : "");
    CHECK(body && strstr(body, "\"remotes\":{\"read\":false,\"pairingOpen\":false,\"skipped\":true}"), "no rf.info while a capture runs: %s", body ? body : "");
    CHECK(body && strstr(body, "\"markerSeen\":true"), "the answer says where the capture began while it runs: %s", body ? body : "");
    free(body);
    free(hdr);

    get_diag("?lines=1", &body, &hdr);
    CHECK(strstr(body, "\"lines\":[\"") && strstr(body, "getProvisionInfo ltcp mode=3"), "lines: %s", body);
    CHECK(!strstr(body, "STALEHISTORY") && !strstr(body, "person@example.invalid") && !strstr(body, "Example Home 5G") &&
        !strstr(body, "13279029") && !strstr(body, "02:00:5e"), "the lines expose a value: %s", body);
    free(body);
    free(hdr);

    post_diag("{\"action\":\"stop\"}", &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"action\":\"stop\"") && strstr(body, "\"state\":\"stopped\""), "stop: %s %s", hdr, body);
    CHECK(strstr(body, "\"verdict\":{\"code\":\"sync_unfinished\""), "verdict after stop: %s", body);
    free(body);
    free(hdr);
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"state\":\"stopped\"") && strstr(body, "\"remotes\":{\"read\":true"), "idle again reads the radio: %s", body);
    free(body);
    free(hdr);
    CHECK(wait_dead(read_pid_file(fake_pid_file()), 2000), "logread outlived the route's stop");

    /* A remote that ends its sync: the capture ends by itself, with a verdict. */
    setenv("FAKE_LOGREAD_MODE", "done", 1);
    forget_run();
    post_diag("{\"action\":\"start\"}", &body, &hdr);
    free(body);
    free(hdr);
    body = hdr = NULL;
    for (tries = 0; tries < 40; tries++) {
        get_diag("", &body, &hdr);
        if (strstr(body, "\"state\":\"done\"")) break;
        free(body);
        free(hdr);
        body = hdr = NULL;
        msleep(150);
    }
    CHECK(body && strstr(body, "\"state\":\"done\"") && strstr(body, "\"verdict\":{\"code\":\"completed\""), "a finished sync: %s", body ? body : "");
    CHECK(body && strstr(body, "\"syncEnded\":true"), "events after a finished sync: %s", body ? body : "");
    free(body);
    free(hdr);
    CHECK(wait_dead(read_pid_file(fake_pid_file()), 2000), "logread outlived an early end");
}

static void test_route_bad_requests(void) {
    char *body, *hdr;
    post_diag("{\"action\":\"explode\"}", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request") && strstr(body, "\"ok\":false"), "unknown action: %s %s", hdr, body);
    free(body);
    free(hdr);
    post_diag("action=start", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request"), "form body: %s", hdr);
    free(body);
    free(hdr);
    post_diag(NULL, &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request"), "no body: %s", hdr);
    free(body);
    free(hdr);
    post_diag("{\"action\":\"stop\"}", &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"action\":\"stop\""), "stop with nothing running: %s %s", hdr, body);
    free(body);
    free(hdr);
}

/* #278: "Repair hub setup": mode 2 to 3, with a copy and a restart. */
#define MODE2_BAK ACCOUNT_PREFERENCES_FILE ".mode2.bak"
#define MODE2_BAK_OLD ACCOUNT_PREFERENCES_FILE ".mode2.bak.1"
#define REPAIR_OK "{\"action\":\"repair_hub_setup\",\"confirm\":true}"

static const char PREFS_MODE2[] = "{\"accountId\":\"ACCT-SECRET-123\",\"authToken\":\"authToken-secret\",\"configStale\":true,"
    "\"discoveryServerUri\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"email\":\"person@example.invalid\","
    "\"language\":\"en\",\"mode\":2,\"name\":\"Hub\",\"remoteId\":20261111,\"subscriptions\":{},\"susChannel\":\"stable\"}\n";

static void clear_repair_files(void) {
    unlink(MODE2_BAK);
    unlink(MODE2_BAK_OLD);
    unlink(ACCOUNT_PREFERENCES_FILE ".new");
    unlink(MODE2_BAK ".new");
    rmdir(ACCOUNT_PREFERENCES_FILE ".new");
    rmdir(MODE2_BAK ".new");
    unlink(TEST_REBOOT_MARKER);
    unlink(HUB_DOCTOR_REBOOT_FILE);
}

static void mode2_state(void) {
    forget_run();      /* an earlier capture that finished a sync would outrank the saved state */
    write_good_state();
    put(ACCOUNT_PREFERENCES_FILE, PREFS_MODE2);
    chmod(ACCOUNT_PREFERENCES_FILE, 0640);
    put(ACCOUNT_STATEDIGEST_FILE, "{\"mode\":2,\"accountId\":\"ACCT-SECRET-123\",\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"isSetupComplete\":false}");
    unlink(RESOURCES_DIR "/Context.json");
    put(RESOURCES_DIR "/index.json", "{\"DeviceList\":\"x\"}");
    clear_repair_files();
    stub_blocker = 1;
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static int file_has(const char *path, const char *text) {
    char *got = slurp(path);
    int same = strcmp(got, text) == 0;
    free(got);
    return same;
}

/* Nothing was changed: the file as it was, no copy, no restart. */
static void expect_untouched(const char *text, const char *what) {
    CHECK(file_has(ACCOUNT_PREFERENCES_FILE, text), "%s: the preferences changed", what);
    CHECK(!file_exists(MODE2_BAK) && !file_exists(MODE2_BAK_OLD), "%s: a copy was made", what);
    CHECK(!file_exists(TEST_REBOOT_MARKER), "%s: the hub was restarted", what);
}

static void test_route_repair_hub_setup(void) {
    char *body, *hdr, *held;
    struct stat st;

    /* The check says what is wrong, what the repair does, and shows no value. */
    mode2_state();
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"preferences\":{\"read\":true,\"mode\":\"number2\",\"accountId\":\"present\",\"discoveryServer\":\"stock\"}"), "preferences: %s", body);
    CHECK(strstr(body, "\"verdict\":{\"code\":\"hub_state_invalid\""), "verdict: %s", body);
    CHECK(strstr(body, "\"repair\":{\"kind\":\"mode2\",\"available\":true,\"backup\":\"preferences.mode2.bak\",\"steps\":[\"Save a copy of the hub's setup file as preferences.mode2.bak.\","
        "\"Change the setup mode in that file from 2 to 3.\",\"Restart the hub once. It is back in about two minutes.\"],"
        "\"keeps\":\"Your account, remotes, devices and activities are not changed.\"}"), "repair offer: %s", body);
    CHECK(strstr(body, "Repair hub setup saves a copy"), "the detail names the repair: %s", body);
    CHECK(!strstr(body, "ACCT-SECRET-123") && !strstr(body, "authToken-secret") && !strstr(body, "person@example.invalid") &&
        !strstr(body, "20261111"), "the answer exposes a value: %s", body);
    free(body);
    free(hdr);

    /* Blocker off: not offered, and the check says to turn it on first. */
    stub_blocker = 0;
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"repair\":{\"kind\":\"mode2\",\"available\":false,\"reason\":\"cloud_blocker_off\"}"), "blocker off: %s", body);
    CHECK(strstr(body, "Turn the cloud blocker on"), "blocker off detail: %s", body);
    CHECK(!strstr(body, "\"steps\""), "blocker off offers no steps: %s", body);
    free(body);
    free(hdr);
    stub_blocker = 1;

    /* Mode 3 and a good hub carry no repair object. */
    write_good_state();
    get_diag("", &body, &hdr);
    CHECK(!strstr(body, "\"repair\""), "a sound mode 3 hub: %s", body);
    free(body);
    free(hdr);
    /* Sprint 3: the text "3" is a hub doctor rule, so its repair is offered,
       names the rule and the copy, and carries no value from the file. */
    put(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"ACCT-SECRET-123\",\"mode\":\"3\"}");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"repair\":{\"kind\":\"doctor\",\"available\":true,\"rules\":[\"mode\"]") &&
        strstr(body, "preferences.mode<old mode>.bak") && !strstr(body, "ACCT-SECRET"),
        "text 3 is offered the doctor repair: %s", body);
    free(body);
    free(hdr);
    put(HUB_DOCTOR_LOG, "2026-12-13T21:00:00Z mode mode text3 changed to 3; copy kept as preferences.modetext3.bak\n");
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"doctor\":[\"2026-12-13T21:00:00Z mode mode text3 changed to 3; copy kept as preferences.modetext3.bak\"]"),
        "the doctor's changes are shown: %s", body);
    free(body);
    free(hdr);
    unlink(HUB_DOCTOR_LOG);
    /* The doctor repair restarts the hub and changes no file itself. */
    unlink(TEST_REBOOT_MARKER);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"doctor\":true") && file_exists(TEST_REBOOT_MARKER) &&
        file_has(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"ACCT-SECRET-123\",\"mode\":\"3\"}"),
        "doctor repair: %s %s", hdr, body);
    free(body);
    free(hdr);
    unlink(TEST_REBOOT_MARKER);

    /* Without confirm, or with anything but true, nothing changes. */
    mode2_state();
    post_diag("{\"action\":\"repair_hub_setup\"}", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request") && strstr(body, "confirm"), "no confirm: %s %s", hdr, body);
    free(body);
    free(hdr);
    post_diag("{\"action\":\"repair_hub_setup\",\"confirm\":false}", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request"), "confirm false: %s", hdr);
    free(body);
    free(hdr);
    post_diag("{\"action\":\"repair_hub_setup\",\"confirm\":\"true\"}", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request"), "confirm as text: %s", hdr);
    free(body);
    free(hdr);
    post_diag("action=repair_hub_setup&confirm=true", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request"), "a form body: %s", hdr);
    free(body);
    free(hdr);
    expect_untouched(PREFS_MODE2, "no confirm");

    /* The cloud blocker off: refused, and the reason is plain. */
    stub_blocker = 0;
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "409 Conflict") && strstr(body, "cloud blocker is off") && strstr(body, "Nothing was changed"), "blocker off: %s %s", hdr, body);
    free(body);
    free(hdr);
    stub_blocker = 1;
    expect_untouched(PREFS_MODE2, "blocker off");

    /* Shapes no rule reaches, on a hub whose other records are sound, are
       refused untouched. The hub doctor's shapes (Sprint 3) restart the hub
       and change no file here: the boot does the repair, with its copies. */
    {
        static const char *const refused[] = {
            "{\"accountId\":\"A\",\"mode\":3,\"remoteId\":1}\n",
            "{\"accountId\":\"A\",\"mode\":\"2\",\"remoteId\":1}\n",
            "{\"mode\":2.0}\n",
            "not json at all\n",
        };
        static const char *const doctor[] = {
            "{\"accountId\":\"A\",\"mode\":1,\"remoteId\":1}\n",
            "{\"accountId\":\"A\",\"mode\":0}\n",
            "{\"accountId\":\"A\",\"mode\":4}\n",
            "{\"accountId\":\"A\"}\n",
        };
        size_t i;
        write_good_state();
        for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
            put(ACCOUNT_PREFERENCES_FILE, refused[i]);
            post_diag(REPAIR_OK, &body, &hdr);
            CHECK(strstr(hdr, "409 Conflict") && strstr(body, "\"ok\":false"), "refused: %s -> %s %s", refused[i], hdr, body);
            free(body);
            free(hdr);
            expect_untouched(refused[i], refused[i]);
        }
        for (i = 0; i < sizeof(doctor) / sizeof(doctor[0]); i++) {
            put(ACCOUNT_PREFERENCES_FILE, doctor[i]);
            unlink(TEST_REBOOT_MARKER);
            post_diag(REPAIR_OK, &body, &hdr);
            CHECK(strstr(hdr, "200 OK") && strstr(body, "\"doctor\":true") && file_exists(TEST_REBOOT_MARKER),
                "doctor shape restarts: %s -> %s %s", doctor[i], hdr, body);
            CHECK(file_has(ACCOUNT_PREFERENCES_FILE, doctor[i]) && !file_exists(MODE2_BAK),
                "doctor shape: no file changed by the route: %s", doctor[i]);
            free(body);
            free(hdr);
            unlink(TEST_REBOOT_MARKER);
        }
        stub_blocker = 0;
        put(ACCOUNT_PREFERENCES_FILE, doctor[0]);
        post_diag(REPAIR_OK, &body, &hdr);
        CHECK(strstr(hdr, "409 Conflict") && strstr(body, "cloud blocker is off"), "doctor shape, blocker off: %s", body);
        free(body);
        free(hdr);
        expect_untouched(doctor[0], "doctor shape, blocker off");
        stub_blocker = 1;
        mode2_state();
    }
    unlink(ACCOUNT_PREFERENCES_FILE);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "409 Conflict") && strstr(body, "could not be read"), "no preferences file: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(!file_exists(MODE2_BAK) && !file_exists(TEST_REBOOT_MARKER), "no file, no copy, no restart");

    /* A copy that can't be written: nothing changes. */
    mode2_state();
    mkdir(MODE2_BAK ".new", 0700);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "500 Internal Server Error") && strstr(body, "could not keep a copy") && strstr(body, "nothing was changed"), "no copy: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(file_has(ACCOUNT_PREFERENCES_FILE, PREFS_MODE2) && !file_exists(TEST_REBOOT_MARKER), "a failed copy leaves the file and the hub alone");
    rmdir(MODE2_BAK ".new");

    /* A change that can't be saved: the file is as it was, the copy stays, no restart. */
    mode2_state();
    mkdir(ACCOUNT_PREFERENCES_FILE ".new", 0700);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "500 Internal Server Error") && strstr(body, "put back"), "no save: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(file_has(ACCOUNT_PREFERENCES_FILE, PREFS_MODE2) && !file_exists(TEST_REBOOT_MARKER), "a failed save leaves the file and the hub alone");
    CHECK(file_has(MODE2_BAK, PREFS_MODE2), "the copy of an unsaved change is still the original");
    rmdir(ACCOUNT_PREFERENCES_FILE ".new");

    /* The repair. */
    mode2_state();
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"ok\":true") && strstr(body, "\"repaired\":true") &&
        strstr(body, "\"backup\":\"preferences.mode2.bak\"") && strstr(body, "\"rebooting\":true"), "repair: %s %s", hdr, body);
    CHECK(strstr(body, "restarting") && strstr(body, "about two minutes"), "the message says what happens next: %s", body);
    CHECK(!strstr(body, "ACCT-SECRET-123") && !strstr(body, "authToken-secret") && !strstr(body, "person@example.invalid"),
        "the repair answer exposes a value: %s", body);
    free(body);
    free(hdr);
    held = slurp(ACCOUNT_PREFERENCES_FILE);
    CHECK(strstr(held, "\"mode\":3") && !strstr(held, "\"mode\":2"), "the file holds mode 3: %s", held);
    CHECK(strlen(held) == strlen(PREFS_MODE2), "no byte was added or removed");
    {
        size_t i, differing = 0;
        for (i = 0; i < strlen(PREFS_MODE2) && i < strlen(held); i++) if (held[i] != PREFS_MODE2[i]) differing++;
        CHECK(differing == 1, "exactly one byte changed: %zu", differing);
    }
    CHECK(strstr(held, "\"authToken\":\"authToken-secret\"") && strstr(held, "\"remoteId\":20261111") &&
        strstr(held, "\"accountId\":\"ACCT-SECRET-123\"") && strstr(held, "\"subscriptions\":{}"), "everything else is kept: %s", held);
    free(held);
    CHECK(file_has(MODE2_BAK, PREFS_MODE2), "the copy is the original, byte for byte");
    CHECK(stat(MODE2_BAK, &st) == 0 && (st.st_mode & 0777) == 0600, "the copy holds a token: owner only, got %o", (unsigned)(st.st_mode & 0777));
    CHECK(stat(ACCOUNT_PREFERENCES_FILE, &st) == 0 && (st.st_mode & 0777) == 0640, "the file keeps its permissions, got %o", (unsigned)(st.st_mode & 0777));
    CHECK(file_exists(TEST_REBOOT_MARKER), "the hub is restarted");
    CHECK(!file_exists(ACCOUNT_PREFERENCES_FILE ".new") && !file_exists(MODE2_BAK ".new"), "no temporary file is left");

    /* After the repair the check reads mode 3. Context and the setup flag
       are seeded by the boot that follows; this hub never restarts, so what
       is left is the doctor's seed rule alone, which only restarts. */
    unlink(TEST_REBOOT_MARKER);
    get_diag("", &body, &hdr);
    CHECK(strstr(body, "\"mode\":\"number3\"") && strstr(body, "\"rules\":[\"seed\"]"), "after the repair: %s", body);
    free(body);
    free(hdr);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"doctor\":true"), "a second repair only restarts: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(file_has(MODE2_BAK, PREFS_MODE2) && !file_exists(MODE2_BAK_OLD), "a second request keeps the copy and makes no second one");
    unlink(TEST_REBOOT_MARKER);
    /* Seeded, a second request has nothing to do. */
    put(ACCOUNT_STATEDIGEST_FILE, "{\"mode\":3,\"accountId\":\"ACCT-SECRET-123\",\"discoveryServer\":\"https://svcs.myharmony.com/Discovery/Discovery.svc\",\"isSetupComplete\":true}");
    put(RESOURCES_DIR "/Context.json", "{\"SetupSession\":{\"Type\":0}}");
    put(RESOURCES_DIR "/index.json", "{\"DeviceList\":\"x\",\"Context\":\"y\"}");
    get_diag("", &body, &hdr);
    CHECK(!strstr(body, "\"repair\""), "a seeded hub offers no repair: %s", body);
    free(body);
    free(hdr);
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "409 Conflict") && strstr(body, "nothing the hub can repair"), "a sound hub: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(!file_exists(TEST_REBOOT_MARKER), "a sound hub is not restarted");
    unlink(RESOURCES_DIR "/Context.json");
    put(RESOURCES_DIR "/index.json", "{\"DeviceList\":\"x\"}");

    /* A restored mode 2 file: the first copy moves aside instead of being overwritten. */
    put(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"B\",\"mode\":2,\"name\":\"Second\"}\n");
    post_diag(REPAIR_OK, &body, &hdr);
    CHECK(strstr(hdr, "200 OK") && strstr(body, "\"repaired\":true"), "second repair: %s %s", hdr, body);
    free(body);
    free(hdr);
    CHECK(file_has(MODE2_BAK_OLD, PREFS_MODE2), "the first copy is kept as .bak.1");
    CHECK(file_has(MODE2_BAK, "{\"accountId\":\"B\",\"mode\":2,\"name\":\"Second\"}\n"), "the new copy is the second original");
    CHECK(file_has(ACCOUNT_PREFERENCES_FILE, "{\"accountId\":\"B\",\"mode\":3,\"name\":\"Second\"}\n"), "the second file holds mode 3");

    /* The doctor's reboot cap: a recent record hides Repair hub setup, says
       why, and POST refuses without changing anything or restarting. */
    mode2_state();
    {
        char rbuf[192];
        snprintf(rbuf, sizeof(rbuf),
            "{\"rule\":\"mode\",\"time\":%ld,\"uptime\":20,\"skips\":0}\n", (long)time(NULL) - 60);
        put(HUB_DOCTOR_REBOOT_FILE, rbuf);
        get_diag("", &body, &hdr);
        CHECK(strstr(body, "\"repair\":{\"kind\":\"doctor\",\"available\":false,\"reason\":\"doctor_reboot_capped\"}") != NULL,
            "capped check hides the repair: %s", body);
        CHECK(strstr(body, "\"available\":true") == NULL && strstr(body, "\"steps\"") == NULL,
            "capped check offers no repair: %s", body);
        CHECK(strstr(body, "The hub tried to repair its setup (mode) and the repair didn't stick, so it stopped restarting. "
            "Restart the hub once by hand; if this message comes back, post the remote setup check's report on GitHub.") != NULL,
            "capped check wording: %s", body);
        CHECK(strstr(body, "Repair hub setup is hidden while the restart cap holds.") != NULL,
            "capped check says why hidden: %s", body);
        free(body);
        free(hdr);
        post_diag(REPAIR_OK, &body, &hdr);
        CHECK(strstr(hdr, "409 Conflict") &&
            strstr(body, "The hub tried to repair its setup (mode) and the repair didn't stick, so it stopped restarting.") != NULL,
            "capped POST repair refused: %s %s", hdr, body);
        free(body);
        free(hdr);
        expect_untouched(PREFS_MODE2, "capped POST repair");

        /* A pre-NTP record (time 0) with a valid hub clock still holds. */
        put(HUB_DOCTOR_REBOOT_FILE, "{\"rule\":\"account\",\"time\":0,\"uptime\":20,\"skips\":0}\n");
        get_diag("", &body, &hdr);
        CHECK(strstr(body, "The hub tried to repair its setup (account) and the repair didn't stick") != NULL &&
            strstr(body, "\"available\":true") == NULL,
            "pre-NTP record holds with valid clock: %s", body);
        free(body);
        free(hdr);

        /* A record older than an hour lifts the cap and offers the repair. */
        snprintf(rbuf, sizeof(rbuf),
            "{\"rule\":\"mode\",\"time\":%ld,\"uptime\":20,\"skips\":0}\n", (long)time(NULL) - 3601);
        put(HUB_DOCTOR_REBOOT_FILE, rbuf);
        get_diag("", &body, &hdr);
        CHECK(strstr(body, "\"repair\":{\"kind\":\"mode2\",\"available\":true") != NULL &&
            strstr(body, "didn't stick") == NULL,
            "expired record offers repair again: %s", body);
        free(body);
        free(hdr);
        unlink(HUB_DOCTOR_REBOOT_FILE);
    }
    mode2_state();

    /* Capture requests still work, and an unknown action still names the repair. */
    post_diag("{\"action\":\"explode\"}", &body, &hdr);
    CHECK(strstr(hdr, "400 Bad Request") && strstr(body, "repair_hub_setup"), "unknown action: %s", body);
    free(body);
    free(hdr);

    clear_repair_files();
    stub_blocker = 1;
    write_good_state();
}

int main(void) {
    mkdir(RESOURCES_DIR, 0700);
    write_good_state();
    test_lifecycle();
    test_single_instance_and_restart();
    test_timeout();
    test_ends_itself_when_the_remote_finishes();
    test_size_cap();
    test_stale_state();
#ifdef __linux__
    test_killed_capture_takes_logread_with_it();
#endif
    test_forced_stop_kills_a_stuck_capture();
    test_route_idle();
    test_route_states();
    test_route_capture_roundtrip();
    test_route_bad_requests();
    test_route_repair_hub_setup();
    forget_run();
    printf("remote diagnostics capture and route: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
