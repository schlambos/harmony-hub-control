#include "config_paths.h"
#include "routes_remote_diag.h"
#include "remote_diag.h"
#include "http.h"
#include "hub_ltcp.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_remotes.h"
#include "sysconfig.h"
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
 *                                 {"action":"send_hub_account","slot":N,"confirm":true}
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

/* One explicit account send. The answer never includes the live provision
 * data or the remote's reply, both of which can hold account credentials. */
static void diag_account_response(int fd, const char *status, int slot, int sent, const char *message) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"action\":\"send_hub_account\",\"sent\":%s",
        sent ? "true" : "false", sent ? "true" : "false");
    if (slot > 0) fprintf(f, ",\"slot\":%d", slot);
    fputs(sent ? ",\"message\":" : ",\"error\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

static int diag_member_count(const char *json, const char *key) {
    const char *p = json;
    size_t klen = strlen(key);
    int depth = 0, count = 0;
    if (!json || !key) return 0;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != '{') return 0;
    for (; *p; p++) {
        if (*p == '"') {
            const char *start = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            if (!*p) return 0;
            if (depth == 1 && (size_t)(p - start) == klen && strncmp(start, key, klen) == 0) {
                const char *q = p + 1;
                while (*q && isspace((unsigned char)*q)) q++;
                if (*q == ':') count++;
            }
        } else if (*p == '{' || *p == '[') depth++;
        else if (*p == '}' || *p == ']') {
            if (--depth == 0) break;
        }
    }
    return count;
}

/* A reply code as a JSON number or its stock string form; -1 when absent,
 * duplicated or not one plain integer. */
static int diag_code(const char *json, const char *key) {
    const char *v;
    char text[32], *end;
    long code;
    if (diag_member_count(json, key) != 1) return -1;
    v = json_top_member(json, key);
    if (!v) return -1;
    if (*v != '"') return json_top_int(json, key, -1);
    if (json_top_string(json, key, text, sizeof(text)) != 1) return -1;
    errno = 0;
    code = strtol(text, &end, 10);
    if (errno || end == text || *end || code < INT_MIN || code > INT_MAX) return -1;
    return (int)code;
}

static int diag_present(const char *json, const char *key) {
    const char *v, *close;
    char *end;
    if (diag_member_count(json, key) != 1) return 0;
    v = json_top_member(json, key);
    if (!v) return 0;
    if (*v == '"') {
        close = json_string_close(v);
        return close && close > v + 1;
    }
    if (*v != '-' && !isdigit((unsigned char)*v)) return 0;
    (void)strtod(v, &end);
    if (end == v) return 0;
    while (*end && isspace((unsigned char)*end)) end++;
    return *end == ',' || *end == '}';
}

static const char *diag_value_end(const char *value) {
    const char *end;
    if (*value == '"') {
        end = json_string_close(value);
        return end ? end + 1 : NULL;
    }
    if (*value == '{' || *value == '[') {
        end = find_matching_json(value, *value, *value == '{' ? '}' : ']');
        return end ? end + 1 : NULL;
    }
    end = value;
    while (*end && *end != ',' && *end != '}' && !isspace((unsigned char)*end)) end++;
    return end;
}

static const char *diag_member_start(const char *object, const char *value, const char *key) {
    const char *p = value, *open, *close;
    size_t klen = strlen(key);
    while (p > object && isspace((unsigned char)p[-1])) p--;
    if (p <= object || p[-1] != ':') return NULL;
    p--;
    while (p > object && isspace((unsigned char)p[-1])) p--;
    if (p <= object || p[-1] != '"') return NULL;
    close = p - 1;
    if ((size_t)(close - object) < klen + 1) return NULL;
    open = close - klen - 1;
    if (*open != '"' || memcmp(open + 1, key, klen) != 0 || open[klen + 1] != '"') return NULL;
    return open;
}

static int diag_remove_member(char *object, const char *key) {
    const char *value = json_top_member(object, key);
    const char *start = value ? diag_member_start(object, value, key) : NULL;
    const char *end = value ? diag_value_end(value) : NULL;
    const char *p, *remove = start;
    if (!start || !end) return -1;
    p = end;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == ',') {
        memmove((char *)start, p + 1, strlen(p + 1) + 1);
        return 0;
    }
    p = start;
    while (p > object && isspace((unsigned char)p[-1])) p--;
    if (p > object && p[-1] == ',') remove = p - 1;
    memmove((char *)remove, end, strlen(end) + 1);
    return 0;
}

enum diag_live_result {
    DIAG_LIVE_OK = 0,
    DIAG_LIVE_INVALID,
    DIAG_LIVE_MODE,
    DIAG_LIVE_ACCOUNT,
    DIAG_LIVE_REMOTE,
    DIAG_LIVE_LARGE
};

/* The engine's live getProvisionInfo answer, shaped exactly like the remote's
 * autoProvisionFromHub: its data object becomes provisionInfo, mode 3 becomes
 * the number 4, and errorCode is omitted. Every other byte and field stays. */
static int diag_build_provision(const char *reply, char *out, size_t outlen) {
    const char *data, *end, *mode;
    char *copy;
    size_t len;
    int n, result = DIAG_LIVE_INVALID;
    if (outlen) out[0] = 0;
    if (!reply || !out || !outlen || diag_code(reply, "code") != 200 ||
            diag_member_count(reply, "data") != 1) return DIAG_LIVE_INVALID;
    data = json_top_member(reply, "data");
    if (!data || *data != '{') return DIAG_LIVE_INVALID;
    end = find_matching_json(data, '{', '}');
    if (!end) return DIAG_LIVE_INVALID;
    len = (size_t)(end - data) + 1;
    copy = malloc(len + 1);
    if (!copy) return DIAG_LIVE_INVALID;
    memcpy(copy, data, len);
    copy[len] = 0;
    if (diag_member_count(copy, "mode") != 1 || json_top_int(copy, "mode", -1) != 3) {
        result = DIAG_LIVE_MODE;
        goto out;
    }
    if (!diag_present(copy, "accountId")) {
        result = DIAG_LIVE_ACCOUNT;
        goto out;
    }
    if (!diag_present(copy, "activeRemoteId")) {
        result = DIAG_LIVE_REMOTE;
        goto out;
    }
    mode = json_top_member(copy, "mode");
    if (!mode || *mode != '3') {
        result = DIAG_LIVE_MODE;
        goto out;
    }
    *((char *)mode) = '4';
    while (json_top_member(copy, "errorCode")) {
        if (diag_remove_member(copy, "errorCode") != 0) goto out;
    }
    if (json_top_int(copy, "mode", -1) != 4 || !diag_present(copy, "accountId") ||
            !diag_present(copy, "activeRemoteId")) goto out;
    n = snprintf(NULL, 0, "{\"provisionInfo\":%s}", copy);
    if (n < 0 || (size_t)n >= outlen) {
        result = DIAG_LIVE_LARGE;
        goto out;
    }
    snprintf(out, outlen, "{\"provisionInfo\":%s}", copy);
    result = DIAG_LIVE_OK;
out:
    memset(copy, 0, len);
    free(copy);
    if (result != DIAG_LIVE_OK && outlen) out[0] = 0;
    return result;
}

enum diag_slot_result {
    DIAG_SLOT_INVALID = -2,
    DIAG_SLOT_MISSING = -1,
    DIAG_SLOT_OTHER = 0,
    DIAG_SLOT_SCREEN = 1
};

static long diag_range_long(const char *start, const char *end, const char *key) {
    char text[32], *endptr;
    long n;
    if (!json_string_range(start, end, key, text, sizeof(text)))
        return json_long_range(start, end, key, 0);
    n = strtol(text, &endptr, 10);
    return endptr != text && !*endptr ? n : 0;
}

/* The selected object in the current rf.info table, not a cached list and not
 * another remote's slot. */
static int diag_screen_slot(const char *reply, int slot) {
    const char *devices, *end, *p;
    int found = 0, result = DIAG_SLOT_MISSING;
    if (diag_code(reply, "code") != 200) return DIAG_SLOT_INVALID;
    devices = strstr(reply, "\"Devices\"");
    devices = devices ? strchr(devices, '[') : NULL;
    end = devices ? find_matching_json(devices, '[', ']') : NULL;
    if (!devices || !end) return DIAG_SLOT_INVALID;
    for (p = devices + 1; p < end; ) {
        const char *object = strchr(p, '{'), *obj_end;
        long device_slot, equad;
        if (!object || object >= end) return DIAG_SLOT_INVALID;
        obj_end = find_matching_json(object, '{', '}');
        if (!obj_end || obj_end > end) return DIAG_SLOT_INVALID;
        device_slot = diag_range_long(object, obj_end + 1, "DeviceIndex");
        if (device_slot <= 0) return DIAG_SLOT_INVALID;
        if (device_slot == slot) {
            if (found) return DIAG_SLOT_INVALID;
            equad = diag_range_long(object, obj_end + 1, "EquadID");
            if (equad <= 0) return DIAG_SLOT_INVALID;
            found = 1;
            result = equad == 16417 ? DIAG_SLOT_SCREEN : DIAG_SLOT_OTHER;
        }
        p = obj_end + 1;
    }
    return found ? result : DIAG_SLOT_MISSING;
}

static void diag_send_hub_account(int fd, const struct request *req) {
    char rf_reply[4096], command[64], message[256];
    char *reply = NULL, *params = NULL;
    int slot = json_top_int(req->body, "slot", 0);
    int rc, result, top_code, handler_code, status = 200, sent = 0;
    if (json_top_bool(req->body, "confirm", 0) != 1) {
        diag_account_response(fd, "400 Bad Request", slot,
            0, "Sending the hub account needs explicit confirmation with {\"confirm\":true}; nothing was sent.");
        return;
    }
    if (slot < 1 || slot > 6) {
        diag_account_response(fd, "400 Bad Request", slot,
            0, "Give the paired screen remote's radio slot, 1 to 6; nothing was sent.");
        return;
    }
    /* A running capture is not a reason to refuse: the capture only follows
       the log, and the send writes nothing into its file. The check flow puts
       the person in a capture, so refusing here left the conflict with no way
       out in that session. */
    rc = remotes_snapshot(rf_reply, sizeof(rf_reply));
    if (rc == -2) {
        diag_account_response(fd, "409 Conflict", slot,
            0, "A pairing window is open, so the radio slot table was not read; nothing was sent.");
        return;
    }
    if (rc != 0) {
        diag_account_response(fd, "502 Bad Gateway", slot,
            0, "The hub's radio slot table could not be read; nothing was sent.");
        return;
    }
    result = diag_screen_slot(rf_reply, slot);
    if (result == DIAG_SLOT_INVALID) {
        diag_account_response(fd, "502 Bad Gateway", slot,
            0, "The hub's radio slot table was not readable; nothing was sent.");
        return;
    }
    if (result == DIAG_SLOT_MISSING) {
        diag_account_response(fd, "404 Not Found", slot,
            0, "No remote is paired in that slot; nothing was sent.");
        return;
    }
    if (result != DIAG_SLOT_SCREEN) {
        diag_account_response(fd, "409 Conflict", slot,
            0, "The remote in that slot does not have a screen; nothing was sent.");
        return;
    }
    reply = malloc(16384);
    params = malloc(16384);
    if (!reply || !params) {
        if (reply) memset(reply, 0, 16384);
        if (params) memset(params, 0, 16384);
        free(reply);
        free(params);
        diag_account_response(fd, "500 Internal Server Error", slot,
            0, "The hub didn't have enough free memory to read the account safely; nothing was sent.");
        return;
    }
    rc = harmony_hbus_call("setup.account?getProvisionInfo", "{}", reply, 16384);
    if (rc != 0) {
        status = 502;
        snprintf(message, sizeof(message), "The hub's live account data could not be read, so nothing was sent.");
        goto out;
    }
    result = diag_build_provision(reply, params, 16384);
    if (result != DIAG_LIVE_OK) {
        status = result == DIAG_LIVE_MODE || result == DIAG_LIVE_ACCOUNT || result == DIAG_LIVE_REMOTE ? 409 : 502;
        if (result == DIAG_LIVE_MODE)
            snprintf(message, sizeof(message), "The hub's live setup mode is not the number 3, so nothing was sent.");
        else if (result == DIAG_LIVE_ACCOUNT)
            snprintf(message, sizeof(message), "The hub's live account id is missing or ambiguous, so nothing was sent.");
        else if (result == DIAG_LIVE_REMOTE)
            snprintf(message, sizeof(message), "The hub's live active remote id is missing or ambiguous, so nothing was sent.");
        else if (result == DIAG_LIVE_LARGE)
            snprintf(message, sizeof(message), "The hub's live account data is too large to send safely, so nothing was sent.");
        else
            snprintf(message, sizeof(message), "The hub's live account answer was not successful, so nothing was sent.");
        goto out;
    }
    snprintf(command, sizeof(command), "hot.1%d.setup.account?provision", slot);
    rc = hub_ltcp_once(command, params, HUB_LTCP_WAIT_SECONDS, NULL, reply, 16384, 0, 0);
    if (rc == HUB_LTCP_TIMED_OUT) {
        status = 504;
        snprintf(message, sizeof(message), "The account send timed out, so the hub cannot confirm it was sent. Check the remote before retrying.");
        goto out;
    }
    if (rc != 0) {
        status = 502;
        snprintf(message, sizeof(message), "The hub couldn't send the account to the remote, so nothing was confirmed as sent.");
        goto out;
    }
    top_code = diag_code(reply, "code");
    handler_code = -1;
    {
        const char *data = json_top_member(reply, "data");
        if (data && *data == '{') handler_code = diag_code(data, "errorCode");
    }
    if (top_code != 200 || handler_code != 200) {
        status = 502;
        if (top_code < 0 || (top_code == 200 && handler_code < 0))
            snprintf(message, sizeof(message), "The hub couldn't confirm the remote's account reply, so the account was not confirmed as sent.");
        else
            snprintf(message, sizeof(message), "The remote refused the account send (reply code %d), so the hub cannot confirm it was applied.",
                handler_code >= 0 ? handler_code : top_code);
        goto out;
    }
    sent = 1;
    /* The remote has the hub's account now, but on battery or USB its screen
       stays on the conflict until it looks at the hub again. Ask the engine
       for its own statedigest notify (connect.statedigest?update bumps the
       state version and broadcasts connect.stateDigest?notify), which is what
       makes the remote resync without a cradle. */
    rc = harmony_hbus_call("connect.statedigest?update", "{\"digest\":{}}", reply, 16384);
    if (rc == 0 && diag_code(reply, "code") == 200)
        snprintf(message, sizeof(message), "The hub account was sent to the remote in slot %d and the hub asked it to sync again. The remote does that while it is awake and not charging over USB. If it still shows Account Conflict, restart it with a 15-second Off hold.", slot);
    else
        snprintf(message, sizeof(message), "The hub account was sent to the remote in slot %d, but the hub could not ask it to sync again. If it still shows Account Conflict, restart it with a 15-second Off hold.", slot);
out:
    memset(reply, 0, 16384);
    memset(params, 0, 16384);
    free(reply);
    free(params);
    diag_account_response(fd, status == 200 && sent ? "200 OK" :
        status == 404 ? "404 Not Found" : status == 409 ? "409 Conflict" :
        status == 504 ? "504 Gateway Timeout" : status == 500 ? "500 Internal Server Error" :
        "502 Bad Gateway", slot, sent, message);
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
    char extra[96];
    FILE *f;
    if (rdiag_parse_request(req->body, &action, &restart) != 0) {
        diag_send_error(fd, "400 Bad Request",
            "Send {\"action\":\"start\"} or {\"action\":\"stop\"} (and \"restart\": true to start over), {\"action\":\"repair_hub_setup\",\"confirm\":true}, or {\"action\":\"send_hub_account\",\"slot\":N,\"confirm\":true}.");
        return;
    }
    if (action == 4) {
        diag_send_hub_account(fd, req);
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
