/*
 * The broker client: one request over the Unix socket codex_hubd listens on
 * (Phase B of REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  See hub_broker.h for
 * what each result means and which of them allow a fallback.
 */

#include "hub_broker.h"
#include "hub_ltcp.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static long long broker_now_ms(void) { return hub_ltcp_now_ms(); }

static int broker_write_all(int fd, const void *buf, size_t len, long long deadline_ms) {
    size_t sent = 0;
    while (sent < len) {
        struct pollfd pfd;
        long long remaining = deadline_ms - broker_now_ms();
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

static int broker_read_exact(int fd, void *buf, size_t len, long long deadline_ms) {
    size_t got = 0;
    while (got < len) {
        struct pollfd pfd;
        long long remaining = deadline_ms - broker_now_ms();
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

int hub_broker_present(void) {
    struct stat st;
    return stat(HUBD_SOCKET_PATH, &st) == 0;
}

int hub_broker_call(unsigned op, unsigned flags, const char *hub_id,
                    const char *cmd, const char *data, const char *aux,
                    int timeout_ms, int gap_ms, char *out, size_t outlen) {
    struct sockaddr_un addr;
    struct hubd_req_hdr hdr;
    struct hubd_reply_hdr reply_hdr;
    long long deadline, call_deadline;
    size_t hub_id_len, cmd_len, data_len, aux_len, copied = 0, left;
    int fd, rc = HUBD_UNKNOWN;

    if (out && outlen) out[0] = 0;
    hub_id_len = hub_id ? strlen(hub_id) : 0;
    cmd_len = cmd ? strlen(cmd) : 0;
    data_len = data ? strlen(data) : 0;
    aux_len = aux ? strlen(aux) : 0;
    if (hub_id_len > HUBD_MAX_HUB_ID || cmd_len > HUBD_MAX_CMD ||
        data_len > HUBD_MAX_DATA || aux_len > HUBD_MAX_AUX) {
        /* It would not fit the broker's fixed frame: nothing is sent, so the
           caller may still do it in-process. */
        return HUBD_NOT_SENT;
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return HUBD_UNAVAILABLE;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", HUBD_SOCKET_PATH);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return HUBD_UNAVAILABLE;
    }

    if (timeout_ms < 1) timeout_ms = 1;
    /* The lane gets the command's own budget plus the slack Phase A allowed
       for connect and teardown; the client waits a little longer than that,
       so the broker always answers before the client gives up. */
    call_deadline = broker_now_ms() + timeout_ms + HUBD_IPC_SLACK_MS;
    deadline = call_deadline + HUBD_IPC_SLACK_MS;

    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = HUBD_MAGIC;
    hdr.op = op;
    hdr.flags = flags;
    hdr.timeout_ms = (uint32_t)timeout_ms;
    hdr.deadline_ms = (uint64_t)call_deadline;
    hdr.gap_ms = (uint32_t)(gap_ms > 0 ? gap_ms : 0);
    hdr.hub_id_len = (uint32_t)hub_id_len;
    hdr.cmd_len = (uint32_t)cmd_len;
    hdr.data_len = (uint32_t)data_len;
    hdr.aux_len = (uint32_t)aux_len;

    /* Until the whole frame is written the broker cannot act on it, so a
       failure here is still "nothing was sent". */
    if (broker_write_all(fd, &hdr, sizeof(hdr), deadline) != 0 ||
        (hub_id_len && broker_write_all(fd, hub_id, hub_id_len, deadline) != 0) ||
        (cmd_len && broker_write_all(fd, cmd, cmd_len, deadline) != 0) ||
        (data_len && broker_write_all(fd, data, data_len, deadline) != 0) ||
        (aux_len && broker_write_all(fd, aux, aux_len, deadline) != 0)) {
        close(fd);
        return HUBD_NOT_SENT;
    }

    /* From here on the broker may already have put this on the wire. */
    if (broker_read_exact(fd, &reply_hdr, sizeof(reply_hdr), deadline) != 0) {
        close(fd);
        return HUBD_UNKNOWN;
    }
    if (reply_hdr.magic != HUBD_REPLY_MAGIC) {
        close(fd);
        return HUBD_UNKNOWN;
    }
    rc = (int)reply_hdr.status;
    left = reply_hdr.text_len;
    while (left > 0) {
        char chunk[4096];
        size_t want = left < sizeof(chunk) ? left : sizeof(chunk);
        if (broker_read_exact(fd, chunk, want, deadline) != 0) {
            close(fd);
            return HUBD_UNKNOWN;
        }
        if (out && outlen && copied + 1 < outlen) {
            size_t take = outlen - 1 - copied;
            if (take > want) take = want;
            memcpy(out + copied, chunk, take);
            copied += take;
            out[copied] = 0;
        }
        left -= want;
    }
    close(fd);
    return rc;
}

int hub_broker_status(char *out, size_t outlen) {
    return hub_broker_call(HUBD_OP_STATUS, 0, NULL, NULL, NULL, NULL, 2000, 0,
                           out, outlen);
}
