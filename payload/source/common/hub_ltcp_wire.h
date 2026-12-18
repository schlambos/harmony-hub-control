#ifndef HUB_LTCP_WIRE_H
#define HUB_LTCP_WIRE_H

/*
 * The byte-level pieces of the hal LTCP protocol shared by the webui client,
 * the keyboard helper and the USB HID daemon.  No connection state, no
 * allocation for send, no globals.
 */

#include <stddef.h>

#define HUB_LTCP_WIRE_FRAME_SIZE 64
#define HUB_LTCP_WIRE_MAX_JSON_SIZE 16383

/*
 * Connect to hal's loopback LTCP listener and send the 0x06 source byte.
 * timeout_s < 0 leaves SO_RCVTIMEO/SO_SNDTIMEO at the socket defaults.
 * nodelay != 0 sets TCP_NODELAY.  Returns the fd, or -errno.
 */
int hub_ltcp_connect_loopback(const char *addr, int port, int timeout_s,
                              int sndtimeo_s, int nodelay,
                              int *nodelay_errno, int *socket_errno);

/* Network-order integer from a parameter value. */
unsigned long hub_ltcp_read_number(const unsigned char *buf, size_t len);

/* Skip zero padding to the next 64-byte frame boundary, if it is all zero. */
size_t hub_ltcp_skip_frame_padding(const unsigned char *buf, size_t pos, size_t len);

/* Send all bytes with send(); 0 on success, -errno on failure. */
int hub_ltcp_send(int fd, const unsigned char *buf, size_t len);

/*
 * Build one command stream (primary + one secondary packet) into the caller
 * buffer.  *out_len receives the exact byte count, with no frame padding.
 * 0 on success, -E2BIG when it does not fit.
 */
int hub_ltcp_build_command(unsigned char *out, size_t cap,
                           const unsigned char *payload, size_t len,
                           size_t *out_len);

/* Pad a built command to whole 64-byte frames and send it (the standalone
   keyboard helper's historical framing). */
int hub_ltcp_send_framed(int fd, const unsigned char *payload, size_t len);

/*
 * Decode a reply stream into out (caller buffer, NUL-terminated when there is
 * room).  Returns 0 with *have=1 when a complete payload is present, 0 with
 * *have=0 when more bytes are needed, -EBADMSG when malformed.
 */
int hub_ltcp_decode_into(const unsigned char *buf, size_t len,
                         unsigned char *out, size_t out_cap,
                         size_t *out_len, int *have);

/* Decode the --bin-hex text into out.  0 on success, -EINVAL on bad hex. */
int hub_ltcp_parse_hex(const char *hex, unsigned char *out, size_t out_cap,
                       size_t *outlen);

#endif /* HUB_LTCP_WIRE_H */