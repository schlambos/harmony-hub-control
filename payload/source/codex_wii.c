/*
 * codex_wii — power a Nintendo Wii over the hub's Bluetooth Classic radio.
 *
 * A paired Wii Remote powers the console on and off by opening an ACL
 * connection and sending HCI_Disconnect with reason 0x15 ("remote device
 * terminated connection due to power off").  The console's Bluetooth module
 * stays powered in standby and watches for that pattern from its paired
 * remote list.  This helper makes the hub's CSR8811 play the remote:
 *
 *   codex_wii discover [--timeout SEC]     listen for a Wii in sync mode,
 *                                          report its BD_ADDR
 *   codex_wii pair [--timeout SEC]         full RVL-CNT-01 emulation while the
 *                                          Wii is in sync mode; stores the
 *                                          link key + console address
 *   codex_wii state AA:BB:CC:DD:EE:FF      probe power state (on/off/unreachable)
 *   codex_wii power AA:BB:CC:DD:EE:FF      connect + disconnect(0x15) = toggle
 *   codex_wii on|off AA:BB:CC:DD:EE:FF     discrete power with a state check
 *   codex_wii unpair AA:BB:CC:DD:EE:FF     drop the stored link key
 *
 * One JSON result line goes to stdout; diagnostics go to stderr.
 *
 * The Harmony Hub image exposes the controller directly to Logitech's HAL
 * while bluetoothd owns the SDP listener on L2CAP PSM 1.  Everything else
 * happens through a raw HCI socket plus kernel L2CAP sockets (the kernel
 * negotiates the L2CAP channels; this program only supplies the Wii-side
 * payloads).  When PSM 1 is already bound the Wiimote service record is
 * published through bluetoothd's local sdpd socket instead of a private
 * SDP server.
 *
 * Keep the Linux Bluetooth ABI declarations local so the helper can be
 * built with the repository's small static cross-toolchain without
 * libbluetooth.  All protocol fields are serialised explicitly
 * little-endian — the hub's MIPS core is big-endian.
 *
 * References:
 *   github.com/nickbits1024/esp32-wii-controller — Wiimote emulation;
 *       the SDP request/response tables below are ported from it
 *   github.com/rnconrad/WiimoteEmulator         — the Wiimote HID
 *       service record (sdp.c) and the emulation flow
 *   wiibrew.org/wiki/Wiimote                  — the 0x15 power-off
 *       disconnect a paired remote sends
 *   wiibrew.org/wiki/Talk:Wiimote             — captured HCI trace of a
 *       real (RDA5875) remote waking the console
 *   bluez lib/sdp.c, src/sdpd-service.c       — the /var/run/sdp record
 *       registration protocol and its persistence semantics
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif

#define BTPROTO_HCI 1
#define BTPROTO_L2CAP 0
#define SOL_HCI 0
#define HCI_DATA_DIR 1
#define HCI_FILTER 2
#define HCI_CMSG_DIR 0x0001
#define HCI_CHANNEL_RAW 0

#define HCI_COMMAND_PKT 0x01
#define HCI_ACLDATA_PKT 0x02
#define HCI_EVENT_PKT 0x04

#define EVT_CONN_COMPLETE 0x03
#define EVT_CONN_REQUEST 0x04
#define EVT_DISCONN_COMPLETE 0x05
#define EVT_AUTH_COMPLETE 0x06
#define EVT_ENCRYPTION_CHANGE 0x08
#define EVT_ROLE_CHANGE 0x0c
#define EVT_MODE_CHANGE 0x14
#define EVT_PIN_CODE_REQUEST 0x16
#define EVT_LINK_KEY_REQUEST 0x17
#define EVT_LINK_KEY_NOTIFY 0x18
#define EVT_IO_CAP_REQUEST 0x31
#define EVT_IO_CAP_RESPONSE 0x32
#define EVT_USER_CONFIRM_REQUEST 0x33
#define EVT_SIMPLE_PAIRING_COMPLETE 0x36
#define EVT_CMD_COMPLETE 0x0e
#define EVT_CMD_STATUS 0x0f

/* opcodes (ogf<<10 | ocf) */
#define OCF_CREATE_CONN 0x0005
#define OCF_DISCONNECT 0x0006
#define OCF_ACCEPT_CONN 0x0009
#define OCF_REJECT_CONN 0x000a
#define OCF_LINK_KEY_REPLY 0x000b
#define OCF_LINK_KEY_NEG_REPLY 0x000c
#define OCF_PIN_REPLY 0x000d
#define OCF_PIN_NEG_REPLY 0x000e
#define OCF_IO_CAP_REPLY 0x002b
#define OCF_USER_CONFIRM_REPLY 0x002c
#define OCF_WRITE_LINK_POLICY 0x000f
#define OCF_READ_SCAN_ENABLE 0x0019
#define OCF_WRITE_SCAN_ENABLE 0x001a
#define OCF_CHANGE_LOCAL_NAME 0x0013
#define OCF_READ_LOCAL_NAME 0x0014
#define OCF_READ_COD 0x0023
#define OCF_WRITE_COD 0x0024
#define OCF_WRITE_IAC_LAP 0x003a
#define OCF_READ_SSP_MODE 0x0055
#define OCF_WRITE_SSP_MODE 0x0056
#define OCF_DEL_STORED_KEY 0x0012
#define OCF_READ_BD_ADDR 0x0009
#define OGF_LINK_CTL 0x01
#define OGF_LINK_POLICY 0x02
#define OGF_HOST_CTL 0x03
#define OGF_INFO 0x04

#define WII_COD 0x000448          /* console class of device */
#define WII_REMOTE_COD 0x002504   /* peripheral/joystick */
#define WII_REMOTE_NAME "Nintendo RVL-CNT-01"
#define SDP_PSM 0x0001
#define HID_CONTROL_PSM 0x0011
#define HID_DATA_PSM 0x0013
#define REASON_POWER_OFF 0x15     /* "remote device terminated, power off" */
#define REASON_USER_ENDED 0x13    /* benign disconnect, stays running */
#define LINK_POLICY_ROLE_SNIFF 0x0005
#define LIAC_LAP 0x9e8b00

#define BT_STORAGE_ROOT "/var/lib/bluetooth"
#define HCI_ADDRESS_PATH "/sys/class/bluetooth/hci0/address"
#define WII_STORE_PATH "/data/codex/wii.json"

#define DEFAULT_PAIR_TIMEOUT 120
#define MAX_TIMEOUT 600
#define ROLE_WATCH_MS 2500
#define OFF_GRACE_MS 1200
#define CONNECT_MS 15000

struct sockaddr_hci {
    sa_family_t hci_family;
    unsigned short hci_dev;
    unsigned short hci_channel;
};

struct sockaddr_l2 {
    sa_family_t l2_family;
    unsigned short l2_psm;
    unsigned char l2_bdaddr[6];
    unsigned short l2_cid;
    unsigned char l2_bdaddr_type;
};

struct hci_filter {
    uint32_t type_mask;
    uint32_t event_mask[2];
    uint16_t opcode;
};

static const char *const hciconfig_clients[] = {
    "/usr/sbin/hciconfig",
    "/usr/bin/hciconfig",
    NULL
};

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig) {
    (void)sig;
    stop_requested = 1;
}

static long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long)(ts.tv_sec * 1000L + ts.tv_nsec / 1000000L);
}

static void close_inherited_fds(void) {
    long limit = sysconf(_SC_OPEN_MAX);
    int fd;
    if (limit < 0 || limit > 4096) limit = 1024;
    for (fd = 3; fd < limit; fd++) close(fd);
}

static void put_le16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v & 0xff);
    p[1] = (unsigned char)(v >> 8);
}

static uint16_t get_le16(const unsigned char *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le24(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint16_t cpu_le16(uint16_t v) {
    union { uint16_t u; unsigned char b[2]; } t;
    t.b[0] = (unsigned char)(v & 0xff);
    t.b[1] = (unsigned char)(v >> 8);
    return t.u;
}

static void format_addr(const unsigned char *raw, char *out, size_t outlen) {
    snprintf(out, outlen, "%02X:%02X:%02X:%02X:%02X:%02X",
        raw[5], raw[4], raw[3], raw[2], raw[1], raw[0]);
}

static int parse_addr(const char *text, unsigned char *raw) {
    unsigned int b[6];
    int i;
    if (!text || strlen(text) != 17) return -1;
    if (sscanf(text, "%02x:%02x:%02x:%02x:%02x:%02x",
            &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return -1;
    for (i = 0; i < 6; i++) {
        if (b[i] > 255) return -1;
        raw[5 - i] = (unsigned char)b[i];
    }
    return 0;
}

static int safe_bt_address(const char *value) {
    size_t i;
    if (!value || strlen(value) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (value[i] != ':') return 0;
        } else if (!((value[i] >= '0' && value[i] <= '9') ||
                     (value[i] >= 'A' && value[i] <= 'F') ||
                     (value[i] >= 'a' && value[i] <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

static void filter_event(struct hci_filter *filter, unsigned int event) {
    if (event < 64) {
        filter->event_mask[event >> 5] |= (uint32_t)1U << (event & 31);
    }
}

/* ------------------------------------------------------------------ */
/* HCI socket                                                         */
/* ------------------------------------------------------------------ */

static int hci_open(void) {
    int fd;
    struct sockaddr_hci address;
    struct hci_filter filter;
    int data_direction = 1;

    fd = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
    if (fd < 0) {
        fprintf(stderr, "codex_wii: HCI socket failed: %s\n", strerror(errno));
        return -1;
    }

    memset(&filter, 0, sizeof(filter));
    filter.type_mask =
        ((uint32_t)1U << HCI_EVENT_PKT) |
        ((uint32_t)1U << HCI_COMMAND_PKT);
    filter_event(&filter, EVT_CONN_COMPLETE);
    filter_event(&filter, EVT_CONN_REQUEST);
    filter_event(&filter, EVT_DISCONN_COMPLETE);
    filter_event(&filter, EVT_AUTH_COMPLETE);
    filter_event(&filter, EVT_ENCRYPTION_CHANGE);
    filter_event(&filter, EVT_ROLE_CHANGE);
    filter_event(&filter, EVT_MODE_CHANGE);
    filter_event(&filter, EVT_PIN_CODE_REQUEST);
    filter_event(&filter, EVT_LINK_KEY_REQUEST);
    filter_event(&filter, EVT_LINK_KEY_NOTIFY);
    filter_event(&filter, EVT_IO_CAP_REQUEST);
    filter_event(&filter, EVT_USER_CONFIRM_REQUEST);
    filter_event(&filter, EVT_SIMPLE_PAIRING_COMPLETE);
    filter_event(&filter, EVT_CMD_COMPLETE);
    filter_event(&filter, EVT_CMD_STATUS);
    if (setsockopt(fd, SOL_HCI, HCI_FILTER, &filter, sizeof(filter)) != 0) {
        fprintf(stderr, "codex_wii: HCI filter failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (setsockopt(fd, SOL_HCI, HCI_DATA_DIR, &data_direction,
            sizeof(data_direction)) != 0) {
        fprintf(stderr, "codex_wii: HCI direction metadata unavailable: %s\n",
            strerror(errno));
    }

    memset(&address, 0, sizeof(address));
    address.hci_family = AF_BLUETOOTH;
    address.hci_dev = 0;
    address.hci_channel = HCI_CHANNEL_RAW;
    if (bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        fprintf(stderr, "codex_wii: HCI bind failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static ssize_t receive_hci_packet(int fd, unsigned char *buf, size_t buflen,
                                  int *incoming) {
    struct msghdr message;
    struct iovec iov;
    unsigned char control[64];
    struct cmsghdr *cmsg;
    ssize_t length;

    memset(&message, 0, sizeof(message));
    memset(control, 0, sizeof(control));
    iov.iov_base = buf;
    iov.iov_len = buflen;
    message.msg_iov = &iov;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    if (incoming) *incoming = -1;

    length = recvmsg(fd, &message, 0);
    if (length < 0) return length;
    for (cmsg = CMSG_FIRSTHDR(&message); cmsg;
         cmsg = CMSG_NXTHDR(&message, cmsg)) {
        if (cmsg->cmsg_level == SOL_HCI &&
            cmsg->cmsg_type == HCI_CMSG_DIR &&
            cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            if (incoming) memcpy(incoming, CMSG_DATA(cmsg), sizeof(int));
            break;
        }
    }
    return length;
}

static int hci_cmd(int fd, uint16_t ogf, uint16_t ocf,
                   const unsigned char *params, unsigned char plen) {
    unsigned char cmd[260];
    uint16_t opcode = (uint16_t)((ogf << 10) | ocf);
    ssize_t written;

    cmd[0] = HCI_COMMAND_PKT;
    put_le16(cmd + 1, opcode);
    cmd[3] = plen;
    if (plen && params) memcpy(cmd + 4, params, plen);
    written = write(fd, cmd, (size_t)plen + 4);
    if (written != (ssize_t)plen + 4) {
        fprintf(stderr, "codex_wii: hci cmd 0x%04x write failed: %s\n",
            opcode, strerror(errno));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Wii Remote SDP + HID canned traffic                                */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *request;
    unsigned short request_size;
    const char *response;
    unsigned short response_size;
} request_response;

/*
 * Replies a real Wii Remote sends on the SDP channel while the console
 * builds its HID record view.  Each entry matches a complete SDP request;
 * trailing entries with request_size == 0 are continuation fragments of
 * the previous response.  Ported from esp32-wii-controller
 * (github.com/nickbits1024/esp32-wii-controller, which in turn captured
 * a genuine RVL-CNT-01).
 */
static const request_response sdp_requests[] = {
    { "\x02\x00\x00\x00\x08\x35\x03\x19\x11\x24\x00\x15\x00", 13, "\x03\x00\x00\x00\x09\x00\x01\x00\x01\x00\x01\x00\x00\x00", 14 },
    { "\x04\x00\x01\x00\x0e\x00\x01\x00\x00\x00\xf0\x35\x05\x0a\x00\x00\xff\xff\x00", 19, "\x05\x00\x01\x00\x7b\x00\x76\x36\x01\xcc\x09\x00\x00\x0a\x00\x01\x00\x00\x09\x00\x01\x35\x03", 23 },
    { NULL, 0, "\x19\x11\x24\x09\x00\x04\x35\x0d\x35\x06\x19\x01\x00\x09\x00\x11\x35\x03\x19\x00\x11\x09\x00\x05\x35\x03\x19", 27 },
    { NULL, 0, "\x10\x02\x09\x00\x06\x35\x09\x09\x65\x6e\x09\x00\x6a\x09\x01\x00\x09\x00\x09\x35\x08\x35\x06\x19\x11\x24\x09", 27 },
    { NULL, 0, "\x01\x00\x09\x00\x0d\x35\x0f\x35\x0d\x35\x06\x19\x01\x00\x09\x00\x13\x35\x03\x19\x00\x11\x09\x01\x00\x25\x13", 27 },
    { NULL, 0, "\x4e\x69\x6e\x74\x65\x6e\x64\x6f\x20\x52\x56\x4c\x2d\x43\x4e\x54\x2d\x30\x31\x09\x01\x02\x00\x76", 24 },
    { "\x04\x00\x02\x00\x10\x00\x01\x00\x00\x00\xf0\x35\x05\x0a\x00\x00\xff\xff\x02\x00\x76", 21, "\x05\x00\x02\x00\x7b\x00\x76\x01\x25\x13\x4e\x69\x6e\x74\x65\x6e\x64\x6f\x20\x52\x56\x4c\x2d", 23 },
    { NULL, 0, "\x43\x4e\x54\x2d\x30\x31\x09\x01\x02\x25\x08\x4e\x69\x6e\x74\x65\x6e\x64\x6f\x09\x02\x00\x09\x01\x00\x09\x02", 27 },
    { NULL, 0, "\x01\x09\x01\x11\x09\x02\x02\x08\x04\x09\x02\x03\x08\x33\x09\x02\x04\x28\x00\x09\x02\x05\x28\x01\x09\x02\x06", 27 },
    { NULL, 0, "\x35\xdf\x35\xdd\x08\x22\x25\xd9\x05\x01\x09\x05\xa1\x01\x85\x10\x15\x00\x26\xff\x00\x75\x08\x95\x01\x06\x00", 27 },
    { NULL, 0, "\xff\x09\x01\x91\x00\x85\x11\x95\x01\x09\x01\x91\x00\x85\x12\x95\x02\x09\x01\x91\x00\x02\x00\xec", 24 },
    { "\x04\x00\x03\x00\x10\x00\x01\x00\x00\x00\xf0\x35\x05\x0a\x00\x00\xff\xff\x02\x00\xec", 21, "\x05\x00\x03\x00\x7b\x00\x76\x85\x13\x95\x01\x09\x01\x91\x00\x85\x14\x95\x01\x09\x01\x91\x00", 23 },
    { NULL, 0, "\x85\x15\x95\x01\x09\x01\x91\x00\x85\x16\x95\x15\x09\x01\x91\x00\x85\x17\x95\x06\x09\x01\x91\x00\x85\x18\x95", 27 },
    { NULL, 0, "\x15\x09\x01\x91\x00\x85\x19\x95\x01\x09\x01\x91\x00\x85\x1a\x95\x01\x09\x01\x91\x00\x85\x20\x95\x06\x09\x01", 27 },
    { NULL, 0, "\x81\x00\x85\x21\x95\x15\x09\x01\x81\x00\x85\x22\x95\x04\x09\x01\x81\x00\x85\x30\x95\x02\x09\x01\x81\x00\x85", 27 },
    { NULL, 0, "\x31\x95\x05\x09\x01\x81\x00\x85\x32\x95\x0a\x09\x01\x81\x00\x85\x33\x95\x11\x09\x01\x02\x01\x62", 24 },
    { "\x04\x00\x04\x00\x10\x00\x01\x00\x00\x00\xf0\x35\x05\x0a\x00\x00\xff\xff\x02\x01\x62", 21, "\x05\x00\x04\x00\x70\x00\x6d\x81\x00\x85\x34\x95\x15\x09\x01\x81\x00\x85\x35\x95\x15\x09\x01", 23 },
    { NULL, 0, "\x81\x00\x85\x36\x95\x15\x09\x01\x81\x00\x85\x37\x95\x15\x09\x01\x81\x00\x85\x3d\x95\x15\x09\x01\x81\x00\x85", 27 },
    { NULL, 0, "\x3e\x95\x15\x09\x01\x81\x00\x85\x3f\x95\x15\x09\x01\x81\x00\xc0\x09\x02\x07\x35\x08\x35\x06\x09\x04\x09\x09", 27 },
    { NULL, 0, "\x01\x00\x09\x02\x08\x28\x00\x09\x02\x09\x28\x01\x09\x02\x0a\x28\x01\x09\x02\x0b\x09\x01\x00\x09\x02\x0c\x09", 27 },
    { NULL, 0, "\x0c\x80\x09\x02\x0d\x28\x00\x09\x02\x0e\x28\x00\x00", 13 }
};

/*
 * Output reports the console pushes down the HID data channel while it
 * enumerates the remote, and the canned input replies.  Same capture
 * source as the SDP table.
 */
static const request_response hid_requests[] = {
    { "\xa2\x17\x00\x00\x17\x70\x00\x01", 8, "\xa1\x21\x00\x00\xf8\x17\x70\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { "\xa2\x12\x06\x30", 4, "\xa1\x22\x00\x00\x12\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x1a\x02", 3, "\xa1\x22\x00\x00\x1a\x00", 6 },
    { "\xa2\x11\x12", 3, "\xa1\x22\x00\x00\x11\x00", 6 },
    { "\xa2\x17\x00\x00\x00\x2a\x00\x38", 8, "\xa1\x21\x00\x00\xf0\x00\x2a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x3a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x4a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x5a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x17\x00\x00\x00\x62\x00\x38", 8, "\xa1\x21\x00\x00\xf0\x00\x62\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x72\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x82\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\x70\x00\x92\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x17\x00\x00\x00\x00\x00\x2a", 8, "\xa1\x21\x00\x00\xf0\x00\x00\x64\xd2\x8b\x68\xd7\x6c\x89\x03\x6c\x91\x4a\x64\xd2\x8b\x68\xd7", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\xf0\x00\x10\x6c\x89\x03\x6c\x91\x4a\x7f\x81\x83\x19\x99\x9b\x9c\x0a\x40\x0b", 23 },
    { NULL, 0, "\xa1\x21\x00\x00\x90\x00\x20\x7f\x81\x83\x19\x99\x9b\x9c\x0a\x40\x0b\x00\x00\x00\x00\x00\x00", 23 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x15\x00", 3, "\xa1\x20\x00\x00\x80\x00\x00\x7d", 8 },
    { "\xa2\x13\x06", 3, "\xa1\x22\x00\x00\x13\x00", 6 },
    { "\xa2\x1a\x06", 3, "\xa1\x22\x00\x00\x1a\x00", 6 },
    { "\xa2\x16\x04\xb0\x00\x30\x01\x01\x00\x15\x00\x14\xbc\xc4\x00\x00\x00\x07\x00\x00\x00\x02\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x00\x09\x02\x00\x00\x71\x01\x00\xaa\x00\x64\x13\xcc\x90\x00\xaa\x84\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x30\x01\x01\x00\x15\x00\x59\x0d\x78\x81\x14\x2c\xbc\x81\x5a\x97\x28\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x1a\x02\x63\x03\xe0\x00\x11\xc2\x6c\x00\x00\x00\x06\x81\x14\x3b\x04\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x00\x09\x02\x00\x00\x71\x01\x00\xaa\x00\x64\x13\xcc\x90\x00\x95\x48\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x33\x01\x03\x00\x00\x81\x14\x3b\x0c\x90\x00\x68\x5c\x90\x00\x68\x80\x81", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x16\x04\xb0\x00\x30\x01\x08\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 23, "\xa1\x22\x00\x00\x16\x00", 6 },
    { NULL, 0, "\xa1\x30\x00\x00", 4 },
    { "\xa2\x12\x06\x33", 4, "\xa1\x33\x40\x00\x7f\x81\x9c\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff", 19 },
    { NULL, 0, NULL, 0 }
};

static void table_respond(int sock, const request_response *table,
                          size_t entries, const unsigned char *packet,
                          size_t length) {
    size_t i, j;
    for (i = 0; i < entries; i++) {
        const request_response *rr = &table[i];
        if (!rr->request || rr->request_size == 0) continue;
        if (length == rr->request_size &&
            memcmp(packet, rr->request, length) == 0) {
            size_t total = rr->response_size;
            unsigned char *out;
            size_t pos = 0;
            for (j = i + 1; j < entries; j++) {
                const request_response *frag = &table[j];
                if (frag->request || !frag->response_size) break;
                total += frag->response_size;
            }
            out = malloc(total);
            if (!out) return;
            memcpy(out, rr->response, rr->response_size);
            pos = rr->response_size;
            for (j = i + 1; j < entries; j++) {
                const request_response *frag = &table[j];
                if (frag->request || !frag->response_size) break;
                memcpy(out + pos, frag->response, frag->response_size);
                pos += frag->response_size;
            }
            if (write(sock, out, total) < 0) {
                fprintf(stderr, "codex_wii: l2cap reply failed: %s\n",
                    strerror(errno));
            }
            free(out);
            return;
        }
    }
    fprintf(stderr, "codex_wii: unmatched request len=%u first=0x%02x\n",
        (unsigned int)length, length ? packet[0] : 0);
}

/* ------------------------------------------------------------------ */
/* Link-key and pairing persistence                                   */
/* ------------------------------------------------------------------ */

static int find_linkkeys_path(char *out, size_t outlen) {
    FILE *address_file;
    char local_address[32];

    address_file = fopen(HCI_ADDRESS_PATH, "r");
    if (address_file) {
        if (fgets(local_address, sizeof(local_address), address_file)) {
            local_address[strcspn(local_address, "\r\n")] = 0;
            if (safe_bt_address(local_address)) {
                snprintf(out, outlen, "%s/%s/linkkeys",
                    BT_STORAGE_ROOT, local_address);
                fclose(address_file);
                return 0;
            }
        }
        fclose(address_file);
    }
    return -1;
}

static int persist_link_key(const char *peer, const unsigned char *key,
                            unsigned int type) {
    char path[256], temp[288], line[256], key_hex[33];
    FILE *input = NULL;
    FILE *output = NULL;
    int fd = -1;
    size_t i;

    if (!safe_bt_address(peer) ||
        find_linkkeys_path(path, sizeof(path)) != 0) {
        errno = ENOENT;
        return -1;
    }
    snprintf(temp, sizeof(temp), "%s.codex-%ld", path, (long)getpid());
    fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    output = fdopen(fd, "w");
    if (!output) {
        close(fd);
        unlink(temp);
        return -1;
    }

    input = fopen(path, "r");
    if (input) {
        while (fgets(line, sizeof(line), input)) {
            if (strncasecmp(line, peer, 17) == 0 &&
                (line[17] == ' ' || line[17] == '\t')) {
                continue;
            }
            fputs(line, output);
        }
        fclose(input);
    }

    for (i = 0; i < 16; i++) {
        snprintf(key_hex + (i * 2), sizeof(key_hex) - (i * 2),
            "%02X", key[i]);
    }
    key_hex[32] = 0;
    fprintf(output, "%s %s %u 0\n", peer, key_hex, type);
    fflush(output);
    if (fsync(fileno(output)) != 0) {
        fclose(output);
        unlink(temp);
        return -1;
    }
    if (fclose(output) != 0) {
        unlink(temp);
        return -1;
    }
    if (chmod(temp, 0600) != 0 || rename(temp, path) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
}

static int read_stored_link_key(const char *peer, unsigned char *key) {
    char path[256], line[256], key_hex[64], found_peer[32];
    FILE *input;
    unsigned int type;
    int i;

    if (find_linkkeys_path(path, sizeof(path)) != 0) return -1;
    input = fopen(path, "r");
    if (!input) return -1;
    while (fgets(line, sizeof(line), input)) {
        if (sscanf(line, "%31s %63s %u", found_peer, key_hex, &type) != 3) {
            continue;
        }
        if (strcasecmp(found_peer, peer) != 0) continue;
        if (strlen(key_hex) != 32) continue;
        for (i = 0; i < 16; i++) {
            unsigned int v;
            if (sscanf(key_hex + i * 2, "%02x", &v) != 1) break;
            key[i] = (unsigned char)v;
        }
        fclose(input);
        return i == 16 ? 0 : -1;
    }
    fclose(input);
    return -1;
}

static int remove_stored_link_key(const char *peer) {
    char path[256], temp[288], line[256];
    FILE *input = NULL;
    FILE *output = NULL;
    int fd = -1;
    int removed = 0;

    if (!safe_bt_address(peer) ||
        find_linkkeys_path(path, sizeof(path)) != 0) {
        errno = ENOENT;
        return -1;
    }
    input = fopen(path, "r");
    if (!input) return -1;
    snprintf(temp, sizeof(temp), "%s.codex-%ld", path, (long)getpid());
    fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        fclose(input);
        return -1;
    }
    output = fdopen(fd, "w");
    if (!output) {
        close(fd);
        fclose(input);
        unlink(temp);
        return -1;
    }
    while (fgets(line, sizeof(line), input)) {
        if (strncasecmp(line, peer, 17) == 0 &&
            (line[17] == ' ' || line[17] == '\t')) {
            removed = 1;
            continue;
        }
        fputs(line, output);
    }
    fclose(input);
    fflush(output);
    if (fsync(fileno(output)) != 0 || fclose(output) != 0 ||
        chmod(temp, 0600) != 0 || rename(temp, path) != 0) {
        unlink(temp);
        return -1;
    }
    return removed ? 0 : -1;
}

static int write_wii_store(const char *wii_mac, int paired) {
    char temp[288];
    FILE *output;
    int fd;

    snprintf(temp, sizeof(temp), "%s.codex-%ld", WII_STORE_PATH,
        (long)getpid());
    fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    output = fdopen(fd, "w");
    if (!output) {
        close(fd);
        unlink(temp);
        return -1;
    }
    fprintf(output, "{\"wiiMac\":\"%s\",\"paired\":%s,\"pairedAt\":%ld}\n",
        wii_mac, paired ? "true" : "false", (long)time(NULL));
    fflush(output);
    if (fsync(fileno(output)) != 0 || fclose(output) != 0 ||
        chmod(temp, 0600) != 0 || rename(temp, WII_STORE_PATH) != 0) {
        unlink(temp);
        return -1;
    }
    return 0;
}

static const char *resolve_client(const char *const *candidates) {
    size_t i;
    for (i = 0; candidates[i] != NULL; i++) {
        if (access(candidates[i], X_OK) == 0) return candidates[i];
    }
    return NULL;
}

static int run_hciconfig(const char *arg1, const char *arg2) {
    const char *path;
    pid_t pid;
    int status;

    path = resolve_client(hciconfig_clients);
    if (!path) return -1;
    pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, 1);
            dup2(devnull, 2);
        }
        execl(path, "hciconfig", "hci0", arg1, arg2, (char *)NULL);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Adapter save / impersonate / restore                               */
/* ------------------------------------------------------------------ */

struct adapter_saved {
    int valid;
    unsigned char cod[3];
    unsigned char scan;
    unsigned char ssp;
    unsigned char name[248];
};

/*
 * One command round-trip: writes the command, then drains the socket until
 * its Command_Complete (or Command_Status for async commands) arrives.
 * Events not belonging to the command are handed to on_event() so nothing
 * is lost while synchronous setup runs.
 */
struct wii_ctx;
typedef void (*event_handler)(struct wii_ctx *ctx, unsigned int event,
                              const unsigned char *payload,
                              size_t payload_len);

static int parse_event(const unsigned char *buf, ssize_t length,
                       unsigned int *event, const unsigned char **payload,
                       size_t *payload_len) {
    size_t pos = 0;
    unsigned int declared;

    if (!buf || length < 2) return 0;
    if (buf[0] == HCI_EVENT_PKT) pos = 1;
    if ((size_t)length < pos + 2) return 0;
    *event = buf[pos];
    declared = buf[pos + 1];
    pos += 2;
    if ((size_t)length < pos + declared) return 0;
    *payload = buf + pos;
    *payload_len = declared;
    return 1;
}

static int cmd_wait(int fd, uint16_t opcode, unsigned char *ret,
                    size_t *ret_len, event_handler on_event,
                    struct wii_ctx *opaque, int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        unsigned char buf[512];
        int incoming;
        ssize_t length;
        struct pollfd pfd;
        int wait_ms = (int)(deadline - now_ms());

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, wait_ms > 500 ? 500 : wait_ms) <= 0) {
            if (errno == EINTR) continue;
            continue;
        }
        length = receive_hci_packet(fd, buf, sizeof(buf), &incoming);
        if (length <= 0) continue;
        {
            unsigned int event;
            const unsigned char *payload;
            size_t payload_len;
            if (!parse_event(buf, length, &event, &payload, &payload_len)) {
                continue;
            }
            if (event == EVT_CMD_COMPLETE && payload_len >= 3 &&
                get_le16(payload + 1) == opcode) {
                if (ret && ret_len) {
                    size_t copy = payload_len - 3;
                    if (copy > *ret_len) copy = *ret_len;
                    memcpy(ret, payload + 3, copy);
                    *ret_len = copy;
                }
                return 0;
            }
            if (event == EVT_CMD_STATUS && payload_len >= 4 &&
                get_le16(payload + 2) == opcode) {
                if (ret && ret_len) {
                    *ret_len = 1;
                    ret[0] = payload[0];
                }
                return payload[0] == 0 ? 0 : -1;
            }
            if (on_event) on_event(opaque, event, payload, payload_len);
        }
    }
    errno = ETIMEDOUT;
    return -1;
}

static int cmd_sync(int fd, uint16_t ogf, uint16_t ocf,
                    const unsigned char *params, unsigned char plen,
                    unsigned char *ret, size_t *ret_len,
                    event_handler on_event, struct wii_ctx *opaque) {
    if (hci_cmd(fd, ogf, ocf, params, plen) != 0) return -1;
    return cmd_wait(fd, (uint16_t)((ogf << 10) | ocf), ret, ret_len,
        on_event, opaque, 2000);
}

static int adapter_snapshot(int fd, struct adapter_saved *saved) {
    unsigned char ret[260];
    size_t ret_len;

    memset(saved, 0, sizeof(*saved));
    ret_len = sizeof(ret);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_READ_COD, NULL, 0,
            ret, &ret_len, NULL, NULL) != 0 || ret_len < 4) return -1;
    memcpy(saved->cod, ret + 1, 3);
    ret_len = sizeof(ret);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_READ_SCAN_ENABLE, NULL, 0,
            ret, &ret_len, NULL, NULL) != 0 || ret_len < 2) return -1;
    saved->scan = ret[1];
    ret_len = sizeof(ret);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_READ_SSP_MODE, NULL, 0,
            ret, &ret_len, NULL, NULL) != 0 || ret_len < 2) {
        saved->ssp = 0xff; /* unknown: controller too old to report */
    } else {
        saved->ssp = ret[1];
    }
    ret_len = sizeof(ret);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_READ_LOCAL_NAME, NULL, 0,
            ret, &ret_len, NULL, NULL) != 0 || ret_len < 2) return -1;
    memset(saved->name, 0, sizeof(saved->name));
    memcpy(saved->name, ret + 1, ret_len - 1 > 248 ? 248 : ret_len - 1);
    saved->valid = 1;
    return 0;
}

static int adapter_impersonate_remote(int fd, event_handler on_event,
                                      struct wii_ctx *opaque) {
    unsigned char params[260];
    size_t i;

    memset(params, 0, sizeof(params));
    params[0] = 0; /* legacy PIN pairing only, like a real remote */
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_SSP_MODE, params, 1,
            NULL, NULL, on_event, opaque) != 0) return -1;

    put_le16(params, LINK_POLICY_ROLE_SNIFF);
    if (cmd_sync(fd, OGF_LINK_POLICY, OCF_WRITE_LINK_POLICY, params, 2,
            NULL, NULL, on_event, opaque) != 0) return -1;

    memset(params, 0, sizeof(params));
    params[0] = (unsigned char)(WII_REMOTE_COD & 0xff);
    params[1] = (unsigned char)((WII_REMOTE_COD >> 8) & 0xff);
    params[2] = (unsigned char)((WII_REMOTE_COD >> 16) & 0xff);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_COD, params, 3,
            NULL, NULL, on_event, opaque) != 0) return -1;

    memset(params, 0, sizeof(params));
    memcpy(params, WII_REMOTE_NAME, sizeof(WII_REMOTE_NAME) - 1);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_CHANGE_LOCAL_NAME, params, 248,
            NULL, NULL, on_event, opaque) != 0) return -1;

    memset(params, 0, sizeof(params));
    params[0] = 1;
    params[1] = (unsigned char)(LIAC_LAP & 0xff);
    params[2] = (unsigned char)((LIAC_LAP >> 8) & 0xff);
    params[3] = (unsigned char)((LIAC_LAP >> 16) & 0xff);
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_IAC_LAP, params, 4,
            NULL, NULL, on_event, opaque) != 0) return -1;

    for (i = 0; i < sizeof(params); i++) params[i] = 0;
    params[0] = 0x03; /* inquiry + page scan */
    if (cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_SCAN_ENABLE, params, 1,
            NULL, NULL, on_event, opaque) != 0) return -1;
    return 0;
}

static void adapter_restore(int fd, const struct adapter_saved *saved) {
    unsigned char params[260];

    if (!saved->valid) return;
    memset(params, 0, sizeof(params));
    params[0] = saved->scan;
    cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_SCAN_ENABLE, params, 1,
        NULL, NULL, NULL, NULL);
    memcpy(params, saved->cod, 3);
    cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_COD, params, 3,
        NULL, NULL, NULL, NULL);
    memset(params, 0, sizeof(params));
    memcpy(params, saved->name, 248);
    cmd_sync(fd, OGF_HOST_CTL, OCF_CHANGE_LOCAL_NAME, params, 248,
        NULL, NULL, NULL, NULL);
    if (saved->ssp != 0xff) {
        memset(params, 0, sizeof(params));
        params[0] = saved->ssp;
        cmd_sync(fd, OGF_HOST_CTL, OCF_WRITE_SSP_MODE, params, 1,
            NULL, NULL, NULL, NULL);
    }
}

/* ------------------------------------------------------------------ */
/* Kernel L2CAP channels                                              */
/* ------------------------------------------------------------------ */

static int l2cap_listen(uint16_t psm) {
    int fd;
    struct sockaddr_l2 sa;

    fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (fd < 0) {
        fprintf(stderr, "codex_wii: l2cap socket failed: %s\n",
            strerror(errno));
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.l2_family = AF_BLUETOOTH;
    sa.l2_psm = cpu_le16(psm);
    sa.l2_cid = 0;
    sa.l2_bdaddr_type = 0;
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        fprintf(stderr, "codex_wii: l2cap bind psm=0x%04x failed: %s\n",
            psm, strerror(errno));
        close(fd);
        return -1;
    }
    if (listen(fd, 1) != 0) {
        fprintf(stderr, "codex_wii: l2cap listen psm=0x%04x failed: %s\n",
            psm, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int l2cap_connect_channel(const unsigned char *wii_addr,
                                 uint16_t psm, int timeout_ms) {
    int fd;
    struct sockaddr_l2 sa;
    struct pollfd pfd;
    int error;
    socklen_t error_len = sizeof(error);

    fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (fd < 0) return -1;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        close(fd);
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.l2_family = AF_BLUETOOTH;
    sa.l2_psm = cpu_le16(psm);
    memcpy(sa.l2_bdaddr, wii_addr, 6);
    sa.l2_bdaddr_type = 0;

    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) return fd;
    if (errno != EINPROGRESS) {
        /* Older kernels return a blocking connect() immediately; treat
           EINPROGRESS as the normal async path. */
        close(fd);
        return -1;
    }
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    if (poll(&pfd, 1, timeout_ms) <= 0) {
        close(fd);
        errno = ETIMEDOUT;
        return -1;
    }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &error_len) != 0 ||
        error != 0) {
        close(fd);
        errno = error ? error : EIO;
        return -1;
    }
    return fd;
}

/* ------------------------------------------------------------------ */
/* Wiimote service record via bluetoothd's local sdpd socket          */
/* ------------------------------------------------------------------ */
/*
 * When a system SDP server already owns PSM 1 (bluetoothd on the hub),
 * the Wiimote HID record is registered in its database over
 * /var/run/sdp so the console's service search still resolves.
 * Registered without SDP_RECORD_PERSIST: sdpd drops the record as soon
 * as the session socket closes, so cleanup is automatic on every exit.
 */

#define SDPD_SOCKET_PATH "/var/run/sdp"
#define SDP_SVC_REGISTER_REQ 0x75
#define SDP_SVC_REGISTER_RSP 0x76
#define SDP_SVC_REMOVE_REQ 0x79
#define SDP_SVC_REMOVE_RSP 0x80
#define SDP_ERROR_RSP 0x01
/* sdp_device_record_register_binary flags (lib/sdp_lib.h) */
#define SDP_RECORD_PERSIST 0x01
#define SDP_DEVICE_RECORD 0x02

/* A real Wiimote's HID service record, 463 bytes — from
 * rnconrad/WiimoteEmulator sdp.c (a capture of a genuine RVL-CNT-01). */
static const unsigned char wii_sdp_record[463] = {
    0x36, 0x01, 0xCC, 0x09, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x00, 0x00, 0x09,
    0x00, 0x01, 0x35, 0x03, 0x19, 0x11, 0x24, 0x09, 0x00, 0x04, 0x35, 0x0D,
    0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x11, 0x35, 0x03, 0x19, 0x00,
    0x11, 0x09, 0x00, 0x05, 0x35, 0x03, 0x19, 0x10, 0x02, 0x09, 0x00, 0x06,
    0x35, 0x09, 0x09, 0x65, 0x6E, 0x09, 0x00, 0x6A, 0x09, 0x01, 0x00, 0x09,
    0x00, 0x09, 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x24, 0x09, 0x01, 0x00,
    0x09, 0x00, 0x0D, 0x35, 0x0F, 0x35, 0x0D, 0x35, 0x06, 0x19, 0x01, 0x00,
    0x09, 0x00, 0x13, 0x35, 0x03, 0x19, 0x00, 0x11, 0x09, 0x01, 0x00, 0x25,
    0x13, 0x4E, 0x69, 0x6E, 0x74, 0x65, 0x6E, 0x64, 0x6F, 0x20, 0x52, 0x56,
    0x4C, 0x2D, 0x43, 0x4E, 0x54, 0x2D, 0x30, 0x31, 0x09, 0x01, 0x01, 0x25,
    0x13, 0x4E, 0x69, 0x6E, 0x74, 0x65, 0x6E, 0x64, 0x6F, 0x20, 0x52, 0x56,
    0x4C, 0x2D, 0x43, 0x4E, 0x54, 0x2D, 0x30, 0x31, 0x09, 0x01, 0x02, 0x25,
    0x08, 0x4E, 0x69, 0x6E, 0x74, 0x65, 0x6E, 0x64, 0x6F, 0x09, 0x02, 0x00,
    0x09, 0x01, 0x00, 0x09, 0x02, 0x01, 0x09, 0x01, 0x11, 0x09, 0x02, 0x02,
    0x08, 0x04, 0x09, 0x02, 0x03, 0x08, 0x33, 0x09, 0x02, 0x04, 0x28, 0x00,
    0x09, 0x02, 0x05, 0x28, 0x01, 0x09, 0x02, 0x06, 0x35, 0xDF, 0x35, 0xDD,
    0x08, 0x22, 0x25, 0xD9, 0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0x85, 0x10,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x01, 0x06, 0x00, 0xFF,
    0x09, 0x01, 0x91, 0x00, 0x85, 0x11, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00,
    0x85, 0x12, 0x95, 0x02, 0x09, 0x01, 0x91, 0x00, 0x85, 0x13, 0x95, 0x01,
    0x09, 0x01, 0x91, 0x00, 0x85, 0x14, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00,
    0x85, 0x15, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00, 0x85, 0x16, 0x95, 0x15,
    0x09, 0x01, 0x91, 0x00, 0x85, 0x17, 0x95, 0x06, 0x09, 0x01, 0x91, 0x00,
    0x85, 0x18, 0x95, 0x15, 0x09, 0x01, 0x91, 0x00, 0x85, 0x19, 0x95, 0x01,
    0x09, 0x01, 0x91, 0x00, 0x85, 0x1A, 0x95, 0x01, 0x09, 0x01, 0x91, 0x00,
    0x85, 0x20, 0x95, 0x06, 0x09, 0x01, 0x81, 0x00, 0x85, 0x21, 0x95, 0x15,
    0x09, 0x01, 0x81, 0x00, 0x85, 0x22, 0x95, 0x04, 0x09, 0x01, 0x81, 0x00,
    0x85, 0x30, 0x95, 0x02, 0x09, 0x01, 0x81, 0x00, 0x85, 0x31, 0x95, 0x05,
    0x09, 0x01, 0x81, 0x00, 0x85, 0x32, 0x95, 0x0A, 0x09, 0x01, 0x81, 0x00,
    0x85, 0x33, 0x95, 0x11, 0x09, 0x01, 0x81, 0x00, 0x85, 0x34, 0x95, 0x15,
    0x09, 0x01, 0x81, 0x00, 0x85, 0x35, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00,
    0x85, 0x36, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x37, 0x95, 0x15,
    0x09, 0x01, 0x81, 0x00, 0x85, 0x3D, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00,
    0x85, 0x3E, 0x95, 0x15, 0x09, 0x01, 0x81, 0x00, 0x85, 0x3F, 0x95, 0x15,
    0x09, 0x01, 0x81, 0x00, 0xC0, 0x09, 0x02, 0x07, 0x35, 0x08, 0x35, 0x06,
    0x09, 0x04, 0x09, 0x09, 0x01, 0x00, 0x09, 0x02, 0x08, 0x28, 0x00, 0x09,
    0x02, 0x09, 0x28, 0x01, 0x09, 0x02, 0x0A, 0x28, 0x01, 0x09, 0x02, 0x0B,
    0x09, 0x01, 0x00, 0x09, 0x02, 0x0C, 0x09, 0x0C, 0x80, 0x09, 0x02, 0x0D,
    0x28, 0x00, 0x09, 0x02, 0x0E, 0x28, 0x00,
};

static int sdpd_open(void) {
    struct sockaddr_un address;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path, sizeof(address.sun_path), "%s",
        SDPD_SOCKET_PATH);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int sdpd_read_exact(int fd, unsigned char *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t got = read(fd, buf + done, len - done);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return -1;
        done += (size_t)got;
    }
    return 0;
}

/*
 * One request/response on an sdpd session.  sdpd reads the whole PDU in
 * a single recv(), so the request goes out in one write.
 */
static int sdpd_transact(int fd, unsigned int pdu_id,
                         const unsigned char *params, size_t params_len,
                         unsigned int *rsp_pdu, unsigned char *rsp,
                         size_t rsp_cap, size_t *rsp_len,
                         char *err, size_t errlen) {
    static unsigned char request[5 + 512];
    static unsigned int transaction;
    unsigned char header[5];
    unsigned int rsp_tid;
    size_t plen;
    ssize_t written;

    if (params_len + 5 > sizeof(request)) {
        snprintf(err, errlen, "request too large");
        return -1;
    }
    transaction = (transaction + 1) & 0xffff;
    request[0] = (unsigned char)pdu_id;
    request[1] = (unsigned char)(transaction >> 8);
    request[2] = (unsigned char)transaction;
    request[3] = (unsigned char)(params_len >> 8);
    request[4] = (unsigned char)params_len;
    memcpy(request + 5, params, params_len);
    do {
        written = send(fd, request, 5 + params_len, MSG_NOSIGNAL);
    } while (written < 0 && errno == EINTR);
    if (written != (ssize_t)(5 + params_len)) {
        snprintf(err, errlen, "write: %s",
            written < 0 ? strerror(errno) : "short write");
        return -1;
    }
    if (sdpd_read_exact(fd, header, sizeof(header)) != 0) {
        snprintf(err, errlen, "read: %s", strerror(errno));
        return -1;
    }
    rsp_tid = ((unsigned int)header[1] << 8) | header[2];
    plen = ((size_t)header[3] << 8) | header[4];
    if (rsp_tid != transaction || plen > rsp_cap) {
        snprintf(err, errlen, "bad response tid=0x%04x len=%u",
            rsp_tid, (unsigned int)plen);
        return -1;
    }
    if (sdpd_read_exact(fd, rsp, plen) != 0) {
        snprintf(err, errlen, "read: %s", strerror(errno));
        return -1;
    }
    *rsp_pdu = header[0];
    *rsp_len = plen;
    return 0;
}

static void sdpd_remove_record(int fd, uint32_t handle);

/*
 * Publishes the Wiimote HID record in the local SDP database and returns
 * the open session fd (the record lives exactly as long as the socket).
 * On success *handle_out receives the allocated record handle.
 */
static int sdpd_register_wiimote(uint32_t *handle_out,
                                 char *err, size_t errlen) {
    unsigned char params[1 + sizeof(wii_sdp_record)];
    unsigned char rsp[64];
    size_t rsp_len;
    unsigned int rsp_pdu;
    int fd;

    fd = sdpd_open();
    if (fd < 0) {
        snprintf(err, errlen, "connect %s: %s", SDPD_SOCKET_PATH,
            strerror(errno));
        return -1;
    }
    /*
     * The record embeds handle 0x10000; if a stale registration from a
     * killed run still occupies it, sdpd would silently keep the old
     * (non-collectable) record.  Remove it first — failure is fine.
     */
    sdpd_remove_record(fd, 0x10000);
    params[0] = 0; /* no persist, no device record: plain service record */
    memcpy(params + 1, wii_sdp_record, sizeof(wii_sdp_record));
    if (sdpd_transact(fd, SDP_SVC_REGISTER_REQ, params, sizeof(params),
            &rsp_pdu, rsp, sizeof(rsp), &rsp_len, err, errlen) != 0) {
        close(fd);
        return -1;
    }
    if (rsp_pdu == SDP_ERROR_RSP) {
        snprintf(err, errlen, "record refused (sdp error)");
        close(fd);
        return -1;
    }
    if (rsp_pdu != SDP_SVC_REGISTER_RSP || rsp_len < 4) {
        snprintf(err, errlen, "unexpected register response 0x%02x",
            rsp_pdu);
        close(fd);
        return -1;
    }
    *handle_out = ((uint32_t)rsp[0] << 24) | ((uint32_t)rsp[1] << 16) |
        ((uint32_t)rsp[2] << 8) | rsp[3];
    return fd;
}

static void sdpd_remove_record(int fd, uint32_t handle) {
    unsigned char params[4];
    unsigned char rsp[16];
    size_t rsp_len;
    unsigned int rsp_pdu;
    char err[96];

    params[0] = (unsigned char)(handle >> 24);
    params[1] = (unsigned char)(handle >> 16);
    params[2] = (unsigned char)(handle >> 8);
    params[3] = (unsigned char)handle;
    if (sdpd_transact(fd, SDP_SVC_REMOVE_REQ, params, sizeof(params),
            &rsp_pdu, rsp, sizeof(rsp), &rsp_len, err, sizeof(err)) != 0 ||
        rsp_pdu != SDP_SVC_REMOVE_RSP) {
        fprintf(stderr, "codex_wii: sdpd remove handle=0x%08lx: %s\n",
            (unsigned long)handle, err);
    }
}

/* ------------------------------------------------------------------ */
/* Event-driven pairing / power state machine                         */
/* ------------------------------------------------------------------ */

enum wii_mode {
    MODE_DISCOVER,
    MODE_PAIR,
    MODE_STATE,
    MODE_POWER,
    MODE_OFF,
    MODE_ON
};

struct wii_ctx {
    int mode;
    int fd;
    unsigned char wii[6];
    char wii_str[18];
    int found;              /* saw the console (discover) */
    int connected;
    uint16_t handle;
    unsigned char link_key[16];
    int have_key;
    int key_seen;
    int auth_ok;
    int role_slave_seen;
    int activity_seen;      /* any auth/role traffic while connected */
    int off_ready;          /* HID data channel usable */
    int sniffed;
    long grace_deadline;
    long phase_deadline;
    long connect_sent_at;
    int connect_pending;
    int disconnect_pending;
    int pair_done;
    int finished;
    int success;
    char state[16];
    char error[96];
    int pin_zero;
    int trace;
    long trace_t0;
    /* accepted channel sockets for the pairing emulation */
    int sdp_sock;
    int ctrl_sock;
    int data_sock;
    int sdp_listen;
    int ctrl_listen;
    int data_listen;
    /* bluetoothd sdpd session while our record is registered */
    int sdpd_fd;
    uint32_t sdpd_handle;
    /* outgoing power-off channels */
    int off_ctrl_req;
    int off_data_req;
};

static void ctx_close_channels(struct wii_ctx *ctx) {
    /* Closing sdpd_fd drops the registered record (non-persistent). */
    int *socks[] = { &ctx->sdp_sock, &ctx->ctrl_sock, &ctx->data_sock,
        &ctx->sdp_listen, &ctx->ctrl_listen, &ctx->data_listen,
        &ctx->sdpd_fd };
    size_t i;
    for (i = 0; i < sizeof(socks) / sizeof(socks[0]); i++) {
        if (*socks[i] >= 0) {
            close(*socks[i]);
            *socks[i] = -1;
        }
    }
}

static void send_disconnect(struct wii_ctx *ctx, unsigned char reason) {
    unsigned char params[3];
    if (!ctx->connected) return;
    put_le16(params, ctx->handle);
    params[2] = reason;
    if (hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_DISCONNECT, params, 3) == 0) {
        ctx->disconnect_pending = 1;
    }
}

static void start_connect(struct wii_ctx *ctx) {
    unsigned char params[13];
    memcpy(params, ctx->wii, 6);
    put_le16(params + 6, 0xcc18); /* DM/DH packet types, like hcitool cc */
    params[8] = 0x02;             /* page scan repetition mode R2 */
    params[9] = 0;
    put_le16(params + 10, 0);
    params[12] = 1;               /* allow role switch */
    if (hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_CREATE_CONN, params, 13) == 0) {
        ctx->connect_pending = 1;
        ctx->connect_sent_at = now_ms();
    } else {
        snprintf(ctx->error, sizeof(ctx->error), "connect send failed");
        ctx->finished = 1;
    }
}

static void reply_link_key(struct wii_ctx *ctx, const unsigned char *bdaddr) {
    char peer[18];
    unsigned char params[22];

    format_addr(bdaddr, peer, sizeof(peer));
    memcpy(params, bdaddr, 6);
    if (ctx->mode == MODE_PAIR ||
        read_stored_link_key(peer, ctx->link_key) == 0) {
        if (ctx->mode == MODE_PAIR) {
            /* Fresh bond: refuse so the controller falls through to PIN. */
            hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_LINK_KEY_NEG_REPLY,
                bdaddr, 6);
            fprintf(stderr, "codex_wii: link-key-request %s -> negative\n",
                peer);
        } else {
            memcpy(params + 6, ctx->link_key, 16);
            hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_LINK_KEY_REPLY, params, 22);
            ctx->have_key = 1;
            fprintf(stderr, "codex_wii: link-key-request %s -> stored key\n",
                peer);
        }
    } else {
        hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_LINK_KEY_NEG_REPLY, bdaddr, 6);
        fprintf(stderr, "codex_wii: link-key-request %s -> none stored\n",
            peer);
    }
}

static void reply_pin(struct wii_ctx *ctx, const unsigned char *bdaddr) {
    unsigned char params[23];

    memcpy(params, bdaddr, 6);
    if (ctx->pin_zero) {
        params[6] = 4;
        memset(params + 7, 0, 16);
    } else {
        /* A real Wiimote answers with the requester's address. */
        params[6] = 6;
        memset(params + 7, 0, 16);
        memcpy(params + 7, bdaddr, 6);
    }
    hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_PIN_REPLY, params, 23);
    fprintf(stderr, "codex_wii: pin-request -> reply (%s)\n",
        ctx->pin_zero ? "zero" : "peer-address");
}

static void reply_io_cap(struct wii_ctx *ctx, const unsigned char *bdaddr) {
    unsigned char params[9];

    memcpy(params, bdaddr, 6);
    params[6] = 0x03; /* NoInputNoOutput -> Just Works */
    params[7] = 0x00; /* no OOB data */
    params[8] = 0x00; /* no MITM, no dedicated bonding */
    hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_IO_CAP_REPLY, params, 9);
}

static void confirm_pairing(struct wii_ctx *ctx, const unsigned char *bdaddr) {
    unsigned char params[6];
    memcpy(params, bdaddr, 6);
    hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_USER_CONFIRM_REPLY, params, 6);
}

static void handle_event(struct wii_ctx *ctx, unsigned int event,
                         const unsigned char *payload, size_t payload_len) {
    char peer[18];

    if (ctx->trace) {
        fprintf(stderr, "codex_wii: t=%ld evt=0x%02x len=%u\n",
            now_ms() - ctx->trace_t0, event, (unsigned int)payload_len);
    }
    switch (event) {
    case EVT_CONN_REQUEST:
        if (payload_len < 10) break;
        format_addr(payload, peer, sizeof(peer));
        fprintf(stderr, "codex_wii: conn-request %s cod=0x%06lx type=%u\n",
            peer, (unsigned long)get_le24(payload + 6), payload[9]);
        if (ctx->mode == MODE_DISCOVER) {
            if (get_le24(payload + 6) == WII_COD && payload[9] == 1) {
                unsigned char params[7];
                memcpy(ctx->wii, payload, 6);
                snprintf(ctx->wii_str, sizeof(ctx->wii_str), "%s", peer);
                ctx->found = 1;
                memcpy(params, payload, 6);
                params[6] = 0x0f; /* host busy / rejected */
                hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_REJECT_CONN, params, 7);
                ctx->finished = 1;
                ctx->success = 1;
            }
        } else if (ctx->mode == MODE_PAIR && !ctx->connected) {
            if (get_le24(payload + 6) == WII_COD && payload[9] == 1) {
                unsigned char params[7];
                memcpy(ctx->wii, payload, 6);
                snprintf(ctx->wii_str, sizeof(ctx->wii_str), "%s", peer);
                memcpy(params, payload, 6);
                params[6] = 0x01; /* slave role, console stays master */
                if (hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_ACCEPT_CONN,
                        params, 7) == 0) {
                    fprintf(stderr, "codex_wii: accepting console %s\n", peer);
                }
            } else {
                unsigned char params[7];
                memcpy(params, payload, 6);
                params[6] = 0x0f;
                hci_cmd(ctx->fd, OGF_LINK_CTL, OCF_REJECT_CONN, params, 7);
            }
        }
        break;
    case EVT_CONN_COMPLETE:
        if (payload_len < 11 || payload[0] != 0) {
            if (ctx->connect_pending) {
                ctx->connect_pending = 0;
                if (ctx->mode == MODE_STATE) {
                    /* Page timed out or was refused: standby accepts the
                       wake connection, so this means absent or RF-dead. */
                    snprintf(ctx->state, sizeof(ctx->state), "unreachable");
                    ctx->success = 1;
                } else {
                    snprintf(ctx->error, sizeof(ctx->error),
                        "connect failed status=%u",
                        payload_len ? payload[0] : 0xff);
                }
                ctx->finished = 1;
            }
            break;
        }
        if (payload[9] != 1) break; /* not an ACL link */
        if (ctx->connect_pending &&
            memcmp(payload + 3, ctx->wii, 6) != 0) break;
        ctx->handle = get_le16(payload + 1);
        ctx->connected = 1;
        ctx->connect_pending = 0;
        ctx->phase_deadline = now_ms() + ROLE_WATCH_MS;
        fprintf(stderr, "codex_wii: connected handle=0x%04x\n", ctx->handle);
        if (ctx->mode == MODE_POWER || ctx->mode == MODE_OFF ||
            ctx->mode == MODE_STATE) {
            /* Like a real remote: open the HID channels to the console.
               A running console accepts them, standby refuses — that is
               also the on/off discriminator for state probes. */
            ctx->off_ctrl_req = 1;
        }
        break;
    case EVT_DISCONN_COMPLETE:
        if (payload_len < 4) break;
        if (get_le16(payload + 1) != ctx->handle) break;
        fprintf(stderr, "codex_wii: disconnected reason=0x%02x\n",
            payload[3]);
        ctx->connected = 0;
        ctx->disconnect_pending = 0;
        switch (ctx->mode) {
        case MODE_POWER:
            ctx->success = 1;
            ctx->finished = 1;
            break;
        case MODE_STATE:
            snprintf(ctx->state, sizeof(ctx->state), "%s",
                ctx->activity_seen || ctx->role_slave_seen ? "on" : "off");
            ctx->success = 1;
            ctx->finished = 1;
            break;
        case MODE_OFF:
            ctx->success = 1;
            ctx->finished = 1;
            break;
        case MODE_PAIR:
            if (ctx->auth_ok || ctx->key_seen) {
                ctx->pair_done = 1;
                ctx->success = 1;
            } else {
                snprintf(ctx->error, sizeof(ctx->error),
                    "console dropped link before pairing finished");
            }
            ctx->finished = 1;
            break;
        default:
            break;
        }
        break;
    case EVT_ROLE_CHANGE:
        if (payload_len >= 8) {
            ctx->role_slave_seen = payload[7] == 1;
            ctx->activity_seen = 1;
        }
        break;
    case EVT_MODE_CHANGE:
        if (payload_len >= 6 && ctx->connected &&
            get_le16(payload + 1) == ctx->handle && payload[3] == 2) {
            ctx->sniffed = 1;
            if (ctx->mode == MODE_PAIR && ctx->auth_ok) {
                send_disconnect(ctx, REASON_USER_ENDED);
                ctx->pair_done = 1;
            } else if ((ctx->mode == MODE_POWER ||
                    ctx->mode == MODE_OFF) && ctx->off_ready) {
                send_disconnect(ctx, REASON_POWER_OFF);
            }
        }
        break;
    case EVT_LINK_KEY_REQUEST:
        if (payload_len >= 6) {
            ctx->activity_seen = 1;
            reply_link_key(ctx, payload);
        }
        break;
    case EVT_PIN_CODE_REQUEST:
        if (payload_len >= 6) {
            ctx->activity_seen = 1;
            reply_pin(ctx, payload);
        }
        break;
    case EVT_IO_CAP_REQUEST:
        if (payload_len >= 6) {
            ctx->activity_seen = 1;
            reply_io_cap(ctx, payload);
        }
        break;
    case EVT_USER_CONFIRM_REQUEST:
        if (payload_len >= 6) confirm_pairing(ctx, payload);
        break;
    case EVT_LINK_KEY_NOTIFY:
        if (payload_len >= 23) {
            format_addr(payload, peer, sizeof(peer));
            memcpy(ctx->link_key, payload + 6, 16);
            ctx->have_key = 1;
            ctx->key_seen = 1;
            ctx->activity_seen = 1;
            if (persist_link_key(peer, payload + 6, payload[22]) == 0) {
                fprintf(stderr, "codex_wii: link-key saved peer=%s\n", peer);
            }
        }
        break;
    case EVT_AUTH_COMPLETE:
        if (payload_len >= 3 && ctx->connected &&
            get_le16(payload + 1) == ctx->handle) {
            fprintf(stderr, "codex_wii: auth-complete status=%u\n",
                payload[0]);
            if (payload[0] == 0) {
                ctx->auth_ok = 1;
                ctx->grace_deadline = now_ms() + 4000;
            } else if (ctx->mode == MODE_PAIR) {
                snprintf(ctx->error, sizeof(ctx->error),
                    "authentication failed status=%u", payload[0]);
                send_disconnect(ctx, REASON_USER_ENDED);
            }
        }
        break;
    case EVT_SIMPLE_PAIRING_COMPLETE:
        if (payload_len >= 7 && payload[0] != 0 && ctx->mode == MODE_PAIR) {
            snprintf(ctx->error, sizeof(ctx->error),
                "ssp failed status=%u", payload[0]);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Command implementations                                            */
/* ------------------------------------------------------------------ */

static void json_result(struct wii_ctx *ctx, const char *command) {
    printf("{\"ok\":%s,\"command\":\"%s\"",
        ctx->success ? "true" : "false", command);
    if (ctx->wii_str[0]) printf(",\"wiiMac\":\"%s\"", ctx->wii_str);
    if (ctx->state[0]) printf(",\"state\":\"%s\"", ctx->state);
    if (ctx->mode == MODE_PAIR) {
        printf(",\"paired\":%s", ctx->pair_done ? "true" : "false");
    }
    if (ctx->error[0]) printf(",\"error\":\"%s\"", ctx->error);
    printf("}\n");
}

static int run_discover_or_pair(struct wii_ctx *ctx, int timeout_s) {
    struct adapter_saved saved;
    long deadline = now_ms() + (long)timeout_s * 1000;

    if (adapter_snapshot(ctx->fd, &saved) != 0) {
        snprintf(ctx->error, sizeof(ctx->error), "adapter snapshot failed");
        return 1;
    }
    if (adapter_impersonate_remote(ctx->fd, NULL, NULL) != 0) {
        snprintf(ctx->error, sizeof(ctx->error),
            "adapter impersonation failed");
        adapter_restore(ctx->fd, &saved);
        return 1;
    }
    fprintf(stderr, "codex_wii: listening as %s (cod 0x%06x)\n",
        WII_REMOTE_NAME, WII_REMOTE_COD);

    if (ctx->mode == MODE_PAIR) {
        ctx->sdp_listen = l2cap_listen(SDP_PSM);
        if (ctx->sdp_listen < 0) {
            /*
             * PSM 1 already has a server (bluetoothd): publish the
             * Wiimote record in its database instead.  The session fd
             * stays open so the record lives for this pairing run.
             */
            char sdp_err[128] = "";
            ctx->sdpd_fd = sdpd_register_wiimote(&ctx->sdpd_handle,
                sdp_err, sizeof(sdp_err));
            if (ctx->sdpd_fd < 0) {
                snprintf(ctx->error, sizeof(ctx->error),
                    "sdp unavailable: %s", sdp_err);
                ctx_close_channels(ctx);
                adapter_restore(ctx->fd, &saved);
                return 1;
            }
            fprintf(stderr,
                "codex_wii: sdpd registered record handle=0x%08lx\n",
                (unsigned long)ctx->sdpd_handle);
        }
        ctx->ctrl_listen = l2cap_listen(HID_CONTROL_PSM);
        ctx->data_listen = l2cap_listen(HID_DATA_PSM);
        if (ctx->ctrl_listen < 0 || ctx->data_listen < 0) {
            snprintf(ctx->error, sizeof(ctx->error),
                "l2cap listeners unavailable");
            ctx_close_channels(ctx);
            adapter_restore(ctx->fd, &saved);
            return 1;
        }
    }

    while (!ctx->finished && !stop_requested && now_ms() < deadline) {
        struct pollfd pfds[8];
        int n = 0;
        int idx_sdp = -1, idx_ctrl = -1, idx_data = -1;
        int idx_sdp_l = -1, idx_ctrl_l = -1, idx_data_l = -1;
        int timeout = 500;
        int rc;

        pfds[n].fd = ctx->fd;
        pfds[n].events = POLLIN;
        pfds[n++].revents = 0;
        if (ctx->sdp_listen >= 0) {
            idx_sdp_l = n;
            pfds[n].fd = ctx->sdp_listen;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->ctrl_listen >= 0) {
            idx_ctrl_l = n;
            pfds[n].fd = ctx->ctrl_listen;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->data_listen >= 0) {
            idx_data_l = n;
            pfds[n].fd = ctx->data_listen;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->sdp_sock >= 0) {
            idx_sdp = n;
            pfds[n].fd = ctx->sdp_sock;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->ctrl_sock >= 0) {
            idx_ctrl = n;
            pfds[n].fd = ctx->ctrl_sock;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->data_sock >= 0) {
            idx_data = n;
            pfds[n].fd = ctx->data_sock;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        rc = poll(pfds, (nfds_t)n, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            snprintf(ctx->error, sizeof(ctx->error), "poll: %s",
                strerror(errno));
            break;
        }
        if (rc > 0 && (pfds[0].revents & POLLIN)) {
            unsigned char buf[1024];
            int incoming;
            ssize_t length = receive_hci_packet(ctx->fd, buf, sizeof(buf),
                &incoming);
            if (length > 0) {
                unsigned int event;
                const unsigned char *payload;
                size_t payload_len;
                if (parse_event(buf, length, &event, &payload, &payload_len)) {
                    handle_event(ctx, event, payload, payload_len);
                }
            }
        }
        if (rc > 0 && idx_sdp_l >= 0 && (pfds[idx_sdp_l].revents & POLLIN)) {
            ctx->sdp_sock = accept(ctx->sdp_listen, NULL, NULL);
            fprintf(stderr, "codex_wii: sdp channel opened fd=%d\n",
                ctx->sdp_sock);
        }
        if (rc > 0 && idx_ctrl_l >= 0 && (pfds[idx_ctrl_l].revents & POLLIN)) {
            ctx->ctrl_sock = accept(ctx->ctrl_listen, NULL, NULL);
            fprintf(stderr, "codex_wii: hid control channel opened fd=%d\n",
                ctx->ctrl_sock);
        }
        if (rc > 0 && idx_data_l >= 0 && (pfds[idx_data_l].revents & POLLIN)) {
            ctx->data_sock = accept(ctx->data_listen, NULL, NULL);
            fprintf(stderr, "codex_wii: hid data channel opened fd=%d\n",
                ctx->data_sock);
        }
        if (rc > 0 && idx_sdp >= 0 && (pfds[idx_sdp].revents & POLLIN)) {
            unsigned char pkt[512];
            ssize_t got = read(ctx->sdp_sock, pkt, sizeof(pkt));
            if (got <= 0) {
                close(ctx->sdp_sock);
                ctx->sdp_sock = -1;
            } else {
                if (ctx->auth_ok) ctx->grace_deadline = now_ms() + 4000;
                table_respond(ctx->sdp_sock, sdp_requests,
                    sizeof(sdp_requests) / sizeof(sdp_requests[0]),
                    pkt, (size_t)got);
            }
        }
        if (rc > 0 && idx_ctrl >= 0 && (pfds[idx_ctrl].revents & POLLIN)) {
            unsigned char pkt[64];
            ssize_t got = read(ctx->ctrl_sock, pkt, sizeof(pkt));
            if (got <= 0) {
                close(ctx->ctrl_sock);
                ctx->ctrl_sock = -1;
            } else if (ctx->auth_ok) {
                ctx->grace_deadline = now_ms() + 4000;
            }
        }
        if (rc > 0 && idx_data >= 0 && (pfds[idx_data].revents & POLLIN)) {
            unsigned char pkt[512];
            ssize_t got = read(ctx->data_sock, pkt, sizeof(pkt));
            if (got <= 0) {
                close(ctx->data_sock);
                ctx->data_sock = -1;
            } else {
                if (ctx->auth_ok) ctx->grace_deadline = now_ms() + 4000;
                table_respond(ctx->data_sock, hid_requests,
                    sizeof(hid_requests) / sizeof(hid_requests[0]),
                    pkt, (size_t)got);
            }
        }
        if (ctx->auth_ok && !ctx->pair_done && ctx->grace_deadline &&
            now_ms() >= ctx->grace_deadline) {
            /* Authentication done, key stored; the link went quiet. */
            send_disconnect(ctx, REASON_USER_ENDED);
            ctx->pair_done = 1;
            ctx->grace_deadline = 0;
        }
    }

    ctx_close_channels(ctx);
    if (ctx->connected) {
        send_disconnect(ctx, REASON_USER_ENDED);
        {
            long end = now_ms() + 3000;
            while (ctx->disconnect_pending && now_ms() < end) {
                struct pollfd pfd;
                unsigned char buf[256];
                ssize_t length;
                pfd.fd = ctx->fd;
                pfd.events = POLLIN;
                pfd.revents = 0;
                if (poll(&pfd, 1, 250) <= 0) continue;
                length = receive_hci_packet(ctx->fd, buf, sizeof(buf), NULL);
                if (length > 0) {
                    unsigned int event;
                    const unsigned char *payload;
                    size_t payload_len;
                    if (parse_event(buf, length, &event, &payload,
                            &payload_len)) {
                        handle_event(ctx, event, payload, payload_len);
                    }
                }
            }
        }
    }
    adapter_restore(ctx->fd, &saved);
    if (!ctx->finished) {
        snprintf(ctx->error, sizeof(ctx->error), "timeout");
    }
    return ctx->success ? 0 : 1;
}

/*
 * Resets the per-run link state so the discrete on/off verbs can run a
 * state probe first and then reuse the ctx for the action pass.
 */
static void ctx_reset_link_state(struct wii_ctx *ctx) {
    ctx->finished = 0;
    ctx->success = 0;
    ctx->connected = 0;
    ctx->handle = 0;
    ctx->disconnect_pending = 0;
    ctx->phase_deadline = 0;
    ctx->sniffed = 0;
    ctx->auth_ok = 0;
    ctx->pair_done = 0;
    ctx->activity_seen = 0;
    ctx->role_slave_seen = 0;
    ctx->grace_deadline = 0;
    ctx->off_ready = 0;
    ctx->off_ctrl_req = 0;
    ctx->off_data_req = 0;
    ctx->state[0] = 0;
    ctx->error[0] = 0;
}

static int run_connect_mode(struct wii_ctx *ctx) {
    long deadline = now_ms() + CONNECT_MS;
    int l2cap_off_tried = 0;
    struct adapter_saved saved;
    int impersonated = 0;

    /*
     * Present the Wiimote identity before connecting, like a real remote
     * does for every connect: the console only negotiates a HID session
     * with what looks like its paired remote, and it only honours the
     * power-off disconnect reason on that established session.
     */
    if (adapter_snapshot(ctx->fd, &saved) == 0 &&
        adapter_impersonate_remote(ctx->fd, NULL, NULL) == 0) {
        impersonated = 1;
    }
    /*
     * Also listen for console-initiated HID channels — depending on its
     * state the console may open the control/interrupt channels to the
     * remote itself instead of answering remote-initiated connects.
     */
    ctx->ctrl_listen = l2cap_listen(HID_CONTROL_PSM);
    ctx->data_listen = l2cap_listen(HID_DATA_PSM);
    if (ctx->ctrl_listen < 0 || ctx->data_listen < 0) {
        fprintf(stderr, "codex_wii: hid channel listeners unavailable\n");
    }
    run_hciconfig("putkey", ctx->wii_str); /* pre-load stored key */
    start_connect(ctx);
    if (!ctx->connect_pending) {
        if (impersonated) adapter_restore(ctx->fd, &saved);
        return 1;
    }

    while (!ctx->finished && !stop_requested && now_ms() < deadline) {
        struct pollfd pfds[8];
        int n = 0;
        int idx_ctrl = -1, idx_data = -1;
        int idx_ctrl_l = -1, idx_data_l = -1;
        int rc;

        pfds[n].fd = ctx->fd;
        pfds[n].events = POLLIN;
        pfds[n++].revents = 0;
        if (ctx->ctrl_listen >= 0) {
            idx_ctrl_l = n;
            pfds[n].fd = ctx->ctrl_listen;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->data_listen >= 0) {
            idx_data_l = n;
            pfds[n].fd = ctx->data_listen;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->ctrl_sock >= 0) {
            idx_ctrl = n;
            pfds[n].fd = ctx->ctrl_sock;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        if (ctx->data_sock >= 0) {
            idx_data = n;
            pfds[n].fd = ctx->data_sock;
            pfds[n].events = POLLIN;
            pfds[n++].revents = 0;
        }
        rc = poll(pfds, (nfds_t)n, 250);
        if (rc < 0) {
            if (errno == EINTR) continue;
            snprintf(ctx->error, sizeof(ctx->error), "poll: %s",
                strerror(errno));
            break;
        }
        if (rc > 0 && (pfds[0].revents & POLLIN)) {
            unsigned char buf[1024];
            int incoming;
            ssize_t length = receive_hci_packet(ctx->fd, buf, sizeof(buf),
                &incoming);
            if (length > 0) {
                unsigned int event;
                const unsigned char *payload;
                size_t payload_len;
                if (parse_event(buf, length, &event, &payload, &payload_len)) {
                    handle_event(ctx, event, payload, payload_len);
                }
            }
        }
        if (rc > 0 && idx_ctrl_l >= 0 &&
            (pfds[idx_ctrl_l].revents & POLLIN)) {
            int accepted = accept(ctx->ctrl_listen, NULL, NULL);
            if (accepted >= 0) {
                if (ctx->ctrl_sock >= 0) {
                    close(accepted);
                } else {
                    ctx->ctrl_sock = accepted;
                    ctx->activity_seen = 1;
                    fprintf(stderr, "codex_wii: console opened hid "
                        "control channel\n");
                }
            }
        }
        if (rc > 0 && idx_data_l >= 0 &&
            (pfds[idx_data_l].revents & POLLIN)) {
            int accepted = accept(ctx->data_listen, NULL, NULL);
            if (accepted >= 0) {
                if (ctx->data_sock >= 0) {
                    close(accepted);
                } else {
                    ctx->data_sock = accepted;
                    ctx->activity_seen = 1;
                    fprintf(stderr, "codex_wii: console opened hid "
                        "data channel\n");
                }
            }
        }
        if (rc > 0 && idx_ctrl >= 0 && (pfds[idx_ctrl].revents & POLLIN)) {
            unsigned char pkt[64];
            if (read(ctx->ctrl_sock, pkt, sizeof(pkt)) <= 0) {
                close(ctx->ctrl_sock);
                ctx->ctrl_sock = -1;
            }
        }
        if (rc > 0 && idx_data >= 0 && (pfds[idx_data].revents & POLLIN)) {
            unsigned char pkt[512];
            ssize_t got = read(ctx->data_sock, pkt, sizeof(pkt));
            if (got <= 0) {
                close(ctx->data_sock);
                ctx->data_sock = -1;
            } else {
                table_respond(ctx->data_sock, hid_requests,
                    sizeof(hid_requests) / sizeof(hid_requests[0]),
                    pkt, (size_t)got);
            }
        }

        if (ctx->connected && ctx->mode != MODE_DISCOVER &&
            ctx->mode != MODE_PAIR) {
            /* Mirror the reference flow: open the HID control and data
               channels like a remote that just woke up, then let the
               console settle (sniff or grace timeout) before the
               power-off disconnect. */
            if (ctx->off_ctrl_req && ctx->ctrl_sock < 0 &&
                !l2cap_off_tried) {
                ctx->ctrl_sock = l2cap_connect_channel(ctx->wii,
                    HID_CONTROL_PSM, 1500);
                ctx->off_ctrl_req = 0;
                l2cap_off_tried = 1;
                fprintf(stderr, "codex_wii: hid control channel %s\n",
                    ctx->ctrl_sock >= 0 ? "open" : "failed");
                if (ctx->ctrl_sock >= 0) ctx->activity_seen = 1;
            }
        }
        if ((ctx->mode == MODE_POWER || ctx->mode == MODE_OFF) &&
            ctx->connected) {
            if (ctx->ctrl_sock >= 0 && ctx->data_sock < 0 &&
                !ctx->off_data_req) {
                ctx->data_sock = l2cap_connect_channel(ctx->wii,
                    HID_DATA_PSM, 1500);
                ctx->off_data_req = 1;
                fprintf(stderr, "codex_wii: hid data channel %s\n",
                    ctx->data_sock >= 0 ? "open" : "failed");
                if (ctx->data_sock >= 0) {
                    ctx->off_ready = 1;
                    ctx->grace_deadline = now_ms() + OFF_GRACE_MS;
                }
            }
            if (!ctx->off_ready && ctx->grace_deadline == 0 &&
                ((ctx->ctrl_sock < 0 && l2cap_off_tried) ||
                 (ctx->off_data_req && ctx->data_sock < 0))) {
                /* Channels refused — send the disconnect anyway; a
                   powered-on console watches the link regardless. */
                ctx->grace_deadline = now_ms() + 1000;
            }
            if (ctx->grace_deadline && now_ms() >= ctx->grace_deadline &&
                !ctx->disconnect_pending) {
                send_disconnect(ctx, REASON_POWER_OFF);
                ctx->grace_deadline = 0;
            }
        }
        if (ctx->mode == MODE_STATE && ctx->connected &&
            ctx->phase_deadline && now_ms() >= ctx->phase_deadline) {
            send_disconnect(ctx, REASON_USER_ENDED);
            ctx->phase_deadline = 0;
        }
    }

    ctx_close_channels(ctx);
    if (ctx->connected) {
        send_disconnect(ctx, REASON_USER_ENDED);
    }
    if (impersonated) adapter_restore(ctx->fd, &saved);
    ctx->connected = 0;
    if (!ctx->finished) {
        snprintf(ctx->error, sizeof(ctx->error), "timeout");
        if (ctx->mode == MODE_STATE) {
            snprintf(ctx->state, sizeof(ctx->state), "unreachable");
        }
    }
    return ctx->success ? 0 : 1;
}

int main(int argc, char **argv) {
    struct wii_ctx ctx;
    const char *verb;
    int timeout_s = DEFAULT_PAIR_TIMEOUT;
    int rc = 1;
    int i;

    memset(&ctx, 0, sizeof(ctx));
    ctx.mode = MODE_DISCOVER;
    ctx.sdp_sock = ctx.ctrl_sock = ctx.data_sock = -1;
    ctx.sdp_listen = ctx.ctrl_listen = ctx.data_listen = -1;
    ctx.sdpd_fd = -1;

    close_inherited_fds();
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (argc < 2) {
        fprintf(stderr,
            "usage: codex_wii discover|pair [--timeout SEC]\n"
            "       codex_wii state|power|on|off|unpair AA:BB:CC:DD:EE:FF\n");
        return 2;
    }
    verb = argv[1];
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_s = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--pin-zero") == 0) {
            ctx.pin_zero = 1;
        } else if (strcmp(argv[i], "--trace") == 0) {
            ctx.trace = 1;
            ctx.trace_t0 = now_ms();
        }
    }
    if (timeout_s < 10) timeout_s = 10;
    if (timeout_s > MAX_TIMEOUT) timeout_s = MAX_TIMEOUT;

    if (strcmp(verb, "discover") == 0) {
        ctx.mode = MODE_DISCOVER;
    } else if (strcmp(verb, "pair") == 0) {
        ctx.mode = MODE_PAIR;
    } else if (strcmp(verb, "state") == 0) {
        ctx.mode = MODE_STATE;
    } else if (strcmp(verb, "power") == 0 || strcmp(verb, "toggle") == 0) {
        ctx.mode = MODE_POWER;
    } else if (strcmp(verb, "off") == 0) {
        ctx.mode = MODE_OFF;
    } else if (strcmp(verb, "on") == 0) {
        ctx.mode = MODE_ON;
    } else if (strcmp(verb, "unpair") == 0) {
        /* handled below */
    } else {
        fprintf(stderr, "codex_wii: unknown command %s\n", verb);
        return 2;
    }

    if (ctx.mode >= MODE_STATE) {
        const char *mac = argc > 2 ? argv[2] : NULL;
        if (!safe_bt_address(mac) || parse_addr(mac, ctx.wii) != 0) {
            fprintf(stderr, "codex_wii: bad console address %s\n",
                mac ? mac : "(missing)");
            return 2;
        }
        snprintf(ctx.wii_str, sizeof(ctx.wii_str), "%s", mac);
    } else if (strcmp(verb, "on") == 0 || strcmp(verb, "unpair") == 0) {
        const char *mac = argc > 2 ? argv[2] : NULL;
        if (!safe_bt_address(mac) || parse_addr(mac, ctx.wii) != 0) {
            fprintf(stderr, "codex_wii: bad console address %s\n",
                mac ? mac : "(missing)");
            return 2;
        }
        snprintf(ctx.wii_str, sizeof(ctx.wii_str), "%s", mac);
    }

    if (strcmp(verb, "unpair") == 0) {
        unsigned char params[7];
        int removed = remove_stored_link_key(ctx.wii_str);
        int fd = hci_open();
        if (fd >= 0) {
            memcpy(params, ctx.wii, 6);
            params[6] = 0;
            cmd_sync(fd, OGF_HOST_CTL, OCF_DEL_STORED_KEY, params, 7,
                NULL, NULL, NULL, NULL);
            close(fd);
        }
        write_wii_store(ctx.wii_str, 0);
        ctx.success = removed == 0;
        if (!ctx.success) {
            snprintf(ctx.error, sizeof(ctx.error), "no stored link key");
        }
        json_result(&ctx, verb);
        return ctx.success ? 0 : 1;
    }

    run_hciconfig("up", NULL); /* best-effort: adapter may already run */
    ctx.fd = hci_open();
    if (ctx.fd < 0) return 1;

    if (ctx.mode == MODE_DISCOVER || ctx.mode == MODE_PAIR) {
        rc = run_discover_or_pair(&ctx, timeout_s);
    } else if (ctx.mode == MODE_ON) {
        /* discrete on: probe first, wake only when the console is off */
        ctx.mode = MODE_STATE;
        rc = run_connect_mode(&ctx);
        if (rc == 0 && strcmp(ctx.state, "off") == 0) {
            ctx.mode = MODE_POWER;
            ctx_reset_link_state(&ctx);
            rc = run_connect_mode(&ctx);
        } else if (rc == 0 && strcmp(ctx.state, "on") == 0) {
            ctx.success = 1; /* already on */
        } else if (rc == 0) {
            snprintf(ctx.error, sizeof(ctx.error), "console unreachable");
            ctx.success = 0;
            rc = 1;
        }
    } else if (strcmp(verb, "off") == 0) {
        /* discrete off: probe first, only act while the console runs */
        ctx.mode = MODE_STATE;
        rc = run_connect_mode(&ctx);
        if (rc == 0 && strcmp(ctx.state, "on") == 0) {
            ctx.mode = MODE_OFF;
            ctx_reset_link_state(&ctx);
            rc = run_connect_mode(&ctx);
        } else if (rc == 0 && strcmp(ctx.state, "off") == 0) {
            ctx.success = 1; /* already off */
        } else if (rc == 0) {
            snprintf(ctx.error, sizeof(ctx.error), "console unreachable");
            ctx.success = 0;
            rc = 1;
        }
    } else {
        rc = run_connect_mode(&ctx);
    }

    json_result(&ctx, verb);
    close(ctx.fd);
    return rc;
}
