/* Linux Bluetooth transport for the Wii plugin's radio capability.
 *
 * Credit: mohnen, PR #608, and the SDP/HID reference projects named in
 * wii_tables.c. This is the jail-safe transport: raw HCI and L2CAP sockets,
 * HCIGETDEVINFO instead of sysfs, HCI commands instead of hciconfig, and only
 * bluetoothd's /var/run/sdp socket (bind-mounted by the supervisor).
 */
#define _GNU_SOURCE
#include "wii_radio_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif

#define BTPROTO_L2CAP 0
#define BTPROTO_HCI 1
#define SOL_HCI 0
#define HCI_DATA_DIR 1
#define HCI_FILTER 2
#define HCI_CHANNEL_RAW 0
#define HCI_COMMAND_PKT 0x01
#define HCI_EVENT_PKT 0x04
#define HCI_UP_FLAG 0x1u
#define HCI_RUNNING_FLAG 0x4u
#define HCIGETDEVINFO _IOR('H', 211, int)

#define EVT_INQUIRY_COMPLETE 0x01
#define EVT_INQUIRY_RESULT 0x02
#define EVT_CONN_COMPLETE 0x03
#define EVT_CONN_REQUEST 0x04
#define EVT_DISCONN_COMPLETE 0x05
#define EVT_AUTH_COMPLETE 0x06
#define EVT_ENCRYPTION_CHANGE 0x08
#define EVT_CMD_COMPLETE 0x0e
#define EVT_CMD_STATUS 0x0f
#define EVT_ROLE_CHANGE 0x12
#define EVT_MODE_CHANGE 0x14
#define EVT_PIN_CODE_REQUEST 0x16
#define EVT_LINK_KEY_REQUEST 0x17
#define EVT_LINK_KEY_NOTIFY 0x18
#define EVT_INQUIRY_RESULT_RSSI 0x22
#define EVT_EXTENDED_INQUIRY_RESULT 0x2f
#define EVT_IO_CAP_REQUEST 0x31
#define EVT_IO_CAP_RESPONSE 0x32
#define EVT_USER_CONFIRM_REQUEST 0x33
#define EVT_SIMPLE_PAIRING_COMPLETE 0x36

struct sockaddr_hci_local {
    sa_family_t family;
    unsigned short dev;
    unsigned short channel;
};

struct sockaddr_l2_local {
    sa_family_t family;
    unsigned short psm;
    unsigned char bdaddr[6];
    unsigned short cid;
    unsigned char bdaddr_type;
};

struct hci_filter_local {
    uint32_t type_mask;
    uint32_t event_mask[2];
    uint16_t opcode;
};

struct hci_dev_stats_local {
    uint32_t err_rx, err_tx, cmd_tx, evt_rx, acl_tx, acl_rx;
    uint32_t sco_tx, sco_rx, byte_rx, byte_tx;
};

/* Exact BlueZ/Linux hci_dev_info layout (92 bytes with natural o32/x86_64
 * alignment). No kernel data is written beyond this structure. */
struct hci_dev_info_local {
    uint16_t dev_id;
    char name[8];
    unsigned char bdaddr[6];
    uint32_t flags;
    uint8_t type;
    uint8_t features[8];
    uint32_t pkt_type;
    uint32_t link_policy;
    uint32_t link_mode;
    uint16_t acl_mtu, acl_pkts, sco_mtu, sco_pkts;
    struct hci_dev_stats_local stat;
};

typedef char hci_dev_info_must_match_kernel[
    sizeof(struct hci_dev_info_local) == 92 ? 1 : -1];

static void put_le16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static uint16_t cpu_le16(uint16_t value)
{
    union { uint16_t u; unsigned char b[2]; } converted;
    converted.b[0] = (unsigned char)value;
    converted.b[1] = (unsigned char)(value >> 8);
    return converted.u;
}

static void filter_event(struct hci_filter_local *filter, unsigned event)
{
    if (event < 64) filter->event_mask[event >> 5] |= (uint32_t)1U << (event & 31);
}

static int nonblock(int fd)
{
    return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

static int linux_open(struct wii_radio *radio, unsigned char local_address[6],
                      uint32_t *adapter_flags, char *error, size_t error_cap)
{
    (void)radio;
    int fd = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
    if (fd < 0) {
        snprintf(error, error_cap, "No Bluetooth adapter is available, or the plugin lacks radio access: %s",
                 strerror(errno));
        return -1;
    }
    struct hci_dev_info_local info;
    memset(&info, 0, sizeof(info));
    info.dev_id = 0;
    if (ioctl(fd, HCIGETDEVINFO, &info) < 0) {
        snprintf(error, error_cap, "No Bluetooth adapter is available: %s", strerror(errno));
        close(fd);
        return -1;
    }
    if (!(info.flags & HCI_UP_FLAG)) {
        snprintf(error, error_cap, "The Bluetooth radio is off. Turn it on and try again.");
        close(fd);
        return -1;
    }
    if (!(info.flags & HCI_RUNNING_FLAG)) {
        snprintf(error, error_cap, "The Bluetooth radio is still starting. Try again in a moment.");
        close(fd);
        return -1;
    }
    memcpy(local_address, info.bdaddr, 6);
    *adapter_flags = info.flags;

    struct hci_filter_local filter;
    memset(&filter, 0, sizeof(filter));
    filter.type_mask = ((uint32_t)1U << HCI_EVENT_PKT) | ((uint32_t)1U << HCI_COMMAND_PKT);
    static const unsigned char events[] = {
        EVT_INQUIRY_COMPLETE, EVT_INQUIRY_RESULT, EVT_CONN_COMPLETE, EVT_CONN_REQUEST,
        EVT_DISCONN_COMPLETE, EVT_AUTH_COMPLETE, EVT_ENCRYPTION_CHANGE, EVT_CMD_COMPLETE,
        EVT_CMD_STATUS, EVT_ROLE_CHANGE, EVT_MODE_CHANGE, EVT_PIN_CODE_REQUEST,
        EVT_LINK_KEY_REQUEST, EVT_LINK_KEY_NOTIFY, EVT_INQUIRY_RESULT_RSSI,
        EVT_EXTENDED_INQUIRY_RESULT, EVT_IO_CAP_REQUEST, EVT_IO_CAP_RESPONSE,
        EVT_USER_CONFIRM_REQUEST, EVT_SIMPLE_PAIRING_COMPLETE
    };
    for (size_t i = 0; i < sizeof(events); i++) filter_event(&filter, events[i]);
    if (setsockopt(fd, SOL_HCI, HCI_FILTER, &filter, sizeof(filter)) < 0) {
        snprintf(error, error_cap, "Could not configure Bluetooth events: %s", strerror(errno));
        close(fd);
        return -1;
    }
    int direction = 1;
    (void)setsockopt(fd, SOL_HCI, HCI_DATA_DIR, &direction, sizeof(direction));

    struct sockaddr_hci_local address;
    memset(&address, 0, sizeof(address));
    address.family = AF_BLUETOOTH;
    address.dev = 0;
    address.channel = HCI_CHANNEL_RAW;
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        if (errno == EBUSY)
            snprintf(error, error_cap, "The Bluetooth radio is busy. Close other Bluetooth setup and try again.");
        else
            snprintf(error, error_cap, "Could not open the Bluetooth radio: %s", strerror(errno));
        close(fd);
        return -1;
    }
    if (nonblock(fd) < 0) {
        snprintf(error, error_cap, "Could not configure the Bluetooth radio: %s", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int linux_command(struct wii_radio *radio, uint16_t opcode,
                         const unsigned char *params, unsigned char params_len)
{
    struct wii_radio_state *s = wii_state(radio);
    unsigned char command[260];
    command[0] = HCI_COMMAND_PKT;
    put_le16(command + 1, opcode);
    command[3] = params_len;
    if (params_len && params) memcpy(command + 4, params, params_len);
    ssize_t written;
    do {
        written = write(s->fd, command, (size_t)params_len + 4);
    } while (written < 0 && errno == EINTR);
    return written == (ssize_t)params_len + 4 ? 0 : -1;
}

static int linux_listen(struct wii_radio *radio, uint16_t psm)
{
    (void)radio;
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (fd < 0) return -1;
    (void)nonblock(fd);
    struct sockaddr_l2_local address;
    memset(&address, 0, sizeof(address));
    address.family = AF_BLUETOOTH;
    address.psm = cpu_le16(psm);
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 || listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int linux_accept(struct wii_radio *radio, int listener)
{
    (void)radio;
    int fd = accept(listener, NULL, NULL);
    if (fd >= 0) (void)nonblock(fd);
    return fd;
}

static int linux_connect_start(struct wii_radio *radio, const unsigned char address[6],
                               uint16_t psm, int *pending)
{
    (void)radio;
    *pending = 0;
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (fd < 0) return -1;
    if (nonblock(fd) < 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_l2_local sa;
    memset(&sa, 0, sizeof(sa));
    sa.family = AF_BLUETOOTH;
    sa.psm = cpu_le16(psm);
    memcpy(sa.bdaddr, address, 6);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) return fd;
    if (errno == EINPROGRESS) {
        *pending = 1;
        return fd;
    }
    close(fd);
    return -1;
}

static int sdpd_read_exact(int fd, unsigned char *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t got = read(fd, buf + done, len - done);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return -1;
        done += (size_t)got;
    }
    return 0;
}

static int sdpd_transact(int fd, unsigned pdu, const unsigned char *params, size_t params_len,
                         unsigned *response_pdu, unsigned char *response, size_t response_cap,
                         size_t *response_len)
{
    static unsigned transaction;
    unsigned char request[5 + WII_SDP_REGISTRATION_SIZE];
    unsigned char header[5];
    if (params_len + 5 > sizeof(request)) return -1;
    transaction = (transaction + 1) & 0xffff;
    request[0] = (unsigned char)pdu;
    request[1] = (unsigned char)(transaction >> 8);
    request[2] = (unsigned char)transaction;
    request[3] = (unsigned char)(params_len >> 8);
    request[4] = (unsigned char)params_len;
    memcpy(request + 5, params, params_len);
    ssize_t written;
    do {
        written = send(fd, request, params_len + 5, MSG_NOSIGNAL);
    } while (written < 0 && errno == EINTR);
    if (written != (ssize_t)(params_len + 5) || sdpd_read_exact(fd, header, 5) < 0) return -1;
    unsigned tid = ((unsigned)header[1] << 8) | header[2];
    size_t len = ((size_t)header[3] << 8) | header[4];
    if (tid != transaction || len > response_cap || sdpd_read_exact(fd, response, len) < 0) return -1;
    *response_pdu = header[0];
    *response_len = len;
    return 0;
}

static void sdpd_remove(int fd, uint32_t handle)
{
    unsigned char params[4] = {
        (unsigned char)(handle >> 24), (unsigned char)(handle >> 16),
        (unsigned char)(handle >> 8), (unsigned char)handle
    };
    unsigned char response[16];
    size_t response_len;
    unsigned response_pdu;
    (void)sdpd_transact(fd, 0x79, params, sizeof(params), &response_pdu,
                        response, sizeof(response), &response_len);
}

static int linux_sdpd_register(struct wii_radio *radio, uint32_t *handle,
                               char *error, size_t error_cap)
{
    (void)radio;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(error, error_cap, "%s", strerror(errno));
        return -1;
    }
    struct timeval timeout = {0, 100000};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path, sizeof(address.sun_path), "/var/run/sdp");
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
        snprintf(error, error_cap, "%s", strerror(errno));
        close(fd);
        return -1;
    }
    sdpd_remove(fd, 0x10000);
    unsigned char params[WII_SDP_REGISTRATION_SIZE];
    wii_sdp_registration_build(params);
    unsigned char response[64];
    size_t response_len;
    unsigned response_pdu;
    if (sdpd_transact(fd, 0x75, params, sizeof(params), &response_pdu,
                      response, sizeof(response), &response_len) < 0) {
        snprintf(error, error_cap, "SDP registration timed out");
        close(fd);
        return -1;
    }
    if (response_pdu != 0x76 || response_len < 4) {
        snprintf(error, error_cap, "bluetoothd refused the Wii Remote SDP record");
        close(fd);
        return -1;
    }
    *handle = ((uint32_t)response[0] << 24) | ((uint32_t)response[1] << 16) |
        ((uint32_t)response[2] << 8) | response[3];
    return fd;
}

static int linux_write_channel(struct wii_radio *radio, int fd,
                               const unsigned char *data, size_t len)
{
    (void)radio;
    ssize_t written;
    do {
        written = send(fd, data, len, MSG_NOSIGNAL);
    } while (written < 0 && errno == EINTR);
    return written == (ssize_t)len ? 0 : -1;
}

static void linux_close(struct wii_radio *radio, int fd)
{
    (void)radio;
    close(fd);
}

enum poll_slot {
    POLL_HCI = 0,
    POLL_SDP_LISTEN,
    POLL_CTRL_LISTEN,
    POLL_DATA_LISTEN,
    POLL_SDP,
    POLL_CTRL,
    POLL_DATA,
    POLL_CTRL_OUT,
    POLL_DATA_OUT,
    POLL_SDPD,
    POLL_SLOTS
};

static int linux_poll(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    struct pollfd fds[POLL_SLOTS];
    for (int i = 0; i < POLL_SLOTS; i++) {
        fds[i].fd = -1;
        fds[i].events = 0;
        fds[i].revents = 0;
    }
    fds[POLL_HCI].fd = s->fd;
    fds[POLL_HCI].events = POLLIN;
    fds[POLL_SDP_LISTEN].fd = s->sdp_listen;
    fds[POLL_CTRL_LISTEN].fd = s->ctrl_listen;
    fds[POLL_DATA_LISTEN].fd = s->data_listen;
    fds[POLL_SDP].fd = s->sdp_sock;
    fds[POLL_CTRL].fd = s->ctrl_sock;
    fds[POLL_DATA].fd = s->data_sock;
    fds[POLL_CTRL_OUT].fd = s->ctrl_out;
    fds[POLL_DATA_OUT].fd = s->data_out;
    fds[POLL_SDPD].fd = s->sdpd_fd;
    for (int i = POLL_SDP_LISTEN; i <= POLL_DATA; i++) fds[i].events = POLLIN;
    fds[POLL_CTRL_OUT].events = fds[POLL_DATA_OUT].events = POLLOUT;
    fds[POLL_SDPD].events = POLLIN;

    int rc;
    do {
        rc = poll(fds, POLL_SLOTS, 0);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) return -1;
    if (rc == 0) return 0;

    if (fds[POLL_HCI].revents & POLLIN) {
        for (unsigned guard = 0; guard < 16; guard++) {
            unsigned char packet[1024];
            ssize_t got = recv(s->fd, packet, sizeof(packet), 0);
            if (got < 0 && errno == EINTR) continue;
            if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (got <= 0) return got == 0 ? -1 : 0;
            (void)wii_radio_hci_packet(radio, packet, (size_t)got);
            if (s->phase >= WII_PH_RESTORE_WAIT || !s->active) return 0;
        }
    }
    if (fds[POLL_HCI].revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;

    const int listeners[] = {POLL_SDP_LISTEN, POLL_CTRL_LISTEN, POLL_DATA_LISTEN};
    const int channels[] = {WII_CHANNEL_SDP, WII_CHANNEL_CTRL, WII_CHANNEL_DATA};
    for (size_t i = 0; i < 3; i++) {
        if (!(fds[listeners[i]].revents & POLLIN)) continue;
        int fd = linux_accept(radio, fds[listeners[i]].fd);
        if (fd >= 0) wii_radio_channel_accept(radio, channels[i], fd);
        if (s->phase >= WII_PH_RESTORE_WAIT || !s->active) return 0;
    }
    const int readable[] = {POLL_SDP, POLL_CTRL, POLL_DATA};
    for (size_t i = 0; i < 3; i++) {
        if (!(fds[readable[i]].revents & POLLIN)) continue;
        unsigned char packet[512];
        ssize_t got = recv(fds[readable[i]].fd, packet, sizeof(packet), 0);
        if (got < 0 && errno == EINTR) continue;
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        (void)wii_radio_channel_packet(radio, channels[i], got > 0 ? packet : NULL,
                                       got > 0 ? (size_t)got : 0);
        if (s->phase >= WII_PH_RESTORE_WAIT || !s->active) return 0;
    }
    const int outgoing[] = {POLL_CTRL_OUT, POLL_DATA_OUT};
    for (size_t i = 0; i < 2; i++) {
        short events = fds[outgoing[i]].revents;
        if (!events) continue;
        int error = 0;
        socklen_t len = sizeof(error);
        if (getsockopt(fds[outgoing[i]].fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0) error = errno;
        wii_radio_connect_result(radio, channels[i + 1], fds[outgoing[i]].fd, error);
        if (s->phase >= WII_PH_RESTORE_WAIT || !s->active) return 0;
    }
    if (fds[POLL_SDPD].revents & (POLLHUP | POLLERR | POLLNVAL)) {
        radio->ops->close_fd(radio, s->sdpd_fd);
        s->sdpd_fd = -1;
        return -1;
    }
    return 0;
}

static const struct wii_radio_ops linux_ops = {
    .open = linux_open,
    .command = linux_command,
    .poll = linux_poll,
    .listen = linux_listen,
    .accept_channel = linux_accept,
    .connect_start = linux_connect_start,
    .sdpd_register = linux_sdpd_register,
    .write_channel = linux_write_channel,
    .close_fd = linux_close,
};

const struct wii_radio_ops *wii_linux_ops(void)
{
    return &linux_ops;
}
