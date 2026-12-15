#include "config_paths.h"
#include "routes_wii.h"
#include "http.h"
#include "io.h"
#include "json.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Nintendo Wii power over the hub's Bluetooth Classic radio. The actual
   HCI work (emulating a paired RVL-CNT-01's connect + power-off disconnect)
   lives in codex_wii so these routes stay thin: they parse the request,
   serialise helper access and relay the helper's JSON answer. */

#define WII_HELPER_PATH "/data/codex/bin/codex_wii"
/* HCI serialisation: pairing emulation and power commands must never run
   on the radio at the same time, and the helper restores adapter settings
   it changed only on a clean exit. */
#define WII_LOCK_FILE "/var/run/codex_wii.lock"
#define WII_REPLY_MAX 4096
#define WII_DEFAULT_DISCOVER_TIMEOUT 30
#define WII_DEFAULT_PAIR_TIMEOUT 90
#define WII_MAX_TIMEOUT 120

static int wii_safe_mac(const char *value) {
    size_t i;
    if (!value || strlen(value) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (value[i] != ':') return 0;
        } else if (!((value[i] >= '0' && value[i] <= '9') ||
                     (value[i] >= 'A' && value[i] <= 'F') ||
                     (value[i] >= 'a' && value[i] <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

/* Run codex_wii via fork()+execv() with zero shell interpolation. Captures
   stdout (one JSON line) into out; stderr is inherited for the log.
   Returns the child exit status, -1 when it could not be run at all. */
static int wii_run_helper(char *const argv[], char *out, size_t outlen,
                          int *exit_status) {
    struct sigaction old_chld, default_chld;
    int restore_chld = 0;
    int pipefd[2];
    pid_t pid;
    int status = 0;
    size_t used = 0;
    ssize_t n;

    if (out && outlen) out[0] = 0;
    if (exit_status) *exit_status = -1;
    if (pipe(pipefd) < 0) {
        if (out && outlen) snprintf(out, outlen, "pipe failed: %s",
            strerror(errno));
        return -1;
    }
    memset(&default_chld, 0, sizeof(default_chld));
    default_chld.sa_handler = SIG_DFL;
    sigemptyset(&default_chld.sa_mask);
    if (sigaction(SIGCHLD, NULL, &old_chld) == 0 &&
        sigaction(SIGCHLD, &default_chld, NULL) == 0) {
        restore_chld = 1;
    }
    pid = fork();
    if (pid < 0) {
        int saved_errno = errno;
        if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
        close(pipefd[0]);
        close(pipefd[1]);
        if (out && outlen) snprintf(out, outlen, "fork failed: %s",
            strerror(saved_errno));
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        close(pipefd[0]);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(WII_HELPER_PATH, argv);
        fprintf(stderr, "exec %s failed: %s\n", WII_HELPER_PATH,
            strerror(errno));
        _exit(127);
    }
    close(pipefd[1]);
    while (1) {
        char buf[256];
        n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (out && outlen && used + 1 < outlen) {
            size_t avail = outlen - 1 - used;
            size_t take = (size_t)n < avail ? (size_t)n : avail;
            memcpy(out + used, buf, take);
            used += take;
            out[used] = 0;
        }
    }
    close(pipefd[0]);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            if (out && outlen && !out[0]) {
                snprintf(out, outlen, "waitpid failed: %s", strerror(errno));
            }
            if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
            return -1;
        }
    }
    if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
    if (!WIFEXITED(status)) return -1;
    if (exit_status) *exit_status = WEXITSTATUS(status);
    return 0;
}

static int wii_lock(void) {
    int lock_fd;
    while ((lock_fd = open(WII_LOCK_FILE, O_CREAT | O_RDWR, 0600)) < 0) {
        if (errno != EINTR) return -1;
    }
    while (flock(lock_fd, LOCK_EX) < 0) {
        if (errno != EINTR) {
            close(lock_fd);
            return -1;
        }
    }
    return lock_fd;
}

/* Relay the helper's own JSON line as the response body. A non-JSON answer
   (helper missing, crashed, no output) collapses into a plain error so the
   caller never relays unvalidated text as JSON. */
static void wii_relay_result(int fd, const char *label, char *out,
                             int run_rc, int exit_status) {
    FILE *f;
    char *p = out;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    chomp(p);
    if (p[0] == '{' && strchr(p, '}')) {
        int ok = json_bool(p, "ok", 0);
        f = send_json_start(fd, ok ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(p, f);
            fputc('\n', f);
            fclose(f);
        }
        return;
    }
    f = send_json_start(fd, "500 Internal Server Error");
    if (f) {
        char msg[256];
        if (run_rc != 0 || exit_status == 127) {
            snprintf(msg, sizeof(msg), "could not run %s helper (exit %d)",
                label, exit_status);
        } else if (exit_status >= 0 && p[0]) {
            snprintf(msg, sizeof(msg), "%s helper failed (exit %d): %s",
                label, exit_status, p);
        } else {
            snprintf(msg, sizeof(msg), "%s helper failed (exit %d)",
                label, exit_status);
        }
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
    }
}

static void wii_send_bad_mac(int fd) {
    FILE *f = send_json_start(fd, "400 Bad Request");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"invalid Wii Bluetooth MAC address\"}\n", f);
        fclose(f);
    }
}

/* POST /api/wii/cmd — called by the Harmony engine through codexactivity's
   webhook: {"device":"..","command":"PowerOn|PowerOff|PowerToggle|State",
   "wiiMac":"AA:BB:CC:DD:EE:FF"}. Loopback requests skip Web UI auth in
   main.c the same way the Switch 2 and webOS command routes do. */
void render_wii_cmd_json(int fd, const struct request *req) {
    char cmd_name[48], wii_mac[32], out[WII_REPLY_MAX];
    const char *verb = NULL;
    char *argv[6];
    int lock_fd, run_rc, exit_status;

    cmd_name[0] = wii_mac[0] = out[0] = 0;
    if (!req->body || !req->body[0]) {
        FILE *f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"request body is required\"}\n", f);
            fclose(f);
        }
        return;
    }
    json_string(req->body, "command", cmd_name, sizeof(cmd_name));
    json_string(req->body, "wiiMac", wii_mac, sizeof(wii_mac));
    if (strcasecmp(cmd_name, "PowerOn") == 0 ||
        strcasecmp(cmd_name, "Wake") == 0 ||
        strcasecmp(cmd_name, "On") == 0) {
        verb = "on";
    } else if (strcasecmp(cmd_name, "PowerOff") == 0 ||
        strcasecmp(cmd_name, "Off") == 0) {
        verb = "off";
    } else if (strcasecmp(cmd_name, "PowerToggle") == 0 ||
        strcasecmp(cmd_name, "Toggle") == 0 ||
        strcasecmp(cmd_name, "Power") == 0) {
        verb = "power";
    } else if (strcasecmp(cmd_name, "State") == 0 ||
        strcasecmp(cmd_name, "Status") == 0) {
        verb = "state";
    } else {
        FILE *f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"unsupported Wii command; expected PowerOn, PowerOff, PowerToggle or State\"}\n", f);
            fclose(f);
        }
        return;
    }
    if (!wii_safe_mac(wii_mac)) {
        wii_send_bad_mac(fd);
        return;
    }
    lock_fd = wii_lock();
    if (lock_fd < 0) {
        FILE *f = send_json_start(fd, "500 Internal Server Error");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"could not take the Bluetooth lock\"}\n", f);
            fclose(f);
        }
        return;
    }
    argv[0] = "codex_wii";
    argv[1] = (char *)verb;
    argv[2] = wii_mac;
    argv[3] = NULL;
    run_rc = wii_run_helper(argv, out, sizeof(out), &exit_status);
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    wii_relay_result(fd, "codex_wii", out, run_rc, exit_status);
}

/* Shared body for the two session helpers: POST /api/wii/discover and
   POST /api/wii/pair both block while codex_wii owns the radio, then relay
   its JSON. discover only reports the console address; pair additionally
   runs the RVL-CNT-01 pairing emulation and stores the link key. */
static void render_wii_session_json(int fd, const struct request *req,
                                    const char *verb, int default_timeout) {
    char out[WII_REPLY_MAX], timeout_str[16];
    char *argv[8];
    int lock_fd, run_rc, exit_status;
    int timeout = default_timeout;

    out[0] = 0;
    if (req->body && req->body[0]) {
        timeout = json_int(req->body, "timeout", default_timeout);
    }
    if (timeout < 10) timeout = 10;
    if (timeout > WII_MAX_TIMEOUT) timeout = WII_MAX_TIMEOUT;
    snprintf(timeout_str, sizeof(timeout_str), "%d", timeout);

    lock_fd = wii_lock();
    if (lock_fd < 0) {
        FILE *f = send_json_start(fd, "500 Internal Server Error");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"could not take the Bluetooth lock\"}\n", f);
            fclose(f);
        }
        return;
    }
    argv[0] = "codex_wii";
    argv[1] = (char *)verb;
    argv[2] = "--timeout";
    argv[3] = timeout_str;
    argv[4] = NULL;
    run_rc = wii_run_helper(argv, out, sizeof(out), &exit_status);
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    wii_relay_result(fd, "codex_wii", out, run_rc, exit_status);
}

/* POST /api/wii/discover {"timeout":30} — listens as a Wii Remote while the
   console's sync (red button) search is running; answers with wiiMac. */
void render_wii_discover_json(int fd, const struct request *req) {
    render_wii_session_json(fd, req, "discover", WII_DEFAULT_DISCOVER_TIMEOUT);
}

/* POST /api/wii/pair {"timeout":90} — full remote emulation so the console
   stores the hub in its paired-remote list. */
void render_wii_pair_json(int fd, const struct request *req) {
    render_wii_session_json(fd, req, "pair", WII_DEFAULT_PAIR_TIMEOUT);
}
