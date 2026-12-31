/*
 * Host-side harness for codex_webui's Bluetooth Harmony pieces. It includes
 * the real source and calls its static functions; nothing touches a hub.
 * Built and driven by tools/bt_harmony_webui_smoke.py.
 */
#define BT_HARMONY_TEST_HOOKS 1
#ifdef BT_WEBHOOK_TEST_HOOKS
#include <stddef.h>
static int test_ensure_bt_address_connection(const char *label, const char *address,
    const char *profile_in, char *detail, size_t detail_len);
#endif
#define main codex_webui_main
#include "webui_test_unity.c"
#undef main

#ifdef BT_WEBHOOK_TEST_HOOKS
static int test_ensure_bt_address_connection(const char *label, const char *address,
    const char *profile_in, char *detail, size_t detail_len) {
    char path[512];
    int fd;
    (void)label;
    (void)profile_in;
    (void)detail;
    (void)detail_len;
    if (strcmp(address, "AA:BB:CC:DD:EE:22") == 0) {
        usleep(300000);
        snprintf(path, sizeof(path), "%s/reconnected-ee22", TEST_DIR);
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) close(fd);
        return 1;
    }
    if (strcmp(address, "AA:BB:CC:DD:EE:10") != 0) return 0;
    snprintf(path, sizeof(path), "%s/queue-reconnect.started", TEST_DIR);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/queue-reconnect.release", TEST_DIR);
    while (access(path, F_OK) != 0) usleep(10000);
    return 1;
}
#endif

static void report(const char *key) {
    char press[96], release[32], err[256];
    if (bt_keyboard_report_hex(key, press, sizeof(press), release, sizeof(release),
            err, sizeof(err)) == 0) {
        printf("report %s %s %s\n", key, press, release[0] ? release : "-");
    } else {
        printf("report %s error\n", key);
    }
}

/* Runs one /api/bt-webhook request against a socketpair and prints the
   status line. The host has no saved-device store, so a well-formed call
   ends at "no Harmony device" (404) and nothing is sent. */
static void webhook(const char *body) {
    int sv[2];
    char buf[1024];
    ssize_t got;
    struct request req;
    char *nl;
    memset(&req, 0, sizeof(req));
    snprintf(req.method, sizeof(req.method), "POST");
    snprintf(req.path, sizeof(req.path), "/api/bt-webhook");
    req.body = body ? strdup(body) : NULL;
    req.body_len = body ? strlen(body) : 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return;
    render_bt_webhook_json(sv[0], &req);
    close(sv[0]);
    got = read(sv[1], buf, sizeof(buf) - 1);
    close(sv[1]);
    buf[got > 0 ? got : 0] = 0;
    nl = strchr(buf, '\r');
    if (nl) *nl = 0;
    printf("webhook %s\n", buf);
    free(req.body);
}

/* Sends one unauthenticated POST to handle_client over a real loopback TCP
   connection (the Harmony engine's path) and prints the status line. The
   smoke test builds this with WEBUI_AUTH_CONFIG naming a file that turns
   sign-in on. */
static void loopback_post(const char *path, const char *body) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int listener, client, server;
    char request[1024], buf[1024], *nl;
    ssize_t got;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
            listen(listener, 1) != 0 || getsockname(listener, (struct sockaddr *)&addr, &len) != 0) {
        printf("loopback %s setup-failed\n", path);
        return;
    }
    client = socket(AF_INET, SOCK_STREAM, 0);
    if (client < 0 || connect(client, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        printf("loopback %s setup-failed\n", path);
        return;
    }
    server = accept(listener, NULL, NULL);
    snprintf(request, sizeof(request),
        "POST %s HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Type: application/json\r\n"
        "Content-Length: %lu\r\n\r\n%s", path, (unsigned long)strlen(body), body);
    send_all(client, request, strlen(request));
    handle_client(server);
    close(server);
    got = read(client, buf, sizeof(buf) - 1);
    buf[got > 0 ? got : 0] = 0;
    nl = strchr(buf, '\r');
    if (nl) *nl = 0;
    printf("loopback %s %s\n", path, buf);
    close(client);
    close(listener);
}

int main(int argc, char **argv) {
    static struct bt_inventory inv;
    char *set;
    int i;
    if (argc > 1 && strcmp(argv[1], "webhook") == 0) {
        webhook(NULL);
        webhook("{\"device\":\"bt_1730000000_42\",\"command\":\"tv home\"}");
        webhook("{\"device\":\"../etc\",\"command\":\"tvhome\"}");
        webhook("{\"device\":\"bt_1730000000_42\",\"command\":\"tvhome\"}");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "webhook-saved") == 0) {
        for (i = 2; i < argc; i++) {
            struct timespec t0, t1;
            long ms;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            webhook(argv[i]);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            ms = (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000);
            printf("elapsed_ms %ld\n", ms);
            fflush(stdout);
            /* Give worker 1 a brief head start so it holds the flock inside
               WAIT 400 before request 2 arrives — deterministic ordering and
               direct proof that request 2 answers while worker 1 is mid-WAIT. */
            if (i == 2) bt_sleep_ms(60);
        }
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "run-saved") == 0 && argc >= 4) {
        char msg[512];
        int rc = send_bt_saved_command(argv[2], argv[3], msg, sizeof(msg));
        printf("rc %d %s\n", rc, msg);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "bt-report") == 0 && argc >= 3) {
        /* One /api/bt-call report through the real route, against the stub
           hal the smoke runs on 127.0.0.1:16716 (and the fake hcitool it
           puts on PATH). Prints the status line and the JSON body so the
           smoke can assert on both. */
        int sv[2];
        char buf[8192];
        ssize_t got;
        struct request req;
        char *split;
        memset(&req, 0, sizeof(req));
        snprintf(req.method, sizeof(req.method), "POST");
        snprintf(req.path, sizeof(req.path), "/api/bt-call");
        req.body = strdup(argv[2]);
        req.body_len = strlen(argv[2]);
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
            printf("bt-report-status setup-failed\n");
            free(req.body);
            return 0;
        }
        render_bluetooth_call_json(sv[0], &req);
        close(sv[0]);
        got = read(sv[1], buf, sizeof(buf) - 1);
        close(sv[1]);
        buf[got > 0 ? got : 0] = 0;
        free(req.body);
        split = strstr(buf, "\r\n\r\n");
        if (split) {
            char *nl;
            *split = 0;
            nl = strchr(buf, '\r');
            if (nl) *nl = 0;
            printf("bt-report-status %s\n", buf);
            printf("bt-report-body %s", split + 4);
            if (got > 0 && buf[got - 1] != '\n') printf("\n");
            fflush(stdout);
        } else {
            printf("bt-report-status no-response\n");
        }
        return 0;
    }
    if (argc > 5 && strcmp(argv[1], "save-press") == 0) {
        char msg[512];
        int press = argv[5][0] ? atoi(argv[5]) : -1;
        int rc = upsert_bt_command(argv[2], argv[3], argv[3], argv[4], 20, press, msg, sizeof(msg));
        printf("rc %d %s\n", rc, msg);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "save-rename-check") == 0) {
        char msg[512];
        int rc1, rc2;
        rc1 = upsert_bt_command("bt_1730000000_42", "", "Cafe", "KEY f5", 20, -1, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("add rc=%d id=%s\n", rc1,
            (inv.device_count > 0 && inv.devices[0].command_count > 0) ? inv.devices[0].commands[inv.devices[0].command_count - 1].id : "");
        rc2 = upsert_bt_command("bt_1730000000_42", "Cafe", "Espresso", "KEY f5", 20, -1, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("rename rc=%d id=%s name=%s\n", rc2,
            (inv.device_count > 0 && inv.devices[0].command_count > 0) ? inv.devices[0].commands[inv.devices[0].command_count - 1].id : "",
            (inv.device_count > 0 && inv.devices[0].command_count > 0) ? inv.devices[0].commands[inv.devices[0].command_count - 1].name : "");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "legacy-rename-check") == 0) {
        char msg[512];
        int rc = upsert_bt_command("bt_1730000000_42", "Cafe", "Espresso", "KEY f6", 20, -1, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("legacy-rename rc=%d id=%s name=%s count=%d\n", rc,
            (inv.device_count > 0 && inv.devices[0].command_count > 0) ? inv.devices[0].commands[0].id : "",
            (inv.device_count > 0 && inv.devices[0].command_count > 0) ? inv.devices[0].commands[0].name : "",
            inv.device_count > 0 ? inv.devices[0].command_count : 0);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "delete-command-check") == 0) {
        char msg[512];
        int rc = delete_bt_command("bt_1730000000_42", "Espresso", msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("delete rc=%d count=%d message=%s\n", rc,
            inv.device_count > 0 ? inv.devices[0].command_count : 0, msg);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "sync-device-check") == 0) {
        char msg[512];
        int rc = upsert_bt_device("bt_1730000000_42", "Work Laptop", "btkeyboard",
            "AA:BB:CC:DD:EE:FF", 5, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("sync rc=%d count=%d message=%s\n", rc,
            inv.device_count > 0 ? inv.devices[0].command_count : 0, msg);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "press-check") == 0) {
        char msg[512];
        int i, rc;
        load_bt_inventory(&inv);
        for (i = 0; i < inv.device_count; i++) {
            printf("loaded %s press=%d\n", inv.devices[i].id, inv.devices[i].press_ms);
        }
        rc = upsert_bt_device("bt_press_1", "Projector", "btkeyboard",
            "AA:BB:CC:DD:EE:01", 9999, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("clamp rc=%d press=%d\n", rc,
            inv.device_count > 0 ? inv.devices[0].press_ms : -1);
        rc = upsert_bt_device("bt_press_1", "Projector", "btkeyboard",
            "AA:BB:CC:DD:EE:01", -1, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("keep rc=%d press=%d\n", rc,
            inv.device_count > 0 ? inv.devices[0].press_ms : -1);
        rc = upsert_bt_device("bt_press_2", "Old device", "btkeyboard",
            "AA:BB:CC:DD:EE:02", 3, msg, sizeof(msg));
        load_bt_inventory(&inv);
        printf("floor rc=%d press=%d\n", rc,
            inv.device_count > 1 ? inv.devices[1].press_ms : -1);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "current-set") == 0) {
        load_bt_inventory(&inv);
        set = bt_harmony_set_json(&inv);
        if (!set) return 1;
        printf("%s\n", set);
        free(set);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "auth") == 0) {
        loopback_post("/api/bt-webhook", "{\"device\":\"bt_1730000000_42\",\"command\":\"tvhome\"}");
        loopback_post("/api/bt-harmony-device", "{}");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "set") == 0) {
        static const char *saved_names[] = {
            "Wake and Sign In",
            "D\xc3\xa9" "verrouiller Caf\xc3\xa9",
            "De\xcc\x81" "tente",
            "Stra\xc3\x9f" "e & C\xc5\x93" "ur",
            "Home",
            "poweron",
            "Wake Laptop And Enter Sign In Password On Lock Screen Now",
            "Wake Laptop And Enter Sign In Password On Lock Screen Later",
            "Caf\xc3\xa9",
            "Cafe",
            "!!!",
        };
        memset(&inv, 0, sizeof(inv));
        inv.device_count = 4;
        snprintf(inv.devices[0].id, sizeof(inv.devices[0].id), "bt_1730000000_42");
        snprintf(inv.devices[0].name, sizeof(inv.devices[0].name), "Homatics Box R 4k");
        snprintf(inv.devices[0].type, sizeof(inv.devices[0].type), "btkeyboard");
        snprintf(inv.devices[0].bdaddr, sizeof(inv.devices[0].bdaddr), "AA:BB:CC:DD:EE:FF");
        inv.devices[0].harmony = 1;
        for (i = 0; i < (int)(sizeof(saved_names) / sizeof(saved_names[0])); i++) {
            snprintf(inv.devices[0].commands[i].name, sizeof(inv.devices[0].commands[i].name), "%s", saved_names[i]);
            snprintf(inv.devices[0].commands[i].script, sizeof(inv.devices[0].commands[i].script), "KEY escape");
            inv.devices[0].commands[i].delay_ms = 35;
        }
        inv.devices[0].command_count = (int)(sizeof(saved_names) / sizeof(saved_names[0]));
        snprintf(inv.devices[1].id, sizeof(inv.devices[1].id), "bt_1730000001_7");
        snprintf(inv.devices[1].name, sizeof(inv.devices[1].name), "Not published");
        snprintf(inv.devices[1].type, sizeof(inv.devices[1].type), "btkeyboard");
        snprintf(inv.devices[2].id, sizeof(inv.devices[2].id), "bt_1730000002_8");
        snprintf(inv.devices[2].name, sizeof(inv.devices[2].name), "Fire stick");
        snprintf(inv.devices[2].type, sizeof(inv.devices[2].type), "fire");
        inv.devices[2].harmony = 1;
        snprintf(inv.devices[3].id, sizeof(inv.devices[3].id), "bt_1730000003_9\"x");
        snprintf(inv.devices[3].name, sizeof(inv.devices[3].name), "Odd \"id\"");
        snprintf(inv.devices[3].type, sizeof(inv.devices[3].type), "btkeyboard");
        inv.devices[3].harmony = 1;
        set = bt_harmony_set_json(&inv);
        if (!set) return 1;
        printf("%s\n", set);
        free(set);
        return 0;
    }
    for (i = 1; i < argc; i++) report(argv[i]);
    return 0;
}
