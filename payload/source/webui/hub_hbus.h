#ifndef HUB_HBUS_H
#define HUB_HBUS_H

/*
 * The engine (HBus) WebSocket client codex_hbus and codex_webui share
 * (Phase A of REVIEW_PERSISTENT_HUB_CONNECTIONS.md).  One implementation:
 * codex_hbus keeps its behaviour, the web UI calls the engine in-process
 * without a shell or a helper exec.
 *
 * Rules every caller inherits:
 *   - every call has a hard deadline and poll-bounded reads (#288); a timeout
 *     is never reported as success;
 *   - a request that put bytes on the wire and then lost the peer, or timed
 *     out, answers HUB_HBUS_UNKNOWN and must never be re-sent;
 *   - only a failure before the request frame went out (connect refused, no
 *     upgrade) is HUB_HBUS_NOT_SENT, which a caller may fall back from.
 */

#include <stddef.h>

#define HUB_HBUS_PORT 8088
#define HUB_HBUS_MAX_PARAMS_BYTES (2 * 1024 * 1024)
#define HUB_HBUS_MAX_RESPONSE_BYTES (2 * 1024 * 1024)
#define HUB_HBUS_RESPONSE_TIMEOUT_MS 95000
#define HUB_HBUS_REQUEST_TIMEOUT_SECONDS 90
#define HUB_HBUS_MAX_RESPONSE_FRAMES 256

#define HUB_HBUS_OK 0
#define HUB_HBUS_NOT_SENT 1 /* nothing of the request reached the socket */
#define HUB_HBUS_UNKNOWN 2  /* the request went out; no matching reply came */

struct hub_hbus_conn {
    int fd;
    int wrote; /* a request byte reached the socket */
};

long long hub_hbus_now_ms(void);

/* The domain the engine's local server accepts from this hub (its discovery
   server's host, or svcs.myharmony.com). */
void hub_hbus_domain(char *out, size_t out_len);

/* codex-<sec>-<usec>-<pid>, the id every request carries. */
void hub_hbus_make_request_id(char *out, size_t out_len);

/* The one text frame a request is: 0 on success, -1 when it does not fit. */
int hub_hbus_build_payload(char *out, size_t out_len, const char *hub_id,
                           const char *cmd, const char *params,
                           const char *request_id);

/* Connect and upgrade.  0 on success, -1 when the connection was refused,
   -2 when the upgrade was refused; nothing of a request is written either
   way, so a caller may still fall back. */
int hub_hbus_open(struct hub_hbus_conn *conn, const char *hub_id);
void hub_hbus_close(struct hub_hbus_conn *conn);

/* One masked text frame (client frames must be masked). */
int hub_hbus_send_text(struct hub_hbus_conn *conn, const char *payload);

/* Read frames until the reply carrying request_id: pings are answered,
 * broadcasts and other ids are skipped, fragments are put back together.
 * out == NULL writes the reply to stdout (codex_hbus); otherwise the head of
 * the reply is copied into out.  deadline_ms is absolute. */
int hub_hbus_recv_reply(struct hub_hbus_conn *conn, const char *request_id,
                        char *out, size_t out_len, long long deadline_ms);

/* Read and throw away whatever the engine has queued for this connection
 * until deadline_ms (absolute): broadcasts, notifications, stale replies.
 * Pings are answered, a close frame or a read error ends the connection.
 * Returns the number of frames discarded, or -1 when the connection is gone.
 * A long-lived connection needs this: without it the engine's broadcasts
 * pile up behind an idle socket and the next request's reply is buried. */
int hub_hbus_drain(struct hub_hbus_conn *conn, long long deadline_ms);

#endif /* HUB_HBUS_H */
