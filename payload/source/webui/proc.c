#include "config_paths.h"
#include "proc.h"
#include "io.h"
#include "hub_broker.h"
#include "hub_hbus.h"
#include "hub_ltcp.h"
#include "sysread.h"

#include <syslog.h>

void shell_escape_single(const char *s, char *out, size_t outlen) {
    size_t w = 0;
    if (outlen == 0) return;
    while (*s && w + 5 < outlen) {
        if (*s == '\'') {
            memcpy(out + w, "'\\''", 4);
            w += 4;
        } else {
            out[w++] = *s;
        }
        s++;
    }
    out[w] = 0;
}

int run_cmd(const char *cmd, char *out, size_t outlen) {
    struct sigaction old_chld, default_chld;
    int restore_chld = 0;
    FILE *p;
    char discard[2048];
    size_t n = 0, got;
    int status;
    memset(&default_chld, 0, sizeof(default_chld));
    default_chld.sa_handler = SIG_DFL;
    sigemptyset(&default_chld.sa_mask);
    if (sigaction(SIGCHLD, NULL, &old_chld) == 0 &&
        sigaction(SIGCHLD, &default_chld, NULL) == 0) {
        restore_chld = 1;
    }
    p = popen(cmd, "r");
    if (!p) {
        if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
        if (outlen) out[0] = 0;
        return -1;
    }
    while ((got = fread(discard, 1, sizeof(discard), p)) > 0) {
        if (outlen && n + 1 < outlen) {
            size_t keep = got;
            if (keep > outlen - n - 1) keep = outlen - n - 1;
            memcpy(out + n, discard, keep);
            n += keep;
        }
    }
    if (outlen) out[n] = 0;
    status = pclose(p);
    if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
    return status;
}

/* run_cmd with a deadline (#288). run_cmd reads the child's stdout until EOF
   and then waits for it, so a child that never finishes holds the request
   child forever: a wedged HCI adapter (hcitool, hciconfig), a bluetoothd that
   stopped answering (dbus-send), or a hal that never replies (codex_hal_ltcp).
   Every Bluetooth path call goes through run_cmd, so one stuck radio stopped
   the hub answering anything at all.
   This reads with poll() until timeout_ms, then kills the child's whole
   process group and returns -2. A timeout is never a success. */

/* How long one Bluetooth path command may take before it is killed (#288).
   hcitool and hciconfig answer in milliseconds on a healthy radio. A hal call
   is allowed the timeout its caller asked for, plus BT_HAL_SLACK_MS for the
   child's own connect and teardown, so a hal that never answers cannot
   outlast the bound either. */

int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms) {
    struct sigaction old_chld, default_chld;
    int restore_chld = 0;
    int pipefd[2];
    pid_t pid;
    int status = 0, timed_out = 0;
    size_t used = 0;
    long long deadline, started;

    if (outlen) out[0] = 0;
    if (timeout_ms < 1) timeout_ms = 1;
    if (pipe(pipefd) < 0) return -1;

    memset(&default_chld, 0, sizeof(default_chld));
    default_chld.sa_handler = SIG_DFL;
    sigemptyset(&default_chld.sa_mask);
    if (sigaction(SIGCHLD, NULL, &old_chld) == 0 &&
        sigaction(SIGCHLD, &default_chld, NULL) == 0) {
        restore_chld = 1;
    }

    started = now_unix_ms();
    pid = fork();
    if (pid < 0) {
        if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        /* Its own process group, so the timeout takes the shell and
           everything the shell started with it. */
        setpgid(0, 0);
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    setpgid(pid, pid); /* both sides set it, so there is no race */
    close(pipefd[1]);

    deadline = started + timeout_ms;
    for (;;) {
        struct pollfd pfd;
        long long remaining = deadline - now_unix_ms();
        char buf[2048];
        ssize_t got;
        int rc;

        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        pfd.fd = pipefd[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, (int)(remaining > 1000 ? 1000 : remaining));
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        got = read(pipefd[0], buf, sizeof(buf));
        if (got < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (got == 0) break; /* the child closed stdout */
        if (outlen && used + 1 < outlen) {
            size_t avail = outlen - 1 - used;
            size_t take = (size_t)got < avail ? (size_t)got : avail;
            memcpy(out + used, buf, take);
            used += take;
            out[used] = 0;
        }
    }
    if (outlen) out[used] = 0;
    close(pipefd[0]);

    if (timed_out) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
    }
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
    if (timed_out) return RUN_CMD_TIMED_OUT;
    return status;
}

int load_hub_id(char *hub_id, size_t hub_id_len) {
    size_t i, n;
    if (!hub_id || hub_id_len == 0) return 0;
    hub_id[0] = '\0';
    read_text(HUB_ID_FILE, hub_id, hub_id_len);
    chomp(hub_id);
    n = strlen(hub_id);
    if (n < 4) return 0;
    for (i = 0; i < n; i++) {
        if (!isdigit((unsigned char)hub_id[i])) return 0;
    }
    return 1;
}

/* ---------------------------------------------------------------------------
 * In-process hub calls (Phase A of REVIEW_PERSISTENT_HUB_CONNECTIONS.md).
 *
 * Every hot call now speaks LTCP (to hal) and HBus (to the engine) from inside
 * this request child: no /bin/sh, no helper exec.  Two rules come with it:
 *
 *   - a call that failed before a single command byte reached the socket
 *     (connect refused, for example) falls back to today's helper exec, and
 *     says so at notice level, rate-limited;
 *   - a call that put bytes on the wire and then lost the peer, or ran out
 *     its deadline, is never re-sent: the caller is told the outcome is
 *     unknown.  A timeout is never a success.
 * ------------------------------------------------------------------------ */

/* One notice a minute at most, however many request children fall back. */
static void note_helper_fallback(const char *what) {
    char text[32];
    long long now = now_unix_ms();
    long long last = 0;
    int fd = open(HUB_FALLBACK_STAMP, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    ssize_t n;
    if (fd >= 0) {
        n = read(fd, text, sizeof(text) - 1);
        if (n > 0) {
            text[n] = 0;
            last = strtoll(text, NULL, 10);
        }
        if (last > 0 && now - last < (long long)HUB_FALLBACK_NOTICE_SECONDS * 1000) {
            close(fd);
            return;
        }
        if (ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0) {
            int len = snprintf(text, sizeof(text), "%lld\n", now);
            if (len > 0 && write(fd, text, (size_t)len) < 0) {
                /* best effort: a missing stamp only costs an extra notice */
            }
        }
        close(fd);
    }
    syslog(LOG_NOTICE, "codex_webui: %s in-process call could not be sent; used the helper exec", what);
}

/* Every request child that could not use the broker counts one fallback in
   RAM (one byte per fallback, so the file's size is the count) and says so
   at notice level, once a minute at most.  Nothing here touches flash. */
static void note_broker_fallback(const char *what) {
    char text[32];
    long long now = now_unix_ms();
    long long last = 0;
    struct stat st;
    int fd = open(HUB_BROKER_FALLBACK_COUNT,
                  O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd >= 0) {
        if (fstat(fd, &st) == 0 && st.st_size < HUB_BROKER_FALLBACK_MAX) {
            if (write(fd, "1", 1) < 0) {
                /* best effort: the count is diagnostics, not control flow */
            }
        }
        close(fd);
    }
    fd = open(HUB_BROKER_FALLBACK_STAMP, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = read(fd, text, sizeof(text) - 1);
        if (n > 0) {
            text[n] = 0;
            last = strtoll(text, NULL, 10);
        }
        if (last > 0 && now - last < (long long)HUB_FALLBACK_NOTICE_SECONDS * 1000) {
            close(fd);
            return;
        }
        if (ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0) {
            int len = snprintf(text, sizeof(text), "%lld\n", now);
            if (len > 0 && write(fd, text, (size_t)len) < 0) {
                /* best effort */
            }
        }
        close(fd);
    }
    syslog(LOG_NOTICE,
        "codex_webui: the broker could not take a %s call; used the in-process client",
        what);
}

/* The engine over HBus, in-process.  Returns HUB_HBUS_OK, HUB_HBUS_NOT_SENT
   (nothing was written: the caller may fall back) or HUB_HBUS_UNKNOWN. */
static int engine_call_inprocess(const char *hub_id, const char *command,
                                 const char *params, char *reply, size_t reply_len) {
    struct hub_hbus_conn conn;
    char request_id[96];
    char payload[16384];
    int rc;

    hub_hbus_make_request_id(request_id, sizeof(request_id));
    if (hub_hbus_build_payload(payload, sizeof(payload), hub_id, command, params,
            request_id) != 0) {
        return HUB_HBUS_NOT_SENT; /* too big for the fixed buffer: not sent */
    }
    if (hub_hbus_open(&conn, hub_id) != 0) {
        return HUB_HBUS_NOT_SENT;
    }
    if (hub_hbus_send_text(&conn, payload) != 0) {
        rc = conn.wrote ? HUB_HBUS_UNKNOWN : HUB_HBUS_NOT_SENT;
        hub_hbus_close(&conn);
        if (rc == HUB_HBUS_UNKNOWN && reply_len) {
            snprintf(reply, reply_len, "%s",
                "outcome unknown: the engine connection closed while the request was going out");
        }
        return rc;
    }
    rc = hub_hbus_recv_reply(&conn, request_id, reply, reply_len,
        hub_hbus_now_ms() + HUB_HBUS_RESPONSE_TIMEOUT_MS);
    hub_hbus_close(&conn);
    if (rc != HUB_HBUS_OK && reply_len) {
        snprintf(reply, reply_len, "%s",
            "outcome unknown: the engine did not answer this request; it may or may not have been applied");
    }
    return rc;
}

int hub_engine_call(const char *hub_id, const char *command, const char *params,
                    char *reply, size_t reply_len) {
    const char *params_arg = params && params[0] ? params : "{}";
    int rc;
    if (reply_len) reply[0] = 0;
    if (!hub_id || !hub_id[0]) {
        snprintf(reply, reply_len, "Hub ID is missing.");
        return -1;
    }
    /* The broker owns the one long-lived engine websocket; this child only
       opens one of its own when the broker provably sent nothing. */
    rc = hub_broker_call(HUBD_OP_HBUS, 0, hub_id, command, params_arg, NULL,
                         HUB_HBUS_RESPONSE_TIMEOUT_MS, 0, 0, reply, reply_len);
    if (rc == HUBD_OK) return 0;
    if (rc == HUBD_UNKNOWN || rc == HUBD_TIMED_OUT || rc == HUBD_REFUSED) {
        if (reply_len) snprintf(reply, reply_len, "%s",
            "outcome unknown: the engine did not answer this request; it may or may not have been applied");
        return -1;
    }
    note_broker_fallback("engine");

    rc = engine_call_inprocess(hub_id, command, params_arg, reply, reply_len);
    if (rc == HUB_HBUS_OK) return 0;
    if (rc == HUB_HBUS_UNKNOWN) return -1;
    note_helper_fallback("engine");
    return hub_engine_call_helper(hub_id, command, params_arg, reply, reply_len);
}

int harmony_hbus_call(
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
) {
    char hub_id[64];
    if (reply_len) reply[0] = 0;
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(reply, reply_len, "Hub ID is missing.");
        return -1;
    }
    return hub_engine_call(hub_id, command, params, reply, reply_len);
}

/* Today's path, kept as the fallback: /bin/sh plus codex_hbus. */
int hub_engine_call_helper(
    const char *hub_id,
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
) {
    char esc_id[128], esc_command[160], esc_params[1536], cmd[2048];
    char params_path[] = "/tmp/codex_hbus_params_XXXXXX";
    char params_ref[128];
    const char *params_arg = params && params[0] ? params : "{}";
    size_t params_len, written = 0;
    int params_fd = -1, rc;
    if (reply_len) reply[0] = 0;
    params_len = strlen(params_arg);
    if (params_len > 700 || strchr(params_arg, '\'') != NULL) {
        params_fd = mkstemp(params_path);
        if (params_fd < 0) {
            snprintf(reply, reply_len, "Unable to create the HBus parameter file.");
            return -1;
        }
        fchmod(params_fd, 0600);
        while (written < params_len) {
            ssize_t n = write(params_fd, params_arg + written, params_len - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                close(params_fd);
                unlink(params_path);
                snprintf(reply, reply_len, "Unable to write the HBus parameter file.");
                return -1;
            }
            written += (size_t)n;
        }
        close(params_fd);
        params_fd = -1;
        snprintf(params_ref, sizeof(params_ref), "@%s", params_path);
        params_arg = params_ref;
    } else {
        params_path[0] = 0;
    }
    shell_escape_single(hub_id, esc_id, sizeof(esc_id));
    shell_escape_single(command, esc_command, sizeof(esc_command));
    shell_escape_single(params_arg, esc_params, sizeof(esc_params));
    snprintf(cmd, sizeof(cmd),
        CODEX_HBUS_BIN " '%s' '%s' '%s' 2>&1",
        esc_id, esc_command, esc_params);
    rc = run_cmd(cmd, reply, reply_len);
    if (params_path[0]) unlink(params_path);
    return rc;
}

/* Start a command detached from this request: its own session, no inherited
 * descriptors (a long-lived child holding the listening socket would stop a
 * restarted codex_webui from binding port 8080). Returns -1 if it couldn't
 * fork, after a few tries (short on memory). */
int spawn_detached(const char *cmd) {
    pid_t pid = -1;
    int tries;
    for (tries = 0; tries < 3; tries++) {
        pid = fork();
        if (pid >= 0) break;
        sleep(1);
    }
    if (pid < 0) {
        fprintf(stderr, "codex_webui: couldn't start: %s\n", cmd);
        return -1;
    }
    if (pid == 0) {
        int fd;
        setsid();
        for (fd = 3; fd < 256; fd++) close(fd);
        fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    return 0;
}

/* hal over LTCP, in-process.  Returns HUB_LTCP_*: only CONNECT_FAILED and
   TOO_LARGE left nothing on the wire, so only those may fall back. */
static int hal_call_inprocess(const char *cmd_name, const char *params_json,
                              const char *payload_hex, int timeout, int bin_hex,
                              char *out, size_t outlen) {
    struct hub_ltcp_conn conn;
    int rc;
    if (hub_ltcp_open(&conn, hub_ltcp_wait_seconds(cmd_name, timeout)) != 0) {
        return HUB_LTCP_CONNECT_FAILED;
    }
    rc = hub_ltcp_call(&conn, cmd_name, params_json, timeout, payload_hex,
                       out, outlen, bin_hex,
                       hub_ltcp_now_ms() + (long long)timeout * 1000 + BT_HAL_SLACK_MS);
    hub_ltcp_close(&conn);
    return rc;
}

/* The in-process result as run_hal_json*'s own return value: 0 sent and
   answered, RUN_CMD_TIMED_OUT when the deadline fired, RUN_CMD_REFUSED when
   the native HID gate refused the command, -1 otherwise.  A timeout is never
   a success (#288). */
static int hal_result(int rc, char *out, size_t outlen) {
    if (rc == HUB_LTCP_OK) return 0;
    if (rc == HUB_LTCP_TIMED_OUT) {
        if (outlen) snprintf(out, outlen, "%s",
            "timed out: hal did not answer within its time limit");
        return RUN_CMD_TIMED_OUT;
    }
    if (rc == HUB_LTCP_REFUSED) {
        /* The gate's reason, so the caller can say it instead of a generic
           failure: the HID link hal itself tracks was not connected. */
        if (outlen) snprintf(out, outlen, "%s",
            "refused: Harmony's native HID state did not report this target "
            "as connected; no report was sent");
        return RUN_CMD_REFUSED;
    }
    if (rc == HUB_LTCP_UNKNOWN || rc == HUB_LTCP_SEND_FAILED) {
        if (outlen) snprintf(out, outlen, "%s",
            "outcome unknown: the hal connection dropped after the command was sent");
    }
    return -1;
}

/* The broker's answer as run_hal_json*'s own return value, or 1 when the
   broker provably sent nothing and the caller may still do it in-process. */
static int hal_broker_result(int rc, char *out, size_t outlen) {
    if (rc == HUBD_OK) return 0;
    if (rc == HUBD_UNKNOWN || rc == HUBD_TIMED_OUT || rc == HUBD_REFUSED) {
        if (rc == HUBD_TIMED_OUT) {
            if (outlen) snprintf(out, outlen, "%s",
                "timed out: hal did not answer within its time limit");
            return RUN_CMD_TIMED_OUT;
        }
        if (rc == HUBD_UNKNOWN && outlen) {
            snprintf(out, outlen, "%s",
                "outcome unknown: the hal connection dropped after the command was sent");
        }
        return -1;
    }
    return 1; /* HUBD_UNAVAILABLE / NOT_SENT / BUSY / BAD_REQUEST */
}

int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], cmd[2400];
    int rc;
    if (timeout < 1) timeout = 1;
    if (timeout > 30) timeout = 30;
    if (outlen) out[0] = 0;
    rc = hal_broker_result(hub_broker_call(HUBD_OP_LTCP, 0, NULL, cmd_name,
            params_json, NULL, timeout * 1000, 0, 0, out, outlen), out, outlen);
    if (rc != 1) return rc;
    note_broker_fallback("hal");
    rc = hal_call_inprocess(cmd_name, params_json, NULL, timeout, 0, out, outlen);
    if (rc != HUB_LTCP_CONNECT_FAILED && rc != HUB_LTCP_TOO_LARGE) {
        return hal_result(rc, out, outlen);
    }
    note_helper_fallback("hal");
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d 2>&1", esc_cmd, esc_params, timeout);
    return run_cmd_timed(cmd, out, outlen, timeout * 1000 + BT_HAL_SLACK_MS);
}

/* A long hal call (rf.pairing's window, ir.cap's capture wait): broker lane 3
   first, then Phase A's in-process client, then the helper exec.  Unlike
   run_hal_json this keeps the caller's own timeout, which is the whole point
   of the call.  A timeout is never a success (#288). */
int run_hal_long_call(const char *cmd_name, const char *params_json,
                      int timeout_seconds, int bin_hex, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], cmd[2400];
    int rc;
    if (timeout_seconds < 1) timeout_seconds = 1;
    if (outlen) out[0] = 0;
    rc = hal_broker_result(hub_broker_call(HUBD_OP_LTCP,
            bin_hex ? HUBD_FLAG_BIN_HEX : 0, NULL, cmd_name, params_json, NULL,
            timeout_seconds * 1000, 0, 0, out, outlen), out, outlen);
    if (rc != 1) return rc;
    note_broker_fallback("hal long call");
    rc = hal_call_inprocess(cmd_name, params_json, NULL, timeout_seconds, bin_hex,
                            out, outlen);
    if (rc != HUB_LTCP_CONNECT_FAILED && rc != HUB_LTCP_TOO_LARGE) {
        return hal_result(rc, out, outlen);
    }
    note_helper_fallback("hal");
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d%s 2>&1",
        esc_cmd, esc_params, timeout_seconds, bin_hex ? " --bin-hex" : "");
    return run_cmd_timed(cmd, out, outlen, timeout_seconds * 1000 + BT_HAL_SLACK_MS);
}

int run_hal_json_binary_sequence(const char *cmd_name, const char *params_json, const char *sequence, int timeout, int gap_ms, int press_ms, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], esc_path[256], cmd[3000], path[160];
    static char last[HUB_LTCP_MAX_RESPONSE_SIZE];
    long stamp = (long)time(NULL);
    int rc, sent = 0;
    long long press_budget_ms;
    const char *scan;
    int seq_keys = 0;
    if (timeout < 1) timeout = 1;
    if (timeout > 30) timeout = 30;
    if (gap_ms < 15) gap_ms = 15;
    if (gap_ms > 5000) gap_ms = 5000;
    if (press_ms < 5) press_ms = 5;
    if (press_ms > 500) press_ms = 500;
    if (outlen) out[0] = 0;
    /* The deadline scales with the press time each key is held down, so a
       long sequence at a long press duration still fits its chunk. */
    for (scan = sequence; scan && *scan; scan++) {
        if (*scan == '\n') seq_keys++;
    }
    if (sequence && *sequence && (!scan || scan == sequence || scan[-1] != '\n')) seq_keys++;
    press_budget_ms = (long long)seq_keys * press_ms;
    /* The broker runs the whole sequence on lane 2's connection, so the
       reports no longer reconnect per key; the bthid guard still serialises
       every bthid.* call, in the broker as it did here. */
    rc = hub_broker_call(HUBD_OP_LTCP_SEQ, 0, NULL, cmd_name, params_json,
                         sequence, (int)((long long)timeout * 1000 + press_budget_ms),
                         gap_ms, press_ms, out, outlen);
    if (rc == HUBD_OK) return 0;
    if (rc == HUBD_UNKNOWN || rc == HUBD_TIMED_OUT || rc == HUBD_REFUSED) {
        return hal_broker_result(rc, out, outlen);
    }
    note_broker_fallback("hal sequence");
    /* One connection for the whole sequence: the reports no longer reconnect
       per key, and the bthid guard still serialises every bthid.* call. */
    rc = hub_ltcp_sequence(cmd_name, params_json, timeout, sequence, gap_ms, press_ms,
                           last, sizeof(last), &sent, 1,
                           hub_ltcp_now_ms() + (long long)timeout * 1000 + BT_HAL_SLACK_MS + press_budget_ms);
    if (rc != HUB_LTCP_CONNECT_FAILED && rc != HUB_LTCP_TOO_LARGE) {
        if (rc == HUB_LTCP_OK) {
            snprintf(out, outlen, "seq_sent=%d last=%s\n", sent, last[0] ? last : "no response");
            return 0;
        }
        return hal_result(rc, out, outlen);
    }
    note_helper_fallback("hal");
    snprintf(path, sizeof(path), "/tmp/codex_bt_seq_%ld_%ld", (long)getpid(), stamp);
    if (write_file_atomic(path, sequence, strlen(sequence)) != 0) {
        snprintf(out, outlen, "failed to stage Bluetooth report sequence");
        return -1;
    }
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    shell_escape_single(path, esc_path, sizeof(esc_path));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d --gap-ms=%d --press-ms=%d --seq-file='%s' 2>&1; rc=$?; rm -f '%s'; exit $rc",
        esc_cmd, esc_params, timeout, gap_ms, press_ms, esc_path, esc_path);
    return run_cmd_timed(cmd, out, outlen, (int)((long long)timeout * 1000 + BT_HAL_SLACK_MS + press_budget_ms));
}

int file_md5(const char *path, char *out, size_t outlen) {
    if (!path || !out || outlen < 33) return -1;
    /* Our own MD5 (sysread.c): no BusyBox md5sum, no temp file. */
    return md5_file_hex(path, out, outlen);
}
