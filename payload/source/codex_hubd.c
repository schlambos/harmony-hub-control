/*
 * codex_hubd — the engine and hal connection broker (Phase B of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).
 *
 * codex_webui forks a child per HTTP request, so no request child can keep a
 * connection for the next one.  This small long-lived process owns them
 * instead: one engine websocket and two hal LTCP connections, and the request
 * children ask it over a Unix socket in /var/volatile.  That turns ~47
 * short-lived engine websockets a minute into one, and one hal connection per
 * command into one per lane.
 *
 * Three lanes, each its own thread, so nothing head-of-line blocks anything
 * else:
 *
 *   lane 1  engine HBus websocket  ws://127.0.0.1:8088   one outstanding
 *           request, id-matched, broadcasts drained while idle, pings
 *           answered, reconnect with capped exponential backoff;
 *   lane 2  hal LTCP short calls  127.0.0.1:16716        taps, LED, RF info,
 *           BT connect/status and BT report sequences, with the cross-process
 *           bthid flock + cool-down hub_ltcp.c already takes;
 *   lane 3  hal LTCP long calls   rf.pairing (up to 120 s) and ir.cap (up to
 *           20 s), on a connection of their own so a pairing window never
 *           parks a button press.
 *
 * Rules that are not negotiable:
 *   - every request carries a deadline, enforced here and again by the client;
 *   - a timeout is never a success;
 *   - a request whose bytes reached the peer is never re-sent: the answer is
 *     "outcome unknown" and the lane's socket is reset;
 *   - only a failure that provably wrote nothing answers NOT_SENT, which is
 *     the one case the client may fall back from;
 *   - fixed-size buffers, no per-request heap growth, nothing on flash.
 */

#include "hub_ipc.h"
#include "hub_hbus.h"
#include "hub_ltcp.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define HUBD_MAX_CLIENTS 8
#define HUBD_QUEUE_DEPTH 4

#define LANE_ENGINE 0
#define LANE_HAL_SHORT 1
#define LANE_HAL_LONG 2
#define HUBD_LANES 3

#define SLOT_FREE 0
#define SLOT_READING 1
#define SLOT_QUEUED 2
#define SLOT_IN_LANE 3

/* Reconnect backoff: 250 ms, doubling, capped at 4 s.  One attempt per
   request, never a retry of a request that already went out. */
#define HUBD_BACKOFF_BASE_MS 250
#define HUBD_BACKOFF_MAX_MS 4000

struct hubd_slot {
    int state;
    int fd;
    int lane;
    size_t head_got;
    unsigned char head[sizeof(struct hubd_req_hdr) + HUBD_MAX_HUB_ID + HUBD_MAX_CMD];
    struct hubd_req_hdr hdr;
    char hub_id[HUBD_MAX_HUB_ID + 1];
    char cmd[HUBD_MAX_CMD + 1];
    long long deadline_ms;
};

struct hubd_lane {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int queue[HUBD_QUEUE_DEPTH];
    int count;
    int stop;
    /* health, read by the status op */
    int connected;
    int ever_connected;
    unsigned long reconnects;
    unsigned long requests;
    unsigned long not_sent;
    unsigned long unknown;
    unsigned long timeouts;
    unsigned long refused;
    /* reconnect backoff */
    int backoff_attempt;
    long long next_attempt_ms;
    /* the request this lane is working on: fixed, never per request */
    char data[HUBD_MAX_DATA + 1];
    char aux[HUBD_MAX_AUX + 1];
};

static struct hubd_slot slots[HUBD_MAX_CLIENTS];
static struct hubd_lane lanes[HUBD_LANES];
static volatile sig_atomic_t hubd_stop;
static long long hubd_started_ms;

/* Lane 1's own state. */
static struct hub_hbus_conn engine_conn;
static char engine_hub_id[HUBD_MAX_HUB_ID + 1];
static char engine_payload[HUBD_MAX_DATA + 1024];
static char engine_reply[HUB_HBUS_MAX_RESPONSE_BYTES + 1];
static unsigned long engine_request_seq;

/* Lanes 2 and 3: a connection and a buffer set each, so a long call never
   shares memory with a short one. */
static struct hub_ltcp_conn hal_conn[2];
static struct hub_ltcp_bufs hal_bufs[2];
static char hal_reply[2][HUB_LTCP_MAX_RESPONSE_SIZE];

static long long now_ms(void) { return hub_ltcp_now_ms(); }

static void note(const char *what) {
    fprintf(stderr, "codex_hubd: %s\n", what);
    fflush(stderr);
}

/* ------------------------------------------------------------------ */
/* small poll-bounded I/O                                              */
/* ------------------------------------------------------------------ */

static int read_exact(int fd, void *buf, size_t len, long long deadline_ms) {
    size_t got = 0;
    while (got < len) {
        struct pollfd pfd;
        long long remaining = deadline_ms - now_ms();
        ssize_t n;
        if (remaining <= 0) return -1;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        n = poll(&pfd, 1, (int)(remaining > 500 ? 500 : remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) continue;
        n = read(fd, (unsigned char *)buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -1;
        }
        if (n == 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int write_all(int fd, const void *buf, size_t len, long long deadline_ms) {
    size_t sent = 0;
    while (sent < len) {
        struct pollfd pfd;
        long long remaining = deadline_ms - now_ms();
        ssize_t n;
        if (remaining <= 0) return -1;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        n = poll(&pfd, 1, (int)(remaining > 500 ? 500 : remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) continue;
        n = write(fd, (const unsigned char *)buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void reply(int fd, uint32_t status, const char *text) {
    struct hubd_reply_hdr hdr;
    size_t len = text ? strlen(text) : 0;
    if (len > HUBD_MAX_TEXT) len = HUBD_MAX_TEXT;
    hdr.magic = HUBD_REPLY_MAGIC;
    hdr.status = status;
    hdr.text_len = (uint32_t)len;
    hdr.reserved = 0;
    /* A client that has gone away costs one failed write; never block a lane
       on it for long. */
    if (write_all(fd, &hdr, sizeof(hdr), now_ms() + 5000) == 0 && len) {
        write_all(fd, text, len, now_ms() + 5000);
    }
}

/* ------------------------------------------------------------------ */
/* health                                                              */
/* ------------------------------------------------------------------ */

static long rss_kb(void) {
    char line[256];
    FILE *f = fopen("/proc/self/status", "r");
    long kb = 0;
    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "VmRSS:", 6) == 0) {
            kb = strtol(line + 6, NULL, 10);
            break;
        }
    }
    fclose(f);
    return kb;
}

static void lane_json(char *out, size_t outlen, int lane, const char *name) {
    struct hubd_lane *l = &lanes[lane];
    pthread_mutex_lock(&l->lock);
    snprintf(out, outlen,
        "\"%s\":{\"connected\":%s,\"reconnects\":%lu,\"requests\":%lu,"
        "\"notSent\":%lu,\"unknown\":%lu,\"timeouts\":%lu,\"refused\":%lu,"
        "\"queued\":%d}",
        name, l->connected ? "true" : "false", l->reconnects, l->requests,
        l->not_sent, l->unknown, l->timeouts, l->refused, l->count);
    pthread_mutex_unlock(&l->lock);
}

static void status_text(char *out, size_t outlen) {
    char engine[256], shortlane[256], longlane[256];
    lane_json(engine, sizeof(engine), LANE_ENGINE, "engine");
    lane_json(shortlane, sizeof(shortlane), LANE_HAL_SHORT, "halShort");
    lane_json(longlane, sizeof(longlane), LANE_HAL_LONG, "halLong");
    snprintf(out, outlen,
        "{\"pid\":%ld,\"uptimeMs\":%lld,\"rssKb\":%ld,%s,%s,%s}",
        (long)getpid(), now_ms() - hubd_started_ms, rss_kb(),
        engine, shortlane, longlane);
}

/* ------------------------------------------------------------------ */
/* lane bookkeeping                                                    */
/* ------------------------------------------------------------------ */

static void lane_requests(struct hubd_lane *l) {
    pthread_mutex_lock(&l->lock);
    l->requests++;
    pthread_mutex_unlock(&l->lock);
}

static void lane_count(struct hubd_lane *l, int which) {
    pthread_mutex_lock(&l->lock);
    switch (which) {
    case HUBD_NOT_SENT: l->not_sent++; break;
    case HUBD_UNKNOWN: l->unknown++; break;
    case HUBD_TIMED_OUT: l->timeouts++; break;
    default: break;
    }
    pthread_mutex_unlock(&l->lock);
}

static void lane_refused(struct hubd_lane *l) {
    pthread_mutex_lock(&l->lock);
    l->refused++;
    pthread_mutex_unlock(&l->lock);
}

static void lane_backoff(struct hubd_lane *l, int failed) {
    long long delay;
    pthread_mutex_lock(&l->lock);
    if (!failed) {
        l->backoff_attempt = 0;
        l->next_attempt_ms = 0;
        l->connected = 1;
        if (l->ever_connected) l->reconnects++;
        l->ever_connected = 1;
        pthread_mutex_unlock(&l->lock);
        return;
    }
    l->connected = 0;
    delay = (long long)HUBD_BACKOFF_BASE_MS << (l->backoff_attempt > 4 ? 4 : l->backoff_attempt);
    if (delay > HUBD_BACKOFF_MAX_MS) delay = HUBD_BACKOFF_MAX_MS;
    if (l->backoff_attempt < 8) l->backoff_attempt++;
    l->next_attempt_ms = now_ms() + delay;
    pthread_mutex_unlock(&l->lock);
}

static int lane_backed_off(struct hubd_lane *l) {
    long long next;
    pthread_mutex_lock(&l->lock);
    next = l->next_attempt_ms;
    pthread_mutex_unlock(&l->lock);
    return next > now_ms();
}

/* Take the next queued slot for this lane, or -1 after a short tick so the
   lane can look after its idle connection. */
static int lane_next(struct hubd_lane *l) {
    int idx = -1;
    struct timespec ts;
    struct timeval tv;

    pthread_mutex_lock(&l->lock);
    while (!l->count && !l->stop) {
        gettimeofday(&tv, NULL);
        ts.tv_sec = tv.tv_sec;
        ts.tv_nsec = (long)tv.tv_usec * 1000L + 200L * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&l->cond, &l->lock, &ts);
        if (!l->count) break; /* tick: go and look after the connection */
    }
    if (l->count) {
        int i;
        idx = l->queue[0];
        for (i = 1; i < l->count; i++) l->queue[i - 1] = l->queue[i];
        l->count--;
        slots[idx].state = SLOT_IN_LANE;
    }
    if (l->stop) idx = -1;
    pthread_mutex_unlock(&l->lock);
    return idx;
}

static void lane_finish(struct hubd_lane *l, int idx) {
    pthread_mutex_lock(&l->lock);
    if (slots[idx].fd >= 0) close(slots[idx].fd);
    slots[idx].fd = -1;
    slots[idx].state = SLOT_FREE;
    slots[idx].head_got = 0;
    pthread_mutex_unlock(&l->lock);
}

/* The fields the main thread did not read: the request body and its
   auxiliary text.  Fixed buffers, so a request never grows the heap. */
static int lane_read_body(struct hubd_lane *l, struct hubd_slot *slot) {
    long long deadline = slot->deadline_ms > 0 ? slot->deadline_ms : now_ms() + 5000;
    if (slot->hdr.data_len > HUBD_MAX_DATA || slot->hdr.aux_len > HUBD_MAX_AUX) return -1;
    if (slot->hdr.data_len &&
        read_exact(slot->fd, l->data, slot->hdr.data_len, deadline) != 0) return -1;
    l->data[slot->hdr.data_len] = 0;
    if (slot->hdr.aux_len &&
        read_exact(slot->fd, l->aux, slot->hdr.aux_len, deadline) != 0) return -1;
    l->aux[slot->hdr.aux_len] = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* lane 1: the engine websocket                                        */
/* ------------------------------------------------------------------ */

static void engine_close(void) {
    hub_hbus_close(&engine_conn);
    engine_hub_id[0] = 0;
}

/* While nothing is outstanding, keep the connection healthy: the engine
   broadcasts to every client it has, and an idle socket that never reads
   them buries the next reply.  A dropped connection is noticed here instead
   of in the middle of a press. */
static void engine_idle(struct hubd_lane *l) {
    struct pollfd pfd;
    int n;
    if (engine_conn.fd < 0) return;
    pfd.fd = engine_conn.fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    n = poll(&pfd, 1, 0);
    if (n <= 0) return;
    if (hub_hbus_drain(&engine_conn, hub_hbus_now_ms() + 50) < 0) {
        engine_close();
        lane_backoff(l, 1);
    }
}

static void engine_run(struct hubd_lane *l, struct hubd_slot *slot) {
    char request_id[96];
    long long remaining;
    uint32_t status;
    int rc;

    lane_requests(l);
    if (lane_read_body(l, slot) != 0) {
        reply(slot->fd, HUBD_BAD_REQUEST, "");
        lane_count(l, HUBD_NOT_SENT);
        return;
    }
    remaining = slot->deadline_ms - now_ms();
    if (remaining <= 0) {
        reply(slot->fd, HUBD_NOT_SENT, "");
        lane_count(l, HUBD_NOT_SENT);
        return;
    }
    if (engine_conn.fd >= 0 && strcmp(engine_hub_id, slot->hub_id) != 0) {
        /* A different hub id means a different engine: start over. */
        engine_close();
    }
    if (engine_conn.fd < 0) {
        if (lane_backed_off(l)) {
            reply(slot->fd, HUBD_NOT_SENT, "");
            lane_count(l, HUBD_NOT_SENT);
            return;
        }
        if (hub_hbus_open(&engine_conn, slot->hub_id) != 0) {
            engine_close();
            lane_backoff(l, 1);
            reply(slot->fd, HUBD_NOT_SENT, "");
            lane_count(l, HUBD_NOT_SENT);
            return;
        }
        snprintf(engine_hub_id, sizeof(engine_hub_id), "%s", slot->hub_id);
        lane_backoff(l, 0);
    }

    snprintf(request_id, sizeof(request_id), "hubd-%ld-%ld-%lu",
        (long)time(NULL), (long)now_ms(), ++engine_request_seq);
    if (hub_hbus_build_payload(engine_payload, sizeof(engine_payload),
            slot->hub_id, slot->cmd, l->data[0] ? l->data : "{}", request_id) != 0) {
        reply(slot->fd, HUBD_NOT_SENT, "");
        lane_count(l, HUBD_NOT_SENT);
        return;
    }
    if (hub_hbus_send_text(&engine_conn, engine_payload) != 0) {
        status = engine_conn.wrote ? HUBD_UNKNOWN : HUBD_NOT_SENT;
        engine_close();
        lane_backoff(l, 1);
        reply(slot->fd, status, "");
        lane_count(l, (int)status);
        return;
    }
    rc = hub_hbus_recv_reply(&engine_conn, request_id, engine_reply,
                             sizeof(engine_reply),
                             hub_hbus_now_ms() + (slot->deadline_ms - now_ms()));
    if (rc != HUB_HBUS_OK) {
        /* The request went out and no matching reply came: it may or may not
           have been applied.  Never re-send it; reset the lane instead. */
        engine_close();
        lane_backoff(l, 1);
        reply(slot->fd, HUBD_UNKNOWN, "");
        lane_count(l, HUBD_UNKNOWN);
        return;
    }
    reply(slot->fd, HUBD_OK, engine_reply);
}

static void *engine_lane(void *arg) {
    struct hubd_lane *l = (struct hubd_lane *)arg;
    engine_conn.fd = -1;
    for (;;) {
        int idx = lane_next(l);
        if (idx < 0) {
            pthread_mutex_lock(&l->lock);
            if (l->stop) {
                pthread_mutex_unlock(&l->lock);
                break;
            }
            pthread_mutex_unlock(&l->lock);
            engine_idle(l);
            continue;
        }
        engine_run(l, &slots[idx]);
        lane_finish(l, idx);
    }
    engine_close();
    return NULL;
}

/* ------------------------------------------------------------------ */
/* lanes 2 and 3: hal over LTCP                                       */
/* ------------------------------------------------------------------ */

static int hal_is_long(const char *cmd) {
    return strcmp(cmd, "rf.pairing") == 0 || strcmp(cmd, "ir.cap") == 0;
}

static void hal_close(int which) {
    hub_ltcp_close(&hal_conn[which]);
}

/* hal keeps LTCP sockets open and never writes unless asked, so anything
   readable while idle is a late reply for a command that already gave up, or
   a peer that went away.  Either way the safe answer is a clean reset. */
static void hal_idle(struct hubd_lane *l, int which) {
    struct pollfd pfd;
    int n;
    if (hal_conn[which].fd < 0) return;
    pfd.fd = hal_conn[which].fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    n = poll(&pfd, 1, 0);
    if (n <= 0) return;
    hal_close(which);
    lane_backoff(l, 1);
}

static uint32_t hal_status(struct hub_ltcp_conn *conn, int rc) {
    if (rc == HUB_LTCP_OK) return HUBD_OK;
    if (rc == HUB_LTCP_TIMED_OUT) return HUBD_TIMED_OUT;
    if (rc == HUB_LTCP_REFUSED) return HUBD_REFUSED;
    /* Nothing on the wire at all: the caller may fall back.  Anything else
       may already have been applied. */
    if (!conn->wrote) return HUBD_NOT_SENT;
    return HUBD_UNKNOWN;
}

static void hal_run(struct hubd_lane *l, int which, struct hubd_slot *slot) {
    struct hub_ltcp_conn *conn = &hal_conn[which];
    int timeout = (int)slot->hdr.timeout_ms / 1000;
    long long remaining;
    uint32_t status;
    int rc;

    lane_requests(l);
    if (lane_read_body(l, slot) != 0) {
        reply(slot->fd, HUBD_BAD_REQUEST, "");
        lane_count(l, HUBD_NOT_SENT);
        return;
    }
    if (timeout < 1) timeout = 1;
    remaining = slot->deadline_ms - now_ms();
    if (remaining <= 0) {
        reply(slot->fd, HUBD_NOT_SENT, "");
        lane_count(l, HUBD_NOT_SENT);
        return;
    }
    if (conn->fd < 0) {
        if (lane_backed_off(l)) {
            reply(slot->fd, HUBD_NOT_SENT, "");
            lane_count(l, HUBD_NOT_SENT);
            return;
        }
        if (hub_ltcp_open(conn, hub_ltcp_wait_seconds(slot->cmd, timeout)) != 0) {
            hal_close(which);
            lane_backoff(l, 1);
            reply(slot->fd, HUBD_NOT_SENT, "");
            lane_count(l, HUBD_NOT_SENT);
            return;
        }
        conn->bufs = &hal_bufs[which];
        lane_backoff(l, 0);
    }

    if (slot->hdr.op == HUBD_OP_LTCP_SEQ) {
        int sent = 0;
        rc = hub_ltcp_sequence_conn(conn, slot->cmd, l->data[0] ? l->data : "{}",
                                    timeout, l->aux, (int)slot->hdr.gap_ms,
                                    hal_reply[which],
                                    sizeof(hal_reply[which]), &sent,
                                    slot->deadline_ms);
        status = hal_status(conn, rc);
        if (rc == HUB_LTCP_OK) {
            char text[HUB_LTCP_MAX_RESPONSE_SIZE + 64];
            snprintf(text, sizeof(text), "seq_sent=%d last=%s\n", sent,
                     hal_reply[which][0] ? hal_reply[which] : "no response");
            reply(slot->fd, HUBD_OK, text);
            return;
        }
    } else {
        rc = hub_ltcp_call(conn, slot->cmd, l->data[0] ? l->data : "{}", timeout,
                           l->aux[0] ? l->aux : NULL, hal_reply[which],
                           sizeof(hal_reply[which]),
                           (slot->hdr.flags & HUBD_FLAG_BIN_HEX) ? 1 : 0,
                           slot->deadline_ms);
        status = hal_status(conn, rc);
        if (rc == HUB_LTCP_OK) {
            reply(slot->fd, HUBD_OK, hal_reply[which]);
            return;
        }
    }

    if (status == HUBD_REFUSED) lane_refused(l);
    else lane_count(l, (int)status);
    /* A lane that lost its peer, timed out or could not decode a reply is
       wedged for the next caller: reset the socket rather than let it read
       the previous command's leftovers.  A request that never reached the
       wire (too large, bad hex, refused before the report) leaves the
       connection perfectly usable, so it stays open. */
    if (rc != HUB_LTCP_TOO_LARGE && rc != HUB_LTCP_REFUSED &&
        !(rc == HUB_LTCP_BAD_REPLY && !conn->wrote)) {
        hal_close(which);
        lane_backoff(l, 1);
    }
    reply(slot->fd, status, "");
}

static void *hal_lane(void *arg) {
    struct hubd_lane *l = (struct hubd_lane *)arg;
    int which = l == &lanes[LANE_HAL_SHORT] ? 0 : 1;
    hal_conn[which].fd = -1;
    for (;;) {
        int idx = lane_next(l);
        if (idx < 0) {
            pthread_mutex_lock(&l->lock);
            if (l->stop) {
                pthread_mutex_unlock(&l->lock);
                break;
            }
            pthread_mutex_unlock(&l->lock);
            hal_idle(l, which);
            continue;
        }
        hal_run(l, which, &slots[idx]);
        lane_finish(l, idx);
    }
    hal_close(which);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* the accept loop                                                     */
/* ------------------------------------------------------------------ */

static void close_slot(struct hubd_slot *slot) {
    if (slot->fd >= 0) close(slot->fd);
    slot->fd = -1;
    slot->state = SLOT_FREE;
    slot->head_got = 0;
}

/* Remove a queued slot from its lane's queue; the caller answers it. */
static int lane_drop(struct hubd_lane *l, int idx) {
    int i, found = 0;
    pthread_mutex_lock(&l->lock);
    for (i = 0; i < l->count; i++) {
        if (l->queue[i] == idx) {
            int j;
            for (j = i + 1; j < l->count; j++) l->queue[j - 1] = l->queue[j];
            l->count--;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&l->lock);
    return found;
}

static int head_complete(struct hubd_slot *slot, size_t *need) {
    const struct hubd_req_hdr *hdr = (const struct hubd_req_hdr *)slot->head;
    if (slot->head_got < sizeof(*hdr)) {
        *need = sizeof(*hdr);
        return 0;
    }
    if (hdr->magic != HUBD_MAGIC || hdr->hub_id_len > HUBD_MAX_HUB_ID ||
        hdr->cmd_len > HUBD_MAX_CMD || hdr->data_len > HUBD_MAX_DATA ||
        hdr->aux_len > HUBD_MAX_AUX) {
        *need = 0;
        return -1;
    }
    *need = sizeof(*hdr) + hdr->hub_id_len + hdr->cmd_len;
    return slot->head_got >= *need ? 1 : 0;
}

static void route(struct hubd_slot *slot, int idx) {
    struct hubd_req_hdr *hdr = &slot->hdr;
    struct hubd_lane *l;
    int lane;

    memcpy(hdr, slot->head, sizeof(*hdr));
    memcpy(slot->hub_id, slot->head + sizeof(*hdr), hdr->hub_id_len);
    slot->hub_id[hdr->hub_id_len] = 0;
    memcpy(slot->cmd, slot->head + sizeof(*hdr) + hdr->hub_id_len, hdr->cmd_len);
    slot->cmd[hdr->cmd_len] = 0;

    if (hdr->op == HUBD_OP_STATUS) {
        char text[1024];
        status_text(text, sizeof(text));
        reply(slot->fd, HUBD_OK, text);
        close_slot(slot);
        return;
    }
    if (hdr->op != HUBD_OP_HBUS && hdr->op != HUBD_OP_LTCP &&
        hdr->op != HUBD_OP_LTCP_SEQ) {
        reply(slot->fd, HUBD_BAD_REQUEST, "");
        close_slot(slot);
        return;
    }
    if (hdr->op == HUBD_OP_HBUS) {
        lane = LANE_ENGINE;
    } else {
        lane = hal_is_long(slot->cmd) ? LANE_HAL_LONG : LANE_HAL_SHORT;
    }
    l = &lanes[lane];
    slot->lane = lane;
    slot->deadline_ms = hdr->deadline_ms
        ? (long long)hdr->deadline_ms
        : now_ms() + (long long)hdr->timeout_ms + HUBD_IPC_SLACK_MS;

    pthread_mutex_lock(&l->lock);
    if (l->count >= HUBD_QUEUE_DEPTH) {
        pthread_mutex_unlock(&l->lock);
        /* Nothing was sent: the client may fall back to Phase A. */
        reply(slot->fd, HUBD_BUSY, "");
        close_slot(slot);
        return;
    }
    l->queue[l->count++] = idx;
    slot->state = SLOT_QUEUED;
    pthread_cond_signal(&l->cond);
    pthread_mutex_unlock(&l->lock);
}

static void accept_client(int listen_fd) {
    int fd = accept(listen_fd, NULL, NULL);
    int i;
    if (fd < 0) return;
    for (i = 0; i < HUBD_MAX_CLIENTS; i++) {
        if (slots[i].state == SLOT_FREE) {
            slots[i].fd = fd;
            slots[i].state = SLOT_READING;
            slots[i].head_got = 0;
            slots[i].deadline_ms = now_ms() + 5000;
            return;
        }
    }
    reply(fd, HUBD_BUSY, "");
    close(fd);
}

static void read_client(int idx) {
    struct hubd_slot *slot = &slots[idx];
    size_t need = sizeof(struct hubd_req_hdr);
    int done = head_complete(slot, &need);
    ssize_t n;

    if (done < 0) {
        reply(slot->fd, HUBD_BAD_REQUEST, "");
        close_slot(slot);
        return;
    }
    if (done > 0) {
        route(slot, idx);
        return;
    }
    n = read(slot->fd, slot->head + slot->head_got, need - slot->head_got);
    if (n < 0) {
        if (errno == EINTR || errno == EAGAIN) return;
        close_slot(slot);
        return;
    }
    if (n == 0) {
        close_slot(slot);
        return;
    }
    slot->head_got += (size_t)n;
    if (head_complete(slot, &need) > 0) route(slot, idx);
    else if (head_complete(slot, &need) < 0) {
        reply(slot->fd, HUBD_BAD_REQUEST, "");
        close_slot(slot);
    }
}

/* A queued request whose deadline passed was never written anywhere: answer
   NOT_SENT so the client can fall back instead of waiting for a lane that
   is busy with something else. */
static void expire_queued(void) {
    long long now = now_ms();
    int i;
    for (i = 0; i < HUBD_MAX_CLIENTS; i++) {
        struct hubd_slot *slot = &slots[i];
        if (slot->deadline_ms <= 0 || now < slot->deadline_ms) continue;
        if (slot->state == SLOT_READING) {
            /* A client that never finished its frame: nothing was sent. */
            close_slot(slot);
            continue;
        }
        if (slot->state != SLOT_QUEUED) continue;
        if (!lane_drop(&lanes[slot->lane], i)) continue;
        reply(slot->fd, HUBD_NOT_SENT, "");
        close_slot(slot);
    }
}

static int listen_socket(const char *path) {
    struct sockaddr_un addr;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        /* A live broker owns the socket; a stale one from a crash does not. */
        int probe = socket(AF_UNIX, SOCK_STREAM, 0);
        int alive = 0;
        if (probe >= 0) {
            alive = connect(probe, (struct sockaddr *)&addr, sizeof(addr)) == 0;
            close(probe);
        }
        if (alive) {
            close(fd);
            return -2;
        }
        unlink(path);
        if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            close(fd);
            return -1;
        }
    }
    chmod(path, 0600);
    if (listen(fd, HUBD_MAX_CLIENTS) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void on_signal(int sig) {
    (void)sig;
    hubd_stop = 1;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : HUBD_SOCKET_PATH;
    struct sigaction sa;
    pthread_attr_t attr;
    pthread_t threads[HUBD_LANES];
    int listen_fd, i;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    hubd_started_ms = now_ms();
    for (i = 0; i < HUBD_MAX_CLIENTS; i++) {
        slots[i].state = SLOT_FREE;
        slots[i].fd = -1;
    }
    for (i = 0; i < HUBD_LANES; i++) {
        pthread_mutex_init(&lanes[i].lock, NULL);
        pthread_cond_init(&lanes[i].cond, NULL);
    }

    listen_fd = listen_socket(path);
    if (listen_fd == -2) {
        note("another codex_hubd already owns the socket");
        return 1;
    }
    if (listen_fd < 0) {
        note("could not bind the broker socket");
        return 1;
    }

    pthread_attr_init(&attr);
    /* Small stacks: the lanes keep their buffers in static memory. */
    pthread_attr_setstacksize(&attr, 256 * 1024);
    pthread_create(&threads[LANE_ENGINE], &attr, engine_lane, &lanes[LANE_ENGINE]);
    pthread_create(&threads[LANE_HAL_SHORT], &attr, hal_lane, &lanes[LANE_HAL_SHORT]);
    pthread_create(&threads[LANE_HAL_LONG], &attr, hal_lane, &lanes[LANE_HAL_LONG]);
    pthread_attr_destroy(&attr);

    while (!hubd_stop) {
        struct pollfd pfds[HUBD_MAX_CLIENTS + 1];
        int map[HUBD_MAX_CLIENTS + 1];
        int n = 0, rc;
        long long wait_ms = 250;

        pfds[n].fd = listen_fd;
        pfds[n].events = POLLIN;
        pfds[n].revents = 0;
        map[n++] = -1;
        for (i = 0; i < HUBD_MAX_CLIENTS; i++) {
            if (slots[i].state != SLOT_READING) continue;
            pfds[n].fd = slots[i].fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            map[n++] = i;
            if (slots[i].deadline_ms > 0) {
                long long left = slots[i].deadline_ms - now_ms();
                if (left < wait_ms) wait_ms = left > 0 ? left : 0;
            }
        }
        rc = poll(pfds, (nfds_t)n, (int)wait_ms);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (i = 0; i < n; i++) {
            if (!pfds[i].revents) continue;
            if (map[i] < 0) accept_client(listen_fd);
            else read_client(map[i]);
        }
        expire_queued();
    }

    for (i = 0; i < HUBD_LANES; i++) {
        pthread_mutex_lock(&lanes[i].lock);
        lanes[i].stop = 1;
        pthread_cond_broadcast(&lanes[i].cond);
        pthread_mutex_unlock(&lanes[i].lock);
    }
    for (i = 0; i < HUBD_LANES; i++) pthread_join(threads[i], NULL);
    close(listen_fd);
    unlink(path);
    return 0;
}
