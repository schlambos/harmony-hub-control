#ifndef MELODIOUS_WII_RADIO_INTERNAL_H
#define MELODIOUS_WII_RADIO_INTERNAL_H

#include "wii_radio.h"

#define WII_CMD_RETURN_CAP 260
#define WII_IAC_DATA_MAX 192
#define WII_CHANNEL_SDP 0
#define WII_CHANNEL_CTRL 1
#define WII_CHANNEL_DATA 2

/* Controller setup is one outstanding HCI command at a time, so IPC health
 * and pair.status remain responsive even when an adapter stops answering. */
enum wii_phase {
    WII_PH_SAVE_COD = 0,
    WII_PH_SAVE_SCAN,
    WII_PH_SAVE_SSP,
    WII_PH_SAVE_NAME,
    WII_PH_SAVE_EIR,
    WII_PH_SAVE_IAC,
    WII_PH_SET_SSP,
    WII_PH_SET_POLICY,
    WII_PH_SET_COD,
    WII_PH_SET_NAME,
    WII_PH_SET_IAC,
    WII_PH_SET_EIR,
    WII_PH_SET_SCAN,
    WII_PH_PREPARE_CHANNELS,
    WII_PH_PRELOAD_KEY,
    WII_PH_START_RADIO,
    WII_PH_RUN,
    WII_PH_DELETE_KEY,
    WII_PH_RESTORE_WAIT,
    WII_PH_RESTORE_SCAN,
    WII_PH_RESTORE_COD,
    WII_PH_RESTORE_NAME,
    WII_PH_RESTORE_SSP,
    WII_PH_RESTORE_EIR,
    WII_PH_RESTORE_IAC,
    WII_PH_FINISH
};

struct wii_adapter_saved {
    int valid;
    unsigned char cod[3];
    unsigned char scan;
    unsigned char ssp;
    unsigned char name[248];
    unsigned char eir_fec;
    unsigned char eir[WII_EIR_SIZE];
    int eir_valid;
    unsigned char iac[WII_IAC_DATA_MAX];
    size_t iac_len;
    int ssp_valid;
    int iac_valid;
};

struct wii_radio_state {
    int fd;
    enum wii_operation operation;
    enum wii_progress progress;
    enum wii_phase phase;
    int active, done, success;
    int cancel_requested;
    int pass;
    int found, paired;
    int connected;
    uint16_t handle;
    int connect_pending, disconnect_pending;
    int inquiry_active;
    int auth_ok, key_seen, activity_seen, role_slave_seen;
    int pair_done, off_ready, sniffed;
    int off_ctrl_req, off_data_req, ctrl_off_tried;
    int have_key;
    unsigned char key[16];
    unsigned char key_type;
    unsigned char address[6];
    unsigned char local_address[6];
    uint32_t adapter_flags;
    int filter_address;
    char address_text[WII_ADDRESS_TEXT_SIZE];
    char power[WII_POWER_SIZE];
    char error[WII_ERROR_SIZE];

    uint16_t pending_opcode;
    uint64_t pending_deadline;
    int phase_result_ready;
    int phase_result_ok;
    unsigned char command_return[WII_CMD_RETURN_CAP];
    size_t command_return_len;

    struct wii_adapter_saved saved;
    uint64_t now;
    uint64_t deadline;
    uint64_t phase_deadline;
    uint64_t grace_deadline;
    uint64_t next_inquiry;
    uint64_t restore_deadline;

    int sdp_sock, ctrl_sock, data_sock;
    int sdp_listen, ctrl_listen, data_listen;
    int sdpd_fd;
    uint32_t sdpd_handle;
    int ctrl_out, data_out;
    int ctrl_out_pending, data_out_pending;
    uint64_t ctrl_out_deadline, data_out_deadline;

    uint32_t connects;
    uint32_t power_presses;
};

static inline struct wii_radio_state *wii_state(struct wii_radio *radio)
{
    return (struct wii_radio_state *)radio->opaque;
}

static inline const struct wii_radio_state *wii_state_const(const struct wii_radio *radio)
{
    return (const struct wii_radio_state *)radio->opaque;
}

#endif
