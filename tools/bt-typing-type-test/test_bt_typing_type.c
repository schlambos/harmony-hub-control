/*
 * What the typing helper (codex_bthid_keyboard) and the report gate
 * (webui/hub_ltcp.c) ask hal before a key report, and which type the
 * report speaks.  A Fire TV paired in the Logitech app is connected by the
 * engine as type fire; asking hal for a status typed btkeyboard makes
 * stock hal connect btkeyboard, which drops that live link, so typed
 * text and key chips lost the keyboard on the first character.  Includes
 * the real sources; the fake hal below models stock hal's Bluetooth HID
 * dialect from its disassembly: a status with no data reports the live
 * link, a status with data runs bt_connect on the named type (dropping a
 * live link of another type), and a report runs bt_connect on its own
 * type before it is sent.  Written against behaviour only, so it builds
 * on both sides of the fix.  The fake listens on loopback only; nothing
 * reaches a hub, a radio or the network.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>

#define main codex_bthid_main
#include "../../payload/source/codex_bthid_keyboard.c"
#undef main
#include "../../payload/source/common/hub_io.c"
#include "../../payload/source/common/hub_ltcp_wire.c"
#include "../../payload/source/webui/hub_ltcp.c"

#define FAKE_HAL_PORT 16716
#define FIRE_TV "AA:BB:CC:DD:EE:01"
#define KEYBOARD "AA:BB:CC:DD:EE:02"
#define DATA_BTKEYBOARD(addr) "{\"type\":\"btkeyboard\",\"bdaddr\":\"" addr "\"}"
#define SEQ_TEXT "A1010000520000000000|A1010000000000000000\n"

static int failures, checks;

/* One scenario's evidence, shown with any failure. */
static char evidence[4096];

static void check(const char *name, int ok) {
    checks++;
    if (!ok) {
        printf("FAIL %s\n  %s\n", name, evidence);
        failures++;
    }
}

/* --------------------------------------------------------------------- */
/* The fake hal: stock's bthid dialect, modelled from the disassembly.    */
/* --------------------------------------------------------------------- */

static pthread_mutex_t hal_lock = PTHREAD_MUTEX_INITIALIZER;
static int hal_live;        /* a HID instance exists */
static int hal_connected;   /* ... and its link is up */
static int hal_disconnects;/* bt_connect dropped a live link */
static char hal_type[40];
static char hal_addr[32];
static char hal_log[16384];
static size_t hal_log_len;
static volatile int hal_listening;
static volatile int hal_failed;
static volatile int hal_stop;
static int hal_lfd = -1;

/* All log_* and hal_*_locked functions run with hal_lock held. */
static void log_line_locked(const char *fmt, ...) {
    va_list ap;
    if (hal_log_len + 2 >= sizeof(hal_log)) return;
    va_start(ap, fmt);
    hal_log_len += (size_t)vsnprintf(hal_log + hal_log_len,
        sizeof(hal_log) - hal_log_len, fmt, ap);
    va_end(ap);
    hal_log[hal_log_len++] = '\n';
    hal_log[hal_log_len] = 0;
}

/* hal's bt_connect(type, bdaddr): the same type at the same address is a
 * no-op; anything else drops the live link and initialises the asked
 * type (not connected, no address: advertise mode). */
static void hal_bt_connect_locked(const char *type, const char *bdaddr) {
    if (!hal_live) {
        snprintf(hal_type, sizeof(hal_type), "%s", type);
        hal_addr[0] = 0;
        hal_connected = 0;
        hal_live = 1;
        log_line_locked("init type=%s", type);
        return;
    }
    if (hal_connected && strcmp(type, hal_type) == 0 &&
        (!bdaddr || strcasecmp(bdaddr, hal_addr) == 0)) {
        log_line_locked("connect type=%s already-up", type);
        return;
    }
    log_line_locked("disconnect %s asked-type=%s", hal_addr, type);
    hal_disconnects++;
    snprintf(hal_type, sizeof(hal_type), "%s", type);
    hal_addr[0] = 0;
    hal_connected = 0;
    log_line_locked("init type=%s", type);
}

/* hal's bthid.status reply: the live instance's type, connected state and
 * (BlueZ-style, lower case) address; no instance, no data member. */
static void hal_status_reply_locked(char *out, size_t outlen) {
    char lower[32];
    size_t i;
    for (i = 0; i + 1 < sizeof(lower) && hal_addr[i]; i++) {
        lower[i] = (char)tolower((unsigned char)hal_addr[i]);
    }
    lower[i] = 0;
    if (!hal_live) {
        snprintf(out, outlen, "{\"id\":1,\"code\":200}");
    } else if (hal_connected && hal_addr[0]) {
        snprintf(out, outlen,
            "{\"id\":1,\"code\":200,\"data\":{\"type\":\"%s\",\"connected\":true,\"bdaddr\":\"%s\"}}",
            hal_type, lower);
    } else {
        snprintf(out, outlen,
            "{\"id\":1,\"code\":200,\"data\":{\"type\":\"%s\",\"connected\":false}}",
            hal_type);
    }
}

/* One decoded request: log it, run hal's handler, leave the reply in out. */
static void hal_handle_request(const unsigned char *payload, size_t len,
                               char *out, size_t outlen) {
    char json[512], cmd[48], type[48], addr[32], hex[64];
    const unsigned char *tail;
    size_t head, tail_len, off, h, i;
    int has_data, rc;
    out[0] = 0;
    off = ltcp_json_prefix_off(payload, len);
    head = len;
    if (off < len) {
        h = ltcp_json_prefix_len(payload + off, len - off);
        if (h) head = off + h;
    }
    if (head > sizeof(json) - 1) head = sizeof(json) - 1;
    memcpy(json, payload, head);
    json[head] = 0;
    tail = payload + (head < len ? head : len);
    tail_len = len - (size_t)(tail - payload);
    pthread_mutex_lock(&hal_lock);
    rc = ltcp_json_reply_string(json, "cmd", cmd, sizeof(cmd));
    has_data = strstr(json, "\"data\"") != NULL;
    if (!rc || strcmp(cmd, "bthid.status") == 0) {
        if (has_data && ltcp_json_reply_string(json, "type", type, sizeof(type))) {
            log_line_locked("status data={\"type\":\"%s\"}", type);
            hal_bt_connect_locked(type, NULL);
        } else {
            log_line_locked("status data=none");
        }
        hal_status_reply_locked(out, outlen);
    } else if (strcmp(cmd, "bthid.report") == 0) {
        if (!ltcp_json_reply_string(json, "type", type, sizeof(type)) ||
            !ltcp_json_reply_string(json, "bdaddr", addr, sizeof(addr))) {
            snprintf(out, outlen, "{\"id\":1,\"code\":400}");
        } else {
            hal_bt_connect_locked(type, addr);
            if (!hal_connected) {
                snprintf(out, outlen, "{\"id\":1,\"code\":500}");
            } else {
                for (i = 0; i < tail_len && i * 2 + 1 < sizeof(hex); i++) {
                    snprintf(hex + i * 2, 3, "%02x", tail[i]);
                }
                hex[i * 2 < sizeof(hex) ? i * 2 : sizeof(hex) - 1] = 0;
                log_line_locked("report type=%s addr=%s bytes=%s", type, addr, hex);
                snprintf(out, outlen, "{\"id\":1,\"code\":200}");
            }
        }
    } else {
        snprintf(out, outlen, "{\"id\":1,\"code\":404}");
    }
    pthread_mutex_unlock(&hal_lock);
}

/* hal's reply framing: primary header, one parameter, one secondary
 * packet (the shape run_self_test builds and stock hal sends). */
static int hal_send_reply(int fd, const char *text) {
    unsigned char frame[1024];
    size_t len = strlen(text), out = 0;
    frame[out++] = 0xff;
    frame[out++] = 0x08;
    frame[out++] = 0x80; /* mid | 0x80, echoing request id 0 */
    frame[out++] = 0x01; /* one parameter */
    frame[out++] = 0x01; /* int, length 1 */
    frame[out++] = 0x02; /* value: two packets */
    frame[out++] = 0x01; /* secondary sequence */
    if (len > 63) {
        frame[out++] = (unsigned char)(0x80 | 0x40 | ((len >> 8) & 0x3f));
        frame[out++] = (unsigned char)(len & 0xff);
    } else {
        frame[out++] = (unsigned char)(0x80 | len);
    }
    memcpy(frame + out, text, len);
    out += len;
    return hub_ltcp_send(fd, frame, out);
}

static int hal_recv_some(int fd, unsigned char *buf, size_t cap, size_t *total) {
    ssize_t n = recv(fd, buf + *total, cap - *total, 0);
    if (n <= 0) return -1;
    *total += (size_t)n;
    return 0;
}

/* One connection: hello, then as many requests as the client sends. */
static void hal_serve_connection(int fd) {
    unsigned char buf[8192], hello;
    unsigned char payload[MAX_RESPONSE_SIZE + 1];
    size_t total = 0, payload_len = 0;
    int have = 0;
    char reply[512];
    struct timeval tv;
    int flags;
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    /* accept() can inherit O_NONBLOCK from the listener; the requests
       must be read blocking, or the connection closes between them. */
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    if (recv(fd, &hello, 1, 0) != 1) return;
    for (;;) {
        int got = 0;
        payload_len = 0;
        have = 0;
        while (!got) {
            if (decode_ltcp_payload(buf, total, payload, sizeof(payload),
                                    &payload_len, &have) == 0 && have) {
                got = 1;
                break;
            }
            if (hal_recv_some(fd, buf, sizeof(buf), &total) != 0) return;
        }
        hal_handle_request(payload, payload_len, reply, sizeof(reply));
        total = 0;
        if (hal_send_reply(fd, reply) != 0) return;
    }
}

static void *hal_server_thread(void *arg) {
    struct sockaddr_in addr;
    int one = 1, flags;
    (void)arg;
    hal_lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (hal_lfd < 0) goto failed;
    setsockopt(hal_lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    flags = fcntl(hal_lfd, F_GETFL, 0);
    if (flags >= 0) fcntl(hal_lfd, F_SETFL, flags | O_NONBLOCK);
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(FAKE_HAL_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(hal_lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(hal_lfd, 8) != 0) {
        perror("fake hal bind");
        close(hal_lfd);
        hal_lfd = -1;
        goto failed;
    }
    hal_listening = 1;
    while (!hal_stop) {
        int fd = accept(hal_lfd, NULL, NULL);
        if (fd < 0) {
            usleep(10000);
            continue;
        }
        hal_serve_connection(fd);
        close(fd);
    }
    close(hal_lfd);
    hal_lfd = -1;
    return NULL;
failed:
    hal_failed = 1;
    return NULL;
}

/* --------------------------------------------------------------------- */
/* Scenario control.                                                      */
/* --------------------------------------------------------------------- */

static void hal_scenario(const char *type, const char *addr) {
    pthread_mutex_lock(&hal_lock);
    hal_log[0] = 0;
    hal_log_len = 0;
    hal_disconnects = 0;
    hal_live = 1;
    hal_connected = 1;
    snprintf(hal_type, sizeof(hal_type), "%s", type);
    snprintf(hal_addr, sizeof(hal_addr), "%s", addr);
    pthread_mutex_unlock(&hal_lock);
    evidence[0] = 0;
}

static void hal_scenario_no_link(void) {
    pthread_mutex_lock(&hal_lock);
    hal_log[0] = 0;
    hal_log_len = 0;
    hal_disconnects = 0;
    hal_live = 0;
    hal_connected = 0;
    hal_type[0] = 0;
    hal_addr[0] = 0;
    pthread_mutex_unlock(&hal_lock);
    evidence[0] = 0;
}

static void hal_evidence(const char *what, int rc, int sent) {
    pthread_mutex_lock(&hal_lock);
    snprintf(evidence, sizeof(evidence), "%s rc=%d sent=%d\nhal saw:\n%s",
        what, rc, sent, hal_log);
    pthread_mutex_unlock(&hal_lock);
}

static void check_has(const char *name, const char *needle) {
    pthread_mutex_lock(&hal_lock);
    check(name, strstr(hal_log, needle) != NULL);
    pthread_mutex_unlock(&hal_lock);
}

static void check_lacks(const char *name, const char *needle) {
    pthread_mutex_lock(&hal_lock);
    check(name, strstr(hal_log, needle) == NULL);
    pthread_mutex_unlock(&hal_lock);
}

static void check_no_drop(const char *name) {
    pthread_mutex_lock(&hal_lock);
    check(name, hal_disconnects == 0);
    pthread_mutex_unlock(&hal_lock);
}

static void check_order(const char *name, const char *const *needles, int count) {
    const char *p;
    int i, ok = 1;
    pthread_mutex_lock(&hal_lock);
    p = hal_log;
    for (i = 0; i < count; i++) {
        p = strstr(p, needles[i]);
        if (!p) {
            ok = 0;
            break;
        }
        p += strlen(needles[i]);
    }
    check(name, ok);
    pthread_mutex_unlock(&hal_lock);
}

/* --------------------------------------------------------------------- */

int main(void) {
    pthread_t hal_thread;
    char last[HUB_LTCP_MAX_RESPONSE_SIZE];
    int rc, sent;

    /* Failures must be visible even when a hang is killed by timeout. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (pthread_create(&hal_thread, NULL, hal_server_thread, NULL) != 0) {
        puts("FAIL cannot start the fake hal thread");
        return 1;
    }
    while (!hal_listening) {
        if (hal_failed) {
            puts("FAIL the fake hal could not listen on 16716");
            return 1;
        }
        usleep(10000);
    }

    /* -- a Fire TV the engine owns: a live fire link at the target ------ */
    hal_scenario("fire", FIRE_TV);
    rc = send_ascii_char("btkeyboard", FIRE_TV, 'a', 2, 2);
    hal_evidence("typing one character with a live fire link", rc, 0);
    check("fire link: the character is sent", rc == 1);
    check_lacks("fire link: no typed bthid.status is sent", "status data={");
    check_has("fire link: the press reports as the live link's type",
        "report type=fire addr=" FIRE_TV " bytes=a1010000040000000000");
    check_has("fire link: the release reports as the live link's type",
        "report type=fire addr=" FIRE_TV " bytes=a1010000000000000000");
    check_no_drop("fire link: the live link is never dropped");

    /* -- Backspace and Delete bytes type like any other character ------- */
    hal_scenario("fire", FIRE_TV);
    {
        unsigned char mod = 0xff, usage = 0;
        int map_bs = map_ascii(0x08, &mod, &usage);
        check("backspace byte: map_ascii maps it to usage 0x2a",
            map_bs == 1 && mod == 0 && usage == 0x2a);
        mod = 0xff;
        usage = 0;
        check("delete byte: map_ascii maps it to usage 0x4c",
            map_ascii(0x7f, &mod, &usage) == 1 && mod == 0 && usage == 0x4c);
    }
    {
        static const char *const order[] = {
            "report type=fire addr=" FIRE_TV " bytes=a1010000040000000000",
            "report type=fire addr=" FIRE_TV " bytes=a1010000050000000000",
            "report type=fire addr=" FIRE_TV " bytes=a1010000060000000000",
            "report type=fire addr=" FIRE_TV " bytes=a10100002a0000000000",
            "report type=fire addr=" FIRE_TV " bytes=a1010000070000000000",
        };
        int rc_a = send_ascii_char("btkeyboard", FIRE_TV, 'a', 2, 2);
        int rc_b = send_ascii_char("btkeyboard", FIRE_TV, 'b', 2, 2);
        int rc_c = send_ascii_char("btkeyboard", FIRE_TV, 'c', 2, 2);
        int rc_bs = send_ascii_char("btkeyboard", FIRE_TV, 0x08, 2, 2);
        int rc_d = send_ascii_char("btkeyboard", FIRE_TV, 'd', 2, 2);
        int rc_del = send_ascii_char("btkeyboard", FIRE_TV, 0x7f, 2, 2);
        hal_evidence("typing abc, backspace, d, delete with a live fire link",
            rc_bs, rc_del);
        check("typing sequence: every byte is sent, backspace included",
            rc_a == 1 && rc_b == 1 && rc_c == 1 && rc_bs == 1 && rc_d == 1);
        check_order("typing sequence: a, b, c, backspace, d land in that order",
            order, 5);
        check("delete byte: the character is sent", rc_del == 1);
        check_has("delete byte: the press reports usage 0x4c",
            "report type=fire addr=" FIRE_TV " bytes=a10100004c0000000000");
        check_no_drop("typing sequence: the live link is never dropped");
    }

    /* -- a Melodious keyboard pairing: a live btkeyboard link ------------ */
    hal_scenario("btkeyboard", KEYBOARD);
    rc = send_ascii_char("btkeyboard", KEYBOARD, 'a', 2, 2);
    hal_evidence("typing one character with a live keyboard pairing", rc, 0);
    check("keyboard pairing: the character is sent", rc == 1);
    check_has("keyboard pairing: the report speaks the pairing's type",
        "report type=btkeyboard addr=" KEYBOARD " bytes=a1010000040000000000");
    check_no_drop("keyboard pairing: the live link is never dropped");

    /* -- no live link: today's typed check still runs -------------------- */
    hal_scenario_no_link();
    rc = send_ascii_char("btkeyboard", FIRE_TV, 'a', 2, 2);
    hal_evidence("typing one character with no live link", rc, 0);
    check("no link: the character is not sent", rc == -1);
    check_has("no link: today's typed status still runs",
        "status data={\"type\":\"btkeyboard\"}");
    check_lacks("no link: no report is sent", "report type=");

    /* -- a key chip through the shared-connection sequence path ---------- */
    hal_scenario("fire", FIRE_TV);
    sent = 0;
    rc = hub_ltcp_sequence("bthid.report", DATA_BTKEYBOARD(FIRE_TV), 8,
        SEQ_TEXT, 15, 5, last, sizeof(last), &sent, 1,
        hub_ltcp_now_ms() + 30000);
    hal_evidence("a key chip with a live fire link (one connection)", rc, sent);
    check("key chip: the press and the release are sent",
        rc == HUB_LTCP_OK && sent == 2);
    check_lacks("key chip: no typed bthid.status is sent", "status data={");
    check_has("key chip: the press reports as the live link's type",
        "report type=fire addr=" FIRE_TV " bytes=a1010000520000000000");
    check_no_drop("key chip: the live link is never dropped");

    /* -- the same chip the helper-binary way: a fresh connection each
          report (what codex_hal_ltcp does) -------------------------------- */
    hal_scenario("fire", FIRE_TV);
    sent = 0;
    rc = hub_ltcp_sequence("bthid.report", DATA_BTKEYBOARD(FIRE_TV), 8,
        SEQ_TEXT, 15, 5, last, sizeof(last), &sent, 0,
        hub_ltcp_now_ms() + 30000);
    hal_evidence("a key chip with a live fire link (fresh connections)", rc, sent);
    check("helper-binary chip: the press and the release are sent",
        rc == HUB_LTCP_OK && sent == 2);
    check_lacks("helper-binary chip: no typed bthid.status is sent",
        "status data={");
    check_has("helper-binary chip: the press reports as the live link's type",
        "report type=fire addr=" FIRE_TV " bytes=a1010000520000000000");
    check_no_drop("helper-binary chip: the live link is never dropped");

    /* -- a key chip for a Melodious keyboard pairing --------------------- */
    hal_scenario("btkeyboard", KEYBOARD);
    sent = 0;
    rc = hub_ltcp_sequence("bthid.report", DATA_BTKEYBOARD(KEYBOARD), 8,
        SEQ_TEXT, 15, 5, last, sizeof(last), &sent, 1,
        hub_ltcp_now_ms() + 30000);
    hal_evidence("a key chip with a live keyboard pairing", rc, sent);
    check("keyboard pairing chip: the press and the release are sent",
        rc == HUB_LTCP_OK && sent == 2);
    check_has("keyboard pairing chip: the report speaks the pairing's type",
        "report type=btkeyboard addr=" KEYBOARD " bytes=a1010000520000000000");
    check_no_drop("keyboard pairing chip: the live link is never dropped");

    /* -- a key chip with no live link: refused, nothing sent -------------- */
    hal_scenario_no_link();
    sent = 0;
    rc = hub_ltcp_sequence("bthid.report", DATA_BTKEYBOARD(FIRE_TV), 8,
        SEQ_TEXT, 15, 5, last, sizeof(last), &sent, 1,
        hub_ltcp_now_ms() + 30000);
    hal_evidence("a key chip with no live link", rc, sent);
    check("no link chip: refused", rc == HUB_LTCP_REFUSED);
    check_has("no link chip: today's typed status still runs",
        "status data={\"type\":\"btkeyboard\"}");
    check_lacks("no link chip: no report is sent", "report type=");

    hal_stop = 1;
    pthread_join(hal_thread, NULL);

    if (failures) {
        printf("FAIL typing helper live-link type (%d of %d checks)\n",
            failures, checks);
        return 1;
    }
    puts("PASS typing helper live-link type");
    return 0;
}
