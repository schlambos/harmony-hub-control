/* Event-driven Nintendo Wii Remote emulation for the Melodious plugin.
 *
 * Behaviour and timings follow mohnen's harmony-hub-control PR #608 (head
 * bab2211d), with credit to nickbits1024/esp32-wii-controller and
 * rnconrad/WiimoteEmulator for the SDP/HID tables. Unlike the 2.x helper this
 * runs inside the plugin jail: no fork/exec, sysfs, link-key files or writes.
 * HCI Inquiry, EIR and stored-key preload are issued directly through the
 * small transport interface in wii_radio.h.
 */
#include "wii_radio_internal.h"
#include "wii_tables.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define WII_COD 0x000448
#define WII_REMOTE_COD 0x002504
#define WII_REMOTE_NAME "Nintendo RVL-CNT-01"
#define WII_SDP_PSM 0x0001
#define WII_HID_CONTROL_PSM 0x0011
#define WII_HID_DATA_PSM 0x0013
#define WII_REASON_POWER_OFF 0x15
#define WII_REASON_USER_ENDED 0x13
#define WII_LINK_POLICY_ROLE_SNIFF 0x0005
#define WII_LIAC_LAP 0x9e8b00
#define WII_PAIR_MS 120000
#define WII_CONNECT_MS 15000
#define WII_COMMAND_MS 2000
#define WII_ROLE_WATCH_MS 2500
#define WII_OFF_GRACE_MS 1200
#define WII_CHANNEL_CONNECT_MS 1500

#define WII_OGF_LINK_CTL 0x01
#define WII_OGF_LINK_POLICY 0x02
#define WII_OGF_HOST_CTL 0x03
#define WII_OPCODE(ogf, ocf) ((uint16_t)((ogf) << 10 | (ocf)))
#define WII_OCF_INQUIRY 0x0001
#define WII_OCF_INQUIRY_CANCEL 0x0002
#define WII_OCF_CREATE_CONN 0x0005
#define WII_OCF_DISCONNECT 0x0006
#define WII_OCF_ACCEPT_CONN 0x0009
#define WII_OCF_REJECT_CONN 0x000a
#define WII_OCF_LINK_KEY_REPLY 0x000b
#define WII_OCF_LINK_KEY_NEG_REPLY 0x000c
#define WII_OCF_PIN_REPLY 0x000d
#define WII_OCF_WRITE_DEFAULT_POLICY 0x000f
#define WII_OCF_IO_CAP_REPLY 0x002b
#define WII_OCF_USER_CONFIRM_REPLY 0x002c
#define WII_OCF_WRITE_STORED_KEY 0x0011
#define WII_OCF_DEL_STORED_KEY 0x0012
#define WII_OCF_CHANGE_LOCAL_NAME 0x0013
#define WII_OCF_READ_LOCAL_NAME 0x0014
#define WII_OCF_READ_SCAN_ENABLE 0x0019
#define WII_OCF_WRITE_SCAN_ENABLE 0x001a
#define WII_OCF_READ_COD 0x0023
#define WII_OCF_WRITE_COD 0x0024
#define WII_OCF_READ_IAC_LAP 0x0039
#define WII_OCF_WRITE_IAC_LAP 0x003a
#define WII_OCF_READ_EIR 0x0051
#define WII_OCF_WRITE_EIR 0x0052
#define WII_OCF_READ_SSP_MODE 0x0055
#define WII_OCF_WRITE_SSP_MODE 0x0056

#define WII_EVT_INQUIRY_COMPLETE 0x01
#define WII_EVT_INQUIRY_RESULT 0x02
#define WII_EVT_CONN_COMPLETE 0x03
#define WII_EVT_CONN_REQUEST 0x04
#define WII_EVT_DISCONN_COMPLETE 0x05
#define WII_EVT_AUTH_COMPLETE 0x06
#define WII_EVT_CMD_COMPLETE 0x0e
#define WII_EVT_CMD_STATUS 0x0f
#define WII_EVT_ROLE_CHANGE 0x12
#define WII_EVT_MODE_CHANGE 0x14
#define WII_EVT_PIN_CODE_REQUEST 0x16
#define WII_EVT_LINK_KEY_REQUEST 0x17
#define WII_EVT_LINK_KEY_NOTIFY 0x18
#define WII_EVT_INQUIRY_RESULT_RSSI 0x22
#define WII_EVT_EXTENDED_INQUIRY_RESULT 0x2f
#define WII_EVT_IO_CAP_REQUEST 0x31
#define WII_EVT_USER_CONFIRM_REQUEST 0x33
#define WII_EVT_SIMPLE_PAIRING_COMPLETE 0x36

static void advance(struct wii_radio *radio);
static void begin_restore(struct wii_radio *radio, int success, const char *error);

typedef char wii_state_must_fit[
    sizeof(struct wii_radio_state) <= sizeof(((struct wii_radio *)0)->opaque) ? 1 : -1];

static uint16_t get_le16(const unsigned char *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le24(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static void put_le16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static void put_le24(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
}

static int address_empty(const unsigned char address[6])
{
    return !address[0] && !address[1] && !address[2] && !address[3] && !address[4] && !address[5];
}

static int address_invalid(const unsigned char address[6])
{
    unsigned zeros = 0, ones = 0;
    for (size_t i = 0; i < 6; i++) {
        zeros += address[i] == 0;
        ones += address[i] == 0xff;
    }
    return zeros == 6 || ones == 6;
}

static void close_one(struct wii_radio *radio, int *fd)
{
    if (*fd >= 0) radio->ops->close_fd(radio, *fd);
    *fd = -1;
}

static void close_channels(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    int *fds[] = {
        &s->sdp_sock, &s->ctrl_sock, &s->data_sock,
        &s->sdp_listen, &s->ctrl_listen, &s->data_listen, &s->sdpd_fd,
        &s->ctrl_out, &s->data_out
    };
    for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) close_one(radio, fds[i]);
    s->ctrl_out_pending = s->data_out_pending = 0;
}

static void set_error(struct wii_radio_state *s, const char *error)
{
    snprintf(s->error, sizeof(s->error), "%s", error ? error : "Bluetooth operation failed.");
}

static int send_raw(struct wii_radio *radio, uint16_t opcode,
                    const unsigned char *params, unsigned char params_len)
{
    return radio->ops->command(radio, opcode, params, params_len);
}

static void command_begin(struct wii_radio *radio, uint16_t opcode,
                          const unsigned char *params, unsigned char params_len)
{
    struct wii_radio_state *s = wii_state(radio);
    s->phase_result_ready = 0;
    s->phase_result_ok = 0;
    s->command_return_len = 0;
    s->pending_opcode = opcode;
    s->pending_deadline = s->now + WII_COMMAND_MS;
    if (send_raw(radio, opcode, params, params_len) < 0) {
        s->pending_opcode = 0;
        s->phase_result_ready = 1;
    }
}

static int consume_result(struct wii_radio_state *s)
{
    int ok = s->phase_result_ok;
    s->phase_result_ready = 0;
    s->phase_result_ok = 0;
    s->pending_opcode = 0;
    return ok;
}

static void send_disconnect(struct wii_radio *radio, unsigned char reason)
{
    struct wii_radio_state *s = wii_state(radio);
    if (!s->connected || s->disconnect_pending) return;
    unsigned char params[3];
    put_le16(params, s->handle);
    params[2] = reason;
    if (send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_DISCONNECT), params, sizeof(params)) == 0) {
        s->disconnect_pending = 1;
        if (reason == WII_REASON_POWER_OFF) s->power_presses++;
    }
}

static void finish_now(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    close_channels(radio);
    close_one(radio, &s->fd);
    s->active = 0;
    s->done = 1;
    s->pending_opcode = 0;
    s->connected = 0;
    s->progress = s->success ? WII_PROGRESS_SUCCESS : WII_PROGRESS_ERROR;
    if (s->operation == WII_OP_PAIR && s->success && s->key_seen) s->paired = 1;
    if (!s->success && !s->error[0]) set_error(s, "Bluetooth operation failed.");
}

static void begin_restore(struct wii_radio *radio, int success, const char *error)
{
    struct wii_radio_state *s = wii_state(radio);
    if (!s->active || s->phase >= WII_PH_RESTORE_WAIT) return;
    s->success = success;
    if (error) set_error(s, error);
    if (!success && !s->error[0]) set_error(s, "Bluetooth operation failed.");
    s->progress = WII_PROGRESS_RESTORING;
    s->pending_opcode = 0;
    s->phase_result_ready = 0;
    close_channels(radio);
    if (s->connected) {
        send_disconnect(radio, WII_REASON_USER_ENDED);
        s->restore_deadline = s->now + 3000;
        s->phase = WII_PH_RESTORE_WAIT;
    } else {
        s->phase = s->saved.valid ? WII_PH_RESTORE_SCAN : WII_PH_FINISH;
    }
}

static int is_state_pass(const struct wii_radio_state *s)
{
    return s->operation == WII_OP_STATE ||
        ((s->operation == WII_OP_ON || s->operation == WII_OP_OFF) && s->pass == 0);
}

static int is_power_action(const struct wii_radio_state *s)
{
    return s->operation == WII_OP_TOGGLE ||
        ((s->operation == WII_OP_ON || s->operation == WII_OP_OFF) && s->pass == 1);
}

static void note_data_ready(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (is_power_action(s) && s->connected && s->ctrl_sock >= 0 && s->data_sock >= 0 && !s->off_ready) {
        s->off_ready = 1;
        s->grace_deadline = s->now + WII_OFF_GRACE_MS;
    }
}

void wii_radio_channel_accept(struct wii_radio *radio, int channel, int fd)
{
    struct wii_radio_state *s = wii_state(radio);
    if (fd < 0) return;
    int *slot = channel == WII_CHANNEL_SDP ? &s->sdp_sock :
        channel == WII_CHANNEL_CTRL ? &s->ctrl_sock :
        channel == WII_CHANNEL_DATA ? &s->data_sock : NULL;
    if (!slot) {
        radio->ops->close_fd(radio, fd);
        return;
    }
    if (*slot >= 0) {
        radio->ops->close_fd(radio, fd);
        return;
    }
    *slot = fd;
    if (channel != WII_CHANNEL_SDP) s->activity_seen = 1;
    note_data_ready(radio);
}

void wii_radio_connect_result(struct wii_radio *radio, int channel, int fd, int error)
{
    struct wii_radio_state *s = wii_state(radio);
    int *out = channel == WII_CHANNEL_CTRL ? &s->ctrl_out :
        channel == WII_CHANNEL_DATA ? &s->data_out : NULL;
    int *pending = channel == WII_CHANNEL_CTRL ? &s->ctrl_out_pending :
        channel == WII_CHANNEL_DATA ? &s->data_out_pending : NULL;
    if (!out || !pending) {
        if (fd >= 0) radio->ops->close_fd(radio, fd);
        return;
    }
    if (*out == fd) *out = -1;
    *pending = 0;
    if (error || fd < 0) {
        if (fd >= 0) radio->ops->close_fd(radio, fd);
        return;
    }
    wii_radio_channel_accept(radio, channel, fd);
}

static void table_respond(struct wii_radio *radio, int fd,
                          const struct wii_request_response *table, size_t entries,
                          const unsigned char *packet, size_t len)
{
    for (size_t i = 0; i < entries; i++) {
        const struct wii_request_response *rr = &table[i];
        if (!rr->request || !rr->request_size || len != rr->request_size ||
            memcmp(packet, rr->request, len)) continue;
        unsigned char out[512];
        size_t total = rr->response_size;
        if (total > sizeof(out)) return;
        memcpy(out, rr->response, rr->response_size);
        for (size_t j = i + 1; j < entries; j++) {
            const struct wii_request_response *fragment = &table[j];
            if (fragment->request || !fragment->response_size) break;
            if (total + fragment->response_size > sizeof(out)) return;
            memcpy(out + total, fragment->response, fragment->response_size);
            total += fragment->response_size;
        }
        (void)radio->ops->write_channel(radio, fd, out, total);
        return;
    }
}

int wii_radio_channel_packet(struct wii_radio *radio, int channel,
                             const unsigned char *packet, size_t len)
{
    struct wii_radio_state *s = wii_state(radio);
    int *slot = channel == WII_CHANNEL_SDP ? &s->sdp_sock :
        channel == WII_CHANNEL_CTRL ? &s->ctrl_sock :
        channel == WII_CHANNEL_DATA ? &s->data_sock : NULL;
    if (!slot) return 0;
    if (!len) {
        close_one(radio, slot);
        return 1;
    }
    if (*slot < 0 || !packet) return 0;
    if (s->operation == WII_OP_PAIR && s->auth_ok) s->grace_deadline = s->now + 4000;
    if (channel == WII_CHANNEL_SDP) {
        table_respond(radio, *slot, wii_sdp_requests, wii_sdp_request_count, packet, len);
    } else if (channel == WII_CHANNEL_DATA) {
        table_respond(radio, *slot, wii_hid_requests, wii_hid_request_count, packet, len);
    }
    return 1;
}

static void inquiry_result(struct wii_radio *radio, unsigned int event,
                           const unsigned char *payload, size_t len)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->operation != WII_OP_PAIR || s->connected || len < 2) return;
    unsigned count = payload[0];
    if (!count || count > 32) return;
    size_t record = event == WII_EVT_INQUIRY_RESULT ? 14 :
        event == WII_EVT_EXTENDED_INQUIRY_RESULT ? 254 : (len - 1) / count;
    if ((record != 14 && record != 15 && record != 254) || len < 1 + count * record) return;
    for (unsigned i = 0; i < count; i++) {
        const unsigned char *item = payload + 1 + i * record;
        size_t class_offset = event == WII_EVT_INQUIRY_RESULT || record == 15 ? 9 : 8;
        if (class_offset + 3 > record || get_le24(item + class_offset) != WII_COD) continue;
        if (s->filter_address && memcmp(item, s->address, 6)) continue;
        memcpy(s->address, item, 6);
        wii_address_format(s->address, s->address_text);
        s->found = 1;
        s->next_inquiry = s->now + 2000;
        if (s->inquiry_active) {
            (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_INQUIRY_CANCEL), NULL, 0);
            s->inquiry_active = 0;
        }
        break;
    }
}

static void state_pass_done(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (!s->power[0]) snprintf(s->power, sizeof(s->power), "unreachable");
    if (s->operation == WII_OP_STATE) {
        begin_restore(radio, 1, NULL);
        return;
    }
    if (!strcmp(s->power, "unreachable")) {
        begin_restore(radio, 0, "The Wii is unreachable. Check standby power and Bluetooth range.");
        return;
    }
    int want_on = s->operation == WII_OP_ON;
    if ((want_on && !strcmp(s->power, "on")) || (!want_on && !strcmp(s->power, "off"))) {
        begin_restore(radio, 1, NULL);
        return;
    }

    /* Discrete power runs the reference's second connect pass without
     * dropping the impersonated identity between the two passes. */
    close_channels(radio);
    s->pass = 1;
    s->connected = 0;
    s->handle = 0;
    s->connect_pending = s->disconnect_pending = 0;
    s->inquiry_active = 0;
    s->auth_ok = s->key_seen = s->activity_seen = s->role_slave_seen = 0;
    s->pair_done = s->off_ready = s->sniffed = 0;
    s->off_ctrl_req = s->off_data_req = s->ctrl_off_tried = 0;
    s->phase_deadline = s->grace_deadline = 0;
    s->deadline = s->now + WII_CONNECT_MS;
    s->progress = WII_PROGRESS_CONNECTING;
    s->phase = WII_PH_PREPARE_CHANNELS;
}

static void handle_event(struct wii_radio *radio, unsigned int event,
                         const unsigned char *payload, size_t len)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->phase >= WII_PH_RESTORE_WAIT && event != WII_EVT_DISCONN_COMPLETE) return;
    switch (event) {
    case WII_EVT_INQUIRY_COMPLETE:
        s->inquiry_active = 0;
        if (s->next_inquiry < s->now) s->next_inquiry = s->now + 250;
        break;
    case WII_EVT_INQUIRY_RESULT:
    case WII_EVT_INQUIRY_RESULT_RSSI:
    case WII_EVT_EXTENDED_INQUIRY_RESULT:
        inquiry_result(radio, event, payload, len);
        break;
    case WII_EVT_CONN_REQUEST: {
        if (s->operation != WII_OP_PAIR || s->connected || len < 10) break;
        if (s->filter_address && memcmp(payload, s->address, 6)) break;
        unsigned char params[7];
        memcpy(params, payload, 6);
        if (get_le24(payload + 6) == WII_COD && payload[9] == 1) {
            memcpy(s->address, payload, 6);
            wii_address_format(s->address, s->address_text);
            s->found = 1;
            params[6] = 0x01; /* Console stays master, like PR #608. */
            if (send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_ACCEPT_CONN), params, 7) == 0)
                s->progress = WII_PROGRESS_PAIRING;
            else
                begin_restore(radio, 0, "The Bluetooth radio refused the Wii connection.");
        } else {
            params[6] = 0x0f;
            (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_REJECT_CONN), params, 7);
        }
        break;
    }
    case WII_EVT_CONN_COMPLETE:
        if (len < 11) break;
        if (payload[0] != 0) {
            if (s->connect_pending) {
                s->connect_pending = 0;
                if (is_state_pass(s)) {
                    snprintf(s->power, sizeof(s->power), "unreachable");
                    state_pass_done(radio);
                } else {
                    begin_restore(radio, 0, "The Wii refused the connection. Check that it is on and in range.");
                }
            }
            break;
        }
        if (payload[9] != 1) break;
        if (s->connect_pending && memcmp(payload + 3, s->address, 6)) break;
        if (s->operation == WII_OP_PAIR && !s->connect_pending) {
            if (s->filter_address && memcmp(payload + 3, s->address, 6)) break;
            memcpy(s->address, payload + 3, 6);
            wii_address_format(s->address, s->address_text);
            s->found = 1;
        }
        s->handle = get_le16(payload + 1);
        s->connected = 1;
        s->connect_pending = 0;
        s->connects++;
        s->phase_deadline = s->now + WII_ROLE_WATCH_MS;
        if (s->operation == WII_OP_PAIR) {
            s->progress = WII_PROGRESS_PAIRING;
        } else {
            s->progress = WII_PROGRESS_CONNECTING;
            s->off_ctrl_req = 1;
        }
        break;
    case WII_EVT_DISCONN_COMPLETE:
        if (len < 4 || get_le16(payload + 1) != s->handle) break;
        s->connected = 0;
        s->disconnect_pending = 0;
        if (s->phase >= WII_PH_RESTORE_WAIT) break;
        if (s->operation == WII_OP_PAIR) {
            if (s->pair_done || s->auth_ok || s->key_seen) begin_restore(radio, 1, NULL);
            else begin_restore(radio, 0, "The Wii dropped the link before pairing finished. Keep it in SYNC mode and try again.");
        } else if (is_state_pass(s)) {
            snprintf(s->power, sizeof(s->power), "%s",
                     s->activity_seen || s->role_slave_seen ? "on" : "off");
            state_pass_done(radio);
        } else if (is_power_action(s)) {
            if (s->operation == WII_OP_ON) snprintf(s->power, sizeof(s->power), "on");
            else if (s->operation == WII_OP_OFF) snprintf(s->power, sizeof(s->power), "off");
            else if (!strcmp(s->power, "on")) snprintf(s->power, sizeof(s->power), "off");
            else if (!strcmp(s->power, "off")) snprintf(s->power, sizeof(s->power), "on");
            else snprintf(s->power, sizeof(s->power), "unknown");
            begin_restore(radio, 1, NULL);
        }
        break;
    case WII_EVT_ROLE_CHANGE:
        if (len >= 8) {
            s->role_slave_seen = payload[7] == 1;
            s->activity_seen = 1;
        }
        break;
    case WII_EVT_MODE_CHANGE:
        if (len >= 6 && s->connected && get_le16(payload + 1) == s->handle && payload[3] == 2) {
            s->sniffed = 1;
            if (s->operation == WII_OP_PAIR && s->auth_ok) {
                s->pair_done = 1;
                send_disconnect(radio, WII_REASON_USER_ENDED);
            } else if (is_power_action(s) && s->off_ready) {
                send_disconnect(radio, WII_REASON_POWER_OFF);
            }
        }
        break;
    case WII_EVT_LINK_KEY_REQUEST:
        if (len >= 6) {
            s->activity_seen = 1;
            unsigned char params[22];
            memcpy(params, payload, 6);
            if (s->operation != WII_OP_PAIR && s->have_key) {
                memcpy(params + 6, s->key, 16);
                (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_LINK_KEY_REPLY), params, 22);
            } else {
                (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_LINK_KEY_NEG_REPLY), payload, 6);
            }
        }
        break;
    case WII_EVT_PIN_CODE_REQUEST:
        if (len >= 6) {
            s->activity_seen = 1;
            unsigned char params[23];
            memcpy(params, payload, 6);
            params[6] = 6; /* A real Wiimote answers with the requester's address. */
            memset(params + 7, 0, 16);
            memcpy(params + 7, payload, 6);
            (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_PIN_REPLY), params, sizeof(params));
        }
        break;
    case WII_EVT_IO_CAP_REQUEST:
        if (len >= 6) {
            s->activity_seen = 1;
            unsigned char params[9];
            memcpy(params, payload, 6);
            params[6] = 0x03; /* NoInputNoOutput. */
            params[7] = params[8] = 0;
            (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_IO_CAP_REPLY), params, sizeof(params));
        }
        break;
    case WII_EVT_USER_CONFIRM_REQUEST:
        if (len >= 6)
            (void)send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_USER_CONFIRM_REPLY), payload, 6);
        break;
    case WII_EVT_LINK_KEY_NOTIFY:
        if (len >= 23) {
            if (s->filter_address && memcmp(payload, s->address, 6)) break;
            memcpy(s->key, payload + 6, 16);
            s->key_type = payload[22];
            s->have_key = 1;
            s->key_seen = 1;
            s->activity_seen = 1;
        }
        break;
    case WII_EVT_AUTH_COMPLETE:
        if (len >= 3 && s->connected && get_le16(payload + 1) == s->handle) {
            if (payload[0] == 0) {
                s->auth_ok = 1;
                s->activity_seen = 1;
                s->grace_deadline = s->now + 4000;
            } else if (s->operation == WII_OP_PAIR) {
                begin_restore(radio, 0, "The Wii refused pairing. Keep it in SYNC mode and try again.");
            }
        }
        break;
    case WII_EVT_SIMPLE_PAIRING_COMPLETE:
        if (len >= 7 && payload[0] != 0 && s->operation == WII_OP_PAIR)
            begin_restore(radio, 0, "The Wii refused pairing. Keep it in SYNC mode and try again.");
        break;
    default:
        break;
    }
}

int wii_radio_hci_packet(struct wii_radio *radio, const unsigned char *packet, size_t len)
{
    struct wii_radio_state *s = wii_state(radio);
    if (!packet || len < 2) return 0;
    size_t pos = packet[0] == 0x04 ? 1 : 0;
    if (len < pos + 2) return 0;
    unsigned int event = packet[pos];
    unsigned declared = packet[pos + 1];
    pos += 2;
    if (len < pos + declared) return 0;
    const unsigned char *payload = packet + pos;
    size_t payload_len = declared;

    if (event == WII_EVT_CMD_COMPLETE && s->pending_opcode && payload_len >= 3 &&
        get_le16(payload + 1) == s->pending_opcode) {
        size_t copy = payload_len - 3;
        if (copy > sizeof(s->command_return)) copy = sizeof(s->command_return);
        memcpy(s->command_return, payload + 3, copy);
        s->command_return_len = copy;
        s->phase_result_ok = copy > 0 && s->command_return[0] == 0;
        s->phase_result_ready = 1;
        s->pending_opcode = 0;
        return 1;
    }
    if (event == WII_EVT_CMD_STATUS && s->pending_opcode && payload_len >= 4 &&
        get_le16(payload + 2) == s->pending_opcode) {
        if (payload[0] != 0) {
            s->command_return_len = 0;
            s->phase_result_ok = 0;
            s->phase_result_ready = 1;
            s->pending_opcode = 0;
        }
        return 1;
    }
    if (s->active) handle_event(radio, event, payload, payload_len);
    return 1;
}

static int start_inquiry(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    unsigned char params[5];
    put_le24(params, WII_LIAC_LAP);
    params[3] = 8; /* 10.24 seconds, as in the reference discovery window. */
    params[4] = 0;
    if (send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_INQUIRY), params, sizeof(params)) < 0)
        return -1;
    s->inquiry_active = 1;
    s->next_inquiry = s->now + 12000;
    return 0;
}

static int start_connect(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    unsigned char params[13];
    memcpy(params, s->address, 6);
    put_le16(params + 6, 0xcc18);
    params[8] = 0x02;
    params[9] = 0;
    put_le16(params + 10, 0);
    params[12] = 1;
    if (send_raw(radio, WII_OPCODE(WII_OGF_LINK_CTL, WII_OCF_CREATE_CONN), params, sizeof(params)) < 0)
        return -1;
    s->connect_pending = 1;
    return 0;
}

static void start_outgoing(struct wii_radio *radio, int channel)
{
    struct wii_radio_state *s = wii_state(radio);
    int pending = 0;
    uint16_t psm = channel == WII_CHANNEL_CTRL ? WII_HID_CONTROL_PSM : WII_HID_DATA_PSM;
    int fd = radio->ops->connect_start(radio, s->address, psm, &pending);
    if (fd < 0) return;
    if (!pending) {
        wii_radio_connect_result(radio, channel, fd, 0);
        return;
    }
    if (channel == WII_CHANNEL_CTRL) {
        s->ctrl_out = fd;
        s->ctrl_out_pending = 1;
        s->ctrl_out_deadline = s->now + WII_CHANNEL_CONNECT_MS;
    } else {
        s->data_out = fd;
        s->data_out_pending = 1;
        s->data_out_deadline = s->now + WII_CHANNEL_CONNECT_MS;
    }
}

static void run_timers(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->ctrl_out_pending && s->now >= s->ctrl_out_deadline)
        wii_radio_connect_result(radio, WII_CHANNEL_CTRL, s->ctrl_out, ETIMEDOUT);
    if (s->data_out_pending && s->now >= s->data_out_deadline)
        wii_radio_connect_result(radio, WII_CHANNEL_DATA, s->data_out, ETIMEDOUT);

    if (s->operation == WII_OP_PAIR && !s->connected && !s->inquiry_active && s->now >= s->next_inquiry) {
        if (start_inquiry(radio) < 0) {
            begin_restore(radio, 0, "The Bluetooth radio is busy. Close other Bluetooth setup and try again.");
            return;
        }
    }

    if (s->connected && s->operation != WII_OP_PAIR) {
        if (s->off_ctrl_req && s->ctrl_sock < 0 && !s->ctrl_off_tried) {
            s->ctrl_off_tried = 1;
            s->off_ctrl_req = 0;
            start_outgoing(radio, WII_CHANNEL_CTRL);
        }
        if (is_power_action(s)) {
            if (s->ctrl_sock >= 0 && s->data_sock < 0 && !s->off_data_req) {
                s->off_data_req = 1;
                start_outgoing(radio, WII_CHANNEL_DATA);
            }
            if (!s->off_ready && !s->grace_deadline &&
                ((s->ctrl_off_tried && s->ctrl_sock < 0 && !s->ctrl_out_pending) ||
                 (s->off_data_req && s->data_sock < 0 && !s->data_out_pending)))
                s->grace_deadline = s->now + 1000;
            if (s->grace_deadline && s->now >= s->grace_deadline && !s->disconnect_pending) {
                send_disconnect(radio, WII_REASON_POWER_OFF);
                s->grace_deadline = 0;
            }
        }
    }

    if (s->operation == WII_OP_PAIR && s->auth_ok && !s->pair_done &&
        s->grace_deadline && s->now >= s->grace_deadline) {
        s->pair_done = 1;
        send_disconnect(radio, WII_REASON_USER_ENDED);
        s->grace_deadline = 0;
    }
    if (is_state_pass(s) && s->connected && s->phase_deadline && s->now >= s->phase_deadline) {
        send_disconnect(radio, WII_REASON_USER_ENDED);
        s->phase_deadline = 0;
    }

    if (s->now >= s->deadline) {
        if (s->operation == WII_OP_PAIR) {
            begin_restore(radio, 0, s->found ?
                "The Wii was found but refused pairing. Keep it in SYNC mode and try again." :
                "No Wii answered. Put the console in SYNC mode while it is on, then try again.");
        } else if (is_state_pass(s)) {
            snprintf(s->power, sizeof(s->power), "unreachable");
            state_pass_done(radio);
        } else {
            begin_restore(radio, 0, "The Wii did not answer. Check Bluetooth range and pair the console again.");
        }
    }
}

static void phase_command(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    unsigned char params[248];
    unsigned char len = 0;
    uint16_t opcode = 0;
    memset(params, 0, sizeof(params));
    switch (s->phase) {
    case WII_PH_SAVE_COD: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_COD); break;
    case WII_PH_SAVE_SCAN: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_SCAN_ENABLE); break;
    case WII_PH_SAVE_SSP: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_SSP_MODE); break;
    case WII_PH_SAVE_NAME: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_LOCAL_NAME); break;
    case WII_PH_SAVE_EIR: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_EIR); break;
    case WII_PH_SAVE_IAC: opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_READ_IAC_LAP); break;
    case WII_PH_SET_SSP:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_SSP_MODE);
        params[0] = 0; len = 1; /* Legacy PIN pairing, like a real remote. */
        break;
    case WII_PH_SET_POLICY:
        opcode = WII_OPCODE(WII_OGF_LINK_POLICY, WII_OCF_WRITE_DEFAULT_POLICY);
        put_le16(params, WII_LINK_POLICY_ROLE_SNIFF); len = 2;
        break;
    case WII_PH_SET_COD:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_COD);
        put_le24(params, WII_REMOTE_COD); len = 3;
        break;
    case WII_PH_SET_NAME:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_CHANGE_LOCAL_NAME);
        memcpy(params, WII_REMOTE_NAME, sizeof(WII_REMOTE_NAME) - 1); len = 248;
        break;
    case WII_PH_SET_IAC:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_IAC_LAP);
        params[0] = 1; put_le24(params + 1, WII_LIAC_LAP); len = 4;
        break;
    case WII_PH_SET_EIR:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_EIR);
        params[0] = 0; wii_eir_build(params + 1); len = 241;
        break;
    case WII_PH_SET_SCAN:
    case WII_PH_RESTORE_SCAN:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_SCAN_ENABLE);
        params[0] = s->phase == WII_PH_SET_SCAN ? 0x03 : s->saved.scan; len = 1;
        break;
    case WII_PH_PRELOAD_KEY:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_STORED_KEY);
        params[0] = 1; memcpy(params + 1, s->address, 6); memcpy(params + 7, s->key, 16); len = 23;
        break;
    case WII_PH_DELETE_KEY:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_DEL_STORED_KEY);
        memcpy(params, s->address, 6); params[6] = 0; len = 7;
        break;
    case WII_PH_RESTORE_COD:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_COD);
        memcpy(params, s->saved.cod, 3); len = 3;
        break;
    case WII_PH_RESTORE_NAME:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_CHANGE_LOCAL_NAME);
        memcpy(params, s->saved.name, 248); len = 248;
        break;
    case WII_PH_RESTORE_SSP:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_SSP_MODE);
        params[0] = s->saved.ssp; len = 1;
        break;
    case WII_PH_RESTORE_EIR:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_EIR);
        params[0] = s->saved.eir_fec; memcpy(params + 1, s->saved.eir, WII_EIR_SIZE); len = 241;
        break;
    case WII_PH_RESTORE_IAC:
        opcode = WII_OPCODE(WII_OGF_HOST_CTL, WII_OCF_WRITE_IAC_LAP);
        params[0] = (unsigned char)(s->saved.iac_len / 3);
        memcpy(params + 1, s->saved.iac, s->saved.iac_len);
        len = (unsigned char)(s->saved.iac_len + 1);
        break;
    default: return;
    }
    command_begin(radio, opcode, params, len);
}

static void phase_result(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    int ok = consume_result(s);
    const unsigned char *ret = s->command_return;
    size_t len = s->command_return_len;
    switch (s->phase) {
    case WII_PH_SAVE_COD:
        if (!ok || len < 4) { begin_restore(radio, 0, "Could not read the Bluetooth adapter."); return; }
        memcpy(s->saved.cod, ret + 1, 3);
        s->phase = WII_PH_SAVE_SCAN;
        break;
    case WII_PH_SAVE_SCAN:
        if (!ok || len < 2) { begin_restore(radio, 0, "Could not read the Bluetooth adapter."); return; }
        s->saved.scan = ret[1];
        s->phase = WII_PH_SAVE_SSP;
        break;
    case WII_PH_SAVE_SSP:
        s->saved.ssp_valid = ok && len >= 2;
        s->saved.ssp = s->saved.ssp_valid ? ret[1] : 0xff;
        s->phase = WII_PH_SAVE_NAME;
        break;
    case WII_PH_SAVE_NAME:
        if (!ok || len < 2) { begin_restore(radio, 0, "Could not read the Bluetooth adapter."); return; }
        memset(s->saved.name, 0, sizeof(s->saved.name));
        memcpy(s->saved.name, ret + 1, len - 1 > sizeof(s->saved.name) ? sizeof(s->saved.name) : len - 1);
        s->phase = WII_PH_SAVE_EIR;
        break;
    case WII_PH_SAVE_EIR:
        s->saved.eir_valid = ok && len >= 2 + WII_EIR_SIZE;
        if (s->saved.eir_valid) {
            s->saved.eir_fec = ret[1];
            memcpy(s->saved.eir, ret + 2, WII_EIR_SIZE);
        }
        s->phase = WII_PH_SAVE_IAC;
        break;
    case WII_PH_SAVE_IAC:
        s->saved.iac_valid = ok && len >= 2 && len - 2 <= WII_IAC_DATA_MAX && ret[1] * 3 == len - 2;
        if (s->saved.iac_valid) {
            s->saved.iac_len = len - 2;
            memcpy(s->saved.iac, ret + 2, s->saved.iac_len);
        }
        s->saved.valid = 1;
        s->phase = WII_PH_SET_SSP;
        break;
    case WII_PH_SET_SSP:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote identity."); return; }
        s->phase = WII_PH_SET_POLICY;
        break;
    case WII_PH_SET_POLICY:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote identity."); return; }
        s->phase = WII_PH_SET_COD;
        break;
    case WII_PH_SET_COD:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote identity."); return; }
        s->phase = WII_PH_SET_NAME;
        break;
    case WII_PH_SET_NAME:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote identity."); return; }
        s->phase = WII_PH_SET_IAC;
        break;
    case WII_PH_SET_IAC:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote identity."); return; }
        s->phase = WII_PH_SET_EIR;
        break;
    case WII_PH_SET_EIR:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter does not support the Wii Remote EIR identity."); return; }
        s->phase = WII_PH_SET_SCAN;
        break;
    case WII_PH_SET_SCAN:
        if (!ok) { begin_restore(radio, 0, "The Bluetooth adapter refused the Wii Remote scan settings."); return; }
        s->phase = WII_PH_PREPARE_CHANNELS;
        break;
    case WII_PH_PRELOAD_KEY:
        if (!ok) { begin_restore(radio, 0, "Could not preload the Wii pairing key. Pair the console again."); return; }
        s->phase = WII_PH_START_RADIO;
        break;
    case WII_PH_DELETE_KEY:
        begin_restore(radio, ok, ok ? NULL : "The Bluetooth adapter refused the pairing removal.");
        return;
    case WII_PH_RESTORE_SCAN: s->phase = WII_PH_RESTORE_COD; break;
    case WII_PH_RESTORE_COD: s->phase = WII_PH_RESTORE_NAME; break;
    case WII_PH_RESTORE_NAME:
        if (s->saved.ssp_valid) s->phase = WII_PH_RESTORE_SSP;
        else if (s->saved.eir_valid) s->phase = WII_PH_RESTORE_EIR;
        else if (s->saved.iac_valid) s->phase = WII_PH_RESTORE_IAC;
        else s->phase = WII_PH_FINISH;
        break;
    case WII_PH_RESTORE_SSP:
        if (s->saved.eir_valid) s->phase = WII_PH_RESTORE_EIR;
        else if (s->saved.iac_valid) s->phase = WII_PH_RESTORE_IAC;
        else s->phase = WII_PH_FINISH;
        break;
    case WII_PH_RESTORE_EIR:
        s->phase = s->saved.iac_valid ? WII_PH_RESTORE_IAC : WII_PH_FINISH;
        break;
    case WII_PH_RESTORE_IAC: s->phase = WII_PH_FINISH; break;
    default: return;
    }
}

static void prepare_channels(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    close_channels(radio);
    if (s->operation == WII_OP_PAIR) {
        s->sdp_listen = radio->ops->listen(radio, WII_SDP_PSM);
        if (s->sdp_listen < 0) {
            char error[WII_ERROR_SIZE] = "";
            s->sdpd_fd = radio->ops->sdpd_register(radio, &s->sdpd_handle, error, sizeof(error));
            if (s->sdpd_fd < 0) {
                char message[WII_ERROR_SIZE];
                snprintf(message, sizeof(message), "Bluetooth pairing service is unavailable: %.85s",
                         error[0] ? error : "could not publish the Wii Remote SDP record");
                begin_restore(radio, 0, message);
                return;
            }
        }
        s->ctrl_listen = radio->ops->listen(radio, WII_HID_CONTROL_PSM);
        s->data_listen = radio->ops->listen(radio, WII_HID_DATA_PSM);
        if (s->ctrl_listen < 0 || s->data_listen < 0) {
            begin_restore(radio, 0, "The Bluetooth radio is busy. Close other Bluetooth setup and try again.");
            return;
        }
    } else {
        /* Console-initiated channels are optional; outgoing channels below
         * still work when another service owns one of these PSMs. */
        s->ctrl_listen = radio->ops->listen(radio, WII_HID_CONTROL_PSM);
        s->data_listen = radio->ops->listen(radio, WII_HID_DATA_PSM);
    }
    s->phase = s->have_key && s->operation != WII_OP_PAIR ? WII_PH_PRELOAD_KEY : WII_PH_START_RADIO;
}

static void advance(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    for (unsigned guard = 0; s->active && guard < 64; guard++) {
        if (s->pending_opcode) return;
        switch (s->phase) {
        case WII_PH_SAVE_COD:
        case WII_PH_SAVE_SCAN:
        case WII_PH_SAVE_SSP:
        case WII_PH_SAVE_NAME:
        case WII_PH_SAVE_EIR:
        case WII_PH_SAVE_IAC:
        case WII_PH_SET_SSP:
        case WII_PH_SET_POLICY:
        case WII_PH_SET_COD:
        case WII_PH_SET_NAME:
        case WII_PH_SET_IAC:
        case WII_PH_SET_EIR:
        case WII_PH_SET_SCAN:
        case WII_PH_PRELOAD_KEY:
        case WII_PH_DELETE_KEY:
        case WII_PH_RESTORE_SCAN:
        case WII_PH_RESTORE_COD:
        case WII_PH_RESTORE_NAME:
        case WII_PH_RESTORE_SSP:
        case WII_PH_RESTORE_EIR:
        case WII_PH_RESTORE_IAC:
            if (!s->phase_result_ready) {
                phase_command(radio);
                return;
            }
            phase_result(radio);
            break;
        case WII_PH_PREPARE_CHANNELS:
            prepare_channels(radio);
            break;
        case WII_PH_START_RADIO:
            if (s->operation == WII_OP_PAIR) {
                s->progress = WII_PROGRESS_SEARCHING;
                if (start_inquiry(radio) < 0) {
                    begin_restore(radio, 0, "The Bluetooth radio is busy. Close other Bluetooth setup and try again.");
                    return;
                }
            } else {
                s->progress = WII_PROGRESS_CONNECTING;
                if (start_connect(radio) < 0) {
                    begin_restore(radio, 0, "The Bluetooth radio refused the connection.");
                    return;
                }
            }
            s->phase = WII_PH_RUN;
            break;
        case WII_PH_RUN:
            run_timers(radio);
            if (s->phase == WII_PH_RUN) return;
            break;
        case WII_PH_RESTORE_WAIT:
            if (s->connected && s->now < s->restore_deadline) return;
            s->connected = 0;
            s->phase = s->saved.valid ? WII_PH_RESTORE_SCAN : WII_PH_FINISH;
            break;
        case WII_PH_FINISH:
            finish_now(radio);
            return;
        default:
            begin_restore(radio, 0, "Bluetooth operation failed.");
            return;
        }
    }
}

void wii_radio_init(struct wii_radio *radio, const struct wii_radio_ops *ops)
{
    memset(radio, 0, sizeof(*radio));
    radio->ops = ops;
    struct wii_radio_state *s = wii_state(radio);
    s->fd = s->sdp_sock = s->ctrl_sock = s->data_sock = -1;
    s->sdp_listen = s->ctrl_listen = s->data_listen = s->sdpd_fd = -1;
    s->ctrl_out = s->data_out = -1;
    snprintf(s->power, sizeof(s->power), "unknown");
}

int wii_radio_start(struct wii_radio *radio, enum wii_operation operation,
                    const unsigned char address[6], const unsigned char key[16],
                    unsigned char key_type, int have_key, uint64_t now_ms,
                    char *error, size_t error_cap)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->active || s->done) {
        snprintf(error, error_cap, "The Bluetooth radio is busy.");
        return -1;
    }
    if (!radio->ops || operation == WII_OP_NONE || operation > WII_OP_UNPAIR ||
        (operation != WII_OP_PAIR && !address) || (address && address_invalid(address)) ||
        (operation != WII_OP_PAIR && operation != WII_OP_UNPAIR && !have_key)) {
        snprintf(error, error_cap, operation != WII_OP_PAIR && operation != WII_OP_UNPAIR && !have_key ?
            "The Wii is not paired. Put it in SYNC mode and pair it again." : "Invalid Bluetooth operation or Wii address.");
        return -1;
    }
    unsigned char saved_local[6], saved_power[WII_POWER_SIZE];
    uint32_t connects = s->connects, power_presses = s->power_presses, flags = s->adapter_flags;
    memcpy(saved_local, s->local_address, 6);
    memcpy(saved_power, s->power, sizeof(saved_power));
    memset(s, 0, sizeof(*s));
    memcpy(s->local_address, saved_local, 6);
    memcpy(s->power, saved_power, sizeof(saved_power));
    s->connects = connects;
    s->power_presses = power_presses;
    s->adapter_flags = flags;
    s->fd = s->sdp_sock = s->ctrl_sock = s->data_sock = -1;
    s->sdp_listen = s->ctrl_listen = s->data_listen = s->sdpd_fd = -1;
    s->ctrl_out = s->data_out = -1;
    s->operation = operation;
    s->progress = WII_PROGRESS_PREPARING;
    s->active = 1;
    s->now = now_ms;
    s->deadline = now_ms + (operation == WII_OP_PAIR ? WII_PAIR_MS :
        operation == WII_OP_UNPAIR ? WII_COMMAND_MS : WII_CONNECT_MS);
    if (address) {
        memcpy(s->address, address, 6);
        s->filter_address = operation == WII_OP_PAIR && !address_empty(address);
        s->found = s->filter_address;
        wii_address_format(s->address, s->address_text);
    }
    if (have_key && key) {
        memcpy(s->key, key, 16);
        s->key_type = key_type;
        s->have_key = 1;
    }
    char open_error[WII_ERROR_SIZE] = "";
    s->fd = radio->ops->open(radio, s->local_address, &s->adapter_flags, open_error, sizeof(open_error));
    if (s->fd < 0) {
        s->active = 0;
        s->done = 1;
        s->success = 0;
        s->progress = WII_PROGRESS_ERROR;
        set_error(s, open_error[0] ? open_error : "No Bluetooth adapter is available.");
        snprintf(error, error_cap, "%s", s->error);
        return -1;
    }
    s->phase = operation == WII_OP_UNPAIR ? WII_PH_DELETE_KEY : WII_PH_SAVE_COD;
    advance(radio);
    return 0;
}

void wii_radio_cancel(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->active) s->cancel_requested = 1;
}

void wii_radio_step(struct wii_radio *radio, uint64_t now_ms)
{
    struct wii_radio_state *s = wii_state(radio);
    if (!s->active) return;
    s->now = now_ms;
    if (radio->ops->poll && radio->ops->poll(radio) < 0 && s->active)
        begin_restore(radio, 0, "Bluetooth radio I/O failed.");
    if (s->active && s->cancel_requested && s->phase < WII_PH_RESTORE_WAIT)
        begin_restore(radio, 0, s->operation == WII_OP_PAIR ? "Pairing cancelled." : "Bluetooth operation cancelled.");
    if (s->active && s->pending_opcode && now_ms >= s->pending_deadline) {
        s->pending_opcode = 0;
        s->command_return_len = 0;
        s->phase_result_ok = 0;
        s->phase_result_ready = 1;
    }
    if (s->active) advance(radio);
}

void wii_radio_info(const struct wii_radio *radio, struct wii_radio_info *info)
{
    const struct wii_radio_state *s = wii_state_const(radio);
    memset(info, 0, sizeof(*info));
    info->active = s->active;
    info->done = s->done;
    info->success = s->success;
    info->found = s->found;
    info->paired = s->paired;
    info->connected = s->connected;
    info->have_key = s->have_key;
    info->operation = s->operation;
    info->progress = s->progress;
    memcpy(info->address, s->address, 6);
    memcpy(info->local_address, s->local_address, 6);
    if (s->have_key) {
        memcpy(info->key, s->key, 16);
        info->key_type = s->key_type;
    }
    info->adapter_flags = s->adapter_flags;
    snprintf(info->address_text, sizeof(info->address_text), "%s", s->address_text);
    snprintf(info->power, sizeof(info->power), "%s", s->power);
    snprintf(info->error, sizeof(info->error), "%s", s->error);
    info->connects = s->connects;
    info->power_presses = s->power_presses;
}

void wii_radio_acknowledge(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    if (s->active) return;
    s->done = 0;
    s->success = 0;
    s->operation = WII_OP_NONE;
    s->progress = WII_PROGRESS_IDLE;
    s->found = s->paired = s->connected = s->have_key = 0;
    s->error[0] = '\0';
    memset(s->key, 0, sizeof(s->key));
    s->key_type = 0;
}
