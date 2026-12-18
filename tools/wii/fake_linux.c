/* Automatic fake radio for wii_worker IPC tests. Implements wii_linux_ops()
 * without any Bluetooth headers, sockets, adapter or host files. */
#define _GNU_SOURCE
#include "wii_radio_internal.h"

#include <stdio.h>
#include <string.h>

#ifdef WII_FAKE_JAIL_CHECK
#include <unistd.h>
#endif
#ifdef WII_FAKE_REQUIRE_RO_SDP
#include <sys/mount.h>
#include <sys/statfs.h>
#endif

#define OPCODE(ogf, ocf) ((uint16_t)((ogf) << 10 | (ocf)))
#define LINK(op) OPCODE(1, op)
#define HOST(op) OPCODE(3, op)

static int fake_power_on = 1;
static int next_fd = 100;
static unsigned char disconnect_reason;

static void put_le16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static void inject(struct wii_radio *radio, unsigned event,
                   const unsigned char *payload, size_t len)
{
    unsigned char packet[300];
    packet[0] = 4;
    packet[1] = (unsigned char)event;
    packet[2] = (unsigned char)len;
    memcpy(packet + 3, payload, len);
    (void)wii_radio_hci_packet(radio, packet, len + 3);
}

static void complete_command(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    uint16_t opcode = s->pending_opcode;
    if (!opcode) return;
    unsigned char response[WII_CMD_RETURN_CAP];
    size_t len = 1;
    memset(response, 0, sizeof(response));
    if (opcode == HOST(0x0023)) {
        response[1] = 0x11; response[2] = 0x22; response[3] = 0x33; len = 4;
    } else if (opcode == HOST(0x0019)) {
        response[1] = 2; len = 2;
    } else if (opcode == HOST(0x0055)) {
        response[1] = 1; len = 2;
    } else if (opcode == HOST(0x0014)) {
        memcpy(response + 1, "Hub", 3); len = 4;
    } else if (opcode == HOST(0x0051)) {
        for (size_t i = 0; i < WII_EIR_SIZE; i++) response[2 + i] = (unsigned char)i;
        len = 2 + WII_EIR_SIZE;
    } else if (opcode == HOST(0x0039)) {
        response[1] = 1; response[2] = 0x33; response[3] = 0x8b; response[4] = 0x9e; len = 5;
    } else if (opcode == HOST(0x0011)) {
        response[1] = 1; len = 2;
    } else if (opcode == HOST(0x0012)) {
        len = 3;
    }
    unsigned char packet[WII_CMD_RETURN_CAP + 6];
    packet[0] = 4; packet[1] = 0x0e; packet[2] = (unsigned char)(len + 3);
    packet[3] = 1; put_le16(packet + 4, opcode);
    memcpy(packet + 6, response, len);
    (void)wii_radio_hci_packet(radio, packet, len + 6);
}

static void connection_complete(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    unsigned char payload[13];
    memset(payload, 0, sizeof(payload));
    put_le16(payload + 1, 0x42);
    memcpy(payload + 3, s->address, 6);
    payload[9] = 1;
    inject(radio, 0x03, payload, sizeof(payload));
}

static void disconnected(struct wii_radio *radio)
{
    unsigned char payload[4];
    payload[0] = 0; put_le16(payload + 1, 0x42); payload[3] = disconnect_reason;
    inject(radio, 0x05, payload, sizeof(payload));
}

static int fake_open(struct wii_radio *radio, unsigned char local[6],
                     uint32_t *flags, char *error, size_t error_cap)
{
    struct wii_radio_state *s = wii_state(radio);
    char text[WII_ADDRESS_TEXT_SIZE];
    wii_address_format(s->address, text);
    if (!strcmp(text, "00:00:00:00:00:01")) {
        snprintf(error, error_cap, "No Bluetooth adapter is available.");
        return -1;
    }
    if (!strcmp(text, "00:00:00:00:00:02")) {
        snprintf(error, error_cap, "The Bluetooth radio is busy.");
        return -1;
    }
#ifdef WII_FAKE_JAIL_CHECK
    if (access("/proc", F_OK) == 0 || access("/dev", F_OK) == 0) {
        snprintf(error, error_cap, "The worker jail exposed /proc or /dev.");
        return -1;
    }
#endif
    for (size_t i = 0; i < 6; i++) local[i] = (unsigned char)(0xa0 + i);
    *flags = 5;
    return next_fd++;
}

static int fake_command(struct wii_radio *radio, uint16_t opcode,
                        const unsigned char *params, unsigned char params_len)
{
    (void)radio;
    if (opcode == LINK(0x0006) && params_len == 3) disconnect_reason = params[2];
    return 0;
}

static int fake_poll(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->pending_opcode) {
        complete_command(radio);
        return 0;
    }
    if (!s->active || s->phase != WII_PH_RUN) return 0;

    if (s->operation == WII_OP_PAIR) {
        if (!s->found) {
            unsigned char inquiry[15] = {1};
            static const unsigned char wii[6] = {0x33, 0x22, 0x11, 0xcc, 0xbb, 0xaa};
            memcpy(s->address, wii, 6);
            memcpy(inquiry + 1, wii, 6);
            inquiry[7] = 1;
            inquiry[10] = 0x48; inquiry[11] = 0x04;
            inject(radio, 0x02, inquiry, sizeof(inquiry));
            unsigned char request[10];
            memcpy(request, wii, 6);
            request[6] = 0x48; request[7] = 0x04; request[8] = 0; request[9] = 1;
            inject(radio, 0x04, request, sizeof(request));
            connection_complete(radio);
            fake_power_on = 1;
        }
        if (s->connected && !s->key_seen) {
            unsigned char notify[23];
            memcpy(notify, s->address, 6);
            for (size_t i = 0; i < 16; i++) notify[6 + i] = (unsigned char)(0x80 + i);
            notify[22] = 4;
            inject(radio, 0x18, notify, sizeof(notify));
            unsigned char auth[3] = {0};
            put_le16(auth + 1, 0x42);
            inject(radio, 0x06, auth, sizeof(auth));
            s->grace_deadline = s->now;
        }
        if (s->disconnect_pending) disconnected(radio);
        return 0;
    }

    if (s->connect_pending) {
        connection_complete(radio);
        return 0;
    }
    if (s->connected && s->operation == WII_OP_STATE) {
        s->activity_seen = fake_power_on;
        s->phase_deadline = s->now;
    } else if (s->connected &&
               ((s->operation == WII_OP_ON || s->operation == WII_OP_OFF) && s->pass == 0)) {
        s->activity_seen = fake_power_on;
        s->phase_deadline = s->now;
    } else if (s->connected &&
               (s->operation == WII_OP_TOGGLE ||
                ((s->operation == WII_OP_ON || s->operation == WII_OP_OFF) && s->pass == 1))) {
        if (s->ctrl_sock < 0) wii_radio_channel_accept(radio, WII_CHANNEL_CTRL, next_fd++);
        if (s->data_sock < 0) wii_radio_channel_accept(radio, WII_CHANNEL_DATA, next_fd++);
        s->grace_deadline = s->now;
    }
    if (s->disconnect_pending) {
        unsigned char reason = disconnect_reason;
        disconnected(radio);
        if (reason == 0x15) {
            if (s->operation == WII_OP_ON) fake_power_on = 1;
            else if (s->operation == WII_OP_OFF) fake_power_on = 0;
            else if (s->operation == WII_OP_TOGGLE) fake_power_on = !fake_power_on;
        }
    }
    return 0;
}

static int fake_listen(struct wii_radio *radio, uint16_t psm)
{
    (void)radio;
    return psm == 1 ? -1 : next_fd++;
}

static int fake_accept(struct wii_radio *radio, int listener)
{
    (void)radio; (void)listener;
    return -1;
}

static int fake_connect(struct wii_radio *radio, const unsigned char address[6],
                        uint16_t psm, int *pending)
{
    (void)radio; (void)address; (void)psm;
    *pending = 0;
    return -1;
}

static int fake_sdpd(struct wii_radio *radio, uint32_t *handle,
                     char *error, size_t error_cap)
{
    (void)radio;
#ifdef WII_FAKE_REQUIRE_RO_SDP
    struct statfs st;
    if (statfs("/var/run/sdp", &st) < 0 || !(st.f_flags & MS_RDONLY)) {
        snprintf(error, error_cap, "The SDP socket is not a read-only jail mount.");
        return -1;
    }
#else
    (void)error; (void)error_cap;
#endif
    *handle = 0x10000;
    return next_fd++;
}

static int fake_write(struct wii_radio *radio, int fd,
                      const unsigned char *data, size_t len)
{
    (void)radio; (void)fd; (void)data; (void)len;
    return 0;
}

static void fake_close(struct wii_radio *radio, int fd)
{
    (void)radio; (void)fd;
}

static const struct wii_radio_ops ops = {
    .open = fake_open,
    .command = fake_command,
    .poll = fake_poll,
    .listen = fake_listen,
    .accept_channel = fake_accept,
    .connect_start = fake_connect,
    .sdpd_register = fake_sdpd,
    .write_channel = fake_write,
    .close_fd = fake_close,
};

const struct wii_radio_ops *wii_linux_ops(void)
{
    return &ops;
}
