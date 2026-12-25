#ifndef WEBUI_HUB_BROKER_H
#define WEBUI_HUB_BROKER_H

/*
 * The client half of the broker (Phase B of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md): a codex_webui request child asks
 * codex_hubd to make one engine or hal call over the connections the broker
 * keeps open, instead of opening a connection of its own.
 *
 * What the caller gets back is one of the HUBD_* results from hub_ipc.h, and
 * only two of them allow a fallback to Phase A's in-process client:
 *
 *   HUBD_UNAVAILABLE / HUBD_NOT_SENT / HUBD_BUSY / HUBD_BAD_REQUEST
 *       nothing of this request reached the engine or hal socket, so doing
 *       it in-process cannot double-send anything;
 *   HUBD_UNKNOWN / HUBD_TIMED_OUT / HUBD_REFUSED
 *       the request went out (or the broker died after taking it): it may or
 *       may not have been applied, and must never be re-sent.
 *
 * The client enforces its own deadline over the socket, so a broker that
 * stops answering fails the request instead of parking the web UI (#288).
 */

#include "hub_ipc.h"

#include <stddef.h>

/* One call through the broker.  hub_id is only used by HUBD_OP_HBUS; aux is
 * the hex payload for HUBD_OP_LTCP and the sequence text for
 * HUBD_OP_LTCP_SEQ.  timeout_ms is the command's own budget; the client
 * waits that plus HUBD_IPC_SLACK_MS for the broker to answer.  The reply text
 * is copied into out (truncated, always NUL-terminated). */
int hub_broker_call(unsigned op, unsigned flags, const char *hub_id,
                    const char *cmd, const char *data, const char *aux,
                    int timeout_ms, int gap_ms, int press_ms, char *out, size_t outlen);

/* The broker's health as JSON, or HUBD_UNAVAILABLE when it is not running. */
int hub_broker_status(char *out, size_t outlen);

/* 1 when the broker's socket is there (it may still refuse a connection). */
int hub_broker_present(void);

#endif /* WEBUI_HUB_BROKER_H */
