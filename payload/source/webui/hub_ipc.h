#ifndef HUB_IPC_H
#define HUB_IPC_H

/*
 * The wire between a codex_webui request child and codex_hubd, the broker
 * that owns the hub's long-lived engine and hal connections (Phase B of
 * REVIEW_PERSISTENT_HUB_CONNECTIONS.md).
 *
 * One request per connection, then the connection closes.  The client writes
 * a fixed header followed by four length-prefixed fields; the broker answers
 * with a fixed header and one text blob.  Everything is host byte order: both
 * ends are the same binary family on the same machine.
 *
 * The rules the protocol exists to keep (#288 and §2.7):
 *
 *   - every request carries a deadline; the broker enforces it lane-side and
 *     the client enforces it again over the socket, so a dead or wedged
 *     broker fails a request instead of parking the UI;
 *   - a timeout is never a success;
 *   - HUBD_NOT_SENT means "nothing of this request reached the engine or hal
 *     socket": the client may fall back to Phase A's in-process client;
 *   - HUBD_UNKNOWN and HUBD_TIMED_OUT mean the request may already have been
 *     applied: the client must never replay it.
 */

#include <stddef.h>
#include <stdint.h>

#ifndef HUBD_SOCKET_PATH
#define HUBD_SOCKET_PATH "/var/volatile/codex-hubd.sock"
#endif

#define HUBD_MAGIC 0x48424431u /* "HBD1" */
#define HUBD_REPLY_MAGIC 0x31444248u

/* Operations. */
#define HUBD_OP_HBUS 1     /* one engine request over the HBus websocket */
#define HUBD_OP_LTCP 2     /* one hal command */
#define HUBD_OP_LTCP_SEQ 3 /* a whole bthid.report-style sequence */
#define HUBD_OP_STATUS 4   /* broker health, answered without a lane */

#define HUBD_FLAG_BIN_HEX 1u

/* Results.  Mirrors HUB_LTCP_* / HUB_HBUS_* closely enough to map. */
#define HUBD_OK 0
#define HUBD_NOT_SENT 1     /* nothing reached the peer: safe to fall back */
#define HUBD_UNKNOWN 2      /* may or may not have been applied: never replay */
#define HUBD_TIMED_OUT 3    /* the deadline fired after the request went out */
#define HUBD_BUSY 4         /* the lane's queue is full: nothing was sent */
#define HUBD_BAD_REQUEST 5  /* malformed frame: nothing was sent */
#define HUBD_UNAVAILABLE 6  /* client side only: no broker socket */
#define HUBD_REFUSED 7      /* bthid.report refused: no native HID link */

/* Field caps.  Fixed sizes: a request never grows the broker's heap. */
#define HUBD_MAX_HUB_ID 64
#define HUBD_MAX_CMD 160
#define HUBD_MAX_DATA 16384
#define HUBD_MAX_AUX 65536
#define HUBD_MAX_TEXT (2 * 1024 * 1024)

/* How long a client waits past its own deadline for the broker to answer. */
#define HUBD_IPC_SLACK_MS 3000

struct hubd_req_hdr {
    uint32_t magic;
    uint32_t op;
    uint32_t flags;
    uint32_t timeout_ms;  /* the command's own budget */
    /* Absolute CLOCK_MONOTONIC ms; 0 = derive it.  64-bit: a 32-bit ms
       timestamp wraps at 49.7 days of uptime, after which every deadline
       would read as already expired.  Sits at offset 16, 8-aligned. */
    uint64_t deadline_ms;
    uint32_t gap_ms;      /* HUBD_OP_LTCP_SEQ only: pause between lines */
    uint32_t hub_id_len;
    uint32_t cmd_len;
    uint32_t data_len;
    uint32_t aux_len;
    uint32_t press_ms;    /* HUBD_OP_LTCP_SEQ only: press/release pause (0 = default); keeps sizeof at 48 */
};

struct hubd_reply_hdr {
    uint32_t magic;
    uint32_t status;
    uint32_t text_len;
    uint32_t reserved;
};

#endif /* HUB_IPC_H */
