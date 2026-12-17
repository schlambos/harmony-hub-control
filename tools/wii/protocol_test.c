/* Host-only Nintendo Wii protocol and fake-HCI conformance tests.
 * Build/run with tools/wii/worker_test.sh. No Bluetooth adapter is used.
 */
#include "wii_radio_internal.h"
#include "wii_store.h"
#include "wii_tables.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OPCODE(ogf, ocf) ((uint16_t)((ogf) << 10 | (ocf)))
#define LINK(op) OPCODE(1, op)
#define HOST(op) OPCODE(3, op)
#define POLICY(op) OPCODE(2, op)

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
        return 1; \
    } \
} while (0)

static uint64_t fnv1a(const unsigned char *data, size_t len)
{
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

static int test_protocol_bytes(void)
{
    size_t descriptor_len = 0;
    const unsigned char *descriptor = wii_hid_descriptor(&descriptor_len);
    CHECK(descriptor_len == 217);
    CHECK(descriptor == wii_sdp_record + 196);
    CHECK(wii_sdp_record[192] == 0x08 && wii_sdp_record[193] == 0x22 &&
          wii_sdp_record[194] == 0x25 && wii_sdp_record[195] == 0xd9);
    CHECK(fnv1a(wii_sdp_record, WII_SDP_RECORD_SIZE) == 0xe502b051948bc0efULL);
    CHECK(fnv1a(descriptor, descriptor_len) == 0xe4a78f2370f85981ULL);

    unsigned char eir[WII_EIR_SIZE];
    CHECK(wii_eir_build(eir) == WII_EIR_SIZE);
    CHECK(eir[0] == 20 && eir[1] == 0x09);
    CHECK(!memcmp(eir + 2, "Nintendo RVL-CNT-01", 19));
    for (size_t i = 21; i < sizeof(eir); i++) CHECK(eir[i] == 0);
    CHECK(fnv1a(eir, sizeof(eir)) == 0xec5755cd6234d1cdULL);

    unsigned char registration[WII_SDP_REGISTRATION_SIZE];
    CHECK(wii_sdp_registration_build(registration) == sizeof(registration));
    CHECK(registration[0] == 0);
    CHECK(!memcmp(registration + 1, wii_sdp_record, WII_SDP_RECORD_SIZE));
    CHECK(fnv1a(registration, sizeof(registration)) == 0x03c98bc9761b24e9ULL);
    CHECK(wii_sdp_request_count == 21);
    CHECK(wii_hid_request_count == 38);
    return 0;
}

static int test_addresses_and_store(void)
{
    unsigned char address[6], key[16];
    CHECK(wii_address_parse("AA:BB:CC:11:22:33", address) == 0);
    char text[WII_ADDRESS_TEXT_SIZE];
    wii_address_format(address, text);
    CHECK(!strcmp(text, "AA:BB:CC:11:22:33"));
    CHECK(wii_address_parse("AA-BB-CC-11-22-33", address) < 0);
    CHECK(wii_address_parse("AA:BB:CC:11:22:3", address) < 0);
    CHECK(wii_address_parse("GG:BB:CC:11:22:33", address) < 0);
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (unsigned char)i;

    struct wii_store_record record;
    memset(&record, 0, sizeof(record));
    memcpy(record.address, address, 6);
    memcpy(record.key, key, 16);
    record.key_type = 5;
    snprintf(record.name, sizeof(record.name), "Living Room");
    record.keys_sent = 0x12345678;
    record.connects = 9;
    unsigned char encoded[WII_STORE_RECORD_SIZE];
    CHECK(wii_store_encode(encoded, &record) == 0);
    CHECK(!memcmp(encoded, "WII1", 4));
    CHECK(encoded[92] == 0x78 && encoded[93] == 0x56 && encoded[94] == 0x34 && encoded[95] == 0x12);
    struct wii_store_record decoded;
    CHECK(wii_store_decode(&decoded, encoded, sizeof(encoded)) == 0);
    CHECK(!memcmp(&decoded, &record, sizeof(record)));
    CHECK(wii_store_decode(&decoded, encoded, sizeof(encoded) - 1) < 0);
    encoded[0] ^= 1;
    CHECK(wii_store_decode(&decoded, encoded, sizeof(encoded)) < 0);
    encoded[0] ^= 1;
    encoded[27] = 65;
    CHECK(wii_store_decode(&decoded, encoded, sizeof(encoded)) < 0);

    char key_name[80];
    CHECK(wii_store_key(key_name, sizeof(key_name), "wii-1_a") == 0);
    CHECK(!strcmp(key_name, "device-wii-1_a"));
    CHECK(wii_store_key(key_name, sizeof(key_name), "Wii") < 0);
    CHECK(wii_device_id_valid("wii-1_a"));
    CHECK(!wii_device_id_valid("wii.1"));
    return 0;
}

struct fake_transport {
    int open_error;
    char open_message[WII_ERROR_SIZE];
    int next_fd;
    int initial_on;
    int command_count;
    uint16_t opcodes[512];
    unsigned char lengths[512];
    unsigned char params[512][248];
    int closed[512];
    int double_close;
    int sdpd_calls;
    int listen_count;
    uint16_t listen_psm[16];
    int channel_writes;
};

static struct fake_transport fake;

static int fake_open(struct wii_radio *radio, unsigned char local[6],
                     uint32_t *flags, char *error, size_t error_cap)
{
    (void)radio;
    if (fake.open_error) {
        snprintf(error, error_cap, "%s", fake.open_message);
        return -1;
    }
    for (size_t i = 0; i < 6; i++) local[i] = (unsigned char)(0xa0 + i);
    *flags = 5;
    return 100;
}

static int fake_command(struct wii_radio *radio, uint16_t opcode,
                        const unsigned char *params, unsigned char params_len)
{
    (void)radio;
    int i = fake.command_count++;
    if (i >= 512) return -1;
    fake.opcodes[i] = opcode;
    fake.lengths[i] = params_len;
    if (params_len) memcpy(fake.params[i], params, params_len);
    return 0;
}

static int fake_poll(struct wii_radio *radio)
{
    (void)radio;
    return 0;
}

static int fake_listen(struct wii_radio *radio, uint16_t psm)
{
    (void)radio;
    if (fake.listen_count < 16) fake.listen_psm[fake.listen_count] = psm;
    fake.listen_count++;
    if (psm == 1) return -1; /* Force the bluetoothd SDP registration path. */
    return fake.next_fd++;
}

static int fake_accept(struct wii_radio *radio, int listener)
{
    (void)radio;
    (void)listener;
    return -1;
}

static int fake_connect_start(struct wii_radio *radio, const unsigned char address[6],
                              uint16_t psm, int *pending)
{
    (void)address;
    (void)psm;
    struct wii_radio_state *s = wii_state(radio);
    *pending = 0;
    if (!fake.initial_on &&
        (s->operation == WII_OP_STATE || ((s->operation == WII_OP_ON || s->operation == WII_OP_OFF) && s->pass == 0)))
        return -1; /* Standby refuses the HID control channel. */
    return fake.next_fd++;
}

static int fake_sdpd_register(struct wii_radio *radio, uint32_t *handle,
                              char *error, size_t error_cap)
{
    (void)radio;
    (void)error;
    (void)error_cap;
    fake.sdpd_calls++;
    *handle = 0x10000;
    return fake.next_fd++;
}

static int fake_write_channel(struct wii_radio *radio, int fd,
                              const unsigned char *data, size_t len)
{
    (void)radio;
    (void)fd;
    (void)data;
    (void)len;
    fake.channel_writes++;
    return 0;
}

static void fake_close(struct wii_radio *radio, int fd)
{
    (void)radio;
    if (fd >= 0 && fd < 512) {
        if (fake.closed[fd]) fake.double_close = 1;
        fake.closed[fd] = 1;
    }
}

static const struct wii_radio_ops fake_ops = {
    .open = fake_open,
    .command = fake_command,
    .poll = fake_poll,
    .listen = fake_listen,
    .accept_channel = fake_accept,
    .connect_start = fake_connect_start,
    .sdpd_register = fake_sdpd_register,
    .write_channel = fake_write_channel,
    .close_fd = fake_close,
};

static void fake_reset(void)
{
    memset(&fake, 0, sizeof(fake));
    fake.next_fd = 101;
}

static void put_le16(unsigned char *p, uint16_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
}

static int complete_pending(struct wii_radio *radio)
{
    struct wii_radio_state *s = wii_state(radio);
    uint16_t opcode = s->pending_opcode;
    if (!opcode) return 0;
    unsigned char response[WII_CMD_RETURN_CAP];
    size_t len = 1;
    memset(response, 0, sizeof(response));
    if (opcode == HOST(0x0023)) { /* Read Class of Device. */
        response[1] = 0x11; response[2] = 0x22; response[3] = 0x33; len = 4;
    } else if (opcode == HOST(0x0019)) { /* Read Scan Enable. */
        response[1] = 2; len = 2;
    } else if (opcode == HOST(0x0055)) { /* Read SSP Mode. */
        response[1] = 1; len = 2;
    } else if (opcode == HOST(0x0014)) { /* Read Local Name. */
        memcpy(response + 1, "Hub", 3); len = 4;
    } else if (opcode == HOST(0x0051)) { /* Read EIR. */
        response[1] = 0;
        for (size_t i = 0; i < WII_EIR_SIZE; i++) response[2 + i] = (unsigned char)i;
        len = 2 + WII_EIR_SIZE;
    } else if (opcode == HOST(0x0039)) { /* Read current IAC LAP. */
        response[1] = 1; response[2] = 0x33; response[3] = 0x8b; response[4] = 0x9e; len = 5;
    } else if (opcode == HOST(0x0011)) { /* Write Stored Link Key. */
        response[1] = 1; len = 2;
    } else if (opcode == HOST(0x0012)) { /* Delete Stored Link Key. */
        response[1] = response[2] = 0; len = 3;
    }
    unsigned char packet[3 + WII_CMD_RETURN_CAP + 3];
    packet[0] = 0x04;
    packet[1] = 0x0e;
    packet[2] = (unsigned char)(3 + len);
    packet[3] = 1;
    put_le16(packet + 4, opcode);
    memcpy(packet + 6, response, len);
    return wii_radio_hci_packet(radio, packet, 6 + len);
}

static void drive_to_run(struct wii_radio *radio, uint64_t *now)
{
    for (unsigned i = 0; i < 100; i++) {
        wii_radio_step(radio, (*now)++);
        struct wii_radio_state *s = wii_state(radio);
        if (!s->active || s->phase == WII_PH_RUN) return;
        (void)complete_pending(radio);
    }
    fprintf(stderr, "FAIL drive_to_run did not reach RUN\n");
    abort();
}

static void drive_done(struct wii_radio *radio, uint64_t *now)
{
    for (unsigned i = 0; i < 150 && wii_state(radio)->active; i++) {
        wii_radio_step(radio, (*now)++);
        (void)complete_pending(radio);
    }
    if (wii_state(radio)->active) {
        fprintf(stderr, "FAIL drive_done did not finish (phase %d)\n", wii_state(radio)->phase);
        abort();
    }
}

static int command_index(uint16_t opcode, int occurrence)
{
    for (int i = 0; i < fake.command_count; i++) {
        if (fake.opcodes[i] == opcode && occurrence-- == 0) return i;
    }
    return -1;
}

static void inject_event(struct wii_radio *radio, unsigned event,
                         const unsigned char *payload, size_t len)
{
    unsigned char packet[300];
    if (len + 3 > sizeof(packet)) abort();
    packet[0] = 0x04;
    packet[1] = (unsigned char)event;
    packet[2] = (unsigned char)len;
    memcpy(packet + 3, payload, len);
    (void)wii_radio_hci_packet(radio, packet, len + 3);
}

static void inject_inquiry(struct wii_radio *radio, const unsigned char address[6])
{
    unsigned char payload[15] = {1};
    memcpy(payload + 1, address, 6);
    payload[7] = 1;
    payload[8] = 0;
    payload[9] = 0;
    payload[10] = 0x48;
    payload[11] = 0x04;
    payload[12] = 0x00;
    inject_event(radio, 0x02, payload, sizeof(payload));
}

static void inject_connection_request(struct wii_radio *radio, const unsigned char address[6])
{
    unsigned char payload[10];
    memcpy(payload, address, 6);
    payload[6] = 0x48; payload[7] = 0x04; payload[8] = 0;
    payload[9] = 1;
    inject_event(radio, 0x04, payload, sizeof(payload));
}

static void inject_connection_complete(struct wii_radio *radio, const unsigned char address[6])
{
    unsigned char payload[13];
    memset(payload, 0, sizeof(payload));
    put_le16(payload + 1, 0x42);
    memcpy(payload + 3, address, 6);
    payload[9] = 1;
    inject_event(radio, 0x03, payload, sizeof(payload));
}

static void inject_disconnect(struct wii_radio *radio, unsigned char reason)
{
    unsigned char payload[4];
    payload[0] = 0;
    put_le16(payload + 1, 0x42);
    payload[3] = reason;
    inject_event(radio, 0x05, payload, sizeof(payload));
}

static void inject_auth(struct wii_radio *radio, unsigned char status)
{
    unsigned char payload[3];
    payload[0] = status;
    put_le16(payload + 1, 0x42);
    inject_event(radio, 0x06, payload, sizeof(payload));
}

static int test_pairing_state_machine(void)
{
    fake_reset();
    struct wii_radio radio;
    wii_radio_init(&radio, &fake_ops);
    char error[WII_ERROR_SIZE];
    uint64_t now = 1000;
    CHECK(wii_radio_start(&radio, WII_OP_PAIR, NULL, NULL, 0, 0, now, error, sizeof(error)) == 0);
    drive_to_run(&radio, &now);
    struct wii_radio_state *s = wii_state(&radio);
    CHECK(s->inquiry_active);
    CHECK(fake.sdpd_calls == 1);
    CHECK(command_index(LINK(0x0001), 0) >= 0); /* HCI Inquiry. */
    int eir = command_index(HOST(0x0052), 0);
    CHECK(eir >= 0 && fake.lengths[eir] == 241);
    CHECK(fake.params[eir][1] == 20 && fake.params[eir][2] == 0x09);
    CHECK(command_index(HOST(0x0011), 0) < 0); /* No preload for a fresh bond. */

    unsigned char address[6], key[16];
    CHECK(wii_address_parse("AA:BB:CC:11:22:33", address) == 0);
    for (size_t i = 0; i < 16; i++) key[i] = (unsigned char)(0x80 + i);
    inject_inquiry(&radio, address);
    CHECK(s->found && !memcmp(s->address, address, 6));
    CHECK(command_index(LINK(0x0002), 0) >= 0); /* Inquiry Cancel. */
    inject_connection_request(&radio, address);
    int accept = command_index(LINK(0x0009), 0);
    CHECK(accept >= 0 && fake.params[accept][6] == 1);
    inject_connection_complete(&radio, address);
    CHECK(s->connected && s->connects == 1);
    unsigned char notify[23];
    memcpy(notify, address, 6);
    memcpy(notify + 6, key, 16);
    notify[22] = 4;
    inject_event(&radio, 0x18, notify, sizeof(notify));
    CHECK(s->have_key && s->key_seen && !memcmp(s->key, key, 16));
    inject_auth(&radio, 0);
    now += 4001;
    wii_radio_step(&radio, now);
    int disconnect = command_index(LINK(0x0006), 0);
    CHECK(disconnect >= 0 && fake.params[disconnect][2] == 0x13);
    inject_disconnect(&radio, 0x13);
    drive_done(&radio, &now);

    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    CHECK(info.done && info.success && info.paired && info.have_key);
    CHECK(!memcmp(info.key, key, 16) && info.key_type == 4);
    CHECK(info.connects == 1 && info.power_presses == 0);
    CHECK(command_index(HOST(0x0024), 1) >= 0); /* Original CoD restored. */
    CHECK(command_index(HOST(0x0014), 0) >= 0);
    CHECK(command_index(HOST(0x0052), 1) >= 0); /* Original EIR restored. */
    CHECK(command_index(HOST(0x003a), 1) >= 0); /* Original IAC restored. */
    CHECK(!fake.double_close);
    wii_radio_acknowledge(&radio);
    wii_radio_info(&radio, &info);
    CHECK(!info.done && !info.have_key);
    return 0;
}

static int start_keyed(struct wii_radio *radio, enum wii_operation operation,
                       const unsigned char address[6], const unsigned char key[16], uint64_t now)
{
    char error[WII_ERROR_SIZE];
    return wii_radio_start(radio, operation, address, key, 4, 1, now, error, sizeof(error));
}

static int run_discrete_power(enum wii_operation operation, int initial_on,
                              int expect_second, const char *expected_power)
{
    fake_reset();
    fake.initial_on = initial_on;
    struct wii_radio radio;
    wii_radio_init(&radio, &fake_ops);
    unsigned char address[6], key[16];
    CHECK(wii_address_parse("AA:BB:CC:11:22:33", address) == 0);
    for (size_t i = 0; i < 16; i++) key[i] = (unsigned char)i;
    uint64_t now = 5000;
    CHECK(start_keyed(&radio, operation, address, key, now) == 0);
    drive_to_run(&radio, &now);
    int preload = command_index(HOST(0x0011), 0);
    CHECK(preload >= 0 && fake.lengths[preload] == 23);
    CHECK(fake.params[preload][0] == 1 && !memcmp(fake.params[preload] + 1, address, 6) &&
          !memcmp(fake.params[preload] + 7, key, 16));
    CHECK(command_index(LINK(0x0005), 0) >= 0);
    inject_connection_complete(&radio, address);
    now++;
    wii_radio_step(&radio, now); /* Outgoing HID control attempt. */
    now += 2500;
    wii_radio_step(&radio, now); /* State probe's benign disconnect. */
    int state_disconnect = command_index(LINK(0x0006), 0);
    CHECK(state_disconnect >= 0 && fake.params[state_disconnect][2] == 0x13);
    inject_disconnect(&radio, 0x13);

    if (expect_second) {
        drive_to_run(&radio, &now);
        CHECK(command_index(LINK(0x0005), 1) >= 0);
        CHECK(command_index(HOST(0x0011), 1) >= 0); /* Preload on every connect. */
        inject_connection_complete(&radio, address);
        now++;
        wii_radio_step(&radio, now); /* Control + interrupt channels open. */
        now += 1200;
        wii_radio_step(&radio, now); /* Tested OFF_GRACE_MS. */
        int power_disconnect = command_index(LINK(0x0006), 1);
        CHECK(power_disconnect >= 0 && fake.params[power_disconnect][2] == 0x15);
        inject_disconnect(&radio, 0x15);
    }
    drive_done(&radio, &now);
    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    CHECK(info.done && info.success);
    CHECK(!strcmp(info.power, expected_power));
    CHECK(info.connects == (expect_second ? 2u : 1u));
    CHECK(info.power_presses == (expect_second ? 1u : 0u));
    CHECK(!fake.double_close);
    return 0;
}

static int test_power_state_machines(void)
{
    CHECK(run_discrete_power(WII_OP_ON, 0, 1, "on") == 0);
    CHECK(run_discrete_power(WII_OP_OFF, 1, 1, "off") == 0);
    CHECK(run_discrete_power(WII_OP_ON, 1, 0, "on") == 0);
    CHECK(run_discrete_power(WII_OP_OFF, 0, 0, "off") == 0);
    return 0;
}

static int test_open_errors_and_refused_pair(void)
{
    struct wii_radio radio;
    char error[WII_ERROR_SIZE];
    uint64_t now = 1;
    fake_reset();
    fake.open_error = 1;
    snprintf(fake.open_message, sizeof(fake.open_message), "No Bluetooth adapter is available.");
    wii_radio_init(&radio, &fake_ops);
    CHECK(wii_radio_start(&radio, WII_OP_PAIR, NULL, NULL, 0, 0, now, error, sizeof(error)) < 0);
    CHECK(strstr(error, "No Bluetooth adapter") != NULL);
    wii_radio_acknowledge(&radio);

    fake_reset();
    fake.open_error = 1;
    snprintf(fake.open_message, sizeof(fake.open_message), "The Bluetooth radio is busy.");
    wii_radio_init(&radio, &fake_ops);
    CHECK(wii_radio_start(&radio, WII_OP_PAIR, NULL, NULL, 0, 0, now, error, sizeof(error)) < 0);
    CHECK(strstr(error, "busy") != NULL);
    wii_radio_acknowledge(&radio);

    fake_reset();
    wii_radio_init(&radio, &fake_ops);
    CHECK(wii_radio_start(&radio, WII_OP_PAIR, NULL, NULL, 0, 0, now, error, sizeof(error)) == 0);
    drive_to_run(&radio, &now);
    unsigned char address[6];
    CHECK(wii_address_parse("AA:BB:CC:11:22:33", address) == 0);
    inject_connection_request(&radio, address);
    inject_connection_complete(&radio, address);
    inject_auth(&radio, 5);
    inject_disconnect(&radio, 0x13);
    drive_done(&radio, &now);
    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    CHECK(info.done && !info.success);
    CHECK(strstr(info.error, "refused pairing") != NULL);
    return 0;
}

struct test_case { const char *name; int (*run)(void); };

int main(void)
{
    static const struct test_case tests[] = {
        {"protocol bytes", test_protocol_bytes},
        {"addresses and vault store", test_addresses_and_store},
        {"pairing state machine", test_pairing_state_machine},
        {"discrete power state machines", test_power_state_machines},
        {"open errors and refused pair", test_open_errors_and_refused_pair},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int rc = tests[i].run();
        printf("%s %s\n", rc ? "FAIL" : "ok  ", tests[i].name);
        failed += rc != 0;
    }
    if (failed) fprintf(stderr, "%d test group(s) failed\n", failed);
    else puts("All Wii host protocol tests passed.");
    return failed ? 1 : 0;
}
