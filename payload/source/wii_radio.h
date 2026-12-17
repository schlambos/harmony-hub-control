#ifndef MELODIOUS_WII_RADIO_H
#define MELODIOUS_WII_RADIO_H

#include <stddef.h>
#include <stdint.h>

#define WII_ADDRESS_TEXT_SIZE 18
#define WII_ERROR_SIZE 128
#define WII_POWER_SIZE 16
#define WII_SDP_RECORD_SIZE 463
#define WII_SDP_REGISTRATION_SIZE (1 + WII_SDP_RECORD_SIZE)
#define WII_EIR_SIZE 240
#define WII_HID_DESCRIPTOR_SIZE 217

enum wii_operation {
    WII_OP_NONE = 0,
    WII_OP_PAIR,
    WII_OP_STATE,
    WII_OP_ON,
    WII_OP_OFF,
    WII_OP_TOGGLE,
    WII_OP_UNPAIR
};

enum wii_progress {
    WII_PROGRESS_IDLE = 0,
    WII_PROGRESS_PREPARING,
    WII_PROGRESS_SEARCHING,
    WII_PROGRESS_CONNECTING,
    WII_PROGRESS_PAIRING,
    WII_PROGRESS_RESTORING,
    WII_PROGRESS_SUCCESS,
    WII_PROGRESS_ERROR
};

struct wii_radio_info {
    int active;
    int done;
    int success;
    int found;
    int paired;
    int connected;
    int have_key;
    enum wii_operation operation;
    enum wii_progress progress;
    unsigned char address[6];
    unsigned char local_address[6];
    unsigned char key[16];
    unsigned char key_type;
    uint32_t adapter_flags;
    char address_text[WII_ADDRESS_TEXT_SIZE];
    char power[WII_POWER_SIZE];
    char error[WII_ERROR_SIZE];
    uint32_t connects;
    uint32_t power_presses;
};

struct wii_radio;

/* All radio I/O is behind this small interface. The production implementation
 * uses raw HCI, kernel L2CAP and bluetoothd's local SDP socket. Host tests
 * replace it with a scripted transport; no test requires a Bluetooth adapter. */
struct wii_radio_ops {
    int (*open)(struct wii_radio *radio, unsigned char local_address[6],
                uint32_t *adapter_flags, char *error, size_t error_cap);
    int (*command)(struct wii_radio *radio, uint16_t opcode,
                   const unsigned char *params, unsigned char params_len);
    /* Drain currently readable radio descriptors without blocking. */
    int (*poll)(struct wii_radio *radio);
    int (*listen)(struct wii_radio *radio, uint16_t psm);
    int (*accept_channel)(struct wii_radio *radio, int listener);
    /* pending is one for an asynchronous connect, zero for immediate success. */
    int (*connect_start)(struct wii_radio *radio, const unsigned char address[6],
                         uint16_t psm, int *pending);
    /* Returns the session fd whose lifetime owns the non-persistent record. */
    int (*sdpd_register)(struct wii_radio *radio, uint32_t *handle,
                         char *error, size_t error_cap);
    int (*write_channel)(struct wii_radio *radio, int fd,
                         const unsigned char *data, size_t len);
    void (*close_fd)(struct wii_radio *radio, int fd);
};

/* Opaque storage is uint64_t-aligned for the implementation's state struct. */
struct wii_radio {
    const struct wii_radio_ops *ops;
    uint64_t opaque[1024];
};

void wii_radio_init(struct wii_radio *radio, const struct wii_radio_ops *ops);
/* Starts an operation. A zero return means it is running asynchronously; -1
 * is an immediate open/validation error and error receives plain wording. */
int wii_radio_start(struct wii_radio *radio, enum wii_operation operation,
                    const unsigned char address[6], const unsigned char key[16],
                    unsigned char key_type, int have_key, uint64_t now_ms,
                    char *error, size_t error_cap);
void wii_radio_cancel(struct wii_radio *radio);
void wii_radio_step(struct wii_radio *radio, uint64_t now_ms);
void wii_radio_info(const struct wii_radio *radio, struct wii_radio_info *info);
/* Retires a completed result after the worker has handled it (including any
 * vault write). The next operation may then start. */
void wii_radio_acknowledge(struct wii_radio *radio);

/* Entry points used by the production poll implementation and by fake HCI
 * transports. Packets may include the leading HCI_EVENT_PKT byte or not. */
int wii_radio_hci_packet(struct wii_radio *radio, const unsigned char *packet, size_t len);
int wii_radio_channel_packet(struct wii_radio *radio, int channel,
                             const unsigned char *packet, size_t len);
void wii_radio_channel_accept(struct wii_radio *radio, int channel, int fd);
void wii_radio_connect_result(struct wii_radio *radio, int channel, int fd, int error);

/* Protocol byte sequences, shared with the host conformance tests. */
int wii_address_parse(const char *text, unsigned char address[6]);
void wii_address_format(const unsigned char address[6], char out[WII_ADDRESS_TEXT_SIZE]);
const unsigned char *wii_hid_descriptor(size_t *len);
size_t wii_eir_build(unsigned char out[WII_EIR_SIZE]);
size_t wii_sdp_registration_build(unsigned char out[WII_SDP_REGISTRATION_SIZE]);
extern const unsigned char wii_sdp_record[WII_SDP_RECORD_SIZE];

/* Production Linux transport; omitted from host protocol-test binaries. */
const struct wii_radio_ops *wii_linux_ops(void);

#endif
