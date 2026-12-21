/*
 * #308 and #288 on the hub's Bluetooth path, with no hub and no radio.
 *
 * #308: a remote with a screen refuses a stock Bluetooth device until the
 * engine's own settings file holds a btAddresses entry for it, and the engine
 * never writes one for a device that already has a BTAddress. This checks
 * repair_engine_bt_pairing_records() rebuilds only the records that are
 * missing, only for devices BlueZ really holds a key for, and leaves a healthy
 * hub's file byte for byte alone.
 *
 * #288: a wedged radio must not stop the hub answering. This checks the
 * unbounded run_cmd really does block (the bug) and that the Bluetooth path's
 * run_cmd_timed does not (the fix), and drives the Bluetooth route with a
 * hcitool that never returns to prove the route still answers.
 *
 * Includes the real source; every path it touches lives in TEST_DIR.
 */
#include <unistd.h>
/* write_file_atomic syncs every filesystem; the test checks files, not disk. */
#define sync() ((void)0)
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

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) {
        printf("FAIL cannot write %s\n", path);
        exit(1);
    }
    fputs(text, f);
    fclose(f);
}

static char *get(const char *path) {
    static char buf[16384];
    FILE *f;
    size_t n;
    buf[0] = 0;
    f = fopen(path, "r");
    if (!f) return buf;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* Three devices: 201 a Bluetooth HID one with a key, 202 a Bluetooth HID one
   with no key, 203 an IP one that happens to carry an address. */
static const char DEVICE_LIST_FIXTURE[] =
    "{\"DevicesWithFeatures\":["
    "{\"Device\":{\"Id-\":201,\"Name\":\"Windows Computer\",\"Model\":\"WindowsPC\","
    "\"Transport\":32,\"BTAddress\":\"AA:BB:CC:DD:EE:01\",\"IsKeyboardAssociated\":false}},"
    "{\"Device\":{\"Id-\":202,\"Name\":\"Shield\",\"Model\":\"SHIELD\","
    "\"Transport\":32,\"BTAddress\":\"AA:BB:CC:DD:EE:02\",\"IsKeyboardAssociated\":false}},"
    "{\"Device\":{\"Id-\":203,\"Name\":\"Living Room TV\",\"Model\":\"Box R\","
    "\"Transport\":64,\"BTAddress\":\"AA:BB:CC:DD:EE:03\",\"IsKeyboardAssociated\":false}}"
    "]}";

static void write_linkkeys(const char *text) {
    char dir[512], path[640];
    snprintf(dir, sizeof(dir), "%s/bluetooth", TEST_DIR);
    mkdir(dir, 0755);
    snprintf(dir, sizeof(dir), "%s/bluetooth/00:11:22:33:44:55", TEST_DIR);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%s/linkkeys", dir);
    put(path, text);
}

static void reset_fixtures(const char *settings) {
    char path[640];
    snprintf(path, sizeof(path), "%s/DeviceList.json", TEST_DIR);
    put(path, DEVICE_LIST_FIXTURE);
    snprintf(path, sizeof(path), "%s/engine", TEST_DIR);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/engine/settings", TEST_DIR);
    if (settings) put(path, settings);
    else unlink(path);
    write_linkkeys("AA:BB:CC:DD:EE:01 00112233445566778899AABBCCDDEEFF 0 16\n");
    unlink(BT_ROUTE_LOG);
    unlink(RESOURCE_RELOAD_FLAG);
}

/* Removes the engine settings directory itself (the #308 follow-up report:
 * /data/luaworks/harmonyengine/ did not exist on the hub, so the write
 * failed silently and nothing was repaired). */
static void remove_engine_dir(void) {
    char path[640];
    snprintf(path, sizeof(path), "%s/engine/settings", TEST_DIR);
    unlink(path);
    snprintf(path, sizeof(path), "%s/engine", TEST_DIR);
    rmdir(path);
}

#define ENGINE_SETTINGS (TEST_DIR "/engine/settings")

/* ---- #308 ------------------------------------------------------------- */

static void test_rebuilds_missing_record(void) {
    int added;
    char *after;
    reset_fixtures("{\"someOtherKey\":\"keep me\"}\n");
    /* Fail-before: this is what a remote with a screen sees today. The engine
       loads BTAddress from DeviceList, bluetoothPairing's connect answers with
       the same address, so it never writes btAddresses, and getbtsettings has
       nothing for the device to check. */
    check("before the repair the engine holds no pairing record for the device",
        strstr(get(ENGINE_SETTINGS), "btAddresses") == NULL, get(ENGINE_SETTINGS));
    added = repair_engine_bt_pairing_records();
    after = get(ENGINE_SETTINGS);
    check("a missing pairing record is rebuilt", added == 1, after);
    check("the rebuilt record names the device", strstr(after, "\"201\":\"AA:BB:CC:DD:EE:01\"") != NULL, after);
    check("the engine's other settings survive", strstr(after, "\"someOtherKey\":\"keep me\"") != NULL, after);
    check("a device BlueZ has no key for is left out",
        strstr(after, "AA:BB:CC:DD:EE:02") == NULL, after);
    check("an IP device is left out", strstr(after, "AA:BB:CC:DD:EE:03") == NULL, after);
}

static void test_healthy_hub_unchanged(void) {
    int added;
    char *after;
    const char *before = "{\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}}\n";
    reset_fixtures(before);
    added = repair_engine_bt_pairing_records();
    after = get(ENGINE_SETTINGS);
    check("a hub that already has the record is not touched", added == 0, after);
    check("a healthy hub's settings file is byte for byte the same",
        strcmp(after, before) == 0, after);
    check("a healthy hub gets no backup",
        !exists(TEST_DIR "/backups/engine-bt-settings-00000000_000000.json"), "backup written");
}

static void test_no_link_key_no_record(void) {
    int added;
    char *after;
    reset_fixtures("{\"someOtherKey\":\"keep me\"}\n");
    /* BlueZ knows nothing about any of the three. */
    write_linkkeys("00:00:00:00:00:00 0011 0 16\n");
    added = repair_engine_bt_pairing_records();
    after = get(ENGINE_SETTINGS);
    check("nothing is recorded without a BlueZ link key", added == 0, after);
    check("the settings file is left alone",
        strcmp(after, "{\"someOtherKey\":\"keep me\"}\n") == 0, after);
}

static void test_adds_into_existing_map(void) {
    int added;
    char *after;
    reset_fixtures("{\"btAddresses\":{\"999\":\"11:22:33:44:55:66\"},\"other\":1}\n");
    added = repair_engine_bt_pairing_records();
    after = get(ENGINE_SETTINGS);
    check("a second device is added to the map the engine keeps", added == 1, after);
    check("the device already recorded is kept",
        strstr(after, "\"999\":\"11:22:33:44:55:66\"") != NULL, after);
    check("the new device is in the same map",
        strstr(after, "\"201\":\"AA:BB:CC:DD:EE:01\"") != NULL, after);
    check("the rest of the file is kept", strstr(after, "\"other\":1") != NULL, after);
}

static void test_missing_file_starts_one(void) {
    int added;
    char *after;
    reset_fixtures(NULL);
    added = repair_engine_bt_pairing_records();
    after = get(ENGINE_SETTINGS);
    check("a hub with no settings file gets one", added == 1, after);
    check("the new file holds the record",
        strstr(after, "\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}") != NULL, after);
}

static void test_backup_written(void) {
    DIR *d;
    struct dirent *de;
    int found = 0;
    reset_fixtures("{\"someOtherKey\":\"keep me\"}\n");
    repair_engine_bt_pairing_records();
    d = opendir(TEST_DIR "/backups");
    if (d) {
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "engine-bt-settings-", 19) == 0) found = 1;
        }
        closedir(d);
    }
    check("the settings file is copied aside before it is changed", found, "no backup");
}

/* #308 follow-up (way-lo's report): the engine folder itself can be missing.
 * The repair must create it (0755, like the stock sibling task folders) and
 * write the file, instead of failing silently. */
static void test_missing_parent_dir_is_created(void) {
    int added;
    char *after;
    struct stat st;
    reset_fixtures(NULL);
    remove_engine_dir();
    check("fail-before: the engine folder can be missing entirely",
        !exists(TEST_DIR "/engine/settings") && !exists(TEST_DIR "/engine"), "still there");
    added = repair_engine_bt_pairing_records();
    check("the missing parent directory is created and the record written", added == 1,
        get(ENGINE_SETTINGS));
    check("the created directory has the stock 0755 mode",
        stat(TEST_DIR "/engine", &st) == 0 && (st.st_mode & 0777) == 0755, "wrong mode");
    after = get(ENGINE_SETTINGS);
    check("the new file holds the record",
        strstr(after, "\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}") != NULL, after);
}

/* A write that cannot happen (here the settings path is blocked by a regular
 * file where the directory should be) must be logged with its reason through
 * log_bt_route, not look like "nothing to repair". */
static void test_write_failure_is_logged(void) {
    int added;
    char *log;
    reset_fixtures(NULL);
    remove_engine_dir();
    put(TEST_DIR "/engine", "not a directory\n");
    unlink(BT_ROUTE_LOG);
    added = repair_engine_bt_pairing_records();
    check("a blocked settings write reports failure", added == -1, "did not return -1");
    log = get(BT_ROUTE_LOG);
    check("the failed write is logged as pairing_record_write_failed",
        strstr(log, "pairing_record_write_failed") != NULL, log);
    check("the log carries the reason",
        strstr(log, "Not a directory") != NULL, log);
    unlink(TEST_DIR "/engine");
}

/* After a successful write the engine must be asked to reload, or it keeps
 * serving the records it loaded at boot until the next reboot. The existing
 * hook is the reload flag codexactivity forwards as config_new {"DeviceList"},
 * which makes harmonyengine re-run postLoad over the settings file. */
static void test_reload_requested_after_write(void) {
    int added;
    reset_fixtures("{\"someOtherKey\":\"keep me\"}\n");
    unlink(RESOURCE_RELOAD_FLAG);
    added = repair_engine_bt_pairing_records();
    check("the record is rebuilt", added == 1, get(ENGINE_SETTINGS));
    check("a DeviceList reload is requested so the engine re-reads its settings",
        strstr(get(RESOURCE_RELOAD_FLAG), "DeviceList") != NULL,
        get(RESOURCE_RELOAD_FLAG));
}

static void test_no_reload_when_nothing_written(void) {
    int added;
    reset_fixtures("{\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}}\n");
    unlink(RESOURCE_RELOAD_FLAG);
    added = repair_engine_bt_pairing_records();
    check("a hub that already has the record writes nothing", added == 0,
        get(ENGINE_SETTINGS));
    check("no reload is requested when nothing was written",
        !exists(RESOURCE_RELOAD_FLAG), get(RESOURCE_RELOAD_FLAG));
}

/* Boot-time backups run before NTP sets the clock, so their names must say
 * so (boot + uptime) instead of looking like a genuine 1970 timestamp, and
 * pruning must keep working across the two namings. */
static void test_backup_names_and_pruning(void) {
    char name[320];
    struct tm boot_tm, now_tm;
    DIR *d;
    struct dirent *de;
    int count;
    static const char *seeded[] = {
        "engine-bt-settings-20260101_000001.json",
        "engine-bt-settings-20260101_000002.json",
        "engine-bt-settings-20260101_000003.json",
        "engine-bt-settings-20260101_000004.json",
        "engine-bt-settings-boot000013_19700101_000013.json",
        "engine-bt-settings-boot000042_19700101_000042.json",
    };
    size_t i;

    memset(&boot_tm, 0, sizeof(boot_tm));
    boot_tm.tm_year = 70; /* 1970 */
    boot_tm.tm_mday = 1;
    boot_tm.tm_hour = 0;
    boot_tm.tm_min = 0;
    boot_tm.tm_sec = 13;
    engine_bt_backup_path(name, sizeof(name), &boot_tm, 13);
    check("a pre-NTP backup name says boot and carries the uptime",
        strstr(name, "engine-bt-settings-boot000013_19700101_000013.json") != NULL, name);

    memset(&now_tm, 0, sizeof(now_tm));
    now_tm.tm_year = 126; /* 2026 */
    now_tm.tm_mon = 0;
    now_tm.tm_mday = 7;
    now_tm.tm_hour = 12;
    now_tm.tm_min = 30;
    now_tm.tm_sec = 5;
    engine_bt_backup_path(name, sizeof(name), &now_tm, 4265);
    check("a clocked backup keeps the plain timestamp name",
        strstr(name, "engine-bt-settings-20260107_123005.json") != NULL, name);

    mkdir(TEST_DIR "/backups", 0755);
    for (i = 0; i < sizeof(seeded) / sizeof(seeded[0]); i++) {
        char path[640];
        snprintf(path, sizeof(path), "%s/backups/%s", TEST_DIR, seeded[i]);
        put(path, "{}\n");
    }
    prune_engine_bt_backups();
    count = 0;
    d = opendir(TEST_DIR "/backups");
    if (d) {
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "engine-bt-settings-", 19) == 0) count++;
        }
        closedir(d);
    }
    check("pruning keeps the newest four across both namings", count == 4,
        "wrong count");
    check("the oldest clocked backups are pruned first",
        !exists(TEST_DIR "/backups/engine-bt-settings-20260101_000001.json") &&
        !exists(TEST_DIR "/backups/engine-bt-settings-20260101_000002.json"),
        "old backups kept");
    check("the just-made boot backups survive pruning",
        exists(TEST_DIR "/backups/engine-bt-settings-boot000013_19700101_000013.json") &&
        exists(TEST_DIR "/backups/engine-bt-settings-boot000042_19700101_000042.json"),
        "boot backup pruned");
}

/* ---- #308: pairing again in Settings -----------------------------------
 * bluetoothUnpairing removes the engine's btAddresses entry but not the
 * device's properties.btAddress, so bluetoothpairing connects to the same
 * address, compares equal, and writes nothing (device.lua:492-500). The pair
 * routes must put the record back themselves. */

static void pair_target_201(struct pair_target *t) {
    memset(t, 0, sizeof(*t));
    snprintf(t->device_id, sizeof(t->device_id), "201");
    snprintf(t->bt_address, sizeof(t->bt_address), "AA:BB:CC:DD:EE:01");
    t->kind = "bluetooth";
}

/* Runs the success path a pairing route takes, and returns its HTTP reply. */
static long long bt_paired_reply(const char *engine_reply, char *out, size_t outlen) {
    struct pair_target t;
    int sv[2];
    ssize_t got, n = 0;
    long long started, took;

    pair_target_201(&t);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(1);
    started = now_unix_ms();
    bt_paired(sv[0], &t, engine_reply);
    took = now_unix_ms() - started;
    close(sv[0]);
    while ((got = read(sv[1], out + n, outlen - 1 - (size_t)n)) > 0) n += got;
    close(sv[1]);
    out[n] = 0;
    return took;
}

static void test_repair_after_pair_again(void) {
    char out[8192];
    long long took;
    const char *paired = "{\"code\":200,\"bdaddr\":\"AA:BB:CC:DD:EE:01\"}";

    reset_fixtures("{\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"},\"other\":1}\n");
    check("the device starts paired", strstr(get(ENGINE_SETTINGS), "\"201\"") != NULL,
        get(ENGINE_SETTINGS));

    /* What the engine's bluetoothUnpairing saves: its btAddresses entry is
       gone, its other settings survive, and DeviceList still has BTAddress. */
    put(ENGINE_SETTINGS, "{\"other\":1}\n");
    check("fail-before: bluetoothUnpairing removed the record",
        strstr(get(ENGINE_SETTINGS), "btAddresses") == NULL, get(ENGINE_SETTINGS));

    /* bluetoothpairing answers 200 with the address the device already had,
       so the engine itself writes nothing. Our success path must. */
    took = bt_paired_reply(paired, out, sizeof(out));
    check("the pair reply is a success", strstr(out, "HTTP/1.1 200 OK") != NULL, out);
    check("the pair reply says done", strstr(out, "\"step\":\"done\"") != NULL, out);
    check("the pair path does not wait on the radio", took < 2000, out);
    check("pass-after: pairing the same address leaves the btAddresses entry present",
        strstr(get(ENGINE_SETTINGS), "\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}") != NULL,
        get(ENGINE_SETTINGS));
    check("pairing the same address keeps the engine's other settings",
        strstr(get(ENGINE_SETTINGS), "\"other\":1") != NULL, get(ENGINE_SETTINGS));
}

/* bluetoothd can save linkkeys a moment after bluetoothpairing answers. The
   reply must not wait for it, and the record must still be rebuilt. */
static void test_pair_repair_waits_for_link_key(void) {
    char out[8192];
    long long took;
    int i, found_record = 0, found_log = 0;
    const char *paired = "{\"code\":200,\"bdaddr\":\"AA:BB:CC:DD:EE:01\"}";

    reset_fixtures("{\"other\":1}\n");
    write_linkkeys(""); /* BlueZ has not saved the key yet. */
    took = bt_paired_reply(paired, out, sizeof(out));
    check("a slow linkkeys write does not hold the pairing reply", took < 2000, out);
    check("no record is invented before the key exists",
        strstr(get(ENGINE_SETTINGS), "btAddresses") == NULL, get(ENGINE_SETTINGS));

    write_linkkeys("AA:BB:CC:DD:EE:01 00112233445566778899AABBCCDDEEFF 0 16\n");
    for (i = 0; i < 80 && !(found_record && found_log); i++) {
        usleep(100000);
        if (!found_record)
            found_record = strstr(get(ENGINE_SETTINGS), "\"201\":\"AA:BB:CC:DD:EE:01\"") != NULL;
        if (!found_log)
            found_log = strstr(get(TEST_DIR "/bt-route.log"), "pairing_record_rebuilt") != NULL;
    }
    check("the record is rebuilt once bluetoothd writes linkkeys", found_record,
        get(ENGINE_SETTINGS));
    check("the late rebuild keeps the engine's other settings",
        strstr(get(ENGINE_SETTINGS), "\"other\":1") != NULL, get(ENGINE_SETTINGS));
    check("the late rebuild is logged", found_log, get(TEST_DIR "/bt-route.log"));
}

/* ---- #308 minor: malformed btAddresses --------------------------------- */

static void test_malformed_bt_addresses_is_left_alone(void) {
    static const char *cases[] = {
        /* The outer object ends before btAddresses' map does. */
        "{\"btAddresses\":{\"201\":\"AA:BB:CC:DD:EE:01\"}\n",
        /* A settings file cut off mid-write. */
        "{\"other\":1,\"btAddresses\":{\"201\":\"AA:BBCC:DD:EE:01\""
    };
    size_t c;

    for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        char *after;
        int added;
        reset_fixtures(cases[c]);
        unlink(BT_ROUTE_LOG);
        added = repair_engine_bt_pairing_records();
        after = get(ENGINE_SETTINGS);
        check("a btAddresses whose closing brace cannot be found is not repaired",
            added == 0, after);
        check("the malformed file is left byte for byte alone",
            strcmp(after, cases[c]) == 0, after);
        check("the malformed file is logged",
            strstr(get(BT_ROUTE_LOG), "pairing_record_unreadable") != NULL,
            get(BT_ROUTE_LOG));
    }
}

/* ---- #288 ------------------------------------------------------------- */

/* The bug: run_cmd waits for a child that never finishes. Proved in a child
   process so the test itself cannot hang. */
static void test_unbounded_runner_blocks(void) {
    pid_t pid = fork();
    int status = 0, alive;
    if (pid == 0) {
        char out[64];
        run_cmd("sleep 30", out, sizeof(out));
        _exit(0);
    }
    usleep(1500000); /* 1.5 s: far less than the 30 s the child waits for */
    alive = (waitpid(pid, &status, WNOHANG) == 0);
    if (alive) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    check("the unbounded runner is still stuck on a child that never finishes "
          "(this is the #288 wedge)", alive, "run_cmd returned early");
}

static void test_timed_runner_returns(void) {
    char out[64];
    long long started = now_unix_ms();
    int rc = run_cmd_timed("sleep 30", out, sizeof(out), 700);
    long long took = now_unix_ms() - started;
    check("the timed runner gives up on a child that never finishes",
        rc == RUN_CMD_TIMED_OUT, "not reported as a timeout");
    check("the timed runner returns inside its limit",
        took >= 600 && took < 5000, "took far longer than its limit");
}

static void test_timed_runner_normal_command(void) {
    char out[64];
    int rc = run_cmd_timed("echo hello", out, sizeof(out), 5000);
    check("a command that finishes still reports its status", rc == 0, out);
    check("a command that finishes still returns its output",
        strstr(out, "hello") != NULL, out);
}

/* The route with a radio that never answers: it must still answer. */
static void test_route_survives_wedged_radio(void) {
    char bin[512], script[640], out[8192];
    struct request req;
    int sv[2];
    ssize_t got, n = 0;
    long long started, took;

    snprintf(bin, sizeof(bin), "%s/wedged-bin", TEST_DIR);
    mkdir(bin, 0755);
    snprintf(script, sizeof(script), "%s/hcitool", bin);
    put(script, "#!/bin/sh\nsleep 60\n");
    chmod(script, 0755);
    snprintf(script, sizeof(script), "%s/hciconfig", bin);
    put(script, "#!/bin/sh\nsleep 60\n");
    chmod(script, 0755);
    setenv("PATH", bin, 1);

    memset(&req, 0, sizeof(req));
    snprintf(req.method, sizeof(req.method), "POST");
    req.body = (char *)"action=report&type=btkeyboard&bdaddr=AA:BB:CC:DD:EE:01&code=tvhome";
    req.body_len = strlen(req.body);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(1);

    started = now_unix_ms();
    render_bluetooth_call_json(sv[0], &req);
    took = now_unix_ms() - started;
    close(sv[0]);
    while ((got = read(sv[1], out + n, sizeof(out) - 1 - n)) > 0) n += got;
    close(sv[1]);
    out[n] = 0;

    check("the Bluetooth route answers while the radio is wedged",
        strstr(out, "HTTP/1.1") != NULL, out);
    check("the Bluetooth route answers well inside the wedge",
        took < 20000, "the route took too long");
    check("the reply does not claim a key was sent",
        strstr(out, "\"ok\":true") == NULL, out);
    printf("  (route answered in %lld ms with a radio that never replies)\n", took);
}

/* #550: the bthid guard flock had no deadline, so a press queued behind a
   slow hal call could hold its request child far past the call's own
   deadline (the #288 unbounded wait in a new form) until the hub answered
   "hub busy". A holder process keeps the guard; a call with a 2.5 s deadline
   must answer TIMED_OUT inside it, not wait for the holder. The once() call
   needs a listener on the LTCP port for its connect to reach the guard. */
static void test_guard_wait_is_bounded(void) {
    char lockpath[512], out[2048];
    int listen_fd, holder_status = 0, caller_status = 0, rc;
    pid_t holder, listener, caller;
    long long started, took;
    struct sockaddr_in addr;

    /* The compiled-in guard path (the test build points it at TEST_DIR). */
    snprintf(lockpath, sizeof(lockpath), "%s", BTHID_LOCK_PATH);

    listener = fork();
    if (listener == 0) {
        int one = 1;
        listen_fd = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(HUB_LTCP_PORT);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) _exit(2);
        listen(listen_fd, 4);
        sleep(60);
        _exit(0);
    }

    holder = fork();
    if (holder == 0) {
        int fd = open(lockpath, O_CREAT | O_RDWR, 0600);
        if (fd < 0 || flock(fd, LOCK_EX) != 0) _exit(2);
        sleep(60);
        _exit(0);
    }
    usleep(300000); /* listener bound, holder holding */

    caller = fork();
    if (caller == 0) {
        char reply[256];
        alarm(12); /* the assertion: a bounded wait needs no rescue */
        rc = hub_ltcp_once("bthid.status", "{}", 2, NULL, reply, sizeof(reply), 0,
                           hub_ltcp_now_ms() + 2500);
        _exit(rc == HUB_LTCP_TIMED_OUT ? 42 : rc + 10);
    }
    started = now_unix_ms();
    while (waitpid(caller, &caller_status, WNOHANG) == 0 &&
           now_unix_ms() - started < 15000) {
        usleep(100000);
    }
    took = now_unix_ms() - started;
    if (waitpid(caller, &caller_status, WNOHANG) == 0) {
        kill(caller, SIGKILL);
        waitpid(caller, &caller_status, 0);
    }
    kill(holder, SIGKILL);
    waitpid(holder, &holder_status, 0);
    kill(listener, SIGKILL);
    waitpid(listener, &holder_status, 0);

    check("fail-before: a press queued on the bthid guard waits out its deadline",
        WIFEXITED(caller_status) && WEXITSTATUS(caller_status) == 42,
        "the call did not answer TIMED_OUT");
    check("the guard wait returns inside the call deadline",
        took < 9000, "the guard wait outlasted the deadline");
    (void)out;
}

int main(void) {
    mkdir(TEST_DIR, 0755);
    printf("== #308: the engine's stock Bluetooth pairing record ==\n");
    test_rebuilds_missing_record();
    test_healthy_hub_unchanged();
    test_no_link_key_no_record();
    test_adds_into_existing_map();
    test_missing_file_starts_one();
    test_backup_written();
    printf("== #308 follow-up: missing folder, logged failures, engine reload ==\n");
    test_missing_parent_dir_is_created();
    test_write_failure_is_logged();
    test_reload_requested_after_write();
    test_no_reload_when_nothing_written();
    test_backup_names_and_pruning();
    printf("== #308: pairing again in Settings ==\n");
    test_repair_after_pair_again();
    test_pair_repair_waits_for_link_key();
    test_malformed_bt_addresses_is_left_alone();
    printf("== #288: a wedged radio must not stop the hub ==\n");
    test_unbounded_runner_blocks();
    test_timed_runner_returns();
    test_timed_runner_normal_command();
    test_route_survives_wedged_radio();
    printf("== #550: the bthid guard wait is bounded ==\n");
    test_guard_wait_is_bounded();
    if (failures) {
        printf("\n%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("\nPASS all %d checks\n", checks);
    return 0;
}
