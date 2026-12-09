/*
 * Night mode for the hub light (#279): GET and POST /api/night-mode, the "find" action of
 * POST /api/led, and the "night-mode" capability in GET /api/version. Includes the real source;
 * run.sh points the driver's two sysfs files and the saved setting into a temporary directory.
 * On the stock kernel neither driver file exists, so the first half runs without them.
 */
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

#include <sys/stat.h>

static int failures, checks;

static void ok(const char *name, int cond, const char *detail) {
    checks++;
    if (!cond) {
        printf("FAIL %s%s%s\n", name, detail ? "\n  " : "", detail ? detail : "");
        failures++;
    }
}

/* Runs one handler against a socketpair and returns the status line and body. */
static char out[4096];
static const char *run(int which, const char *body_text) {
    int sv[2];
    ssize_t got, n = 0;
    struct request req;
    char *body;
    memset(&req, 0, sizeof(req));
    req.body = (char *)body_text;
    req.body_len = body_text ? strlen(body_text) : 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) exit(1);
    switch (which) {
    case 0: render_night_mode_json(sv[0]); break;
    case 1: render_night_mode_set_json(sv[0], &req); break;
    case 2: render_led_json(sv[0], &req); break;
    case 3: render_version_json(sv[0]); break;
    }
    close(sv[0]);
    while ((got = read(sv[1], out + n, sizeof(out) - 1 - n)) > 0) n += got;
    close(sv[1]);
    out[n] = 0;
    body = strstr(out, "\r\n\r\n");
    (void)body;
    return out;
}
#define GET_NIGHT() run(0, NULL)
#define POST_NIGHT(b) run(1, (b))
#define POST_LED(b) run(2, (b))
#define GET_VERSION() run(3, NULL)

static void put(const char *name, const char *text) {
    char path[512];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    f = fopen(path, "w");
    if (!f) { printf("FAIL cannot write %s\n", path); exit(1); }
    fputs(text, f);
    fclose(f);
}

static void slurp(const char *name, char *buf, size_t len) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    if (read_text(path, buf, len) < 0) snprintf(buf, len, "(missing)");
}

static unsigned long inode_of(const char *name) {
    char path[512];
    struct stat st;
    snprintf(path, sizeof(path), "%s/%s", TEST_DIR, name);
    return stat(path, &st) == 0 ? (unsigned long)st.st_ino : 0;
}

int main(void) {
    char v[64];
    unsigned long ino;

    /* --- the stock kernel: no driver files --- */
    ok("stock: GET says unsupported", strstr(GET_NIGHT(), "\"supported\":false,\"enabled\":false,\"findSupported\":false") != NULL, out);
    ok("stock: version has no night-mode", strstr(GET_VERSION(), "night-mode") == NULL, out);
    ok("stock: POST is refused with 409", strstr(POST_NIGHT("{\"enabled\":true}"), "409 Conflict") != NULL, out);
    ok("stock: the refusal says why", strstr(out, "needs the newer hub kernel") != NULL, out);
    slurp("night_mode.conf", v, sizeof(v));
    ok("stock: a refused POST saves nothing", strcmp(v, "(missing)") == 0, v);
    ok("stock: find falls back to pairing_start", strstr(POST_LED("action=find"), "\"action\":\"find\"") != NULL && strstr(out, "\"bypass\":false") != NULL, out);
    slurp("led_find", v, sizeof(v));
    ok("stock: find writes no driver file", strcmp(v, "(missing)") == 0, v);
    ok("stock: other actions are still validated", strstr(POST_LED("action=nonsense"), "invalid LED action") != NULL, out);

    /* --- the 6.18 kernel: the driver's files exist --- */
    put("night_mode", "0\n");
    put("led_find", "0\n");
    ok("6.18: GET says supported, off", strstr(GET_NIGHT(), "\"supported\":true,\"enabled\":false,\"findSupported\":true") != NULL, out);
    ok("6.18: version lists night-mode", strstr(GET_VERSION(), "\"night-mode\"") != NULL, out);

    ok("6.18: POST on answers enabled", strstr(POST_NIGHT("{\"enabled\":true}"), "\"supported\":true,\"enabled\":true") != NULL, out);
    slurp("night_mode", v, sizeof(v));
    ok("6.18: the driver got 1", strcmp(v, "1\n") == 0, v);
    slurp("night_mode.conf", v, sizeof(v));
    ok("6.18: the setting is saved", strcmp(v, "1\n") == 0, v);
    ino = inode_of("night_mode.conf");
    POST_NIGHT("{\"enabled\":true}");
    ok("6.18: the same value is not written again", inode_of("night_mode.conf") == ino, NULL);
    ok("6.18: GET reads the driver", strstr(GET_NIGHT(), "\"enabled\":true") != NULL, out);
    ok("6.18: POST off answers disabled", strstr(POST_NIGHT("{\"enabled\":false}"), "\"enabled\":false") != NULL, out);
    slurp("night_mode", v, sizeof(v));
    ok("6.18: the driver got 0", strcmp(v, "0\n") == 0, v);
    slurp("night_mode.conf", v, sizeof(v));
    ok("6.18: off is saved too", strcmp(v, "0\n") == 0, v);

    ok("6.18: no body is a 400", strstr(POST_NIGHT(NULL), "400 Bad Request") != NULL, out);
    ok("6.18: a missing field is a 400", strstr(POST_NIGHT("{}"), "400 Bad Request") != NULL, out);
    ok("6.18: a string is a 400", strstr(POST_NIGHT("{\"enabled\":\"yes\"}"), "400 Bad Request") != NULL, out);
    slurp("night_mode.conf", v, sizeof(v));
    ok("6.18: bad requests change nothing", strcmp(v, "0\n") == 0, v);

    ok("6.18: find answers bypass", strstr(POST_LED("action=find"), "\"action\":\"find\",\"bypass\":true") != NULL, out);
    slurp("led_find", v, sizeof(v));
    ok("6.18: find writes the pattern to led_find", strcmp(v, "3\n") == 0, v);
    ok("6.18: other actions still go to hal, not the bypass", strstr(POST_LED("action=pairing_start"), "\"bypass\":false") != NULL, out);
    slurp("led_find", v, sizeof(v));
    ok("6.18: and leave led_find alone", strcmp(v, "3\n") == 0, v);

    /* --- a driver that refuses the write: the saved setting must match the light --- */
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/night_mode", TEST_DIR);
        unlink(path);
        mkdir(path, 0700); /* a directory: access() is fine, the write is not */
        ok("refused write: 500", strstr(POST_NIGHT("{\"enabled\":true}"), "500 Internal Server Error") != NULL, out);
        slurp("night_mode.conf", v, sizeof(v));
        ok("refused write: the saved setting is rolled back", strcmp(v, "0\n") == 0, v);
        rmdir(path);
    }

    if (failures) {
        printf("%d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("ok: %d checks (night mode API)\n", checks);
    return 0;
}
