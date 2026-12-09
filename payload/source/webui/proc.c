static void shell_escape_single(const char *s, char *out, size_t outlen) {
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

static int run_cmd(const char *cmd, char *out, size_t outlen) {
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
#define RUN_CMD_TIMED_OUT (-2)

/* How long one Bluetooth path command may take before it is killed (#288).
   hcitool and hciconfig answer in milliseconds on a healthy radio. A hal call
   is allowed the timeout its caller asked for, plus BT_HAL_SLACK_MS for the
   child's own connect and teardown, so a hal that never answers cannot
   outlast the bound either. */
#define BT_CMD_TIMEOUT_MS 6000
#define BT_HAL_SLACK_MS 5000
#define BT_SCAN_TIMEOUT_MS 20000

static int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms) {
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

static int load_hub_id(char *hub_id, size_t hub_id_len) {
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

static int harmony_hbus_call(
    const char *command,
    const char *params,
    char *reply,
    size_t reply_len
) {
    char hub_id[64], esc_id[128], esc_command[160], esc_params[1536], cmd[2048];
    char params_path[] = "/tmp/codex_hbus_params_XXXXXX";
    char params_ref[128];
    const char *params_arg;
    size_t params_len, written = 0;
    int params_fd = -1, rc;
    if (reply_len) reply[0] = 0;
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(reply, reply_len, "Hub ID is missing.");
        return -1;
    }
    params_arg = params && params[0] ? params : "{}";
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
static int spawn_detached(const char *cmd) {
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

static int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], cmd[2400];
    if (timeout < 1) timeout = 1;
    if (timeout > 30) timeout = 30;
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d 2>&1", esc_cmd, esc_params, timeout);
    return run_cmd_timed(cmd, out, outlen, timeout * 1000 + BT_HAL_SLACK_MS);
}

static int run_hal_json_binary_hex(const char *cmd_name, const char *params_json, const char *payload_hex, int timeout, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], esc_payload[512], cmd[3000];
    if (timeout < 1) timeout = 1;
    if (timeout > 30) timeout = 30;
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    shell_escape_single(payload_hex, esc_payload, sizeof(esc_payload));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d '%s' 2>&1", esc_cmd, esc_params, timeout, esc_payload);
    return run_cmd_timed(cmd, out, outlen, timeout * 1000 + BT_HAL_SLACK_MS);
}

static int run_hal_json_binary_sequence(const char *cmd_name, const char *params_json, const char *sequence, int timeout, int gap_ms, char *out, size_t outlen) {
    char esc_cmd[128], esc_params[2048], esc_path[256], cmd[3000], path[160];
    long stamp = (long)time(NULL);
    if (timeout < 1) timeout = 1;
    if (timeout > 30) timeout = 30;
    if (gap_ms < 15) gap_ms = 15;
    if (gap_ms > 5000) gap_ms = 5000;
    snprintf(path, sizeof(path), "/tmp/codex_bt_seq_%ld_%ld", (long)getpid(), stamp);
    if (write_file_atomic(path, sequence, strlen(sequence)) != 0) {
        snprintf(out, outlen, "failed to stage Bluetooth report sequence");
        return -1;
    }
    shell_escape_single(cmd_name, esc_cmd, sizeof(esc_cmd));
    shell_escape_single(params_json, esc_params, sizeof(esc_params));
    shell_escape_single(path, esc_path, sizeof(esc_path));
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " '%s' '%s' %d --gap-ms=%d --seq-file='%s' 2>&1; rc=$?; rm -f '%s'; exit $rc",
        esc_cmd, esc_params, timeout, gap_ms, esc_path, esc_path);
    return run_cmd_timed(cmd, out, outlen, timeout * 1000 + BT_HAL_SLACK_MS);
}

static int parse_md5_text(const char *reply, char *out, size_t outlen) {
    char hash[33];
    int i;
    if (!reply || !out || outlen < 33 || strlen(reply) < 32) return -1;
    for (i = 0; i < 32; i++) {
        if (!isxdigit((unsigned char)reply[i])) return -1;
        hash[i] = (char)tolower((unsigned char)reply[i]);
    }
    hash[32] = 0;
    snprintf(out, outlen, "%s", hash);
    return 0;
}

static int file_md5(const char *path, char *out, size_t outlen) {
    char cmd[768], reply[256], tmp[96], esc_path[384], esc_tmp[160];
    FILE *f;
    size_t n = 0;
    int rc;
    if (!path || !out || outlen < 33) return -1;
    shell_escape_single(path, esc_path, sizeof(esc_path));
    snprintf(cmd, sizeof(cmd), "/bin/busybox md5sum '%s' 2>/dev/null", esc_path);
    reply[0] = 0;
    if (run_cmd(cmd, reply, sizeof(reply)) == 0 && parse_md5_text(reply, out, outlen) == 0) return 0;
    snprintf(tmp, sizeof(tmp), "/tmp/codex-md5-%ld.txt", (long)getpid());
    shell_escape_single(tmp, esc_tmp, sizeof(esc_tmp));
    snprintf(cmd, sizeof(cmd), "/bin/busybox md5sum '%s' > '%s' 2>/dev/null", esc_path, esc_tmp);
    rc = system(cmd);
    if (rc != 0) {
        unlink(tmp);
        return -1;
    }
    f = fopen(tmp, "rb");
    if (f) {
        n = fread(reply, 1, sizeof(reply) - 1, f);
        fclose(f);
    }
    unlink(tmp);
    reply[n] = 0;
    return parse_md5_text(reply, out, outlen);
}

