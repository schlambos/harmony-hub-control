#include "config_paths.h"
#include "routes_remote_diag.h"
#include "remote_diag.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "routes_remotes.h"
#include "sysconfig.h"
#include "common/hub_ltcp_wire.h"
#include <math.h>
#ifndef REMOTE_DIAG_NO_SYSLOG
#include <syslog.h>
#endif

/*
 * Remote setup diagnostics (#422, #380, #278).
 *
 * GET  /api/remotes/diagnostics   the hub's saved setup, the paired remotes,
 *                                 what the capture is doing and the verdict
 *                                 (?lines=1 adds the captured lines)
 * POST /api/remotes/diagnostics   {"action":"start"|"stop","restart":bool}
 *                                 {"action":"repair_hub_setup","confirm":true}
 *
 * repair_hub_setup (#278): a hub that Logitech's cloud activated in mode 2
 * (Extender) and was rooted later keeps mode 2 in provision/preferences, so
 * its offline setup is never seeded and a remote pairs but never syncs. With
 * the cloud blocker on and the number 2 in the file, it keeps a copy as
 * preferences.mode2.bak (an older copy moves to .bak.1), changes that one
 * token to 3 (every other byte stays), reads the file back, and restarts the
 * hub. The boot-time repair in netservicestarter.lua does the same on its own.
 *
 * A capture is one process that streams `logread -f`, keeps only the lines
 * about a remote's setup and the radio, masks every private value on the hub
 * before a line reaches the file, and writes at most REMOTE_DIAG_MAX_BYTES
 * into RAM. It holds REMOTE_DIAG_LOCK while it runs, which is the single
 * instance guard and how status tells it is alive. It ends by itself after
 * REMOTE_DIAG_MAX_SECONDS, shortly after the remote's sync ends ("done"), when
 * the file is full, or when told to, and takes its logread with it.
 *
 * The syslog ring is 256 KiB and wraps in minutes. Nothing here reads it on a
 * timer: a capture follows it once, and a status request reads only files
 * (and the radio's slot table while no capture runs).
 */

/* How long a capture waits to see its own marker before it stops skipping. */
#define DIAG_MARKER_WAIT_MS 10000
/* Left in the file for the line that says it filled up. */
#define DIAG_FULL_NOTE "-- capture full --\n"
/* #278: the copy "Repair hub setup" keeps of provision/preferences. */
#define DIAG_MODE2_BACKUP_NAME "preferences.mode2.bak"
#define DIAG_MODE2_BACKUP_PATH ACCOUNT_PREFERENCES_FILE ".mode2.bak"
#define DIAG_MODE2_BACKUP_OLD_PATH ACCOUNT_PREFERENCES_FILE ".mode2.bak.1"
/* The hub doctor's log (netservicestarter.lua offlineSetup.DOCTOR_LOG). */
#ifndef HUB_DOCTOR_LOG
#define HUB_DOCTOR_LOG "/data/codex/hub-doctor.log"
#endif
/* The hub doctor's reboot record (offlineSetup.DOCTOR_REBOOT_FILE). */
#ifndef HUB_DOCTOR_REBOOT_FILE
#define HUB_DOCTOR_REBOOT_FILE "/data/codex/hub-doctor-reboot"
#endif
/* The restart after a repair: the answer is sent first. The tests replace it. */
#ifndef REMOTE_DIAG_REBOOT_CMD
#define REMOTE_DIAG_REBOOT_CMD "(sleep 3; /sbin/reboot) >/dev/null 2>&1 &"
#endif

/* On-demand remote read-back. The content caps do not include the JSON head
 * or LTCP framing; those have their own small, fixed allowances below. */
#ifndef REMOTE_DIAG_HAL_ADDR
#define REMOTE_DIAG_HAL_ADDR "127.0.0.1"
#endif
#ifndef REMOTE_DIAG_HAL_PORT
#define REMOTE_DIAG_HAL_PORT 16716
#endif
#define DIAG_REMOTE_CALL_MS 2000
#define DIAG_REMOTE_HOT_MS 1500
#define DIAG_HAL_IO_S 1
#define DIAG_INDEX_CAP 8192
#define DIAG_SMALL_CAP 4096
#define DIAG_PING_CAP 64
#define DIAG_JSON_HEADROOM 1024
#define DIAG_FRAME_HEADROOM 2048
#define DIAG_REQUEST_CAP 1024
#define DIAG_TEXT_CAP 64
#define DIAG_CRASH_MAX 20                 /* stock crash-log retention */
#define DIAG_CRASH_PATH "/rf/hot/1/proc/../cache"
#define DIAG_WORKSPACE_MAX (2 * (DIAG_INDEX_CAP + DIAG_JSON_HEADROOM) + \
    DIAG_FRAME_HEADROOM + DIAG_REQUEST_CAP + 1)

enum diag_hal_result {
    DIAG_HAL_OK = 0,
    DIAG_HAL_TIMEOUT,
    DIAG_HAL_ERROR,
    DIAG_HAL_LARGE
};

enum diag_read_status {
    DIAG_READ_SKIPPED = 0,
    DIAG_READ_OK,
    DIAG_READ_ERROR,
    DIAG_READ_TIMEOUT
};

struct diag_reading {
    long at;
    int status;
    int code;
    int has_value;
    char value[DIAG_TEXT_CAP];
};

struct diag_reply {
    unsigned char *workspace;
    unsigned char *raw;
    unsigned char *payload;
    unsigned char *request;
    size_t raw_cap;
    size_t payload_cap;
    size_t request_cap;
    size_t raw_len;
    size_t payload_len;
    size_t json_len;
    size_t content_cap;
};

static volatile sig_atomic_t diag_stop_flag = 0;

static void diag_on_signal(int sig) {
    (void)sig;
    diag_stop_flag = 1;
}

static long long diag_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void diag_write_all(int fd, const char *data, size_t len) {
    while (len) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        data += n;
        len -= (size_t)n;
    }
}

static void diag_state_write(long started, long ended, const char *result, int marker) {
    char buf[160];
    int n, fd;
    n = snprintf(buf, sizeof(buf), "started=%ld\nended=%ld\nresult=%s\nmarker=%d\n",
        started, ended, result, marker);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return;
    fd = open(REMOTE_DIAG_STATE, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    diag_write_all(fd, buf, (size_t)n);
    close(fd);
}

static int diag_state_value(const char *text, const char *key, char *out, size_t outlen) {
    size_t klen = strlen(key);
    const char *p = text;
    if (outlen) out[0] = 0;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t n = 0;
            p += klen + 1;
            while (*p && *p != '\n' && n + 1 < outlen) out[n++] = *p++;
            out[n] = 0;
            return 1;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return 0;
}

static pid_t diag_read_pid(void) {
    char text[32];
    long pid;
    if (read_text(REMOTE_DIAG_PID, text, sizeof(text)) <= 0) return 0;
    pid = strtol(text, NULL, 10);
    return pid > 1 && pid < 4194304 ? (pid_t)pid : 0;
}

/* The command a capture follows the log with. It never keeps the lock. */
static pid_t diag_spawn_logread(int *read_fd, const char *nonce) {
    int pipefd[2];
    pid_t pid;
    /* < 0, not != 0: the hub's libc returns the first descriptor on success. */
    if (pipe(pipefd) < 0) return -1;
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        int fd, devnull;
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
#ifdef __linux__
        /* If the capture is killed outright, logread goes with it. */
        prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        dup2(pipefd[1], 1);
        devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        for (fd = 3; fd < 64; fd++) close(fd);
        setenv("REMOTE_DIAG_NONCE", nonce, 1);
        execlp(REMOTE_DIAG_LOGREAD, "logread", "-f", (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    *read_fd = pipefd[0];
    return pid;
}

static void diag_reap_logread(pid_t pid) {
    int i, status;
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    for (i = 0; i < 20; i++) {
        if (waitpid(pid, &status, WNOHANG) != 0) return;
        usleep(50000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
}

struct diag_run {
    int out_fd;
    char nonce[48];
    int seen_marker;
    int marker;
    size_t written;
    int capped;
    long long done_at;    /* when the sync ended and the capture may end too; 0 until then */
};

/* One log line: skipped until the capture's own marker, then kept if it is
   about a remote's setup or the radio, masked, and written. */
static void diag_handle_line(struct diag_run *run, const char *raw) {
    char out[RDIAG_MAX_LINE + 4];
    size_t len;
    if (run->capped) return;
    if (!run->seen_marker) {
        if (strstr(raw, run->nonce)) {
            run->seen_marker = 1;
            run->marker = 1;
        }
        return;
    }
    if (!rdiag_line_wanted(raw)) return;
    len = rdiag_redact(raw, out, sizeof(out) - 1);
    if (!len) return;
    if (run->written + len + 1 + sizeof(DIAG_FULL_NOTE) > REMOTE_DIAG_MAX_BYTES) {
        diag_write_all(run->out_fd, DIAG_FULL_NOTE, sizeof(DIAG_FULL_NOTE) - 1);
        run->written += sizeof(DIAG_FULL_NOTE) - 1;
        run->capped = 1;
        return;
    }
    out[len++] = '\n';
    diag_write_all(run->out_fd, out, len);
    run->written += len;
    /* The remote ended its sync: nothing more to learn. A web app's own
       setup.sync?end is not the remote's, so it must be the remote's line. */
    if (!run->done_at && strstr(raw, "setup.sync?end") &&
            (strstr(raw, "transport: ltcp") || strstr(raw, "acknowledged local-only sync"))) {
        run->done_at = diag_mono_ms() + REMOTE_DIAG_DONE_GRACE_MS;
    }
}

static void diag_daemon(void) {
    struct sigaction sa;
    struct diag_run run;
    char raw[RDIAG_RAW_LINE + 2], chunk[1024], pidtext[24];
    size_t rawlen = 0;
    int overlong = 0, in_fd = -1, pidfd, marker_noted = 0;
    long started = (long)time(NULL);
    long long now, deadline, marker_deadline;
    const char *result = "stopped";
    pid_t logread;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = diag_on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);

    memset(&run, 0, sizeof(run));
    snprintf(run.nonce, sizeof(run.nonce), "rd%ldx%ld", started, (long)getpid());
    snprintf(pidtext, sizeof(pidtext), "%ld\n", (long)getpid());
    pidfd = open(REMOTE_DIAG_PID, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (pidfd >= 0) {
        diag_write_all(pidfd, pidtext, strlen(pidtext));
        close(pidfd);
    }
    run.out_fd = open(REMOTE_DIAG_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    diag_state_write(started, 0, "running", 0);
    if (run.out_fd < 0) {
        diag_state_write(started, (long)time(NULL), "error", 0);
        unlink(REMOTE_DIAG_PID);
        return;
    }
    logread = diag_spawn_logread(&in_fd, run.nonce);
    if (logread < 0) {
        close(run.out_fd);
        diag_state_write(started, (long)time(NULL), "error", 0);
        unlink(REMOTE_DIAG_PID);
        return;
    }
#ifndef REMOTE_DIAG_NO_SYSLOG
    /* Where this capture begins: logread -f first replays the whole ring, and
       everything before this line is older than the check. */
    openlog("codex_webui", LOG_PID, LOG_USER);
    syslog(LOG_NOTICE, "remote setup check begin %s", run.nonce);
    closelog();
#endif

    now = diag_mono_ms();
    deadline = now + (long long)REMOTE_DIAG_MAX_SECONDS * 1000LL;
    marker_deadline = now + DIAG_MARKER_WAIT_MS;
    while (1) {
        struct pollfd pfd;
        long long wait;
        int pr;
        now = diag_mono_ms();
        if (diag_stop_flag) { result = "stopped"; break; }
        if (now >= deadline) { result = "timeout"; break; }
        if (run.capped) { result = "capped"; break; }
        if (run.done_at && now >= run.done_at) { result = "done"; break; }
        if (!run.seen_marker && now >= marker_deadline) {
            /* The marker never came back (no syslog): from here on is new. */
            run.seen_marker = 1;
            run.marker = 0;
        }
        wait = deadline - now;
        if (run.done_at && run.done_at - now < wait) wait = run.done_at - now;
        if (wait > 500) wait = 500;
        if (wait < 1) wait = 1;
        pfd.fd = in_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, (int)wait);
        if (pr < 0) {
            if (errno == EINTR) continue;
            result = "error";
            break;
        }
        if (pr == 0) continue;
        {
            ssize_t n = read(in_fd, chunk, sizeof(chunk));
            ssize_t i;
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                result = "error";
                break;
            }
            if (n == 0) { result = "error"; break; }   /* logread ended */
            for (i = 0; i < n && !run.capped; i++) {
                if (chunk[i] == '\n') {
                    raw[rawlen] = 0;
                    if (rawlen && raw[rawlen - 1] == '\r') raw[rawlen - 1] = 0;
                    diag_handle_line(&run, raw);
                    rawlen = 0;
                    overlong = 0;
                } else if (!overlong) {
                    if (rawlen < RDIAG_RAW_LINE) raw[rawlen++] = chunk[i];
                    else overlong = 1;
                }
            }
            /* Status reads this while the capture runs, not only after it. */
            if (run.marker && !marker_noted) {
                marker_noted = 1;
                diag_state_write(started, 0, "running", 1);
            }
        }
    }
    close(in_fd);
    diag_reap_logread(logread);
    close(run.out_fd);
    diag_state_write(started, (long)time(NULL), result, run.marker);
    unlink(REMOTE_DIAG_PID);
}

/* A second fd on the lock file. Held by the capture process for as long as it
   runs: close-on-exec so no logread ever keeps it. */
static int diag_open_lock(void) {
    int fd = open(REMOTE_DIAG_LOCK, O_RDWR | O_CREAT, 0600);
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

static int diag_wait_unlocked(int lock_fd, int tries) {
    int i;
    for (i = 0; i < tries; i++) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) {
            flock(lock_fd, LOCK_UN);
            return 0;
        }
        usleep(50000);
    }
    return -1;
}

int remote_diag_capture_stop(void) {
    int lock_fd, rc;
    pid_t pid = diag_read_pid();
    lock_fd = diag_open_lock();
    if (lock_fd < 0) return -1;
    if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) {
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
        return 0;     /* nothing holds it */
    }
    if (pid) kill(pid, SIGTERM);
    rc = diag_wait_unlocked(lock_fd, 60);
    if (rc != 0 && pid) {
        /* Its process group is the capture and its logread; signal the
           capture itself too, in case it is not its group's leader. */
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
        rc = diag_wait_unlocked(lock_fd, 40);
        if (rc == 0) {
            unlink(REMOTE_DIAG_PID);
            diag_state_write(0, (long)time(NULL), "error", 0);
        }
    }
    close(lock_fd);
    return rc;
}

int remote_diag_capture_start(int restart) {
    int lock_fd;
    pid_t pid;
    lock_fd = diag_open_lock();
    if (lock_fd < 0) return -1;
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (!restart) {
            close(lock_fd);
            return 1;
        }
        if (remote_diag_capture_stop() != 0) {
            close(lock_fd);
            return -1;
        }
        if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(lock_fd);
            return 1;    /* another start won the race */
        }
    }
    /* Overwrite: nothing of an older capture is left in the file. */
    {
        int fd = open(REMOTE_DIAG_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) close(fd);
    }
    diag_state_write((long)time(NULL), 0, "running", 0);
    pid = fork();
    if (pid < 0) {
        close(lock_fd);
        diag_state_write(0, (long)time(NULL), "error", 0);
        return -1;
    }
    if (pid == 0) {
        pid_t grand;
        int fd;
        setsid();
        signal(SIGCHLD, SIG_DFL);
        grand = fork();
        if (grand != 0) _exit(grand < 0 ? 1 : 0);
        /* Own process group (led by this pid, the one the pid file holds), so
           the forced stop's kill(-pid, …) reaches the capture and its logread,
           not the exited session leader's group. */
        setpgid(0, 0);
        for (fd = 3; fd < 64; fd++) {
            if (fd != lock_fd) close(fd);
        }
        fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, 0);
            dup2(fd, 1);
            dup2(fd, 2);
            if (fd > 2) close(fd);
        }
        diag_daemon();
        _exit(0);
    }
    close(lock_fd);     /* the capture holds the lock now */
    waitpid(pid, NULL, 0);
    return 0;
}

void remote_diag_capture_status(struct remote_diag_capture *c) {
    char text[256], v[32], word[sizeof(c->result)];
    struct stat st;
    int fd;
    memset(c, 0, sizeof(*c));
    snprintf(c->result, sizeof(c->result), "idle");
    fd = diag_open_lock();
    if (fd >= 0) {
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) c->running = 1;
        else flock(fd, LOCK_UN);
        close(fd);
    }
    if (read_text(REMOTE_DIAG_STATE, text, sizeof(text)) > 0) {
        if (diag_state_value(text, "started", v, sizeof(v))) c->started = atol(v);
        if (diag_state_value(text, "ended", v, sizeof(v))) c->ended = atol(v);
        if (diag_state_value(text, "marker", v, sizeof(v))) c->marker = atoi(v) == 1;
        if (diag_state_value(text, "result", word, sizeof(word))) snprintf(c->result, sizeof(c->result), "%s", word);
    }
    if (c->running) snprintf(c->result, sizeof(c->result), "running");
    /* The state says running but nothing holds the lock: it was killed. */
    else if (strcmp(c->result, "running") == 0) snprintf(c->result, sizeof(c->result), "error");
    if (stat(REMOTE_DIAG_LOG, &st) == 0) c->bytes = (long)st.st_size;
}

/* ---------------------------------------------------------------------- */
/* The hub's saved state                                                   */
/* ---------------------------------------------------------------------- */

static char *diag_read_small(const char *path, size_t max) {
    size_t n;
    return read_file_alloc(path, max, &n);
}

struct diag_state {
    struct rdiag_static s;
    char rf_reply[4096];
    int rf_rc;            /* 0 ok, -1 no answer, -2 pairing window open, 1 not read */
    int multi_enabled, multi_active;
    char two_screen[16];
};

/* Reads the doctor's reboot record and returns 1 while its cap holds, with
   the rule in `rule`. A record that exists but cannot be parsed fails closed,
   as the doctor does: the cap holds. */
static int diag_doctor_reboot_cap(char *rule, size_t rulelen) {
    struct stat st;
    char *text;
    long last_epoch = 0, last_uptime = -1;
    int skips = 0, capped;
    if (rule && rulelen) rule[0] = 0;
    if (stat(HUB_DOCTOR_REBOOT_FILE, &st) != 0) return 0;
    text = diag_read_small(HUB_DOCTOR_REBOOT_FILE, 1024);
    if (!text || !rdiag_doctor_reboot_parse(text, rule, rulelen, &last_epoch, &last_uptime, &skips)) {
        free(text);
        if (rule && rulelen) snprintf(rule, rulelen, "setup");
        return 1;
    }
    free(text);
    capped = rdiag_doctor_reboot_capped((long)time(NULL), last_epoch, last_uptime, skips);
    if (!capped && rule && rulelen) rule[0] = 0;
    return capped;
}

static void diag_two_screen(char *out, size_t outlen) {
    char text[32];
    int n = read_text(BACKUP_TWO_SCREEN_CONF, text, sizeof(text));
    chomp(text);
    if (n <= 0 || !text[0] || strcmp(text, "0") == 0) snprintf(out, outlen, "off");
    else if (strcmp(text, "1") == 0) snprintf(out, outlen, "on");
    else if (strcmp(text, "once") == 0) snprintf(out, outlen, "once");
    else if (strcmp(text, "serial") == 0) snprintf(out, outlen, "serial");
    else if (strcmp(text, "serial-once") == 0) snprintf(out, outlen, "serial-once");
    else snprintf(out, outlen, "off");
}

static void diag_read_state(struct diag_state *d, int read_radio) {
    char *text;
    struct stat st;
    rdiag_static_init(&d->s);
    d->rf_rc = 1;
    d->rf_reply[0] = 0;
    text = diag_read_small(ACCOUNT_PREFERENCES_FILE, 65536);
    rdiag_prefs_parse(text, &d->s);
    free(text);
    d->s.cloud_blocker = load_cloud_blocker() ? RDIAG_YES : RDIAG_NO;
    text = diag_read_small(ACCOUNT_STATEDIGEST_FILE, 65536);
    rdiag_digest_parse(text, &d->s);
    free(text);
    text = diag_read_small(RESOURCES_DIR "/Context.json", 512 * 1024);
    if (text) {
        rdiag_context_parse(text, &d->s);
        free(text);
    }
    d->s.context_present = stat(RESOURCES_DIR "/Context.json", &st) == 0;
    text = diag_read_small(RESOURCES_DIR "/index.json", 256 * 1024);
    d->s.context_indexed = rdiag_index_has_context(text);
    free(text);
    if (read_radio) {
        d->rf_rc = remotes_snapshot(d->rf_reply, sizeof(d->rf_reply));
        if (d->rf_rc == 0) {
            int screens = rdiag_rfinfo_screen_remotes(d->rf_reply);
            d->s.remotes_read = screens >= 0;
            d->s.screen_remotes = screens > 0 ? screens : 0;
        }
    }
    remotes_multi_remote_state(&d->multi_enabled, &d->multi_active);
    diag_two_screen(d->two_screen, sizeof(d->two_screen));
    d->s.doctor_reboot_capped = diag_doctor_reboot_cap(d->s.doctor_reboot_rule,
        sizeof(d->s.doctor_reboot_rule));
}

/* ---------------------------------------------------------------------- */
/* Bounded direct hal client                                               */
/* ---------------------------------------------------------------------- */

static void diag_reading_init(struct diag_reading *r) {
    memset(r, 0, sizeof(*r));
    r->code = -1;
}

static void diag_reading_begin(struct diag_reading *r) {
    diag_reading_init(r);
    r->at = (long)time(NULL);
    r->status = DIAG_READ_ERROR;
}

static void diag_reading_value(struct diag_reading *r, const char *value) {
    if (!value) return;
    snprintf(r->value, sizeof(r->value), "%s", value);
    r->has_value = 1;
}

static void diag_reply_free(struct diag_reply *r) {
    free(r->workspace);
    memset(r, 0, sizeof(*r));
}

static int diag_reply_allocate(struct diag_reply *r, size_t content_cap) {
    size_t total;
    memset(r, 0, sizeof(*r));
    r->content_cap = content_cap;
    r->payload_cap = content_cap + DIAG_JSON_HEADROOM;
    r->raw_cap = r->payload_cap + DIAG_FRAME_HEADROOM;
    r->request_cap = DIAG_REQUEST_CAP;
    total = r->raw_cap + r->payload_cap + 1 + r->request_cap;
    r->workspace = (unsigned char *)malloc(total);
    if (!r->workspace) return -1;
    r->raw = r->workspace;
    r->payload = r->raw + r->raw_cap;
    r->request = r->payload + r->payload_cap + 1;
    return 0;
}

/* Returns the byte after the leading JSON object, or 0 when it is incomplete. */
static size_t diag_json_head_len(const unsigned char *p, size_t n) {
    size_t i = 0, depth = 0;
    int in_str = 0, esc = 0, started = 0;
    while (i < n && p[i] != '{') i++;
    for (; i < n; i++) {
        unsigned char c = p[i];
        if (in_str) {
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') in_str = 1;
        else if (c == '{' || c == '[') { depth++; started = 1; }
        else if (c == '}' || c == ']') {
            if (depth == 0) return 0;
            if (--depth == 0 && started) return i + 1;
        }
    }
    return 0;
}

static int diag_wait_fd(int fd, short events, long long deadline_ms) {
    for (;;) {
        struct pollfd pfd;
        long long left = deadline_ms - diag_mono_ms();
        int rc;
        if (left <= 0) return 0;
        pfd.fd = fd;
        pfd.events = events;
        pfd.revents = 0;
        rc = poll(&pfd, 1, (int)(left > 250 ? 250 : left));
        if (rc > 0) return 1;
        if (rc == 0) continue;
        if (errno == EINTR) continue;
        return -1;
    }
}

/* 0: the deadline fired, -1: another failure, otherwise the connected fd. */
static int diag_open_hal(long long deadline_ms) {
    int fd, flags;
    if (diag_mono_ms() >= deadline_ms) return 0;
    fd = hub_ltcp_connect_loopback(REMOTE_DIAG_HAL_ADDR, REMOTE_DIAG_HAL_PORT,
        DIAG_HAL_IO_S, DIAG_HAL_IO_S, 0, NULL, NULL);
    if (fd < 0) return -1;
    if (diag_mono_ms() >= deadline_ms) {
        close(fd);
        return 0;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int diag_send_bounded(int fd, const unsigned char *buf, size_t len,
        long long deadline_ms) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int ready = diag_wait_fd(fd, POLLOUT, deadline_ms);
            if (ready > 0) continue;
            return ready == 0 ? 0 : -1;
        }
        return -1;
    }
    return 1;
}

static int diag_hal_call(const char *cmd, const char *data, struct diag_reply *r) {
    char json[512];
    size_t json_len, request_len = 0, out_len = 0;
    long long deadline = diag_mono_ms() + DIAG_REMOTE_CALL_MS;
    int fd, rc = DIAG_HAL_ERROR, have = 0;

    json_len = (size_t)snprintf(json, sizeof(json),
        "{\"id\":1,\"cmd\":\"%s\",\"data\":%s,\"timeout\":%d}",
        cmd, data, DIAG_REMOTE_HOT_MS);
    if (json_len == 0 || json_len >= sizeof(json) ||
            hub_ltcp_build_command(r->request, r->request_cap,
                (const unsigned char *)json, json_len, &request_len) != 0)
        return DIAG_HAL_LARGE;
    fd = diag_open_hal(deadline);
    if (fd == 0) return DIAG_HAL_TIMEOUT;
    if (fd < 0) return DIAG_HAL_ERROR;
    if (diag_send_bounded(fd, r->request, request_len, deadline) <= 0) {
        rc = diag_mono_ms() >= deadline ? DIAG_HAL_TIMEOUT : DIAG_HAL_ERROR;
        goto done;
    }

    while (r->raw_len < r->raw_cap) {
        ssize_t n;
        int ready = diag_wait_fd(fd, POLLIN, deadline);
        if (ready <= 0) {
            rc = ready == 0 ? DIAG_HAL_TIMEOUT : DIAG_HAL_ERROR;
            goto done;
        }
        n = recv(fd, r->raw + r->raw_len, r->raw_cap - r->raw_len, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            goto done;
        }
        if (n == 0) goto done;
        r->raw_len += (size_t)n;
        out_len = 0;
        have = 0;
        if (hub_ltcp_decode_into(r->raw, r->raw_len, r->payload,
                r->payload_cap, &out_len, &have) == 0 && have) {
            r->payload_len = out_len;
            r->json_len = diag_json_head_len(r->payload, r->payload_len);
            if (!r->json_len) goto done;
            rc = DIAG_HAL_OK;
            goto done;
        }
        if (out_len >= r->payload_cap) {
            rc = DIAG_HAL_LARGE;
            goto done;
        }
    }
    rc = DIAG_HAL_LARGE;

done:
    close(fd);
    return rc;
}

static int diag_reply_code(struct diag_reply *r) {
    unsigned char saved;
    int code;
    if (!r->json_len || r->json_len > r->payload_len) return -1;
    saved = r->payload[r->json_len];
    r->payload[r->json_len] = 0;
    code = json_top_int((const char *)r->payload, "code", -1);
    r->payload[r->json_len] = saved;
    return code;
}

static char *diag_reply_head_copy(const struct diag_reply *r) {
    char *head;
    if (!r->json_len || r->json_len > r->payload_len) return NULL;
    head = (char *)malloc(r->json_len + 1);
    if (!head) return NULL;
    memcpy(head, r->payload, r->json_len);
    head[r->json_len] = 0;
    return head;
}

static void diag_reply_tail(const struct diag_reply *r,
        const unsigned char **tail, size_t *tail_len) {
    *tail = r->payload + r->json_len;
    *tail_len = r->payload_len - r->json_len;
}

static int diag_remote_fetch(const char *cmd, const char *data, size_t cap,
        struct diag_reply *r, struct diag_reading *reading) {
    int rc, code;
    const unsigned char *tail;
    size_t tail_len;
    diag_reading_begin(reading);
    if (diag_reply_allocate(r, cap) != 0) return DIAG_HAL_LARGE;
    rc = diag_hal_call(cmd, data, r);
    if (rc == DIAG_HAL_TIMEOUT) reading->status = DIAG_READ_TIMEOUT;
    if (rc != DIAG_HAL_OK) return rc;
    code = diag_reply_code(r);
    reading->code = code;
    if (code != 200) return DIAG_HAL_ERROR;
    diag_reply_tail(r, &tail, &tail_len);
    if (tail_len > cap) return DIAG_HAL_LARGE;
    reading->status = DIAG_READ_OK;
    return DIAG_HAL_OK;
}

/* ---------------------------------------------------------------------- */
/* Bounded file operations for the crash-log directory listing             */
/* ---------------------------------------------------------------------- */

struct diag_primary {
    size_t header_len;
    int count;
    unsigned long value[3];
    const unsigned char *string[3];
    size_t string_len[3];
};

/* 1: a complete primary, 0: more bytes are needed, -1: malformed. */
static int diag_primary_parse(const unsigned char *raw, size_t len,
        unsigned char command, struct diag_primary *p) {
    size_t pos = 4;
    int i;
    memset(p, 0, sizeof(*p));
    if (len < 4) return 0;
    if (raw[0] != 0xff || raw[1] != command || raw[2] == 0xff) return -1;
    p->count = raw[3] & 0x3f;
    if (p->count > 3) return -1;
    for (i = 0; i < p->count; i++) {
        unsigned int tag, plen;
        if (pos >= len) return 0;
        tag = raw[pos++];
        plen = tag & 0x3f;
        if (plen == 0) {
            size_t start = pos;
            while (pos < len && raw[pos] != 0) pos++;
            if (pos >= len) return 0;
            p->string[i] = raw + start;
            p->string_len[i] = pos - start;
            pos++;
        } else {
            if (pos + plen > len) return 0;
            p->value[i] = hub_ltcp_read_number(raw + pos, plen);
            pos += plen;
        }
    }
    p->header_len = pos;
    return 1;
}

/* Parse a read reply's secondary packets. 1: complete, 0: incomplete,
 * -1: malformed, -2: over the caller's cap. */
static int diag_file_data_parse(const unsigned char *raw, size_t len,
        size_t pos, unsigned char *out, size_t out_cap, size_t *out_len,
        size_t expected, int *eof) {
    *out_len = 0;
    *eof = 0;
    for (;;) {
        unsigned int hdr, chunk, header;
        pos = hub_ltcp_skip_frame_padding(raw, pos, len);
        if (pos >= len) return 0;
        if (raw[pos] == 0xfe) {
            *eof = 1;
            return 1;
        }
        if (raw[pos] == 0xff) return -1;
        if (pos + 2 > len) return 0;
        hdr = raw[pos + 1];
        chunk = hdr & 0x3f;
        header = 2;
        if (hdr & 0x40) {
            if (pos + 3 > len) return 0;
            chunk = ((hdr & 0x3f) << 8) | raw[pos + 2];
            header = 3;
        }
        if (chunk == 0) {
            *eof = 1;
            return 1;
        }
        if (pos + header + chunk > len) return 0;
        if (*out_len + chunk > out_cap) return -2;
        if (out) memcpy(out + *out_len, raw + pos + header, chunk);
        *out_len += chunk;
        pos += header + chunk;
        if (*out_len >= expected) return 1;
    }
}

static int diag_file_roundtrip(int fd, const unsigned char *request,
        size_t request_len, unsigned char command, unsigned char *raw,
        size_t raw_cap, size_t *raw_len, unsigned char *out, size_t out_cap,
        size_t expected, size_t *out_len, long long deadline_ms) {
    int sent = diag_send_bounded(fd, request, request_len, deadline_ms);
    if (sent <= 0) return sent == 0 ? DIAG_HAL_TIMEOUT : DIAG_HAL_ERROR;
    *raw_len = 0;
    if (out_len) *out_len = 0;
    while (*raw_len < raw_cap) {
        ssize_t n;
        int ready = diag_wait_fd(fd, POLLIN, deadline_ms);
        if (ready <= 0) return ready == 0 ? DIAG_HAL_TIMEOUT : DIAG_HAL_ERROR;
        n = recv(fd, raw + *raw_len, raw_cap - *raw_len, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return DIAG_HAL_ERROR;
        }
        if (n == 0) return DIAG_HAL_ERROR;
        *raw_len += (size_t)n;
        {
            struct diag_primary primary;
            int parsed = diag_primary_parse(raw, *raw_len, command, &primary);
            if (parsed < 0) return DIAG_HAL_ERROR;
            if (parsed == 0) continue;
            if (expected == (size_t)-1) return DIAG_HAL_OK;
            {
                int eof = 0;
                size_t got = 0;
                parsed = diag_file_data_parse(raw, *raw_len, primary.header_len,
                    out, out_cap, &got, expected, &eof);
                if (parsed == -2) return DIAG_HAL_LARGE;
                if (parsed < 0) return DIAG_HAL_ERROR;
                if (parsed > 0) {
                    if (out_len) *out_len = got;
                    if (got < expected) return DIAG_HAL_ERROR;
                    return DIAG_HAL_OK;
                }
            }
        }
    }
    return DIAG_HAL_LARGE;
}

static size_t diag_file_open_request(const char *path, unsigned char *out, size_t cap) {
    size_t n = strlen(path), pos = 0;
    if (n + 10 > cap) return 0;
    out[pos++] = 0xff;
    out[pos++] = 0x01;
    out[pos++] = 0x00;
    out[pos++] = 0x02;
    out[pos++] = 0x80;
    memcpy(out + pos, path, n);
    pos += n;
    out[pos++] = 0;
    out[pos++] = 0x80;
    out[pos++] = 'R';
    out[pos++] = 0;
    return pos;
}

static size_t diag_file_handle_request(unsigned char command, unsigned int handle,
        unsigned int packets, unsigned char *out, size_t cap) {
    size_t pos = 0;
    if (cap < 8) return 0;
    out[pos++] = 0xff;
    out[pos++] = command;
    out[pos++] = 0x00;
    out[pos++] = command == 0x04 ? 0x02 : 0x01;
    out[pos++] = 0x01;
    out[pos++] = (unsigned char)handle;
    if (command == 0x04) {
        out[pos++] = 0x01;
        out[pos++] = (unsigned char)packets;
    }
    return pos;
}

static int diag_file_reading_result(struct diag_reading *reading, int rc) {
    if (rc == DIAG_HAL_OK) reading->status = DIAG_READ_OK;
    else if (rc == DIAG_HAL_TIMEOUT) reading->status = DIAG_READ_TIMEOUT;
    else reading->status = DIAG_READ_ERROR;
    return rc;
}

/* Reads only a directory listing. No crash log is opened or downloaded. */
static int diag_file_listing(struct diag_reading *reading, char *listing,
        size_t listing_cap, size_t *listing_len) {
    unsigned char *workspace = NULL, *raw, *request;
    char *data = listing;
    size_t raw_cap = DIAG_SMALL_CAP + 1024, request_cap = 512;
    size_t raw_len = 0, request_len, got = 0;
    long long deadline = diag_mono_ms() + DIAG_REMOTE_CALL_MS;
    int fd = -1, rc = DIAG_HAL_ERROR;
    struct diag_primary primary;

    *listing_len = 0;
    diag_reading_begin(reading);
    workspace = (unsigned char *)malloc(raw_cap + request_cap);
    if (!workspace) return diag_file_reading_result(reading, DIAG_HAL_LARGE);
    raw = workspace;
    request = raw + raw_cap;
    fd = diag_open_hal(deadline);
    if (fd == 0) { rc = DIAG_HAL_TIMEOUT; goto done; }
    if (fd < 0) { rc = DIAG_HAL_ERROR; goto done; }

    request_len = diag_file_open_request(DIAG_CRASH_PATH, request, request_cap);
    if (!request_len) { rc = DIAG_HAL_LARGE; goto done; }
    rc = diag_file_roundtrip(fd, request, request_len, 0x01, raw, raw_cap,
        &raw_len, NULL, 0, (size_t)-1, NULL, deadline);
    if (rc != DIAG_HAL_OK) goto done;
    if (diag_primary_parse(raw, raw_len, 0x01, &primary) != 1 || primary.count < 2) {
        rc = DIAG_HAL_ERROR;
        goto done;
    }
    if (primary.value[0] > 255) {
        rc = DIAG_HAL_ERROR;
        goto close_done;
    }
    if (primary.value[1] > listing_cap) {
        rc = DIAG_HAL_LARGE;
        goto close_done;
    }
    if (primary.value[1] > 0) {
        unsigned int packets = (unsigned int)((primary.value[1] + 61) / 62);
        if (packets == 0 || packets > 255) { rc = DIAG_HAL_LARGE; goto close_done; }
        request_len = diag_file_handle_request(0x04, (unsigned int)primary.value[0],
            packets, request, request_cap);
        if (!request_len) { rc = DIAG_HAL_LARGE; goto close_done; }
        rc = diag_file_roundtrip(fd, request, request_len, 0x04, raw, raw_cap,
            &raw_len, (unsigned char *)data, listing_cap, (size_t)primary.value[1],
            &got, deadline);
        if (rc != DIAG_HAL_OK) goto close_done;
    }
    *listing_len = got;
    data[got] = 0;
    rc = DIAG_HAL_OK;

close_done:
    {
        int close_rc;
        request_len = diag_file_handle_request(0x07, (unsigned int)primary.value[0],
            0, request, request_cap);
        if (request_len) {
            close_rc = diag_file_roundtrip(fd, request, request_len, 0x07, raw,
                raw_cap, &raw_len, NULL, 0, (size_t)-1, NULL, deadline);
            if (rc == DIAG_HAL_OK && close_rc != DIAG_HAL_OK) rc = close_rc;
        } else if (rc == DIAG_HAL_OK) rc = DIAG_HAL_ERROR;
    }

done:
    if (fd >= 0) close(fd);
    free(workspace);
    return diag_file_reading_result(reading, rc);
}

/* ---------------------------------------------------------------------- */
/* Remote check state and small, field-limited parsers                     */
/* ---------------------------------------------------------------------- */

enum diag_health_field {
    DIAG_HEALTH_VBAT = 0,
    DIAG_HEALTH_SOC,
    DIAG_HEALTH_CURRENT,
    DIAG_HEALTH_TEMPERATURE,
    DIAG_HEALTH_POWER,
    DIAG_HEALTH_BACKLIGHT,
    DIAG_HEALTH_BACKLIGHT_MAX,
    DIAG_HEALTH_LED,
    DIAG_HEALTH_LED_MAX,
    DIAG_HEALTH_COUNT
};

enum diag_text_kind {
    DIAG_TEXT_PLAIN = 0,
    DIAG_TEXT_NUMBER,
    DIAG_TEXT_INTEGER
};

struct diag_digest {
    struct diag_reading reading;
    long config_version;
    long content_version;
    long state_version;
    long mode;
    long sync_status;
    int setup_complete;
};

struct diag_cached_hub {
    struct diag_reading reading;
    char fw_ver[32];
    char skin[16];
    char link_hw[16];
};

struct diag_index_entry {
    char name[128];
    char etag[256];
    char hetag[64];
    int has_etag;
    int has_hetag;
};

struct diag_index_parser {
    const char *p;
    const char *end;
    char value[1024];
};

struct diag_index_summary {
    struct diag_reading remote_reading;
    struct diag_reading hub_reading;
    int state;                 /* 1 match, 0 differ, -1 unknown */
    int remote_total;
    int hub_total;
    int matched;
    int different;
    int remote_only;
    int hub_only;
    int unknown;
    int fixed[9];
    struct diag_index_parser remote_parser;
    struct diag_index_parser hub_parser;
};

struct diag_rf_stats {
    struct diag_reading reading;
    long link_loss;
    long io_error;
    long timeout;
    long msg_seq_error;
    long rx_objects;
    long tx_objects;
    int slot_link[6];
};

struct diag_crash_entry {
    char name[96];
    char date[32];
};

struct diag_crash_list {
    struct diag_reading reading;
    int count;
    int truncated;
    struct diag_crash_entry entries[DIAG_CRASH_MAX];
};

struct diag_remote_check {
    const char *status;
    char message[256];
    long started_at;
    long finished_at;
    int stop;
    struct diag_reading ping;
    struct diag_rf_stats rf;
    struct diag_index_summary index;
    struct diag_reading sync_reading;
    struct diag_digest ui_digest;
    struct diag_digest engine_digest;
    struct diag_digest hub_digest;
    struct diag_cached_hub cached;
    struct diag_reading health[DIAG_HEALTH_COUNT];
    struct diag_crash_list crashes;
    struct diag_reading exposure_reading;
    int exposure_active;
    char *hub_index_text;
};

static const char *const diag_fixed_resources[9] = {
    "ActivityList", "DeviceList", "MapList", "Context", "Settings",
    "AutomationConfig", "ProtocolList", "CapabilityList", "ContentUser"
};

static void diag_digest_init(struct diag_digest *d) {
    memset(d, 0, sizeof(*d));
    diag_reading_init(&d->reading);
    d->config_version = -1;
    d->content_version = -1;
    d->state_version = -1;
    d->mode = -1;
    d->sync_status = -1;
    d->setup_complete = -1;
}

static void diag_index_init(struct diag_index_summary *s) {
    int i;
    memset(s, 0, sizeof(*s));
    diag_reading_init(&s->remote_reading);
    diag_reading_init(&s->hub_reading);
    s->state = -1;
    for (i = 0; i < 9; i++) s->fixed[i] = -3;
}

static void diag_rf_init(struct diag_rf_stats *r) {
    int i;
    memset(r, 0, sizeof(*r));
    diag_reading_init(&r->reading);
    r->link_loss = -1;
    r->io_error = -1;
    r->timeout = -1;
    r->msg_seq_error = -1;
    r->rx_objects = -1;
    r->tx_objects = -1;
    for (i = 0; i < 6; i++) r->slot_link[i] = -1;
}

static void diag_remote_check_init(struct diag_remote_check *c) {
    int i;
    memset(c, 0, sizeof(*c));
    c->status = "ok";
    diag_reading_init(&c->ping);
    diag_rf_init(&c->rf);
    diag_index_init(&c->index);
    diag_reading_init(&c->sync_reading);
    diag_digest_init(&c->ui_digest);
    diag_digest_init(&c->engine_digest);
    diag_digest_init(&c->hub_digest);
    diag_reading_init(&c->cached.reading);
    for (i = 0; i < DIAG_HEALTH_COUNT; i++) diag_reading_init(&c->health[i]);
    diag_reading_init(&c->crashes.reading);
    diag_reading_init(&c->exposure_reading);
}

static int diag_json_object(const char *text, const char **start_out,
        const char **end_out) {
    const char *start = text, *end, *tail;
    if (!text) return -1;
    while (*start && isspace((unsigned char)*start)) start++;
    if (*start != '{') return -1;
    end = find_matching_json(start, '{', '}');
    if (!end) return -1;
    for (tail = end + 1; *tail; tail++) {
        if (!isspace((unsigned char)*tail)) return -1;
    }
    if (start_out) *start_out = start;
    if (end_out) *end_out = end;
    return 0;
}

static int diag_remote_json_tail(struct diag_reply *r,
        struct diag_reading *reading, const char **text) {
    const unsigned char *tail;
    size_t len;
    diag_reply_tail(r, &tail, &len);
    if (!len || memchr(tail, 0, len) || diag_json_object((const char *)tail, NULL, NULL) != 0) {
        reading->status = DIAG_READ_ERROR;
        reading->code = -3;
        return -1;
    }
    *text = (const char *)tail;
    return 0;
}

static void diag_check_note(struct diag_remote_check *c,
        const struct diag_reading *reading) {
    if (reading->status == DIAG_READ_TIMEOUT) c->stop = 1;
}

static void diag_remote_text(struct diag_remote_check *c, const char *path,
        size_t cap, enum diag_text_kind kind, struct diag_reading *reading) {
    char data[256];
    struct diag_reply reply;
    const unsigned char *tail;
    size_t len, start, end;
    char token[DIAG_TEXT_CAP];
    int rc;

    if (c->stop) return;
    snprintf(data, sizeof(data), "{\"file\":\"%s\"}", path);
    rc = diag_remote_fetch("hot.1.data.resource", data, cap, &reply, reading);
    if (rc == DIAG_HAL_OK) {
        diag_reply_tail(&reply, &tail, &len);
        start = 0;
        while (start < len && isspace(tail[start])) start++;
        end = start;
        while (end < len && tail[end] && !isspace(tail[end])) end++;
        if (end == start || end - start >= sizeof(token)) {
            reading->status = DIAG_READ_ERROR;
            reading->code = -3;
        } else {
            memcpy(token, tail + start, end - start);
            token[end - start] = 0;
            if (kind == DIAG_TEXT_NUMBER) {
                char *number_end = NULL;
                double value;
                errno = 0;
                value = strtod(token, &number_end);
                if (errno == ERANGE || number_end != token + (end - start) || !isfinite(value)) {
                    reading->status = DIAG_READ_ERROR;
                    reading->code = -3;
                }
            } else if (kind == DIAG_TEXT_INTEGER) {
                char *number_end = NULL;
                errno = 0;
                (void)strtol(token, &number_end, 10);
                if (errno == ERANGE || number_end != token + (end - start)) {
                    reading->status = DIAG_READ_ERROR;
                    reading->code = -3;
                }
            } else {
                size_t i;
                for (i = 0; token[i]; i++) {
                    if ((unsigned char)token[i] < 0x20 || (unsigned char)token[i] == 0x7f) {
                        reading->status = DIAG_READ_ERROR;
                        reading->code = -3;
                        break;
                    }
                }
            }
            if (reading->status == DIAG_READ_OK) diag_reading_value(reading, token);
        }
    }
    diag_reply_free(&reply);
    diag_check_note(c, reading);
}

static void diag_local_file(const char *path, size_t cap,
        struct diag_reading *reading, char **text) {
    diag_reading_begin(reading);
    *text = diag_read_small(path, cap);
    if (*text) reading->status = DIAG_READ_OK;
}

static void diag_digest_parse(struct diag_digest *d, const char *text) {
    if (diag_json_object(text, NULL, NULL) != 0) goto malformed;
    d->config_version = json_top_int(text, "configVersion", -1);
    d->content_version = json_top_int(text, "contentVersion", -1);
    d->state_version = json_top_int(text, "stateVersion", -1);
    d->mode = json_top_int(text, "mode", -1);
    d->sync_status = json_top_int(text, "syncStatus", -1);
    d->setup_complete = json_top_bool(text, "isSetupComplete", -1);
    if (d->config_version < 0 && d->content_version < 0 && d->state_version < 0 &&
            d->mode < 0 && d->sync_status < 0 && d->setup_complete < 0) goto malformed;
    return;
malformed:
    d->reading.status = DIAG_READ_ERROR;
    d->reading.code = -3;
}

static void diag_remote_digest(struct diag_remote_check *c, const char *path,
        struct diag_digest *d) {
    char data[256];
    struct diag_reply reply;
    const char *text;
    int rc;
    if (c->stop) return;
    snprintf(data, sizeof(data), "{\"file\":\"%s\"}", path);
    rc = diag_remote_fetch("hot.1.data.resource", data, DIAG_SMALL_CAP, &reply, &d->reading);
    if (rc == DIAG_HAL_OK && diag_remote_json_tail(&reply, &d->reading, &text) == 0)
        diag_digest_parse(d, text);
    diag_reply_free(&reply);
    diag_check_note(c, &d->reading);
}

static void diag_hub_digest(struct diag_remote_check *c) {
    char *text = NULL;
    diag_local_file(ACCOUNT_STATEDIGEST_FILE, DIAG_SMALL_CAP, &c->hub_digest.reading, &text);
    if (text) diag_digest_parse(&c->hub_digest, text);
    free(text);
}

static void diag_remote_sync_counter(struct diag_remote_check *c) {
    static const char path[] = "/data/loggly/SyncCounter.json";
    char data[256];
    struct diag_reply reply;
    const char *text;
    int rc;
    if (c->stop) return;
    snprintf(data, sizeof(data), "{\"file\":\"%s\"}", path);
    rc = diag_remote_fetch("hot.1.data.resource", data, DIAG_SMALL_CAP,
        &reply, &c->sync_reading);
    if (rc == DIAG_HAL_OK && diag_remote_json_tail(&reply, &c->sync_reading, &text) == 0) {
        char value[DIAG_TEXT_CAP];
        if (json_top_string(text, "lastSyncSuccess", value, sizeof(value)) == 1 && value[0])
            diag_reading_value(&c->sync_reading, value);
        else {
            c->sync_reading.status = DIAG_READ_ERROR;
            c->sync_reading.code = -3;
        }
    }
    diag_reply_free(&reply);
    diag_check_note(c, &c->sync_reading);
}

static void diag_remote_cached_hub(struct diag_remote_check *c) {
    static const char path[] = "/data/luaworks/tasks/harmonywebservices/main/hubsysinfo.json";
    char data[256];
    struct diag_reply reply;
    const char *text;
    int rc, fields = 0;
    if (c->stop) return;
    snprintf(data, sizeof(data), "{\"file\":\"%s\"}", path);
    rc = diag_remote_fetch("hot.1.data.resource", data, DIAG_SMALL_CAP,
        &reply, &c->cached.reading);
    if (rc == DIAG_HAL_OK && diag_remote_json_tail(&reply, &c->cached.reading, &text) == 0) {
        fields += json_top_string(text, "fw_ver", c->cached.fw_ver, sizeof(c->cached.fw_ver)) == 1;
        fields += json_top_string(text, "skin", c->cached.skin, sizeof(c->cached.skin)) == 1;
        fields += json_top_string(text, "link_hw", c->cached.link_hw, sizeof(c->cached.link_hw)) == 1;
        if (!fields) {
            c->cached.reading.status = DIAG_READ_ERROR;
            c->cached.reading.code = -3;
        }
    }
    diag_reply_free(&reply);
    diag_check_note(c, &c->cached.reading);
}

static void diag_read_rf_stats(struct diag_remote_check *c) {
    struct diag_reply reply;
    struct diag_reading *reading = &c->rf.reading;
    char *head = NULL;
    const char *data;
    int rc, code, i;
    diag_reading_begin(reading);
    if (diag_reply_allocate(&reply, DIAG_SMALL_CAP) != 0) return;
    rc = diag_hal_call("hot.stats", "{}", &reply);
    if (rc == DIAG_HAL_TIMEOUT) reading->status = DIAG_READ_TIMEOUT;
    if (rc == DIAG_HAL_OK) {
        code = diag_reply_code(&reply);
        reading->code = code;
        if (code == 200) {
            head = diag_reply_head_copy(&reply);
            data = head ? json_top_member(head, "data") : NULL;
            if (data) {
                reading->status = DIAG_READ_OK;
                c->rf.link_loss = json_long_range(data, NULL, "LINK LOSS", -1);
                c->rf.io_error = json_long_range(data, NULL, "IO ERROR", -1);
                c->rf.timeout = json_long_range(data, NULL, "TIMEOUT", -1);
                c->rf.msg_seq_error = json_long_range(data, NULL, "MSG SEQ ERROR", -1);
                c->rf.rx_objects = json_long_range(data, NULL, "RX OBJECTS", -1);
                c->rf.tx_objects = json_long_range(data, NULL, "TX OBJECTS", -1);
                for (i = 0; i < 6; i++) {
                    char key[16];
                    snprintf(key, sizeof(key), "S%d LINK", i + 1);
                    c->rf.slot_link[i] = (int)json_long_range(data, NULL, key, -1);
                }
            }
        }
    }
    free(head);
    diag_reply_free(&reply);
}

/* ---------------------------------------------------------------------- */
/* Resource index comparison (values compared, never printed)              */
/* ---------------------------------------------------------------------- */

static const char *diag_string_close(const char *p) {
    if (!p || *p != '"') return NULL;
    for (p++; *p; p++) {
        if (*p == '\\' && p[1]) p++;
        else if (*p == '"') return p;
    }
    return NULL;
}

static int diag_index_start(struct diag_index_parser *parser, const char *text) {
    const char *start, *end;
    memset(parser, 0, sizeof(*parser));
    if (diag_json_object(text, &start, &end) != 0) return -1;
    parser->p = start + 1;
    parser->end = end;
    return 0;
}

/* 1: an entry, 0: end, -1: malformed, -2: an over-cap entry (skipped). */
static int diag_index_next(struct diag_index_parser *parser,
        struct diag_index_entry *entry) {
    const char *key_close, *value_close, *v, *close;
    int valid = 1;
    memset(entry, 0, sizeof(*entry));
    for (;;) {
        while (parser->p < parser->end &&
                (isspace((unsigned char)*parser->p) || *parser->p == ',')) parser->p++;
        if (parser->p >= parser->end || *parser->p == '}') return 0;
        break;
    }
    if (*parser->p != '"') return -1;
    key_close = diag_string_close(parser->p);
    if (!key_close || key_close >= parser->end) return -1;
    if (!json_parse_string_val(parser->p, key_close + 1,
            entry->name, sizeof(entry->name))) valid = 0;
    parser->p = key_close + 1;
    while (parser->p < parser->end && isspace((unsigned char)*parser->p)) parser->p++;
    if (parser->p >= parser->end || *parser->p != ':') return -1;
    parser->p++;
    while (parser->p < parser->end && isspace((unsigned char)*parser->p)) parser->p++;
    value_close = diag_string_close(parser->p);
    if (!value_close || value_close >= parser->end) return -1;
    if (valid && !json_parse_string_val(parser->p, value_close + 1,
            parser->value, sizeof(parser->value))) valid = 0;
    parser->p = value_close + 1;
    if (!valid) return -2;
    if (diag_json_object(parser->value, NULL, NULL) != 0) return -2;

    v = json_top_member(parser->value, "etag");
    if (v) {
        close = diag_string_close(v);
        if (!close || !json_parse_string_val(v, close + 1,
                entry->etag, sizeof(entry->etag))) return -2;
        entry->has_etag = 1;
    }
    v = json_top_member(parser->value, "hetag");
    if (v) {
        close = diag_string_close(v);
        if (!close || !json_parse_string_val(v, close + 1,
                entry->hetag, sizeof(entry->hetag))) return -2;
        entry->has_hetag = 1;
    }
    return 1;
}

static int diag_index_find(struct diag_index_parser *parser, const char *text,
        const char *name, struct diag_index_entry *entry) {
    int rc;
    if (diag_index_start(parser, text) != 0) return -1;
    for (;;) {
        rc = diag_index_next(parser, entry);
        if (rc == 0) return 0;
        if (rc == -1) return -1;
        if (rc == -2) continue;
        if (strcmp(entry->name, name) == 0) return 1;
    }
}

static void diag_fixed_set(struct diag_index_summary *s, const char *name,
        int status, int overwrite) {
    int i;
    for (i = 0; i < 9; i++) {
        if (strcmp(name, diag_fixed_resources[i]) == 0) {
            if (overwrite || s->fixed[i] == -3) s->fixed[i] = status;
            return;
        }
    }
}

static void diag_index_compare(struct diag_remote_check *c, const char *remote_text) {
    struct diag_index_summary *s = &c->index;
    struct diag_index_entry remote, hub, other;
    int rc;

    if (diag_index_start(&s->remote_parser, remote_text) != 0) {
        s->unknown++;
        s->state = -1;
        return;
    }
    for (;;) {
        rc = diag_index_next(&s->remote_parser, &remote);
        if (rc == 0) break;
        if (rc == -1) {
            s->unknown++;
            break;
        }
        s->remote_total++;
        if (rc == -2) {
            s->unknown++;
            continue;
        }
        rc = diag_index_find(&s->hub_parser, c->hub_index_text, remote.name, &hub);
        if (rc < 0) {
            s->unknown++;
            diag_fixed_set(s, remote.name, -3, 1);
        } else if (rc == 0) {
            s->remote_only++;
            diag_fixed_set(s, remote.name, -2, 1);
        } else if (!remote.has_etag || !remote.has_hetag ||
                !hub.has_etag || !hub.has_hetag) {
            s->unknown++;
            diag_fixed_set(s, remote.name, -3, 1);
        } else if (strcmp(remote.etag, hub.etag) == 0 &&
                strcmp(remote.hetag, hub.hetag) == 0) {
            s->matched++;
            diag_fixed_set(s, remote.name, 1, 1);
        } else {
            s->different++;
            diag_fixed_set(s, remote.name, 0, 1);
        }
    }

    if (diag_index_start(&s->hub_parser, c->hub_index_text) != 0) {
        s->unknown++;
        s->state = -1;
        return;
    }
    for (;;) {
        rc = diag_index_next(&s->hub_parser, &hub);
        if (rc == 0) break;
        if (rc == -1) {
            s->unknown++;
            break;
        }
        s->hub_total++;
        if (rc == -2) {
            s->unknown++;
            continue;
        }
        rc = diag_index_find(&s->remote_parser, remote_text, hub.name, &other);
        if (rc < 0) {
            s->unknown++;
        } else if (rc == 0) {
            s->hub_only++;
            diag_fixed_set(s, hub.name, -1, 0);
        }
    }

    if (s->unknown) s->state = -1;
    else if (s->different || s->remote_only || s->hub_only) s->state = 0;
    else if (!s->remote_total || !s->hub_total) s->state = -1;
    else s->state = 1;
}

static void diag_hub_index(struct diag_remote_check *c) {
    diag_local_file(RESOURCES_DIR "/index.json", DIAG_INDEX_CAP,
        &c->index.hub_reading, &c->hub_index_text);
    if (c->hub_index_text && diag_json_object(c->hub_index_text, NULL, NULL) != 0) {
        c->index.hub_reading.status = DIAG_READ_ERROR;
        c->index.hub_reading.code = -3;
        free(c->hub_index_text);
        c->hub_index_text = NULL;
    }
}

static void diag_remote_index(struct diag_remote_check *c) {
    static const char path[] = "/data/resources/index.json";
    char data[256];
    struct diag_reply reply;
    const char *text;
    int rc;
    if (c->stop) return;
    snprintf(data, sizeof(data), "{\"file\":\"%s\"}", path);
    rc = diag_remote_fetch("hot.1.data.resource", data, DIAG_INDEX_CAP,
        &reply, &c->index.remote_reading);
    if (rc == DIAG_HAL_OK && diag_remote_json_tail(&reply,
            &c->index.remote_reading, &text) == 0 && c->hub_index_text)
        diag_index_compare(c, text);
    diag_reply_free(&reply);
    diag_check_note(c, &c->index.remote_reading);
}

/* ---------------------------------------------------------------------- */
/* The complete on-demand check                                            */
/* ---------------------------------------------------------------------- */

static int diag_crash_date(const char *name, char out[32]) {
    size_t len = strlen(name), i;
    unsigned int byte[4];
    unsigned long stamp;
    time_t epoch;
    struct tm tm;
    if (len != 30 || strncmp(name, "crashlog-", 9) != 0 ||
            strcmp(name + len - 5, ".json") != 0) return 0;
    for (i = 9; i < 25; i++) {
        if (!isxdigit((unsigned char)name[i])) return 0;
    }
    /* The filename's four timestamp bytes are little-endian. This matches
     * the audited 2026-12-19 crash at 13:36:52 UTC, not a 2031 date. */
    for (i = 0; i < 4; i++) {
        char pair[3];
        pair[0] = name[17 + i * 2];
        pair[1] = name[18 + i * 2];
        pair[2] = 0;
        byte[i] = (unsigned int)strtoul(pair, NULL, 16);
    }
    stamp = (unsigned long)byte[0] | ((unsigned long)byte[1] << 8) |
        ((unsigned long)byte[2] << 16) | ((unsigned long)byte[3] << 24);
    epoch = (time_t)stamp;
    if (!gmtime_r(&epoch, &tm)) return 0;
    return strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm) > 0;
}

static int diag_crash_name(const char *name, size_t len) {
    size_t i;
    if (len <= 14 || len >= 96 || strncmp(name, "crashlog-", 9) != 0 ||
            len < 5 || memcmp(name + len - 5, ".json", 5) != 0) return 0;
    for (i = 9; i < len - 5; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '-' && c != '_' && c != '.') return 0;
    }
    return 1;
}

static void diag_read_crashes(struct diag_remote_check *c) {
    char *listing;
    size_t len = 0;
    int rc;
    if (c->stop) return;
    listing = (char *)malloc(DIAG_SMALL_CAP + 1);
    if (!listing) {
        diag_reading_begin(&c->crashes.reading);
        return;
    }
    rc = diag_file_listing(&c->crashes.reading, listing, DIAG_SMALL_CAP, &len);
    if (rc == DIAG_HAL_OK) {
        const char *p = listing, *end = listing + len;
        while (p < end) {
            const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
            size_t n = nl ? (size_t)(nl - p) : (size_t)(end - p);
            if (diag_crash_name(p, n)) {
                if (c->crashes.count < DIAG_CRASH_MAX) {
                    struct diag_crash_entry *e = &c->crashes.entries[c->crashes.count++];
                    memcpy(e->name, p, n);
                    e->name[n] = 0;
                    if (!diag_crash_date(e->name, e->date)) e->date[0] = 0;
                } else c->crashes.truncated = 1;
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    free(listing);
    diag_check_note(c, &c->crashes.reading);
}

static int diag_any_read_error(const struct diag_remote_check *c) {
    int i;
    const struct diag_reading *readings[] = {
        &c->ping, &c->rf.reading, &c->index.remote_reading, &c->index.hub_reading,
        &c->sync_reading, &c->ui_digest.reading, &c->engine_digest.reading,
        &c->hub_digest.reading, &c->cached.reading, &c->crashes.reading,
        &c->exposure_reading
    };
    for (i = 0; i < (int)(sizeof(readings) / sizeof(readings[0])); i++) {
        if (readings[i]->status == DIAG_READ_ERROR || readings[i]->status == DIAG_READ_TIMEOUT)
            return 1;
    }
    for (i = 0; i < DIAG_HEALTH_COUNT; i++) {
        if (c->health[i].status == DIAG_READ_ERROR || c->health[i].status == DIAG_READ_TIMEOUT)
            return 1;
    }
    return 0;
}

static void diag_remote_check_run(struct diag_remote_check *c) {
    struct diag_reply reply;
    int rc;
    diag_remote_check_init(c);
    c->started_at = (long)time(NULL);

    /* Hub-side records and counters are read only for this explicit check. */
    diag_read_rf_stats(c);
    diag_hub_index(c);
    diag_hub_digest(c);

    rc = diag_remote_fetch("hot.1.sys.ping", "{}", DIAG_PING_CAP, &reply, &c->ping);
    if (rc == DIAG_HAL_OK) diag_reading_value(&c->ping, "answered");
    diag_reply_free(&reply);
    diag_check_note(c, &c->ping);
    if (c->ping.status != DIAG_READ_OK) c->stop = 1;

    if (!c->stop) {
        diag_remote_index(c);
        diag_remote_sync_counter(c);
        diag_remote_digest(c, "/data/luadraws/statedigest.json", &c->ui_digest);
        diag_remote_digest(c, "/data/luaworks/tasks/harmonywebservices/core/statedigest",
            &c->engine_digest);
        diag_remote_cached_hub(c);

        diag_remote_text(c, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/vbat",
            DIAG_SMALL_CAP, DIAG_TEXT_NUMBER, &c->health[DIAG_HEALTH_VBAT]);
        diag_remote_text(c, "/sys/bus/i2c/devices/1-0070/soc",
            DIAG_SMALL_CAP, DIAG_TEXT_NUMBER, &c->health[DIAG_HEALTH_SOC]);
        diag_remote_text(c, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/battcharge",
            DIAG_SMALL_CAP, DIAG_TEXT_NUMBER, &c->health[DIAG_HEALTH_CURRENT]);
        diag_remote_text(c, "/sys/bus/i2c/devices/1-0070/temperature",
            DIAG_SMALL_CAP, DIAG_TEXT_NUMBER, &c->health[DIAG_HEALTH_TEMPERATURE]);
        diag_remote_text(c, "/sys/bus/i2c/devices/1-0048/tps6507x-juniper/powersource",
            DIAG_SMALL_CAP, DIAG_TEXT_PLAIN, &c->health[DIAG_HEALTH_POWER]);
        diag_remote_text(c, "/sys/class/backlight/ap3156_backlight/actual_brightness",
            DIAG_SMALL_CAP, DIAG_TEXT_INTEGER, &c->health[DIAG_HEALTH_BACKLIGHT]);
        diag_remote_text(c, "/sys/class/backlight/ap3156_backlight/max_brightness",
            DIAG_SMALL_CAP, DIAG_TEXT_INTEGER, &c->health[DIAG_HEALTH_BACKLIGHT_MAX]);
        diag_remote_text(c, "/sys/class/leds/tps6507x:white/brightness",
            DIAG_SMALL_CAP, DIAG_TEXT_INTEGER, &c->health[DIAG_HEALTH_LED]);
        diag_remote_text(c, "/sys/class/leds/tps6507x:white/max_brightness",
            DIAG_SMALL_CAP, DIAG_TEXT_INTEGER, &c->health[DIAG_HEALTH_LED_MAX]);
        diag_remote_text(c, "/sys/class/net/usb0/operstate",
            DIAG_SMALL_CAP, DIAG_TEXT_PLAIN, &c->exposure_reading);
        c->exposure_active = c->exposure_reading.status == DIAG_READ_OK;
        diag_read_crashes(c);
    }
    c->finished_at = (long)time(NULL);

    if (c->ping.status == DIAG_READ_TIMEOUT) {
        c->status = "timeout";
        snprintf(c->message, sizeof(c->message),
            "The remote did not answer within the %d ms cap. It may be asleep or the RF link may be down; no remote values were read.",
            DIAG_REMOTE_CALL_MS);
    } else if (c->ping.status != DIAG_READ_OK) {
        c->status = "no_answer";
        if (c->ping.code >= 0) {
            snprintf(c->message, sizeof(c->message),
                "The remote returned code %d to the ping read. It may be asleep or the RF link may be down; no remote values were read.",
                c->ping.code);
        } else {
            snprintf(c->message, sizeof(c->message),
                "The remote ping read failed. It may be asleep or the RF link may be down; no remote values were read.");
        }
    } else if (c->stop) {
        c->status = "timeout";
        snprintf(c->message, sizeof(c->message),
            "The remote answered ping, but a later read reached the %d ms cap. Remaining reads were not attempted; those values are unknown.",
            DIAG_REMOTE_CALL_MS);
    } else if (diag_any_read_error(c)) {
        c->status = "partial";
        snprintf(c->message, sizeof(c->message),
            "The remote answered ping. Some reads failed; failed values are unknown. No values were guessed.");
    } else if (c->index.state == 0) {
        c->status = "ok";
        snprintf(c->message, sizeof(c->message),
            "The remote answered ping. Some committed etags differ from the hub's current records; no sync was triggered.");
    } else if (c->index.state == 1) {
        c->status = "ok";
        snprintf(c->message, sizeof(c->message),
            "The remote answered ping. All compared committed etags match the hub's current records; no sync was triggered.");
    } else {
        c->status = "ok";
        snprintf(c->message, sizeof(c->message),
            "The remote answered ping. These are point-in-time reads; no sync or write was triggered.");
    }
    free(c->hub_index_text);
    c->hub_index_text = NULL;
}

/* ---------------------------------------------------------------------- */
/* Remote check JSON                                                       */
/* ---------------------------------------------------------------------- */

static const char *diag_read_status_word(int status) {
    switch (status) {
    case DIAG_READ_OK: return "ok";
    case DIAG_READ_ERROR: return "error";
    case DIAG_READ_TIMEOUT: return "timeout";
    default: return "skipped";
    }
}

static void diag_write_long(FILE *f, long value) {
    if (value < 0) fputs("null", f);
    else fprintf(f, "%ld", value);
}

static void diag_write_string_null(FILE *f, const char *value) {
    if (value && value[0]) json_write_string(f, value);
    else fputs("null", f);
}

static void diag_write_reading(FILE *f, const struct diag_reading *r) {
    fputs("{\"at\":", f);
    if (r->at > 0) fprintf(f, "%ld", r->at);
    else fputs("null", f);
    fprintf(f, ",\"status\":\"%s\",\"code\":", diag_read_status_word(r->status));
    if (r->code >= 0) fprintf(f, "%d", r->code);
    else fputs("null", f);
    fputs(",\"value\":", f);
    if (r->status == DIAG_READ_OK && r->has_value) json_write_string(f, r->value);
    else fputs("null", f);
    fputs("}", f);
}

static void diag_write_digest(FILE *f, const struct diag_digest *d, const char *role) {
    fputs("{\"role\":", f);
    json_write_string(f, role);
    fputs(",\"reading\":", f);
    diag_write_reading(f, &d->reading);
    fputs(",\"configVersion\":", f);
    diag_write_long(f, d->config_version);
    fputs(",\"contentVersion\":", f);
    diag_write_long(f, d->content_version);
    fputs(",\"stateVersion\":", f);
    diag_write_long(f, d->state_version);
    fputs(",\"mode\":", f);
    diag_write_long(f, d->mode);
    fputs(",\"syncStatus\":", f);
    diag_write_long(f, d->sync_status);
    fprintf(f, ",\"setupComplete\":\"%s\"}",
        d->setup_complete == 1 ? "true" : d->setup_complete == 0 ? "false" : "unknown");
}

static void diag_write_rf(FILE *f, const struct diag_rf_stats *r) {
    int i, first = 1, available = 0;
    fputs("{\"reading\":", f);
    diag_write_reading(f, &r->reading);
    fputs(",\"linkLoss\":", f);
    diag_write_long(f, r->link_loss);
    fputs(",\"ioError\":", f);
    diag_write_long(f, r->io_error);
    fputs(",\"timeout\":", f);
    diag_write_long(f, r->timeout);
    fputs(",\"msgSeqError\":", f);
    diag_write_long(f, r->msg_seq_error);
    fputs(",\"rxObjects\":", f);
    diag_write_long(f, r->rx_objects);
    fputs(",\"txObjects\":", f);
    diag_write_long(f, r->tx_objects);
    fputs(",\"slots\":[", f);
    for (i = 0; i < 6; i++) {
        if (r->slot_link[i] < 0) continue;
        available = 1;
        fprintf(f, "%s{\"slot\":%d,\"link\":%d}", first ? "" : ",", i + 1, r->slot_link[i]);
        first = 0;
    }
    fprintf(f, "],\"linkFlagAvailable\":%s}", available ? "true" : "false");
}

static const char *diag_index_status_word(int status) {
    switch (status) {
    case 1: return "match";
    case 0: return "different";
    case -1: return "missing_on_remote";
    case -2: return "missing_on_hub";
    default: return "unknown";
    }
}

static void diag_write_index(FILE *f, const struct diag_index_summary *s) {
    int i;
    fputs("{\"role\":\"committed resource etags; raw values withheld, comparison only\"", f);
    fputs(",\"remote\":", f);
    diag_write_reading(f, &s->remote_reading);
    fputs(",\"hub\":", f);
    diag_write_reading(f, &s->hub_reading);
    fprintf(f, ",\"match\":\"%s\"", s->state == 1 ? "yes" : s->state == 0 ? "no" : "unknown");
    fprintf(f, ",\"remoteRecords\":%d,\"hubRecords\":%d,\"matched\":%d,"
        "\"different\":%d,\"remoteOnly\":%d,\"hubOnly\":%d,\"unknown\":%d",
        s->remote_total, s->hub_total, s->matched, s->different,
        s->remote_only, s->hub_only, s->unknown);
    fputs(",\"resources\":[", f);
    for (i = 0; i < 9; i++) {
        fprintf(f, "%s{\"name\":", i ? "," : "");
        json_write_string(f, diag_fixed_resources[i]);
        fprintf(f, ",\"status\":\"%s\"}", diag_index_status_word(s->fixed[i]));
    }
    fputs("]}", f);
}

static void diag_write_cached(FILE *f, const struct diag_cached_hub *c) {
    fputs("{\"role\":\"cached hub record; it may describe a different hub\",\"reading\":", f);
    diag_write_reading(f, &c->reading);
    fputs(",\"fwVer\":", f);
    diag_write_string_null(f, c->fw_ver);
    fputs(",\"skin\":", f);
    diag_write_string_null(f, c->skin);
    fputs(",\"linkHw\":", f);
    diag_write_string_null(f, c->link_hw);
    fputs("}", f);
}

static void diag_write_crashes(FILE *f, const struct diag_crash_list *c) {
    int i;
    fputs("{\"reading\":", f);
    diag_write_reading(f, &c->reading);
    fputs(",\"sizeReason\":\"Sizes are unknown: the stock directory listing has no size metadata, and opening a log would read the whole file. No crash log was opened or downloaded.\"", f);
    fprintf(f, ",\"truncated\":%s,\"entries\":[", c->truncated ? "true" : "false");
    for (i = 0; i < c->count; i++) {
        fprintf(f, "%s{\"name\":", i ? "," : "");
        json_write_string(f, c->entries[i].name);
        fputs(",\"size\":null,\"date\":", f);
        diag_write_string_null(f, c->entries[i].date);
        fputs(",\"dateRole\":", f);
        if (c->entries[i].date[0]) fputs("\"filename timestamp\"", f);
        else fputs("null", f);
        fputs("}", f);
    }
    fputs("]}", f);
}

static void diag_write_exposure(FILE *f, const struct diag_remote_check *c) {
    fputs("{\"reading\":", f);
    diag_write_reading(f, &c->exposure_reading);
    fprintf(f, ",\"status\":\"%s\",\"warning\":",
        c->exposure_active ? "usb_ethernet" : "unknown");
    if (c->exposure_active) {
        fputs("\"USB-Ethernet is active. Stock services on ports 5222 and 8088 listen on all interfaces. Use a trusted network only; no bind or firewall setting was changed.\"", f);
        fputs(",\"services\":[{\"port\":5222,\"bind\":\"0.0.0.0\",\"owner\":\"luaworks XMPP\"},"
            "{\"port\":8088,\"bind\":\"0.0.0.0\",\"owner\":\"luaworks HBus HTTP/WebSocket/SSDP\"}]}", f);
    } else {
        fputs("null,\"services\":[]}", f);
    }
}

static void diag_write_remote_check(FILE *f, const struct diag_remote_check *c) {
    fputs("{\"status\":", f);
    json_write_string(f, c->status);
    fputs(",\"message\":", f);
    json_write_string(f, c->message);
    fprintf(f, ",\"startedAt\":%ld,\"finishedAt\":%ld", c->started_at, c->finished_at);
    fprintf(f, ",\"caps\":{\"timeMs\":%d,\"hotTimeoutMs\":%d,\"indexBytes\":%d,"
        "\"smallBytes\":%d,\"pingBytes\":%d,\"crashListingBytes\":%d,\"maxWorkspaceBytes\":%d}",
        DIAG_REMOTE_CALL_MS, DIAG_REMOTE_HOT_MS, DIAG_INDEX_CAP, DIAG_SMALL_CAP,
        DIAG_PING_CAP, DIAG_SMALL_CAP, DIAG_WORKSPACE_MAX);
    fputs(",\"ping\":", f);
    diag_write_reading(f, &c->ping);
    fputs(",\"rf\":", f);
    diag_write_rf(f, &c->rf);
    fputs(",\"divergence\":{\"index\":", f);
    diag_write_index(f, &c->index);
    fputs(",\"syncCounter\":{\"role\":\"last successful sync time (remote local time)\",\"reading\":", f);
    diag_write_reading(f, &c->sync_reading);
    fputs("},\"uiDigest\":", f);
    diag_write_digest(f, &c->ui_digest, "remote UI copy (/data/luadraws/statedigest.json)");
    fputs(",\"engineDigest\":", f);
    diag_write_digest(f, &c->engine_digest,
        "remote engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)");
    fputs(",\"hubDigest\":", f);
    diag_write_digest(f, &c->hub_digest,
        "hub engine copy (/data/luaworks/tasks/harmonywebservices/core/statedigest)");
    fputs(",\"cachedHub\":", f);
    diag_write_cached(f, &c->cached);
    fputs("},\"health\":{\"batteryVoltage\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_VBAT]);
    fputs(",\"fuelGaugeSoc\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_SOC]);
    fputs(",\"chargeCurrent\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_CURRENT]);
    fputs(",\"temperature\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_TEMPERATURE]);
    fputs(",\"powerSource\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_POWER]);
    fputs(",\"backlight\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_BACKLIGHT]);
    fputs(",\"backlightMax\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_BACKLIGHT_MAX]);
    fputs(",\"led\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_LED]);
    fputs(",\"ledMax\":", f);
    diag_write_reading(f, &c->health[DIAG_HEALTH_LED_MAX]);
    fputs("},\"crashLogs\":", f);
    diag_write_crashes(f, &c->crashes);
    fputs(",\"exposure\":", f);
    diag_write_exposure(f, c);
    fputs("}", f);
}

/* ---------------------------------------------------------------------- */
/* The answer                                                              */
/* ---------------------------------------------------------------------- */

static const char *diag_mode_word(int mode) {
    switch (mode) {
    case RDIAG_MODE_NUMERIC_3: return "number3";
    case RDIAG_MODE_NUMERIC_2: return "number2";
    case RDIAG_MODE_STRING_3: return "string3";
    case RDIAG_MODE_UNSET: return "missing";
    case RDIAG_MODE_OTHER: return "other";
    default: return "unknown";
    }
}

static const char *diag_discovery_word(int kind) {
    switch (kind) {
    case RDIAG_DISCOVERY_STOCK: return "stock";
    case RDIAG_DISCOVERY_CUSTOM: return "custom";
    case RDIAG_DISCOVERY_MISSING: return "missing";
    default: return "unknown";
    }
}

static const char *diag_tri_word(int v, const char *yes, const char *no) {
    return v == RDIAG_YES ? yes : v == RDIAG_NO ? no : "unknown";
}

/* The paired remotes from hal's reply: slot, model and skin, never a radio id. */
static void diag_write_remotes(FILE *f, const char *reply) {
    const char *dev, *end, *p;
    int first = 1, count = 0;
    fputs("[", f);
    dev = strstr(reply, "\"Devices\"");
    dev = dev ? strchr(dev, '[') : NULL;
    end = dev ? find_matching_json(dev, '[', ']') : NULL;
    for (p = dev ? dev + 1 : NULL; p && end && p < end && count < 8; ) {
        const char *obj = strchr(p, '{'), *obj_end;
        char equad[16] = "", skin[16] = "", slot[16] = "";
        if (!obj || obj >= end) break;
        obj_end = find_matching_json(obj, '{', '}');
        if (!obj_end || obj_end > end) break;
        json_string_range(obj, obj_end + 1, "EquadID", equad, sizeof(equad));
        json_string_range(obj, obj_end + 1, "SkinId", skin, sizeof(skin));
        json_string_range(obj, obj_end + 1, "DeviceIndex", slot, sizeof(slot));
        if (atoi(slot) > 0 && equad[0] && strcmp(equad, "0") != 0) {
            fprintf(f, "%s{\"slot\":%d,\"equadId\":", first ? "" : ",", atoi(slot));
            json_write_string(f, equad);
            fputs(",\"skinId\":", f);
            json_write_string(f, skin);
            fputs("}", f);
            first = 0;
            count++;
        }
        p = obj_end + 1;
    }
    fputs("]", f);
}

static void diag_write_body(FILE *f, int with_lines, const char *extra) {
    struct diag_state d;
    struct remote_diag_capture cap;
    struct rdiag_events ev;
    struct rdiag_verdict verdict;
    struct rdiag_hubinfo hub;
    char firmware[128], *capture = NULL, line[RDIAG_RAW_LINE], red[RDIAG_MAX_LINE + 4];
    char uptime_text[64], meminfo_text[2048];
    int cap_state;
    long elapsed = 0, remaining = REMOTE_DIAG_MAX_SECONDS;
    long now = (long)time(NULL);

    /* How long this hub has been up and what memory it has (#525): a hub
       that restarted minutes ago explains a clock at Jan 1 and a remote
       that stopped, and the report should say so plainly. */
    rdiag_hubinfo_init(&hub);
    if (read_text("/proc/uptime", uptime_text, sizeof(uptime_text)) > 0)
        rdiag_uptime_parse(uptime_text, &hub);
    if (read_text("/proc/meminfo", meminfo_text, sizeof(meminfo_text)) > 0)
        rdiag_meminfo_parse(meminfo_text, &hub);

    remote_diag_capture_status(&cap);
    /* No rf.info while a capture runs: each read writes lines into the very
       ring being followed, and the page already holds the slot table. */
    diag_read_state(&d, !cap.running);
    read_text("/etc/version", firmware, sizeof(firmware));
    chomp(firmware);

    capture = diag_read_small(REMOTE_DIAG_LOG, REMOTE_DIAG_MAX_BYTES + 4096);
    cap_state = cap.running ? RDIAG_CAP_RUNNING : strcmp(cap.result, "idle") == 0 ? RDIAG_CAP_NONE : RDIAG_CAP_DONE;
    rdiag_diagnose_text(capture, &d.s, cap_state, &ev, &verdict);

    if (cap.started > 0) {
        long end = cap.running || !cap.ended ? now : cap.ended;
        elapsed = end - cap.started;
        if (elapsed < 0) elapsed = 0;
        if (elapsed > REMOTE_DIAG_MAX_SECONDS) elapsed = REMOTE_DIAG_MAX_SECONDS;
        remaining = cap.running ? REMOTE_DIAG_MAX_SECONDS - elapsed : 0;
    }

    fputs("{\"ok\":true,", f);
    if (extra) fputs(extra, f);
    fputs("\"api\":1,\"melodious\":", f);
    json_write_string(f, MELODIOUS_VERSION);
    fputs(",\"firmware\":", f);
    json_write_string(f, firmware[0] ? firmware : "unknown");
    fprintf(f, ",\"hub\":{\"uptimeSeconds\":%ld,\"memTotalKb\":%ld,\"memFreeKb\":%ld,"
        "\"memAvailableKb\":%ld,\"restartedRecently\":%s}",
        hub.uptime_seconds, hub.mem_total_kb, hub.mem_free_kb, hub.mem_available_kb,
        rdiag_hub_restarted_recently(&hub) ? "true" : "false");

    fputs(",\"checks\":{\"remotes\":", f);
    if (d.rf_rc == 0) {
        fputs("{\"read\":true,\"pairingOpen\":false,\"paired\":", f);
        diag_write_remotes(f, d.rf_reply);
        fprintf(f, ",\"screenRemotes\":%d}", d.s.screen_remotes);
    } else if (d.rf_rc == -2) {
        fputs("{\"read\":false,\"pairingOpen\":true}", f);
    } else if (d.rf_rc == 1) {
        fputs("{\"read\":false,\"pairingOpen\":false,\"skipped\":true}", f);
    } else {
        fputs("{\"read\":false,\"pairingOpen\":false}", f);
    }
    fprintf(f, ",\"multiRemote\":{\"enabled\":%s,\"active\":%s},\"twoScreen\":",
        d.multi_enabled ? "true" : "false", d.multi_active ? "true" : "false");
    json_write_string(f, d.two_screen);
    fprintf(f, ",\"preferences\":{\"read\":%s,\"mode\":\"%s\",\"accountId\":\"%s\",\"discoveryServer\":\"%s\"}",
        d.s.prefs_read ? "true" : "false", d.s.prefs_read ? diag_mode_word(d.s.mode) : "unknown",
        d.s.prefs_read ? diag_tri_word(d.s.account_id, "present", "missing") : "unknown",
        d.s.prefs_read ? diag_discovery_word(d.s.discovery) : "unknown");
    fprintf(f, ",\"statedigest\":{\"read\":%s,\"isSetupComplete\":\"%s\",\"mode\":\"%s\",\"accountId\":\"%s\",\"discoveryServer\":\"%s\"}",
        d.s.digest_read ? "true" : "false",
        d.s.digest_read ? diag_tri_word(d.s.setup_complete, "true", "false") : "unknown",
        d.s.digest_read ? diag_mode_word(d.s.digest_mode) : "unknown",
        d.s.digest_read ? diag_tri_word(d.s.digest_account_id, "present", "missing") : "unknown",
        d.s.digest_read ? diag_discovery_word(d.s.digest_discovery) : "unknown");
    fprintf(f, ",\"context\":{\"present\":%s,\"indexed\":%s,\"setupSessionType0\":\"%s\"}}",
        d.s.context_present ? "true" : "false", d.s.context_indexed ? "true" : "false",
        diag_tri_word(d.s.setup_session_type0, "yes", "no"));

    fprintf(f, ",\"capture\":{\"state\":\"%s\",\"startedAt\":%ld,\"elapsedSeconds\":%ld,\"maxSeconds\":%d,"
        "\"remainingSeconds\":%ld,\"bytes\":%ld,\"maxBytes\":%d,\"lines\":%d,\"markerSeen\":%s}",
        cap.result, cap.started, elapsed, REMOTE_DIAG_MAX_SECONDS, remaining,
        cap.bytes, REMOTE_DIAG_MAX_BYTES, ev.lines, cap.marker ? "true" : "false");
    fprintf(f, ",\"events\":{\"asked\":%s,\"answered\":%s,\"syncStarted\":%s,\"syncEnded\":%s,"
        "\"failed\":%d,\"linkLoss\":%d,\"linkEstablished\":%d,"
        "\"digestReply\":%d,\"digestUnchanged\":%s}",
        ev.asked ? "true" : "false", ev.answered ? "true" : "false",
        ev.sync_started ? "true" : "false", ev.sync_end ? "true" : "false",
        ev.fetch_failed, ev.link_loss, ev.link_established,
        ev.digest_reply, ev.digest_unchanged ? "true" : "false");
    fputs(",\"verdict\":{\"code\":", f);
    json_write_string(f, verdict.code);
    fputs(",\"title\":", f);
    json_write_string(f, verdict.title);
    fputs(",\"detail\":", f);
    json_write_string(f, verdict.detail);
    if (verdict.repair == RDIAG_REPAIR_MODE2) {
        /* What "Repair hub setup" will do, in the words the page shows before it asks. */
        fputs(",\"repair\":{\"kind\":\"mode2\",\"available\":true,\"backup\":\"" DIAG_MODE2_BACKUP_NAME "\","
            "\"steps\":[\"Save a copy of the hub's setup file as " DIAG_MODE2_BACKUP_NAME ".\","
            "\"Change the setup mode in that file from 2 to 3.\","
            "\"Restart the hub once. It is back in about two minutes.\"],"
            "\"keeps\":\"Your account, remotes, devices and activities are not changed.\"}", f);
    } else if (verdict.repair == RDIAG_REPAIR_MODE2_BLOCKER_OFF) {
        fputs(",\"repair\":{\"kind\":\"mode2\",\"available\":false,\"reason\":\"cloud_blocker_off\"}", f);
    } else if (verdict.repair == RDIAG_REPAIR_DOCTOR) {
        int rules = rdiag_doctor_rules(&d.s), first = 1;
        fputs(",\"repair\":{\"kind\":\"doctor\",\"available\":true,\"rules\":[", f);
        if (rules & RDIAG_RULE_ACCOUNT) { fputs("\"account\"", f); first = 0; }
        if (rules & RDIAG_RULE_MODE) { fputs(first ? "\"mode\"" : ",\"mode\"", f); first = 0; }
        if (rules & RDIAG_RULE_SESSION) { fputs(first ? "\"session\"" : ",\"session\"", f); first = 0; }
        if (rules & RDIAG_RULE_SEED) { fputs(first ? "\"seed\"" : ",\"seed\"", f); first = 0; }
        fputs("],\"steps\":[", f);
        first = 1;
        if (rules & RDIAG_RULE_ACCOUNT) {
            fputs("\"Give the hub its local account id. A copy of the setup file is kept as preferences.account.bak.\"", f);
            first = 0;
        }
        if (rules & RDIAG_RULE_MODE) {
            fputs(first ? "" : ",", f);
            fputs("\"Set the setup mode to the number 3. A copy of the setup file is kept as preferences.mode<old mode>.bak.\"", f);
            first = 0;
        }
        if (rules & RDIAG_RULE_SESSION) {
            fputs(first ? "" : ",", f);
            fputs("\"Close the setup session left open in Context. A copy is kept as Context.json.doctor.bak.\"", f);
            first = 0;
        }
        if (rules & RDIAG_RULE_SEED) {
            fputs(first ? "" : ",", f);
            fputs("\"Add the setup records a remote needs, where they are missing.\"", f);
        }
        fputs(",\"Restart the hub once. It is back in about two minutes.\"],"
            "\"keeps\":\"Your remotes, devices and activities are not changed.\"}", f);
    } else if (verdict.repair == RDIAG_REPAIR_DOCTOR_BLOCKER_OFF) {
        fputs(",\"repair\":{\"kind\":\"doctor\",\"available\":false,\"reason\":\"cloud_blocker_off\"}", f);
    } else if (verdict.repair == RDIAG_REPAIR_DOCTOR_CAPPED) {
        fputs(",\"repair\":{\"kind\":\"doctor\",\"available\":false,\"reason\":\"doctor_reboot_capped\"}", f);
    }
    fputs("}", f);
    /* What the hub doctor changed at boot, newest last (Sprint 3): the
       rule, what it did and the copy it kept. No values from the files. */
    {
        char *doctor = diag_read_small(HUB_DOCTOR_LOG, 8192);
        const char *p = doctor;
        int first = 1;
        fputs(",\"doctor\":[", f);
        while (p && *p) {
            const char *nl = strchr(p, '\n');
            size_t n = nl ? (size_t)(nl - p) : strlen(p);
            if (n && n < sizeof(line)) {
                memcpy(line, p, n);
                line[n] = 0;
                if (rdiag_redact(line, red, sizeof(red) - 1)) {
                    fputs(first ? "" : ",", f);
                    json_write_string(f, red);
                    first = 0;
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
        fputs("]", f);
        free(doctor);
    }

    if (with_lines) {
        const char *p = capture ? capture : "";
        int first = 1;
        fputs(",\"lines\":[", f);
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t n = nl ? (size_t)(nl - p) : strlen(p);
            if (n >= sizeof(line)) n = sizeof(line) - 1;
            memcpy(line, p, n);
            line[n] = 0;
            /* Masked once on the way into the file and once more on the way out. */
            if (n && rdiag_redact(line, red, sizeof(red) - 1)) {
                fputs(first ? "" : ",", f);
                json_write_string(f, red);
                first = 0;
            }
            p += nl ? (size_t)(nl - p) + 1 : n;
            if (!nl) break;
        }
        fputs("]", f);
    }
    fputs("}\n", f);
    free(capture);
}

void render_remote_diag_json(int fd, const struct request *req) {
    char flag[8];
    FILE *f;
    query_value(req->path, "lines", flag, sizeof(flag));
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    diag_write_body(f, strcmp(flag, "1") == 0, NULL);
    fclose(f);
}

static void diag_send_error(int fd, const char *status, const char *message) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

/* The file's text again, to check what was written. 1 when it is the same. */
static int diag_file_is(const char *path, const char *want, size_t want_len) {
    size_t n = 0;
    char *got = read_file_alloc(path, want_len + 4096, &n);
    int same = got && n == want_len && memcmp(got, want, want_len) == 0;
    free(got);
    return same;
}

/* #278: mode 2 to 3. Every refusal says what is wrong and changes nothing. */
static void diag_repair_hub_setup(int fd, const struct request *req) {
    struct rdiag_static s;
    struct stat st;
    char *text = NULL, *out = NULL;
    size_t n = 0;
    int file_mode = 0600;
    FILE *f;

    if (json_top_bool(req->body, "confirm", 0) != 1) {
        diag_send_error(fd, "400 Bad Request",
            "Repair hub setup changes the hub's setup file and restarts the hub, so it needs {\"confirm\":true}.");
        return;
    }
    {
        char rule[16], msg[400];
        if (diag_doctor_reboot_cap(rule, sizeof(rule))) {
            snprintf(msg, sizeof(msg),
                "The hub tried to repair its setup (%s) and the repair didn't stick, so it stopped restarting. Restart the hub once by hand; if this message comes back, post the remote setup check's report on GitHub. Nothing was changed.",
                rule[0] ? rule : "setup");
            diag_send_error(fd, "409 Conflict", msg);
            return;
        }
    }
    text = read_file_alloc(ACCOUNT_PREFERENCES_FILE, 65536, &n);
    if (!text || n == 0) {
        free(text);
        diag_send_error(fd, "409 Conflict", "The hub's setup file could not be read, so nothing was changed.");
        return;
    }
    rdiag_static_init(&s);
    rdiag_prefs_parse(text, &s);
    if (!s.prefs_read || s.mode != RDIAG_MODE_NUMERIC_2) {
        /* Sprint 3: every other rule runs in the hub doctor at boot, so the
           repair is one restart. The same rules decide whether it is offered. */
        struct diag_state ds;
        int rules;
        free(text);
        diag_read_state(&ds, 0);
        rules = rdiag_doctor_rules(&ds.s);
        if (!rules || (rules & RDIAG_RULE_UNFIXABLE)) {
            diag_send_error(fd, "409 Conflict",
                "The hub's setup has nothing the hub can repair by itself, so nothing was changed.");
            return;
        }
        if (!load_cloud_blocker()) {
            diag_send_error(fd, "409 Conflict",
                "The cloud blocker is off. Turn it on in Settings, System first: with it off, mode 3 would make the hub try Logitech's servers. Nothing was changed.");
            return;
        }
#ifndef REMOTE_DIAG_NO_SYSLOG
        syslog(LOG_NOTICE, "codex hub doctor: repair requested from the web UI (rules %d), restarting", rules);
#endif
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":\"repair_hub_setup\",\"repaired\":false,\"doctor\":true,\"rebooting\":true,"
            "\"message\":\"The hub is restarting and repairs its setup as it starts. It is back in about two minutes; run this check again then.\"}\n", f);
        fclose(f);
        shutdown(fd, SHUT_WR);
        if (system(REMOTE_DIAG_REBOOT_CMD) != 0) {}
        return;
    }
    if (!load_cloud_blocker()) {
        free(text);
        diag_send_error(fd, "409 Conflict",
            "The cloud blocker is off. Turn it on in Settings, System first: with it off, mode 3 would make the hub try Logitech's servers. Nothing was changed.");
        return;
    }
    out = malloc(n + 1);
    if (!out || rdiag_prefs_set_mode3(text, out, n + 1) != 0) {
        free(text);
        free(out);
        diag_send_error(fd, "409 Conflict",
            "The hub's setup file is not in a shape this repair can change safely, so nothing was changed.");
        return;
    }
    if (stat(ACCOUNT_PREFERENCES_FILE, &st) == 0) file_mode = (int)(st.st_mode & 0777);

    /* The copy first. An older copy moves aside rather than being overwritten. */
    if (stat(DIAG_MODE2_BACKUP_PATH, &st) == 0) rename(DIAG_MODE2_BACKUP_PATH, DIAG_MODE2_BACKUP_OLD_PATH);
    if (write_file_atomic_ex(DIAG_MODE2_BACKUP_PATH, text, n, 0, 0600) != 0 ||
            !diag_file_is(DIAG_MODE2_BACKUP_PATH, text, n)) {
        free(text);
        free(out);
        diag_send_error(fd, "500 Internal Server Error",
            "The hub could not keep a copy of its setup file, so nothing was changed.");
        return;
    }
    if (write_file_atomic_ex(ACCOUNT_PREFERENCES_FILE, out, n, 0, file_mode) != 0 ||
            !diag_file_is(ACCOUNT_PREFERENCES_FILE, out, n)) {
        /* Put the original back; the copy stays. */
        write_file_atomic_ex(ACCOUNT_PREFERENCES_FILE, text, n, 0, file_mode);
        free(text);
        free(out);
        diag_send_error(fd, "500 Internal Server Error",
            "The hub could not save the change, so its setup file was put back as it was. Nothing was changed.");
        return;
    }
#ifndef REMOTE_DIAG_NO_SYSLOG
    syslog(LOG_NOTICE, "codex hub setup: mode 2 changed to 3 from the web UI; copy kept as %s, restarting", DIAG_MODE2_BACKUP_NAME);
#endif
    free(text);
    free(out);

    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"action\":\"repair_hub_setup\",\"repaired\":true,\"backup\":\"" DIAG_MODE2_BACKUP_NAME "\","
        "\"rebooting\":true,\"message\":\"The hub's setup mode is now 3 and a copy of the old file is kept as "
        DIAG_MODE2_BACKUP_NAME ". The hub is restarting and is back in about two minutes.\"}\n", f);
    fclose(f);
    /* End the response now: the restart job inherits this socket and would
       otherwise hold the close-delimited reply open until the hub goes down. */
    shutdown(fd, SHUT_WR);
    if (system(REMOTE_DIAG_REBOOT_CMD) != 0) {}
}

void render_remote_diag_set_json(int fd, const struct request *req) {
    int action = 0, restart = 0, rc;
    char extra[96], word[24];
    FILE *f;
    if (req->body && json_top_string(req->body, "action", word, sizeof(word)) == 1 &&
            strcmp(word, "check_remote") == 0) {
        struct diag_remote_check *remote = (struct diag_remote_check *)calloc(1, sizeof(*remote));
        if (!remote) {
            diag_send_error(fd, "500 Internal Server Error", "The hub couldn't allocate the remote check.");
            return;
        }
        diag_remote_check_run(remote);
        f = send_json_start(fd, "200 OK");
        if (!f) {
            free(remote);
            return;
        }
        fputs("{\"ok\":true,\"action\":\"check_remote\",\"remote\":", f);
        diag_write_remote_check(f, remote);
        fputs("}\n", f);
        fclose(f);
        free(remote);
        return;
    }
    if (rdiag_parse_request(req->body, &action, &restart) != 0) {
        diag_send_error(fd, "400 Bad Request",
            "Send {\"action\":\"start\"} or {\"action\":\"stop\"} (and \"restart\": true to start over), {\"action\":\"repair_hub_setup\",\"confirm\":true}, or {\"action\":\"check_remote\"}.");
        return;
    }
    if (action == 3) {
        diag_repair_hub_setup(fd, req);
        return;
    }
    if (action == 1) {
        rc = remote_diag_capture_start(restart);
        if (rc < 0) {
            diag_send_error(fd, "500 Internal Server Error", "The hub couldn't start the capture.");
            return;
        }
        snprintf(extra, sizeof(extra), "\"action\":\"start\",\"started\":%s,\"alreadyRunning\":%s,",
            rc == 0 ? "true" : "false", rc == 1 ? "true" : "false");
    } else {
        rc = remote_diag_capture_stop();
        if (rc != 0) {
            diag_send_error(fd, "500 Internal Server Error", "The capture wouldn't stop.");
            return;
        }
        snprintf(extra, sizeof(extra), "\"action\":\"stop\",");
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    diag_write_body(f, 0, extra);
    fclose(f);
}
