#ifndef HUB_LTCP_H
#define HUB_LTCP_H

/*
 * The LTCP client codex_hal_ltcp and codex_webui share (Phase A of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  One implementation: the helper
 * keeps its behaviour, the web UI calls hal in-process over the same code.
 *
 * Every call has a hard deadline and poll-bounded reads (#288): a timeout is
 * never reported as success.  A call that wrote command bytes and then lost
 * the peer answers HUB_LTCP_UNKNOWN and must never be re-sent by a caller.
 * Buffers are fixed size (the caps codex_hal_ltcp always used), so a request
 * never grows the heap.
 */

#include <stddef.h>

#ifndef HUB_LTCP_PORT
#define HUB_LTCP_PORT 16716
#endif
#define HUB_LTCP_WAIT_SECONDS 8
#define HUB_LTCP_FRAME_SIZE 64
#define HUB_LTCP_MAX_JSON_SIZE 16383
#define HUB_LTCP_MAX_RESPONSE_SIZE 32768
/* One request: the JSON head plus an optional binary tail. */
#define HUB_LTCP_MAX_REQUEST_SIZE 32768

/* Result codes.  codex_hal_ltcp maps them back to its own exit codes. */
#define HUB_LTCP_OK 0
#define HUB_LTCP_CONNECT_FAILED 1 /* nothing was written: safe to retry elsewhere */
#define HUB_LTCP_SEND_FAILED 2    /* command bytes left the socket: outcome unknown */
#define HUB_LTCP_BAD_REPLY 3      /* undecodable reply, or an invalid hex payload */
#define HUB_LTCP_REFUSED 4        /* bthid.report refused: no native HID link */
#define HUB_LTCP_TIMED_OUT 5      /* the deadline fired */
#define HUB_LTCP_UNKNOWN 6        /* the peer dropped after the command went out */
#define HUB_LTCP_TOO_LARGE 7      /* the request does not fit the fixed buffer */

struct hub_ltcp_bufs;

struct hub_ltcp_conn {
    int fd;
    int wrote;           /* a command byte reached the socket */
    size_t last_raw_len; /* bytes read by the last call */
    /* The call's fixed buffers.  NULL uses the shared set every single-
       connection caller (codex_hal_ltcp, a webui child) has always used;
       codex_hubd gives each of its two hal lanes a set of its own so a long
       rf.pairing never shares a buffer with a short call. */
    struct hub_ltcp_bufs *bufs;
};

/* One call's working memory, fixed size.  Only codex_hubd allocates these. */
struct hub_ltcp_bufs {
    unsigned char stream[HUB_LTCP_MAX_REQUEST_SIZE];
    unsigned char read[HUB_LTCP_MAX_RESPONSE_SIZE];
    unsigned char payload[HUB_LTCP_MAX_RESPONSE_SIZE + 1];
    char json[HUB_LTCP_MAX_JSON_SIZE + 1];
    unsigned char binary[HUB_LTCP_MAX_REQUEST_SIZE];
    unsigned char request[HUB_LTCP_MAX_REQUEST_SIZE];
};

/* The bthid guard (flock + cool-down) every bthid.* call takes. Waits for
 * the lock only until deadline_ms (CLOCK_MONOTONIC ms; <= 0 means no wait
 * limit) so a queue of presses cannot hold a request past its deadline
 * (#550, the #288 unbounded-wait pattern). Returns the lock fd, -1 on a
 * hard error (the caller proceeds unguarded, as before), or -2 when the
 * deadline passed while waiting: nothing was sent, so the caller answers
 * HUB_LTCP_TIMED_OUT. */
int hub_ltcp_guard_begin(const char *cmd, long long deadline_ms);
void hub_ltcp_guard_end(int guard_fd, const char *cmd);

/* How long hal may take to answer this command. */
int hub_ltcp_wait_seconds(const char *cmd, int timeout);

/* Connect and say hello.  0 on success; nothing of a command is written. */
int hub_ltcp_open(struct hub_ltcp_conn *conn, int wait_seconds);
void hub_ltcp_close(struct hub_ltcp_conn *conn);

/* One command on an open connection, guarded.  deadline_ms is an absolute
   CLOCK_MONOTONIC deadline in milliseconds. */
int hub_ltcp_call(struct hub_ltcp_conn *conn, const char *cmd, const char *data,
                  int timeout, const char *payload_hex, char *response,
                  size_t response_len, int bin_hex, long long deadline_ms);

/* bthid.report's precondition: the native HID link is up for this address. */
int hub_ltcp_ensure_bthid_report_ready(struct hub_ltcp_conn *conn, const char *data,
                                       int timeout, long long deadline_ms);

/* A whole report sequence (the --seq-file format) on one connection when
   one_connection is set, or one fresh connection per report otherwise (what
   codex_hal_ltcp has always done).  last/sent describe the final state. */
int hub_ltcp_sequence(const char *cmd, const char *data, int timeout,
                      const char *text, int gap_ms, int press_ms, char *last, size_t last_len,
                      int *sent, int one_connection, long long deadline_ms);

/* The same sequence on a connection the caller already opened (codex_hubd's
   lane 2).  Nothing is connected or closed here: a connect failure is the
   caller's to report, so nothing of the sequence is written in that case. */
int hub_ltcp_sequence_conn(struct hub_ltcp_conn *conn, const char *cmd,
                           const char *data, int timeout, const char *text,
                           int gap_ms, int press_ms, char *last, size_t last_len, int *sent,
                           long long deadline_ms);

/* One command on a connection of its own, guarded: the helper's per-call
   behaviour.  deadline_ms is absolute; 0 means "this command's own wait". */
int hub_ltcp_once(const char *cmd, const char *data, int timeout,
                  const char *payload_hex, char *response, size_t response_len,
                  int bin_hex, long long deadline_ms);

/* Monotonic milliseconds, the clock every deadline here uses. */
long long hub_ltcp_now_ms(void);

#endif /* HUB_LTCP_H */
