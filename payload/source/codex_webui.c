#include "webui/config_paths.h"
#include "webui/assets.c"
static const char BUILTIN_PROTOCOL_TOSHIBA_32[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4490,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":32,\"Encodings\":[{\"Atoms\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":552,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1662,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":107870,\"Name\":\"Toshiba 32 Bit\"}],\"Attributes\":[],\"IsPadded\":true,\"IsFullSequence\":true,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":1,\"SendingType\":0,\"Name\":\"Toshiba 32 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":2,\"CodeSegments\":[{\"Header\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":2230,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":null,\"TotalLength\":0,\"Trailer\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":96077,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Atoms\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":2230,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":96077,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Name\":\"Toshiba 32 Bit KeyCodeRepeat\"}],\"KeyCode\":{\"Start\":[{\"SegmentType\":1,\"SegmentName\":\"Toshiba 32 Bit\"}],\"Repeat\":[{\"SegmentType\":0,\"SegmentName\":\"Toshiba 32 Bit KeyCodeRepeat\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SONY_15[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":2400,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":15,\"Encodings\":[{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":600,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1200,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[],\"TotalLength\":45000,\"Name\":\"Sony 15 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Sony 15 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":40000,\"Id-\":17,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Sony 15 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SONY_20[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":2400,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":20,\"Encodings\":[{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":600,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1200,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[],\"TotalLength\":45000,\"Name\":\"Sony 20 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Sony 20 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":40000,\"Id-\":18,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Sony 20 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SAITEK_11[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":1874,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":520,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":11,\"Encodings\":[{\"Atoms\":[{\"Value\":525,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":460,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":809,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Saitek 11 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":false,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Saitek 11 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38150,\"Id-\":202,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Saitek 11 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_MEMOREX_O1[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":9000,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":32,\"Encodings\":[{\"Atoms\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":560,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1690,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":107600,\"Name\":\"MemorexO1 32 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"MemorexO1 32 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":679,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"MemorexO1 32 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SAMSUNG_16_20[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":4500,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4480,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":16,\"Encodings\":[{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Samsung 16 and 20 Bit\"},{\"Header\":[],\"Payload\":{\"NumberOfBits\":20,\"Encodings\":[{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":57500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Samsung 16 and 20 Bit 1\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":1,\"SendingType\":0,\"Name\":\"Samsung 16 and 20 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":686,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Samsung 16 and 20 Bit\"},{\"SegmentType\":1,\"SegmentName\":\"Samsung 16 and 20 Bit 1\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

struct builtin_protocol {
    int id;
    const char *name;
    const char *json;
};

static const struct builtin_protocol BUILTIN_PROTOCOLS[] = {
    { 2,   "Toshiba 32 Bit",        BUILTIN_PROTOCOL_TOSHIBA_32 },
    { 17,  "Sony 15 Bit",           BUILTIN_PROTOCOL_SONY_15 },
    { 18,  "Sony 20 Bit",           BUILTIN_PROTOCOL_SONY_20 },
    { 202, "Saitek 11 Bit",         BUILTIN_PROTOCOL_SAITEK_11 },
    { 679, "MemorexO1 32 Bit",      BUILTIN_PROTOCOL_MEMOREX_O1 },
    { 686, "Samsung 16 and 20 Bit", BUILTIN_PROTOCOL_SAMSUNG_16_20 },
};

#define BUILTIN_PROTOCOL_COUNT ((int)(sizeof(BUILTIN_PROTOCOLS) / sizeof(BUILTIN_PROTOCOLS[0])))
static void analyze_capture_storage(const char *raw_code, const char *keycode_in, const char *nec_in, const char *protocol_text, char *mode_out, size_t mode_len, char *keycode_out, size_t keycode_len, char *nec_out, size_t nec_len, int *protocol_id_out, char *summary, size_t summary_len);
static int is_harmony_raw(const char *s);
static int capture_reply_is_empty(const char *s);
static int hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen);
static int split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen);
static int capture_ir_via_hal(char *raw, size_t rawlen);
static int repair_known_protocols_for_current_commands(void);
static int safe_bt_addr(const char *s);
static int bt_type_allowed(const char *type);
static void read_bthid_profile(char *type, size_t typelen);
static void save_bthid_target(const char *type, const char *bdaddr);
static void save_bthid_profile(const char *type);
static int bt_connection_active(const char *wanted, char *raw, size_t rawlen);
static int bt_connection_authenticated(const char *wanted, char *raw, size_t rawlen);
static int wait_for_bt_connection(const char *bdaddr, int timeout_seconds, char *raw, size_t rawlen);
static void ensure_bt_hid_control_runtime(void);
static int load_bt_link_key(const char *bdaddr);
static int bt_native_code(const char *reply);
static int run_hal_json(const char *cmd_name, const char *params_json, int timeout, char *out, size_t outlen);
static long long now_unix_ms(void);
static int run_cmd_timed(const char *cmd, char *out, size_t outlen, int timeout_ms);
static int repair_engine_bt_pairing_records(void);
static int file_md5(const char *path, char *out, size_t outlen);
static int multi_remote_off_pending(void);
static int run_bt_saved_script(const char *type, const char *bdaddr, const char *script, int gap_ms, char *out, size_t outlen);
struct bt_inventory;
static int bt_harmony_commit(const struct bt_inventory *inv, int dry_run, char *reply, size_t reply_len, char *msg, size_t msg_len);
static int bt_harmony_cleanup_retained(struct bt_inventory *inv, const char *reply);
static int bt_harmony_name_publishable(const char *raw);
static int webui_auth_ok(const struct request *req);
static int engine_reply_code_or(const char *reply, int missing);
static int load_cloud_blocker(void);
static char *redact_wpa_psk(const char *raw);
static char *redact_json_password(const char *raw);
static void trigger_mqtt_discover(void);
static void render_page(int fd, const char *message);
static const char *device_pairing_kind(const char *device_id);
static void pairing_marker_set(const char *device_id, const char *reason, const char *command);
static void pairing_marker_clear(const char *device_id, const char *command);
static int load_ir_inventory(struct ir_inventory *inv);
static void destroy_ir_inventory(struct ir_inventory *inv);
static int load_bt_inventory(struct bt_inventory *inv);
#include "webui/io.c"
#include "webui/proc.c"
#include "webui/http.c"
#include "webui/auth.c"
#include "webui/json.c"
static void scan_command_array(const char *arr, const char *arr_end, int *count, long *max_id) {
    const char *cpos;
    if (count) *count = 0;
    if (!arr || !arr_end) return;
    cpos = arr + 1;
    while ((cpos = strchr(cpos, '{')) != NULL && cpos < arr_end) {
        const char *obj_end = find_matching_json(cpos, '{', '}');
        long cid;
        if (!obj_end || obj_end > arr_end) break;
        cid = json_long_range(cpos, obj_end, "Id-", 0);
        if (max_id && cid > *max_id) *max_id = cid;
        if (count) (*count)++;
        cpos = obj_end + 1;
    }
}

static int command_array_has_name(const char *arr, const char *arr_end, const char *name) {
    const char *cpos;
    if (!arr || !arr_end || !name || !name[0]) return 0;
    cpos = arr + 1;
    while ((cpos = strchr(cpos, '{')) != NULL && cpos < arr_end) {
        const char *obj_end = find_matching_json(cpos, '{', '}');
        char existing[128];
        if (!obj_end || obj_end > arr_end) break;
        json_string_range(cpos, obj_end, "Name", existing, sizeof(existing));
        if (strcmp(existing, name) == 0) return 1;
        cpos = obj_end + 1;
    }
    return 0;
}

static int command_fragment_has_name(const char *fragment, const char *name) {
    const char *cpos = fragment;
    if (!fragment || !name || !name[0]) return 0;
    while ((cpos = strchr(cpos, '{')) != NULL) {
        const char *obj_end = find_matching_json(cpos, '{', '}');
        char existing[128];
        if (!obj_end) break;
        json_string_range(cpos, obj_end, "Name", existing, sizeof(existing));
        if (strcmp(existing, name) == 0) return 1;
        cpos = obj_end + 1;
    }
    return 0;
}

static void scan_ir_resource_stats_from_raw(const char *raw, int *device_count, int *total_commands, long *max_device_id, long *max_command_id) {
    const char *p = raw;
    if (device_count) *device_count = 0;
    if (total_commands) *total_commands = 0;
    if (max_device_id) *max_device_id = 0;
    if (max_command_id) *max_command_id = 0;
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *next_dev, *cmd_key, *cmd_arr, *cmd_end;
        long id;
        int cmd_count = 0;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        if (id > 0) {
            if (device_count) (*device_count)++;
            if (max_device_id && id > *max_device_id) *max_device_id = id;
        }
        next_dev = strstr(dev_end + 1, "\"Device\":{");
        cmd_key = strstr(dev_end, "\"Commands\":[");
        if (cmd_key && (!next_dev || cmd_key < next_dev)) {
            cmd_arr = strchr(cmd_key, '[');
            cmd_end = cmd_arr ? find_matching_json(cmd_arr, '[', ']') : NULL;
            scan_command_array(cmd_arr, cmd_end, &cmd_count, max_command_id);
        }
        if (total_commands) *total_commands += cmd_count;
        p = dev_end + 1;
    }
}

static int scan_ir_resource_stats(int *device_count, int *total_commands, long *max_device_id, long *max_command_id) {
    char *raw;
    size_t len = 0;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    (void)len;
    if (!raw) return -1;
    scan_ir_resource_stats_from_raw(raw, device_count, total_commands, max_device_id, max_command_id);
    free(raw);
    return 0;
}

static int load_ir_inventory(struct ir_inventory *inv) {
    char *raw;
    const char *p;
    size_t len = 0;
    memset(inv, 0, sizeof(*inv));
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) return -1;
    p = raw;
    while ((p = strstr(p, "\"Device\":{")) != NULL && inv->device_count < MAX_IR_DEVICES) {
        struct ir_device *dev = &inv->devices[inv->device_count];
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *next_dev, *cmd_key, *cmd_arr, *cmd_end, *cpos;
        long id;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        if (id <= 0) {
            p = dev_end + 1;
            continue;
        }
        snprintf(dev->id, sizeof(dev->id), "%ld", id);
        if (id > inv->max_device_id) inv->max_device_id = id;
        json_string_range(dev_obj, dev_end, "Name", dev->name, sizeof(dev->name));
        json_string_range(dev_obj, dev_end, "Manufacturer", dev->manufacturer, sizeof(dev->manufacturer));
        json_string_range(dev_obj, dev_end, "Model", dev->model, sizeof(dev->model));
        json_string_range(dev_obj, dev_end, "DeviceTypeDisplayName", dev->type, sizeof(dev->type));
        dev->control_port = (int)json_long_range(dev_obj, dev_end, "ControlPort", 7);
        dev->transport = (int)json_long_range(dev_obj, dev_end, "Transport", 1);
        next_dev = strstr(dev_end + 1, "\"Device\":{");
        cmd_key = strstr(dev_end, "\"Commands\":[");
        cmd_arr = (cmd_key && (!next_dev || cmd_key < next_dev)) ? strchr(cmd_key, '[') : NULL;
        cmd_end = cmd_arr ? find_matching_json(cmd_arr, '[', ']') : NULL;
        if (cmd_arr && cmd_end) {
            cpos = cmd_arr + 1;
            while ((cpos = strchr(cpos, '{')) != NULL && cpos < cmd_end && dev->command_count < MAX_IR_COMMANDS) {
                struct ir_command *cmd;
                const char *obj_end = find_matching_json(cpos, '{', '}');
                if (dev->command_count >= dev->command_cap) {
                    int ncap = dev->command_cap ? dev->command_cap * 2 : 8;
                    struct ir_command *grown;
                    if (ncap > MAX_IR_COMMANDS) ncap = MAX_IR_COMMANDS;
                    grown = (struct ir_command *)realloc(dev->commands, (size_t)ncap * sizeof(*grown));
                    if (!grown) break;
                    dev->commands = grown;
                    dev->command_cap = ncap;
                }
                cmd = &dev->commands[dev->command_count];
                memset(cmd, 0, sizeof(*cmd));
                long cid;
                if (!obj_end || obj_end > cmd_end) break;
                cid = json_long_range(cpos, obj_end, "Id-", 0);
                snprintf(cmd->id, sizeof(cmd->id), "%ld", cid);
                if (cid > inv->max_command_id) inv->max_command_id = cid;
                json_string_range(cpos, obj_end, "Name", cmd->name, sizeof(cmd->name));
                json_string_range(cpos, obj_end, "KeyCode", cmd->keycode, sizeof(cmd->keycode));
                json_string_range(cpos, obj_end, "Raw", cmd->raw, sizeof(cmd->raw));
                cmd->protocol_id = (int)json_long_range(cpos, obj_end, "ProtocolId", 0);
                cmd->learned = json_bool_range(cpos, obj_end, "IsLearned", 0);
                cmd->has_raw = json_has_nonnull_value(cpos, obj_end, "Raw") && !cmd->keycode[0];
                dev->command_count++;
                cpos = obj_end + 1;
            }
        }
        inv->device_count++;
        p = dev_end + 1;
    }
    free(raw);
    return 0;
}

/* Release the per-device command arrays allocated by load_ir_inventory.
 * Safe on a zero-initialized or partially loaded inventory. */
static void free_ir_inventory(struct ir_inventory *inv) {
    int i;
    if (!inv) return;
    for (i = 0; i < inv->device_count && i < MAX_IR_DEVICES; i++) {
        free(inv->devices[i].commands);
        inv->devices[i].commands = NULL;
        inv->devices[i].command_cap = 0;
        inv->devices[i].command_count = 0;
    }
    inv->device_count = 0;
}

/* Free a heap-allocated inventory together with its command arrays. */
static void destroy_ir_inventory(struct ir_inventory *inv) {
    if (!inv) return;
    free_ir_inventory(inv);
    free(inv);
}

static int find_ir_device_by_name(const char *name, char *device_id, size_t device_id_len) {
    struct ir_inventory *inv;
    int i;
    if (!name || !name[0] || !device_id || !device_id_len) return -1;
    /* Keep the inventory on the heap like the other call sites; its command
     * arrays are heap-allocated by load_ir_inventory and freed by
     * destroy_ir_inventory. */
    inv = (struct ir_inventory *)calloc(1, sizeof(*inv));
    if (!inv) return -1;
    if (load_ir_inventory(inv) != 0) { destroy_ir_inventory(inv); return -1; }
    for (i = 0; i < inv->device_count; i++) {
        if (strcasecmp(inv->devices[i].name, name) == 0) {
            snprintf(device_id, device_id_len, "%s", inv->devices[i].id);
            destroy_ir_inventory(inv);
            return 0;
        }
    }
    destroy_ir_inventory(inv);
    return -1;
}

static void capture_ir_command_action(char *out, size_t outlen);
static int find_device_command_array(const char *raw, const char *device_id, const char **arr, const char **arr_end);

static void render_inventory_json(int fd) {
    char *raw;
    size_t len = 0;
    const char *p;
    FILE *f = send_json_start(fd, "200 OK");
    int device_count = 0, total_commands = 0, emitted = 0;
    if (!f) {
        return;
    }
    repair_known_protocols_for_current_commands();
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) {
        fputs("{\"ok\":false,\"error\":\"unable to read inventory\"}\n", f);
        fclose(f);
        return;
    }
    scan_ir_resource_stats_from_raw(raw, &device_count, &total_commands, NULL, NULL);
    fprintf(f, "{\"ok\":true,\"deviceCount\":%d,\"totalCommandCount\":%d,\"displayDeviceLimit\":%d,\"displayCommandLimit\":%d,\"storageCommandLimit\":%d,\"batchCommandLimit\":%d,\"requestBodyLimit\":%d,\"resourceFileLimit\":%d,\"devices\":[",
        device_count, total_commands, MAX_IR_DEVICES, MAX_IR_COMMANDS, MAX_IR_STORED_COMMANDS,
        MAX_IR_BATCH_COMMANDS, MAX_REQUEST_BODY, MAX_RESOURCE_FILE);
    p = raw;
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *next_dev, *cmd_key, *cmd_arr, *cmd_end, *cpos;
        char id[32], name[128], manufacturer[128], model[128], type[80];
        long did;
        int command_emitted = 0;
        if (!dev_obj || !dev_end) break;
        did = json_long_range(dev_obj, dev_end, "Id-", 0);
        if (did <= 0) {
            p = dev_end + 1;
            continue;
        }
        snprintf(id, sizeof(id), "%ld", did);
        json_string_range(dev_obj, dev_end, "Name", name, sizeof(name));
        json_string_range(dev_obj, dev_end, "Manufacturer", manufacturer, sizeof(manufacturer));
        json_string_range(dev_obj, dev_end, "Model", model, sizeof(model));
        json_string_range(dev_obj, dev_end, "DeviceTypeDisplayName", type, sizeof(type));
        if (emitted++) fputc(',', f);
        fputs("{\"id\":", f); json_write_string(f, id);
        fputs(",\"name\":", f); json_write_string(f, name);
        fputs(",\"manufacturer\":", f); json_write_string(f, manufacturer);
        fputs(",\"model\":", f); json_write_string(f, model);
        fputs(",\"type\":", f); json_write_string(f, type);
        fprintf(f, ",\"controlPort\":%ld,\"transport\":%ld,\"commands\":[",
            json_long_range(dev_obj, dev_end, "ControlPort", 7),
            json_long_range(dev_obj, dev_end, "Transport", 1));
        next_dev = strstr(dev_end + 1, "\"Device\":{");
        cmd_key = strstr(dev_end, "\"Commands\":[");
        cmd_arr = (cmd_key && (!next_dev || cmd_key < next_dev)) ? strchr(cmd_key, '[') : NULL;
        cmd_end = cmd_arr ? find_matching_json(cmd_arr, '[', ']') : NULL;
        cpos = (cmd_arr && cmd_end) ? cmd_arr + 1 : NULL;
        while (cpos && (cpos = strchr(cpos, '{')) != NULL && cpos < cmd_end) {
            const char *obj_end = find_matching_json(cpos, '{', '}');
            char cid[32], cmd_name[128], keycode[256];
            long cid_num;
            int has_raw;
            if (!obj_end || obj_end > cmd_end) break;
            cid_num = json_long_range(cpos, obj_end, "Id-", 0);
            snprintf(cid, sizeof(cid), "%ld", cid_num);
            json_string_range(cpos, obj_end, "Name", cmd_name, sizeof(cmd_name));
            json_string_range(cpos, obj_end, "KeyCode", keycode, sizeof(keycode));
            has_raw = json_has_nonnull_value(cpos, obj_end, "Raw") && !keycode[0];
            if (command_emitted++) fputc(',', f);
            fputs("{\"id\":", f); json_write_string(f, cid);
            fputs(",\"name\":", f); json_write_string(f, cmd_name);
            fputs(",\"keycode\":", f); json_write_string(f, keycode);
            fprintf(f, ",\"protocolId\":%ld,\"learned\":%s,\"raw\":%s}",
                json_long_range(cpos, obj_end, "ProtocolId", 0),
                json_bool_range(cpos, obj_end, "IsLearned", 0) ? "true" : "false",
                has_raw ? "true" : "false");
            cpos = obj_end + 1;
        }
        fputs("]}", f);
        p = dev_end + 1;
    }
    fputs("]}\n", f);
    fclose(f);
    free(raw);
}

static void render_device_commands_json(int fd, const struct request *req) {
    char device_id[64];
    char *raw;
    size_t len = 0;
    const char *arr, *arr_end, *cpos;
    int emitted = 0;
    FILE *f;
    if (strcmp(req->method, "POST") == 0) {
        form_value(req->body, "deviceId", device_id, sizeof(device_id));
    } else {
        query_value(req->path, "deviceId", device_id, sizeof(device_id));
    }
    if (!safe_label(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid IR device id\"}\n", f);
        fclose(f);
        return;
    }
    repair_known_protocols_for_current_commands();
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw || find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        f = send_json_start(fd, "404 Not Found");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"device not found\"}\n", f);
        fclose(f);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(raw);
        return;
    }
    fputs("{\"ok\":true,\"deviceId\":", f); json_write_string(f, device_id);
    fputs(",\"commands\":[", f);
    cpos = arr + 1;
    while ((cpos = strchr(cpos, '{')) != NULL && cpos < arr_end) {
        const char *obj_end = find_matching_json(cpos, '{', '}');
        char cid[32], cmd_name[128], keycode[256];
        long cid_num;
        int has_raw;
        if (!obj_end || obj_end > arr_end) break;
        cid_num = json_long_range(cpos, obj_end, "Id-", 0);
        snprintf(cid, sizeof(cid), "%ld", cid_num);
        json_string_range(cpos, obj_end, "Name", cmd_name, sizeof(cmd_name));
        json_string_range(cpos, obj_end, "KeyCode", keycode, sizeof(keycode));
        has_raw = json_has_nonnull_value(cpos, obj_end, "Raw") && !keycode[0];
        if (emitted++) fputc(',', f);
        fputs("{\"id\":", f); json_write_string(f, cid);
        fputs(",\"name\":", f); json_write_string(f, cmd_name);
        fputs(",\"keycode\":", f); json_write_string(f, keycode);
        fprintf(f, ",\"protocolId\":%ld,\"learned\":%s,\"raw\":%s}",
            json_long_range(cpos, obj_end, "ProtocolId", 0),
            json_bool_range(cpos, obj_end, "IsLearned", 0) ? "true" : "false",
            has_raw ? "true" : "false");
        cpos = obj_end + 1;
    }
    fprintf(f, "],\"count\":%d}\n", emitted);
    fclose(f);
    free(raw);
}

static void render_capture_json(int fd) {
    char reply[4096];
    char mode[16], keycode[512], nec[64], summary[160];
    int protocol_id = 2;
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    capture_ir_command_action(reply, sizeof(reply));
    analyze_capture_storage(reply, "", "", "2", mode, sizeof(mode), keycode, sizeof(keycode), nec, sizeof(nec), &protocol_id, summary, sizeof(summary));
    fputs("{\"ok\":true,\"raw\":", f); json_write_string(f, reply);
    fputs(",\"mode\":", f); json_write_string(f, mode);
    fprintf(f, ",\"protocolId\":%d,\"keycode\":", protocol_id); json_write_string(f, keycode);
    fputs(",\"nec\":", f); json_write_string(f, nec);
    fputs(",\"analysis\":", f); json_write_string(f, summary);
    fputs("}\n", f);
    fclose(f);
}

static int safe_remotecentral_path(const char *path) {
    const unsigned char *p = (const unsigned char *)path;
    size_t n = strlen(path);
    if (n == 0 || n > 360) return 0;
    if (strncmp(path, "/cgi-bin/codes/", 15) != 0) return 0;
    if (strstr(path, "..") || strstr(path, "://")) return 0;
    while (*p) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
            (*p >= '0' && *p <= '9') || *p == '/' || *p == '_' ||
            *p == '-' || *p == '.' || *p == '?' || *p == '=' ||
            *p == '&') {
            p++;
            continue;
        }
        if (*p == '%') {
            int a, b;
            if (!isxdigit((unsigned char)p[1]) || !isxdigit((unsigned char)p[2])) return 0;
            a = tolower((unsigned char)p[1]);
            b = tolower((unsigned char)p[2]);
            if (a == '2' && b == 'e') return 0;
            p += 3;
            continue;
        }
        return 0;
    }
    return 1;
}

static void normalize_remotecentral_path(char *path) {
    const char *hosts[] = {
        "https://www.remotecentral.com",
        "http://www.remotecentral.com",
        "https://remotecentral.com",
        "http://remotecentral.com"
    };
    int i;
    for (i = 0; i < 4; i++) {
        const char *host = hosts[i];
        size_t n = strlen(host);
        if (strncasecmp(path, host, n) == 0) {
            memmove(path, path + n, strlen(path + n) + 1);
            return;
        }
    }
}

static void render_remotecentral_fetch_json(int fd, const struct request *req) {
    char path[384], err[128];
    char *remote = NULL;
    FILE *f;
    if (strcmp(req->method, "POST") == 0) {
        form_value(req->body, "path", path, sizeof(path));
    } else {
        query_value(req->path, "path", path, sizeof(path));
    }
    chomp(path);
    normalize_remotecentral_path(path);
    if (!safe_remotecentral_path(path)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"source\":\"remotecentral\",\"error\":\"invalid RemoteCentral path\"}\n", f);
        fclose(f);
        return;
    }
    if (http_get_body("www.remotecentral.com", path, &remote, MAX_REQUEST_BODY, err, sizeof(err)) != 0) {
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":false,\"source\":\"remotecentral\",\"path\":", f);
        json_write_string(f, path);
        fputs(",\"error\":", f);
        json_write_string(f, err[0] ? err : "RemoteCentral request failed");
        fputs("}\n", f);
        fclose(f);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(remote);
        return;
    }
    fputs("{\"ok\":true,\"source\":\"remotecentral\",\"path\":", f);
    json_write_string(f, path);
    fputs(",\"html\":", f);
    json_write_string(f, remote);
    fputs("}\n", f);
    fclose(f);
    free(remote);
}

/* Activity time restrictions in backups; defined with their API further down. */
static char *restrictions_backup_text(void);
static void send_restrictions_download(int fd);
static int import_restrictions(const char *payload, int save, char *msg, size_t msglen);
/* Room for the largest file the limits allow (64 activities x 8 times). */
#define RESTRICTIONS_IMPORT_MAX (128 * 1024)

/* ---- The owner bundle ---------------------------------------------------
 *
 * {"format":"harmony-owner-bundle-v3","formatVersion":3,
 *  "source":{"hubId":"<this hub's /data/codex/hub_id>"},
 *  "files":{"<member>":"<text, or base64 for .png>", ...}}
 *
 * v1 had its members at the top level and v2 moved them under "files"; both
 * still restore. v3 adds the source hub (so a restore knows whether it comes
 * back to the same hub) and the members v2 left out: time zone and NTP,
 * two-screen and multi-remote configs, the remote's settings, favourites,
 * capabilities and custom backgrounds ("resources/..."), and the Logitech-era
 * account files ("account/...", which hold tokens). The patched hal_remotes
 * binary is the installer's, never the bundle's.
 *
 * Members are read from the bundle's text in place and decoded one at a
 * time, so a restore never holds more than the body and one member.     */
#define BUNDLE_FORMAT_VERSION 3
#define BUNDLE_FORMAT_NAME "harmony-owner-bundle-v3"

#define BACKUP_RESOURCE_PREFIX "resources/"
#define BACKUP_ACCOUNT_PREFIX "account/"
#define BACKUP_MAX_EXTRA_RESOURCES 128

/* A string member of the bundle as it sits in the text: the bytes between
   the quotes, still escaped. */
struct bspan {
    const char *p;
    size_t n;
};

static const char *bundle_skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p)) p++;
    return p;
}

/* p is at an opening quote: the byte after its closing quote, or NULL. */
static const char *bundle_string_end(const char *p, struct bspan *inner) {
    const char *start = ++p;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        p++;
    }
    if (*p != '"') return NULL;
    if (inner) {
        inner->p = start;
        inner->n = (size_t)(p - start);
    }
    return p + 1;
}

/* Steps over one JSON value of any kind; NULL when it is malformed. */
static const char *bundle_skip_value(const char *p) {
    p = bundle_skip_ws(p);
    if (*p == '"') return bundle_string_end(p, NULL);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        for (; *p; p++) {
            if (*p == '"') {
                p = bundle_string_end(p, NULL);
                if (!p) return NULL;
                p--;
            } else if (*p == '{' || *p == '[') {
                depth++;
            } else if (*p == '}' || *p == ']') {
                if (--depth == 0) return p + 1;
            }
        }
        return NULL;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

/* Iterates the members of the object that starts at *cursor's '{' (call
   first with the '{'): the next member whose value is a string, as its key
   and value spans. 0 at the end of the object or on malformed text. */
static int bundle_next(const char **cursor, struct bspan *key, struct bspan *val) {
    const char *p = *cursor;
    p = bundle_skip_ws(p);
    if (*p == '{') p++;
    for (;;) {
        p = bundle_skip_ws(p);
        while (*p == ',') p = bundle_skip_ws(p + 1);
        if (*p != '"') return 0;
        p = bundle_string_end(p, key);
        if (!p) return 0;
        p = bundle_skip_ws(p);
        if (*p != ':') return 0;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') {
            p = bundle_string_end(p, val);
            if (!p) return 0;
            *cursor = p;
            return 1;
        }
        p = bundle_skip_value(p);
        if (!p) return 0;
    }
}

/* Where a bundle's members live: the "files" object (v2, v3), or the top
   level itself (v1). */
static const char *bundle_members_root(const char *bundle) {
    const char *files = json_top_member(bundle, "files");
    if (files) {
        files = bundle_skip_ws(files);
        if (*files == '{') return files;
    }
    return bundle_skip_ws(bundle);
}

static int bundle_key_is(const struct bspan *key, const char *name) {
    size_t n = strlen(name);
    return key->n == n && strncmp(key->p, name, n) == 0;
}

/* The string member `name` (an exact, escape-free key): 1 and its value. */
static int bundle_member(const char *root, const char *name, struct bspan *val) {
    const char *cur = root;
    struct bspan key;
    while (bundle_next(&cur, &key, val)) {
        if (bundle_key_is(&key, name)) return 1;
    }
    val->p = NULL;
    val->n = 0;
    return 0;
}

/* The member's text with its JSON escapes undone, in a new buffer the caller
   frees. The decoded text is never longer than the span. */
static char *bundle_decode(const struct bspan *s, size_t *outlen) {
    char *out = (char *)malloc(s->n + 1);
    size_t w = 0, i = 0;
    if (!out) return NULL;
    while (i < s->n) {
        unsigned char c = (unsigned char)s->p[i++];
        if (c != '\\' || i >= s->n) {
            out[w++] = (char)c;
            continue;
        }
        c = (unsigned char)s->p[i++];
        switch (c) {
        case 'n': out[w++] = '\n'; break;
        case 't': out[w++] = '\t'; break;
        case 'r': out[w++] = '\r'; break;
        case 'b': out[w++] = '\b'; break;
        case 'f': out[w++] = '\f'; break;
        case 'u': {
            unsigned long cp = 0;
            int k, ok = 1;
            for (k = 0; k < 4 && ok; k++) {
                int h = i + (size_t)k < s->n ? s->p[i + (size_t)k] : -1;
                if (h >= '0' && h <= '9') cp = cp * 16 + (unsigned long)(h - '0');
                else if (h >= 'a' && h <= 'f') cp = cp * 16 + (unsigned long)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp = cp * 16 + (unsigned long)(h - 'A' + 10);
                else ok = 0;
            }
            if (!ok) { out[w++] = 'u'; break; }
            i += 4;
            /* A surrogate pair is one code point. */
            if (cp >= 0xd800 && cp < 0xdc00 && i + 6 <= s->n && s->p[i] == '\\' && s->p[i + 1] == 'u') {
                unsigned long lo = 0;
                int good = 1;
                for (k = 0; k < 4; k++) {
                    int h = s->p[i + 2 + (size_t)k];
                    if (h >= '0' && h <= '9') lo = lo * 16 + (unsigned long)(h - '0');
                    else if (h >= 'a' && h <= 'f') lo = lo * 16 + (unsigned long)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') lo = lo * 16 + (unsigned long)(h - 'A' + 10);
                    else good = 0;
                }
                if (good && lo >= 0xdc00 && lo < 0xe000) {
                    cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                    i += 6;
                }
            }
            if (cp < 0x80) {
                out[w++] = (char)cp;
            } else if (cp < 0x800) {
                out[w++] = (char)(0xc0 | (cp >> 6));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            } else if (cp < 0x10000) {
                out[w++] = (char)(0xe0 | (cp >> 12));
                out[w++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            } else {
                out[w++] = (char)(0xf0 | (cp >> 18));
                out[w++] = (char)(0x80 | ((cp >> 12) & 0x3f));
                out[w++] = (char)(0x80 | ((cp >> 6) & 0x3f));
                out[w++] = (char)(0x80 | (cp & 0x3f));
            }
            break;
        }
        default: out[w++] = (char)c; break; /* \" \\ \/ */
        }
    }
    out[w] = 0;
    if (outlen) *outlen = w;
    return out;
}

static const char BASE64_DIGITS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void bundle_write_base64(FILE *f, const unsigned char *d, size_t n) {
    size_t i;
    for (i = 0; i + 2 < n; i += 3) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[((d[i] & 3) << 4) | (d[i + 1] >> 4)], f);
        fputc(BASE64_DIGITS[((d[i + 1] & 15) << 2) | (d[i + 2] >> 6)], f);
        fputc(BASE64_DIGITS[d[i + 2] & 63], f);
    }
    if (i + 1 == n) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[(d[i] & 3) << 4], f);
        fputs("==", f);
    } else if (i + 2 == n) {
        fputc(BASE64_DIGITS[d[i] >> 2], f);
        fputc(BASE64_DIGITS[((d[i] & 3) << 4) | (d[i + 1] >> 4)], f);
        fputc(BASE64_DIGITS[(d[i + 1] & 15) << 2], f);
        fputc('=', f);
    }
}

/* Base64 text (whitespace allowed) to bytes in a new buffer, or NULL. */
static unsigned char *bundle_decode_base64(const char *in, size_t n, size_t *outlen) {
    unsigned char *out = (unsigned char *)malloc(n / 4 * 3 + 4);
    size_t i, w = 0;
    unsigned int acc = 0;
    int bits = 0, pad = 0;
    if (!out) return NULL;
    for (i = 0; i < n; i++) {
        const char *at;
        unsigned char c = (unsigned char)in[i];
        if (isspace(c)) continue;
        if (c == '=') { pad++; continue; }
        if (pad || c == 0 || !(at = strchr(BASE64_DIGITS, c))) {
            free(out);
            return NULL;
        }
        acc = (acc << 6) | (unsigned int)(at - BASE64_DIGITS);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[w++] = (unsigned char)((acc >> bits) & 0xff);
        }
    }
    if (outlen) *outlen = w;
    return out;
}

/* Valid JSON for any text: control characters are \u-escaped, which
   json_write_string() leaves raw. */
static int backup_resource_name_ok(const char *name, int *is_png) {
    size_t n = strlen(name), i;
    if (is_png) *is_png = 0;
    if (n == 0 || n > 120) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') return 0;
    }
    if (strcmp(name, "Settings.json") == 0 || strcmp(name, "ContentUser.json") == 0 ||
        strcmp(name, "CapabilityList.json") == 0 || strcmp(name, "index.json") == 0) return 1;
    if ((strncmp(name, "CD_", 3) == 0 || strncmp(name, "CS_", 3) == 0) && n > 8 &&
        strcmp(name + n - 5, ".json") == 0) {
        for (i = 3; i < n - 5; i++) if (!isdigit((unsigned char)name[i])) return 0;
        return 1;
    }
    /* <accountId>_<uuid>.png and its _small.png */
    if (n > 8 && strcmp(name + n - 4, ".png") == 0 && isdigit((unsigned char)name[0])) {
        i = 0;
        while (i < n && isdigit((unsigned char)name[i])) i++;
        if (i >= n || name[i] != '_') return 0;
        if (is_png) *is_png = 1;
        return 1;
    }
    return 0;
}

static int backup_name_cmp(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

/* The resource index without the Context entry (its etag spells out the
   account holder's details); the others are image and favourites entries a
   restore merges back in. A new buffer, or NULL. */
static char *backup_index_for_export(const char *text) {
    struct sbuf out = {NULL, 0, 0};
    const char *cur = bundle_skip_ws(text);
    struct bspan key, val;
    int first = 1;
    if (sbuf_append(&out, "{", 1) != 0) return NULL;
    while (bundle_next(&cur, &key, &val)) {
        if (bundle_key_is(&key, "Context")) continue;
        if ((!first && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) {
            free(out.buf);
            return NULL;
        }
        first = 0;
    }
    if (sbuf_append(&out, "}", 1) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

struct bundle_out {
    FILE *f;
    int count;
};

static void bundle_member_start(struct bundle_out *o, const char *key) {
    if (o->count++) fputc(',', o->f);
    json_write_string_strict(o->f, key, strlen(key));
    fputc(':', o->f);
}

/* A text file as a member; absent files add no member (an empty one would
   read as "restore nothing" and an old hub as "missing"). With raw_text the
   member is written even when empty, for the core members every reader
   expects. */
static void bundle_emit_file(struct bundle_out *o, const char *key, const char *path, int always) {
    size_t len = 0;
    char *data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data && !always) return;
    bundle_member_start(o, key);
    json_write_string_strict(o->f, data ? data : "", data ? len : 0);
    free(data);
}

static void bundle_emit_secret_file(struct bundle_out *o, const char *key, const char *path, int mqtt) {
    size_t len = 0;
    char *data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (data && !webui_auth_is_enabled()) {
        char *redacted = mqtt ? redact_json_password(data) : redact_wpa_psk(data);
        free(data);
        data = redacted; /* NULL: omit the secret rather than bundle it raw (B3) */
        len = data ? strlen(data) : 0;
    }
    bundle_member_start(o, key);
    json_write_string_strict(o->f, data ? data : "", data ? len : 0);
    free(data);
}

static void bundle_emit_resource(struct bundle_out *o, const char *name, int is_png) {
    char path[320], key[160];
    size_t len = 0;
    char *data;
    snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, name);
    data = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!data) return;
    if (strcmp(name, "index.json") == 0) {
        char *filtered = backup_index_for_export(data);
        free(data);
        data = filtered;
        len = data ? strlen(data) : 0;
        if (!data) return;
    }
    snprintf(key, sizeof(key), BACKUP_RESOURCE_PREFIX "%s", name);
    bundle_member_start(o, key);
    if (is_png) {
        fputc('"', o->f);
        bundle_write_base64(o->f, (const unsigned char *)data, len);
        fputc('"', o->f);
    } else {
        json_write_string_strict(o->f, data, len);
    }
    free(data);
}

static void send_bundle_download(int fd) {
    const char *hdr =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Cache-Control: no-store\r\n"
        "Content-Disposition: attachment; filename=\"harmony-owner-bundle.json\"\r\n"
        "Connection: close\r\n\r\n";
    struct bundle_out out;
    char hub_id[64];
    char names[BACKUP_MAX_EXTRA_RESOURCES][128];
    int name_count = 0, i;
    DIR *dir;
    struct dirent *ent;
    send_all(fd, hdr, strlen(hdr));
    out.f = fdopen(dup(fd), "w");
    out.count = 0;
    if (!out.f) return;
    if (!load_hub_id(hub_id, sizeof(hub_id))) hub_id[0] = 0;
    fprintf(out.f, "{\"format\":\"%s\",\"formatVersion\":%d,\"source\":{\"hubId\":", BUNDLE_FORMAT_NAME,
        BUNDLE_FORMAT_VERSION);
    json_write_string_strict(out.f, hub_id, strlen(hub_id));
    /* The Logitech account files hold sign-in tokens, so like the Wi-Fi PSK
       and MQTT password they leave the hub only for an authenticated caller:
       with web sign-in off they are omitted and the bundle says why, so a
       restore can name them as skipped instead of silently lacking them. */
    if (!webui_auth_is_enabled()) fputs("},\"accountFiles\":\"omitted-signin-off\",\"files\":{", out.f);
    else fputs("},\"files\":{", out.f);
    bundle_emit_file(&out, "DeviceList.json", DEVICE_LIST, 1);
    bundle_emit_file(&out, "FunctionList.json", FUNCTION_LIST, 1);
    bundle_emit_file(&out, "ProtocolList.json", PROTOCOL_LIST, 1);
    bundle_emit_file(&out, "ActivityList.json", ACTIVITY_LIST, 1);
    bundle_emit_file(&out, "MapList.json", MAP_LIST, 1);
    bundle_emit_file(&out, "AutomationConfig.json", AUTOMATION_CONFIG, 1);
    bundle_emit_secret_file(&out, "mqtt-config.json", MQTT_CONFIG, 1);
    bundle_emit_secret_file(&out, "wpa_supplicant.conf", WPA_CONFIG, 0);
    bundle_emit_file(&out, "bt-devices.json", BT_DEVICE_STORE, 1);
    {
        char *text = restrictions_backup_text();
        const char *body = text ? text : "{\"version\":1,\"activities\":{}}";
        bundle_member_start(&out, "activity-restrictions.json");
        json_write_string_strict(out.f, body, strlen(body));
        free(text);
    }
    {
        const char *cloud = load_cloud_blocker() ? "1\n" : "0\n";
        bundle_member_start(&out, "cloud-blocker.conf");
        json_write_string_strict(out.f, cloud, strlen(cloud));
    }
    bundle_emit_file(&out, "timezone.conf", TIMEZONE_CONFIG, 0);
    bundle_emit_file(&out, "ntp_servers.conf", NTP_SERVERS_CONFIG, 0);
    bundle_emit_file(&out, "two_screen.conf", BACKUP_TWO_SCREEN_CONF, 0);
    bundle_emit_file(&out, "multi_remote.conf", BACKUP_MULTI_REMOTE_CONF, 0);
    dir = opendir(RESOURCES_DIR);
    if (dir) {
        while ((ent = readdir(dir)) != NULL && name_count < BACKUP_MAX_EXTRA_RESOURCES) {
            if (backup_resource_name_ok(ent->d_name, NULL) && strlen(ent->d_name) < sizeof(names[0])) {
                snprintf(names[name_count++], sizeof(names[0]), "%s", ent->d_name);
            }
        }
        closedir(dir);
    }
    qsort(names, (size_t)name_count, sizeof(names[0]), backup_name_cmp);
    for (i = 0; i < name_count; i++) {
        int is_png = 0;
        backup_resource_name_ok(names[i], &is_png);
        bundle_emit_resource(&out, names[i], is_png);
    }
    /* Logitech-era account files: they hold tokens, so a bundle is secret
       material (the Backup page says so); a restore writes them 0600. They
       are included only when web sign-in is on (see the accountFiles marker
       above); with sign-in off anyone on the LAN could download them. */
    if (webui_auth_is_enabled()) {
        char path[320];
        snprintf(path, sizeof(path), "%s/Context.json", RESOURCES_DIR);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "Context.json", path, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "preferences", ACCOUNT_PREFERENCES_FILE, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "statedigest", ACCOUNT_STATEDIGEST_FILE, 0);
        bundle_emit_file(&out, BACKUP_ACCOUNT_PREFIX "policymgr.json", ACCOUNT_POLICYMGR_FILE, 0);
    }
    fputs("}}\n", out.f);
    fclose(out.f);
}

#include "webui/semjson.c"
#include "webui/engine.c"
/* One device's power and timing settings. codexactivity checks them against
   the device's own commands, saves DeviceList, and reloads the engine. */
static void render_device_settings_json(int fd, const struct request *req) {
    char device_id[32], request_id[96], msg[768], reply[4096];
    char *settings = NULL, *request = NULL;
    size_t settings_len = 0, request_len;
    int written, rc;
    FILE *f;
    device_id[0] = 0;
    if (req->body) json_string(req->body, "deviceId", device_id, sizeof(device_id));
    if (!safe_device_id(device_id) ||
        json_object_value_copy(req->body, "settings", &settings, &settings_len) != 0 ||
        settings_len > MAX_DEVICE_SETTINGS) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain a numeric deviceId and a settings object\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(settings, settings_len));
    request_len = settings_len + strlen(device_id) + strlen(request_id) + 128;
    request = (char *)malloc(request_len);
    if (!request) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory for the device settings\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    written = snprintf(request, request_len,
        "{\"id\":\"%s\",\"op\":\"CommitDeviceSettings\",\"deviceId\":\"%s\",\"settings\":%s}",
        request_id, device_id, settings);
    backup_resources();
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" :
        (reply[0] ? "422 Unprocessable Entity" : "503 Service Unavailable"));
    if (f) {
        fprintf(f, "{\"ok\":%s,\"saved\":%s,\"localOnly\":true,\"deviceId\":",
            rc == 0 ? "true" : "false", rc == 0 ? "true" : "false");
        json_write_string(f, device_id);
        if (rc == 0) {
            fputs(",\"message\":\"Device settings were saved and reloaded in the Hub engine.\"", f);
        } else {
            fputs(",\"error\":", f);
            json_write_string(f, msg[0] ? msg : "The device settings were not saved.");
        }
        fputs(",\"reply\":", f);
        json_write_string(f, reply);
        fputs("}\n", f);
        fclose(f);
    }
out:
    free(settings);
    free(request);
}

/* An input name as a client may send it: 1 to 64 printable bytes, with no
   quote and no backslash, so it can go into the writer request as it is. */
static int safe_input_name(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 64) return 0;
    while (*p) {
        if (*p < 32 || *p == 127 || *p == '"' || *p == '\\') return 0;
        p++;
    }
    return 1;
}

/* What the hub believes each device is on, and the correction that sends
   nothing (POST and GET /api/device-state, #307).
   POST {"deviceId":..,"state":"Input","value":"HDMI 2"} goes to codexactivity
   as SetTrackedState: the engine's tracked input is set and saved, and no
   infrared, Bluetooth or network command is sent. Its JSON reply is the
   response body.
   GET asks codexactivity's Status operation for every tracked input. */
static void render_device_state_json(int fd, const struct request *req) {
    char device_id[32], state_name[32], value[96], request_id[96], msg[768], reply[4096];
    char request[512];
    int written, rc, device_ok = 0, state_ok = 0, value_ok = 0;
    FILE *f;
    device_id[0] = 0;
    state_name[0] = 0;
    value[0] = 0;
    if (req->body) {
        device_ok = json_top_string(req->body, "deviceId", device_id, sizeof(device_id));
        state_ok = json_top_string(req->body, "state", state_name, sizeof(state_name));
        value_ok = json_top_string(req->body, "value", value, sizeof(value));
    }
    if (device_ok != 1 || state_ok != 1 || value_ok != 1 ||
        !safe_device_id(device_id) || strcmp(state_name, "Input") != 0 ||
        !safe_input_name(value)) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain a numeric deviceId, the state \\\"Input\\\" and the name of an input\"}\n", f);
            fclose(f);
        }
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%s",
        (long)getpid(), (long)time(NULL), device_id);
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"SetTrackedState\",\"deviceId\":\"%s\",\"state\":\"Input\",\"value\":\"%s\"}",
        request_id, device_id, value);
    if (written < 0 || (size_t)written >= sizeof(request)) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"that request was too long\"}\n", f);
            fclose(f);
        }
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            json_write_string(f, msg[0] ? msg : "The hub did not answer.");
            fputs("}\n", f);
            fclose(f);
        }
    }
}

/* GET /api/device-state: {"ok":true,"localOnly":true,"trackedInputs":{...}}
   with one entry per device the hub tracks, its input or null. Only that
   member of the writer's Status answer is passed on, so a hub whose other
   status fields are unhappy still answers the question. */
static void render_device_state_get_json(int fd) {
    char request_id[96], msg[768], reply[16384];
    char request[160];
    const char *member = NULL, *end = NULL;
    int written, rc;
    FILE *f;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-status",
        (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"Status\"}", request_id);
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    if (reply[0] == '{') {
        member = json_top_member(reply, "trackedInputs");
        if (member && *member == '{') end = find_matching_json(member, '{', '}');
    }
    if (member && end) {
        f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":true,\"localOnly\":true,\"trackedInputs\":", f);
            fwrite(member, 1, (size_t)(end - member + 1), f);
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    if (rc == 0 || reply[0] == '{') {
        /* The writer answered, but not with tracked inputs (an older hub).
           Say so with an empty map: no device is corrected by this hub. */
        f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":true,\"localOnly\":true,\"trackedInputs\":{}}\n", f);
            fclose(f);
        }
        return;
    }
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
        json_write_string(f, msg[0] ? msg : "The hub did not answer.");
        fputs("}\n", f);
        fclose(f);
    }
}

/* A device set the hub already holds must cost nothing: Home Assistant re-sends
   its set whenever it thinks it changed, and each full pass copies every
   resource to flash (JFFS2 GC) and parks the engine in the writer, so remote
   presses time out. The memo in RAM keys the last committed set by its hash
   plus the resources' identities; a match skips the backup, and once the
   writer has answered "unchanged" for it, the writer too. */
#define DEVICE_SET_MEMO_FMT "/var/volatile/codex-%s.last"

static void device_set_memo_key(char *out, size_t out_len, unsigned int set_hash) {
    static const char *const paths[] = {
        DEVICE_LIST, PROTOCOL_LIST, MAP_LIST, ACTIVITY_LIST, FUNCTION_LIST
    };
    struct stat st;
    size_t used, i;
    int n = snprintf(out, out_len, "%08x", set_hash);
    used = n > 0 ? (size_t)n : 0;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]) && used < out_len; i++) {
        if (stat(paths[i], &st) != 0) memset(&st, 0, sizeof(st));
        n = snprintf(out + used, out_len - used, " %lu.%ld.%ld",
            (unsigned long)st.st_ino, (long)st.st_size, (long)st.st_mtime);
        if (n < 0) break;
        used += (size_t)n;
    }
}

/* Memo layout: "<key>\n<0|1><reply>", 1 marking a refusal. Returns 1 when
   the memo holds this key; *cached gets the stored writer reply, if any. */
static int device_set_memo_lookup(const char *path, const char *key, int *refused, char **cached) {
    size_t len = 0, key_len = strlen(key);
    char *data = read_file_alloc(path, MAX_HA_DEVICE_REPLY + 512, &len);
    *cached = NULL;
    *refused = 0;
    if (!data) return 0;
    if (len <= key_len + 1 || strncmp(data, key, key_len) != 0 || data[key_len] != '\n') {
        free(data);
        return 0;
    }
    *refused = data[key_len + 1] == '1';
    if (data[key_len + 2] == '{') {
        *cached = strdup(data + key_len + 2);
    }
    free(data);
    return 1;
}

static void device_set_memo_store(const char *path, const char *key, int refused, const char *reply) {
    size_t key_len = strlen(key), reply_len = reply ? strlen(reply) : 0;
    char *data = (char *)malloc(key_len + reply_len + 3);
    if (!data) {
        unlink(path);
        return;
    }
    memcpy(data, key, key_len);
    data[key_len] = '\n';
    data[key_len + 1] = refused ? '1' : '0';
    if (reply_len) memcpy(data + key_len + 2, reply, reply_len);
    if (write_file_atomic(path, data, key_len + 2 + reply_len) != 0) unlink(path);
    free(data);
}

/* The Home Assistant device set: {"webhook":..,"devices":[..],"dryRun":bool}.
   codexactivity validates it, reconciles the devices it owns, saves DeviceList
   and ProtocolList with new etags, reloads the engine and publishes, so the
   Touch pulls the change. Its JSON reply is the response body. */
/* A whole device set for one of codexactivity's IP device families:
   CommitHaDevices (Home Assistant entities) or CommitAndroidTvDevices (network
   Android/Google TVs driven by codex_androidtv). */
static void render_device_set_json(int fd, const struct request *req, const char *op, const char *label) {
    const char *start = req->body, *end = NULL, *trail;
    char request_id[96], msg[768], memo_path[96], memo_key[160];
    char *request = NULL, *reply = NULL, *cached = NULL;
    size_t set_len = 0, request_len;
    int written, rc, dry_run, memo_hit = 0, refused = 0;
    unsigned int set_hash;
    FILE *f;
    while (start && *start && isspace((unsigned char)*start)) start++;
    if (start && *start == '{') end = find_matching_json(start, '{', '}');
    for (trail = end ? end + 1 : NULL; trail && *trail; trail++) {
        if (!isspace((unsigned char)*trail)) {
            end = NULL;
            break;
        }
    }
    if (end) set_len = (size_t)(end - start) + 1;
    if (!end || set_len > MAX_HA_DEVICE_SET) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must be one JSON object with a devices list\"}\n", f);
            fclose(f);
        }
        return;
    }
    dry_run = json_bool(start, "dryRun", 0);
    set_hash = resource_hash(start, set_len);
    snprintf(memo_path, sizeof(memo_path), DEVICE_SET_MEMO_FMT, op);
    if (!dry_run) {
        device_set_memo_key(memo_key, sizeof(memo_key), set_hash);
        memo_hit = device_set_memo_lookup(memo_path, memo_key, &refused, &cached);
        if (cached) {
            size_t n = strlen(cached);
            while (n && isspace((unsigned char)cached[n - 1])) cached[--n] = 0;
            f = send_json_start(fd, refused ? "422 Unprocessable Entity" : "200 OK");
            if (f) {
                fputs(cached, f);
                fputc('\n', f);
                fclose(f);
            }
            free(cached);
            return;
        }
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), set_hash);
    request_len = set_len + strlen(request_id) + 128;
    request = (char *)malloc(request_len);
    reply = (char *)malloc(MAX_HA_DEVICE_REPLY);
    if (!request || !reply) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory for the device set\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    written = snprintf(request, request_len,
        "{\"id\":\"%s\",\"op\":\"%s\",\"dryRun\":%s,\"set\":%.*s}",
        request_id, op, dry_run ? "true" : "false", (int)set_len, start);
    if (!dry_run && !memo_hit) backup_resources();
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, MAX_HA_DEVICE_REPLY, msg, sizeof(msg));
    if (!dry_run) {
        if (rc == 0 && reply[0] == '{') {
            /* After a write the files have new identities; key on those. Only
               an "unchanged" reply is safe to replay for the same set. */
            device_set_memo_key(memo_key, sizeof(memo_key), set_hash);
            device_set_memo_store(memo_path, memo_key, 0,
                json_bool(reply, "changed", 1) ? NULL : reply);
        } else if (reply[0] == '{') {
            /* A refusal depends only on the set and the files, which it left
               alone; the same set gets the same answer. */
            device_set_memo_store(memo_path, memo_key, 1, reply);
        } else {
            unlink(memo_path);
        }
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            char fallback[96];
            snprintf(fallback, sizeof(fallback), "The %s devices were not saved.", label);
            json_write_string(f, msg[0] ? msg : fallback);
            fputs("}\n", f);
            fclose(f);
        }
    }
out:
    free(request);
    free(reply);
}

static void render_ha_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitHaDevices", "Home Assistant");
}

static void render_androidtv_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitAndroidTvDevices", "network TV");
}

static void render_switch2_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitSwitch2Devices", "Nintendo Switch 2");
}

static void render_webos_devices_json(int fd, const struct request *req) {
    render_device_set_json(fd, req, "CommitWebOsDevices", "LG webOS TV");
}

/* Home-control devices added in the Logitech app (#352). They live in
   AutomationConfig.json, which Melodious only edited for the #301 key-binding
   repair; nothing removed a device from it. Both routes go through the
   offline writer, so the list an app confirms against and the removal it then
   asks for can never disagree: codexactivity's ListAutomationDevices and
   CommitRemoveAutomationDevice read the same files and share one scan.
   The writer's own reply is the response body. Its reply file is read with a
   32 KB cap, so a truncated answer is refused rather than sent as JSON. */
#define MAX_AUTOMATION_REPLY 32768

/* An AutomationConfig device id as a client may send it: 1 to 128 printable
   bytes with no quote and no backslash, so it can go into the writer request
   as it is. Real ids look like hue-00:17:88:01:0d:67:e5:c8-0b, hueScene-abc or
   smartthings/z1CW-EWtaebLfRjI_yH5RQ. */
static int safe_automation_device_id(const char *value) {
    size_t i, n;
    if (!value) return 0;
    n = strlen(value);
    if (n == 0 || n > 128) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)value[i];
        if (c < 0x21 || c > 0x7e || c == '"' || c == '\\') return 0;
    }
    return 1;
}

static void send_automation_unavailable(int fd, const char *msg) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (!f) return;
    fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* The writer answered, but its reply did not fit the 32 KB the response file
   is read with. A truncated JSON body would be worse than an error, so an
   answer that is at the cap or does not end in a closing brace is refused. */
static int automation_reply_truncated(const char *reply, size_t cap) {
    size_t n, end;
    if (!reply || !cap) return 0;
    n = strlen(reply);
    if (n + 1 >= cap) return 1;
    end = n;
    while (end > 0 && isspace((unsigned char)reply[end - 1])) end--;
    return end == 0 || reply[end - 1] != '}';
}

static void render_home_control_devices_json(int fd) {
    char request_id[96], msg[768], request[192];
    char *reply = NULL;
    int written, rc;
    FILE *f;
    reply = (char *)malloc(MAX_AUTOMATION_REPLY);
    if (!reply) {
        send_automation_unavailable(fd, "not enough memory for the home-control device list");
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-home-control-list",
        (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"ListAutomationDevices\"}", request_id);
    if (written < 0 || (size_t)written >= sizeof(request)) {
        free(reply);
        send_automation_unavailable(fd, "the home-control device list request was too large");
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    /* A read: no backup, and the writer takes the shared lock anyway. */
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, MAX_AUTOMATION_REPLY, msg, sizeof(msg));
    if (rc == 0 && automation_reply_truncated(reply, MAX_AUTOMATION_REPLY)) {
        free(reply);
        send_automation_unavailable(fd,
            "the hub's home-control device list is too large to send in one answer");
        return;
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        send_automation_unavailable(fd,
            msg[0] ? msg : "The hub couldn't list its home-control devices.");
    }
    free(reply);
}

/* POST /api/home-control/remove {"deviceId":"hue-..","dryRun":false}. Removes
   the device and every reference to it, and the bridge or account entry when
   nothing is left on it. codexactivity backs the resources up itself and
   refuses when it cannot, so no backup is taken here. */
static void render_home_control_remove_json(int fd, const struct request *req) {
    char device_id[160], request_id[96], msg[768], request[512];
    char *reply = NULL;
    int written, rc, dry_run;
    size_t device_len;
    FILE *f;
    device_id[0] = 0;
    if (req->body) json_string(req->body, "deviceId", device_id, sizeof(device_id));
    if (!safe_automation_device_id(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain a home-control deviceId\"}\n", f);
            fclose(f);
        }
        return;
    }
    dry_run = req->body ? json_bool(req->body, "dryRun", 0) : 0;
    device_len = strlen(device_id);
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(device_id, device_len));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"CommitRemoveAutomationDevice\","
        "\"deviceId\":\"%s\",\"dryRun\":%s}",
        request_id, device_id, dry_run ? "true" : "false");
    if (written < 0 || (size_t)written >= sizeof(request)) {
        send_automation_unavailable(fd, "the home-control removal request was too large");
        return;
    }
    reply = (char *)malloc(MAX_AUTOMATION_REPLY);
    if (!reply) {
        send_automation_unavailable(fd, "not enough memory for the home-control removal");
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, MAX_AUTOMATION_REPLY, msg, sizeof(msg));
    if (rc == 0 && automation_reply_truncated(reply, MAX_AUTOMATION_REPLY)) {
        free(reply);
        send_automation_unavailable(fd,
            "the hub's answer to the home-control removal is too large to send");
        return;
    }
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        send_automation_unavailable(fd,
            msg[0] ? msg : "The home-control device was not removed.");
    }
    free(reply);
}

/* Nintendo Switch 2 BLE wake beacon (Option C).
   Replays the PoC-verified 31-byte BLE advertisement over hci0 using
   Own_Address_Type = 0x01 (random address = bonded controller MAC), 2-second
   burst, then disables advertising. Never touches the hub's public BD_ADDR,
   never invokes bccmd, and never interpolates user input into a shell. */
static int switch2_hex_nibble(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Strict 6-byte MAC parser: accepts AA:BB:CC:DD:EE:FF, AA-BB-CC-DD-EE-FF, or
   AABBCCDDEEFF (with optional leading/trailing ASCII whitespace). Rejects
   mixed separators, non-hex, all-zero and broadcast FF:FF:FF:FF:FF:FF. */
static int switch2_parse_mac(const char *text, unsigned char out[6]) {
    const char *p, *end;
    size_t len;
    int sep = 0, i, all_zero = 1, all_ff = 1;
    if (!text || !out) return -1;
    p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    len = (size_t)(end - p);
    if (len == 17) {
        sep = p[2];
        if (sep != ':' && sep != '-') return -1;
    } else if (len != 12) {
        return -1;
    }
    for (i = 0; i < 6; i++) {
        int hi = switch2_hex_nibble((unsigned char)p[0]);
        int lo = switch2_hex_nibble((unsigned char)p[1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (unsigned char)((hi << 4) | lo);
        if (out[i] != 0x00) all_zero = 0;
        if (out[i] != 0xFF) all_ff = 0;
        p += 2;
        if (sep && i < 5) {
            if (*p != sep) return -1;
            p++;
        }
    }
    if (p != end || all_zero || all_ff) return -1;
    return 0;
}

/* Strict 2-byte PID parser in BLE wire order (<PID lo> <PID hi>): accepts
   "66 20", "66:20", "66-20", or "6620". */
static int switch2_parse_pid(const char *text, unsigned char out[2]) {
    const char *p, *end;
    size_t len;
    int h0, l0, h1, l1;
    if (!text || !out) return -1;
    p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    end = p + strlen(p);
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) end--;
    len = (size_t)(end - p);
    if (len == 5) {
        if (p[2] != ' ' && p[2] != ':' && p[2] != '-') return -1;
    } else if (len != 4) {
        return -1;
    }
    h0 = switch2_hex_nibble((unsigned char)p[0]);
    l0 = switch2_hex_nibble((unsigned char)p[1]);
    p += (len == 5) ? 3 : 2;
    h1 = switch2_hex_nibble((unsigned char)p[0]);
    l1 = switch2_hex_nibble((unsigned char)p[1]);
    if (h0 < 0 || l0 < 0 || h1 < 0 || l1 < 0) return -1;
    out[0] = (unsigned char)((h0 << 4) | l0);
    out[1] = (unsigned char)((h1 << 4) | l1);
    return 0;
}

/* Exact 31-byte Switch 2 BLE wake advertisement payload from the hardware PoC:
   02 01 06 1B FF 53 05 01 00 03 7E 05 <PID lo> <PID hi> 00 01 81
   <Switch 2 MAC reversed> 0F 00 00 00 00 00 00 00 */
static void switch2_build_payload(
    const unsigned char switch2_mac[6],
    const unsigned char pid[2],
    unsigned char out[31]
) {
    static const unsigned char prefix[12] = {
        0x02, 0x01, 0x06, 0x1B, 0xFF, 0x53, 0x05, 0x01, 0x00, 0x03, 0x7E, 0x05
    };
    memcpy(out, prefix, 12);
    out[12] = pid[0];
    out[13] = pid[1];
    out[14] = 0x00;
    out[15] = 0x01;
    out[16] = 0x81;
    out[17] = switch2_mac[5];
    out[18] = switch2_mac[4];
    out[19] = switch2_mac[3];
    out[20] = switch2_mac[2];
    out[21] = switch2_mac[1];
    out[22] = switch2_mac[0];
    out[23] = 0x0F;
    memset(out + 24, 0, 7);
}

/* Parse the status byte of BlueZ hcitool's Command Complete output:
   "> HCI Event: 0x0e plen 4\n  01 <ocf_lo> <ocf_hi> <status>".
   Returns 0x00..0xFF when found, or -1 if no Command Complete line is present. */
static int switch2_parse_hci_cc_status(const char *text) {
    const char *p = text;
    if (!p) return -1;
    while ((p = strstr(p, "HCI Event:")) != NULL) {
        const char *nl;
        unsigned int b0, b1, b2, b3;
        if (strstr(p, "0x0e") == NULL && strstr(p, "0x0E") == NULL) break;
        nl = strchr(p, '\n');
        if (!nl) break;
        if (sscanf(nl + 1, " %x %x %x %x", &b0, &b1, &b2, &b3) == 4 && b3 <= 0xFF) {
            return (int)b3;
        }
        p = nl + 1;
    }
    return -1;
}

/* Run hcitool directly via fork()+execv() with zero shell interpolation.
   Returns 0 only when the child exits 0 and any reported HCI Command Complete
   status is 0x00. */
static int switch2_run_hcitool(char *const argv[], char *out, size_t outlen, int *hci_status) {
    struct sigaction old_chld, default_chld;
    int restore_chld = 0;
    int pipefd[2];
    pid_t pid;
    int status = 0;
    int rc = -1;
    size_t used = 0;
    ssize_t n;
    if (out && outlen) out[0] = 0;
    if (hci_status) *hci_status = -1;
    if (pipe(pipefd) < 0) {
        if (out && outlen) snprintf(out, outlen, "pipe failed: %s", strerror(errno));
        return -1;
    }
    memset(&default_chld, 0, sizeof(default_chld));
    default_chld.sa_handler = SIG_DFL;
    sigemptyset(&default_chld.sa_mask);
    if (sigaction(SIGCHLD, NULL, &old_chld) == 0 &&
        sigaction(SIGCHLD, &default_chld, NULL) == 0) {
        restore_chld = 1;
    }
    pid = fork();
    if (pid < 0) {
        int saved_errno = errno;
        if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
        close(pipefd[0]);
        close(pipefd[1]);
        if (out && outlen) snprintf(out, outlen, "fork failed: %s", strerror(saved_errno));
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        close(pipefd[0]);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(SWITCH2_HCITOOL_PATH, argv);
        fprintf(stderr, "exec %s failed: %s\n", SWITCH2_HCITOOL_PATH, strerror(errno));
        _exit(127);
    }
    close(pipefd[1]);
    while (1) {
        char buf[256];
        n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        if (out && outlen && used + 1 < outlen) {
            size_t avail = outlen - 1 - used;
            size_t take = (size_t)n < avail ? (size_t)n : avail;
            memcpy(out + used, buf, take);
            used += take;
            out[used] = 0;
        }
    }
    close(pipefd[0]);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            if (out && outlen && !out[0]) snprintf(out, outlen, "waitpid failed: %s", strerror(errno));
            goto cleanup;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        goto cleanup;
    }
    if (out && outlen) {
        int cc = switch2_parse_hci_cc_status(out);
        if (hci_status) *hci_status = cc;
        if (cc > 0) goto cleanup;
    }
    rc = 0;

cleanup:
    if (restore_chld) sigaction(SIGCHLD, &old_chld, NULL);
    return rc;
}

static void switch2_sleep_ms(int ms) {
    struct timespec req, rem;
    if (ms <= 0) return;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
}

/* Execute one serialized Switch 2 BLE wake burst. Always runs advertise-off
   (LE_Set_Advertise_Enable 0x00) in cleanup even if an earlier step fails. */
static int switch2_execute_wake_burst(
    const unsigned char switch2_mac[6],
    const unsigned char controller_mac[6],
    const unsigned char pid[2],
    char *err,
    size_t errlen
) {
    unsigned char payload[31];
    char ctrl_hex[6][5];
    char payload_hex[31][5];
    char out[512];
    int lock_fd = -1, rc = -1, hci_st = -1, i;
    char *argv_rand[13];
    char *argv_params[22] = {
        "hcitool", "-i", "hci0", "cmd", "0x08", "0x0006",
        "0x20", "0x00", "0x40", "0x00", "0x00", "0x01",
        "0x00", "0x00", "0x00", "0x00", "0x00", "0x00",
        "0x00", "0x07", "0x00", NULL
    };
    char *argv_data[39];
    char *argv_on[8]  = {"hcitool", "-i", "hci0", "cmd", "0x08", "0x000A", "0x01", NULL};
    char *argv_off[8] = {"hcitool", "-i", "hci0", "cmd", "0x08", "0x000A", "0x00", NULL};

    if (err && errlen) err[0] = 0;
    switch2_build_payload(switch2_mac, pid, payload);
    for (i = 0; i < 6; i++) {
        snprintf(ctrl_hex[i], sizeof(ctrl_hex[i]), "0x%02X", (unsigned)controller_mac[5 - i]);
    }
    for (i = 0; i < 31; i++) {
        snprintf(payload_hex[i], sizeof(payload_hex[i]), "0x%02X", (unsigned)payload[i]);
    }

    argv_rand[0] = "hcitool"; argv_rand[1] = "-i"; argv_rand[2] = "hci0";
    argv_rand[3] = "cmd"; argv_rand[4] = "0x08"; argv_rand[5] = "0x0005";
    for (i = 0; i < 6; i++) argv_rand[6 + i] = ctrl_hex[i];
    argv_rand[12] = NULL;

    argv_data[0] = "hcitool"; argv_data[1] = "-i"; argv_data[2] = "hci0";
    argv_data[3] = "cmd"; argv_data[4] = "0x08"; argv_data[5] = "0x0008";
    argv_data[6] = "0x1F";
    for (i = 0; i < 31; i++) argv_data[7 + i] = payload_hex[i];
    argv_data[38] = NULL;

    lock_fd = open(SWITCH2_LOCK_FILE, O_CREAT | O_RDWR, 0600);
    if (lock_fd < 0) {
        if (err && errlen) snprintf(err, errlen, "could not open wake lock %s: %s", SWITCH2_LOCK_FILE, strerror(errno));
        return -1;
    }
    while (flock(lock_fd, LOCK_EX) < 0) {
        if (errno != EINTR) {
            if (err && errlen) snprintf(err, errlen, "could not acquire wake lock: %s", strerror(errno));
            close(lock_fd);
            return -1;
        }
    }

    if (switch2_run_hcitool(argv_rand, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Random_Address rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Random_Address failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_params, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertising_Parameters rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertising_Parameters failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_data, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertising_Data rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertising_Data failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    if (switch2_run_hcitool(argv_on, out, sizeof(out), &hci_st) != 0) {
        if (err && errlen) {
            if (hci_st > 0) snprintf(err, errlen, "LE_Set_Advertise_Enable(on) rejected (HCI status 0x%02X)", hci_st);
            else snprintf(err, errlen, "LE_Set_Advertise_Enable(on) failed%s%s", out[0] ? ": " : "", out);
        }
        goto cleanup;
    }
    switch2_sleep_ms(SWITCH2_BURST_MS);
    rc = 0;

cleanup:
    {
        char off_out[512];
        int off_st = -1;
        int off_rc = switch2_run_hcitool(argv_off, off_out, sizeof(off_out), &off_st);
        /* 0x0C (Command Disallowed) means advertising was already off. Only
           report an advertise-off failure when the burst itself had enabled
           advertising and disabling did not succeed (and wasn't already off). */
        if (rc == 0 && off_rc != 0 && off_st != 0x0C) {
            rc = -1;
            if (err && errlen) {
                if (off_st > 0) snprintf(err, errlen, "LE_Set_Advertise_Enable(off) rejected (HCI status 0x%02X)", off_st);
                else snprintf(err, errlen, "LE_Set_Advertise_Enable(off) failed%s%s", off_out[0] ? ": " : "", off_out);
            }
        }
    }
    flock(lock_fd, LOCK_UN);
    close(lock_fd);
    return rc;
}

/* POST /api/switch2/cmd:
   {"device":"switch2...","command":"Wake","switch2Mac":"...","controllerMac":"...","pid":"6620"} */
static void render_switch2_cmd_json(int fd, const struct request *req) {
    char cmd_name[48], s2_str[32], ctrl_str[32], pid_str[16], err[512];
    unsigned char s2_mac[6], ctrl_mac[6], pid[2];
    FILE *f;
    cmd_name[0] = s2_str[0] = ctrl_str[0] = pid_str[0] = err[0] = 0;
    if (!req->body || !req->body[0]) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"request body is required\"}\n", f); fclose(f); }
        return;
    }
    json_string(req->body, "command", cmd_name, sizeof(cmd_name));
    json_string(req->body, "switch2Mac", s2_str, sizeof(s2_str));
    json_string(req->body, "controllerMac", ctrl_str, sizeof(ctrl_str));
    json_string(req->body, "pid", pid_str, sizeof(pid_str));
    if (strcasecmp(cmd_name, "Wake") != 0 && strcasecmp(cmd_name, "PowerOn") != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"unsupported Switch 2 command; only Wake is supported\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_mac(s2_str, s2_mac) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid Switch 2 Bluetooth MAC address\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_mac(ctrl_str, ctrl_mac) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid bonded controller MAC address\"}\n", f); fclose(f); }
        return;
    }
    if (memcmp(s2_mac, ctrl_mac, 6) == 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"bonded controller MAC must differ from Switch 2 MAC\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_parse_pid(pid_str, pid) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) { fputs("{\"ok\":false,\"error\":\"invalid controller PID (expected 2 hex bytes, e.g. 66 20)\"}\n", f); fclose(f); }
        return;
    }
    if (switch2_execute_wake_burst(s2_mac, ctrl_mac, pid, err, sizeof(err)) != 0) {
        chomp(err);
        f = send_json_start(fd, "500 Internal Server Error");
        if (f) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, err[0] ? err : "Switch 2 wake burst failed");
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true}\n", f);
        fclose(f);
    }
}

/* codex_androidtv: the network TV daemon, on 127.0.0.1 only. The web app's
   /api/androidtv/... routes are relayed to it as they are; it answers JSON with
   HTTP 200, errors as {"ok":false,"error":...}. */
#define ANDROIDTV_DAEMON_PORT 8095
/* A TV's input profile comes back JSON-escaped: up to twice its 12 KB. */
#define ANDROIDTV_REPLY_MAX 32768
#define ANDROIDTV_PROFILE_MAX 12288
#define ANDROIDTV_PRESETS_PATH "/data/codex/androidtv-input-presets.json"
#define ANDROIDTV_PRESETS_MAX 65536

/* Send method+path (and body) to codex_androidtv and relay its JSON answer. */
static void androidtv_relay(int fd, const char *method, const char *path, const char *req_body, size_t body_len) {
    struct sockaddr_in addr;
    struct timeval tv = {4, 0};
    char head[384], *reply = NULL, *body;
    size_t got = 0;
    int sock = -1, n;
    FILE *f;
    reply = (char *)malloc(ANDROIDTV_REPLY_MAX + 1);
    if (!reply) goto unavailable;
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) goto unavailable;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ANDROIDTV_DAEMON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) goto unavailable;
    n = snprintf(head, sizeof(head),
        "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
        "Content-Length: %u\r\n\r\n", method, path, (unsigned)body_len);
    if (n <= 0 || (size_t)n >= sizeof(head)) goto unavailable;
    if (send(sock, head, (size_t)n, MSG_NOSIGNAL) != n) goto unavailable;
    if (body_len && send(sock, req_body, body_len, MSG_NOSIGNAL) != (ssize_t)body_len) goto unavailable;
    for (;;) {
        ssize_t r = recv(sock, reply + got, ANDROIDTV_REPLY_MAX - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        if (got >= ANDROIDTV_REPLY_MAX) break;
    }
    reply[got] = 0;
    body = strstr(reply, "\r\n\r\n");
    if (!body || body[4] != '{') goto unavailable;
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs(body + 4, f);
        fputc('\n', f);
        fclose(f);
    }
    close(sock);
    free(reply);
    return;
unavailable:
    if (sock >= 0) close(sock);
    free(reply);
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's network TV service (codex_androidtv) isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void render_androidtv_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    if (body_len > 4096) body_len = 4096;
    androidtv_relay(fd, method, path, req->body, body_len);
}

/* A codex_androidtv TV id: "androidtv" and hex digits. */
static int androidtv_id_ok(const char *id) {
    size_t i, n = strlen(id);
    if (n < 10 || n > 23 || strncmp(id, "androidtv", 9) != 0) return 0;
    for (i = 9; i < n; i++)
        if (!isxdigit((unsigned char)id[i])) return 0;
    return 1;
}

static void send_androidtv_error(int fd, const char *status, const char *message) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

/* GET /api/androidtv/inputs?device=<id>: the TV's input profile. */
static void render_androidtv_inputs_get(int fd, const struct request *req) {
    char id[32] = "", path[64];
    const char *q = strstr(req->path, "device=");
    if (q) sscanf(q + 7, "%31[^&]", id);
    if (!androidtv_id_ok(id)) {
        send_androidtv_error(fd, "400 Bad Request", "device must be a network TV id such as androidtv1a2b3c4d");
        return;
    }
    snprintf(path, sizeof(path), "/inputs?device=%s", id);
    androidtv_relay(fd, "GET", path, NULL, 0);
}

/* POST /api/androidtv/inputs {"device":"<id>","profile":"<text>"}: save the
   TV's input profile (codex_androidtv checks it; "" goes back to built-in). */
static void render_androidtv_inputs_set(int fd, const struct request *req) {
    char id[32] = "", path[64], *profile;
    if (!req->body || req->body_truncated) {
        send_androidtv_error(fd, "413 Payload Too Large", "the input settings are too long");
        return;
    }
    json_string(req->body, "device", id, sizeof(id));
    if (!androidtv_id_ok(id)) {
        send_androidtv_error(fd, "400 Bad Request", "device must be a network TV id such as androidtv1a2b3c4d");
        return;
    }
    profile = (char *)malloc(ANDROIDTV_PROFILE_MAX + 2);
    if (!profile) {
        send_androidtv_error(fd, "503 Service Unavailable", "out of memory");
        return;
    }
    /* "profile":"" is the one way back to the built-in behaviour: a request
       without the key is refused, not taken as a reset. */
    if (!json_string(req->body, "profile", profile, ANDROIDTV_PROFILE_MAX + 2)) {
        free(profile);
        send_androidtv_error(fd, "400 Bad Request", "profile (the input settings as text, or \"\" for the built-in behaviour) is required");
        return;
    }
    if (strlen(profile) > ANDROIDTV_PROFILE_MAX) {
        free(profile);
        send_androidtv_error(fd, "413 Payload Too Large", "the input settings are too long");
        return;
    }
    snprintf(path, sizeof(path), "/inputs?device=%s", id);
    androidtv_relay(fd, "POST", path, profile, strlen(profile));
    free(profile);
}

/* GET /api/androidtv/input-presets: the brand presets file as it is; the web
   app checks it. A missing file is {"ok":false,...}: no suggestions. */
static void render_androidtv_presets(int fd) {
    FILE *in = fopen(ANDROIDTV_PRESETS_PATH, "rb"), *f;
    char *buf;
    size_t n;
    if (!in) {
        send_androidtv_error(fd, "200 OK", "no input presets file on the hub");
        return;
    }
    buf = (char *)malloc(ANDROIDTV_PRESETS_MAX + 1);
    if (!buf) {
        fclose(in);
        send_androidtv_error(fd, "503 Service Unavailable", "out of memory");
        return;
    }
    n = fread(buf, 1, ANDROIDTV_PRESETS_MAX + 1, in);
    fclose(in);
    if (n == 0 || n > ANDROIDTV_PRESETS_MAX || buf[0] != '{') {
        free(buf);
        send_androidtv_error(fd, "200 OK", "the input presets file isn't usable");
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fwrite(buf, 1, n, f);
        fclose(f);
    }
    free(buf);
}

/* codex_webos: native LG webOS TV daemon, on 127.0.0.1:8096 only. The web app's
   /api/webos/... routes are relayed to it; pairing client-keys never leave the daemon. */
#define WEBOS_DAEMON_PORT 8096
#define WEBOS_REPLY_MAX 32768

static void webos_relay(int fd, const char *method, const char *path, const char *req_body, size_t body_len) {
    struct sockaddr_in addr;
    struct timeval tv = {4, 0};
    char head[384], *reply = NULL, *body;
    size_t got = 0;
    int sock = -1, n;
    FILE *f;
    reply = (char *)malloc(WEBOS_REPLY_MAX + 1);
    if (!reply) goto unavailable;
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) goto unavailable;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WEBOS_DAEMON_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) goto unavailable;
    n = snprintf(head, sizeof(head),
        "%s %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
        "Content-Length: %u\r\n\r\n", method, path, (unsigned)body_len);
    if (n <= 0 || (size_t)n >= sizeof(head)) goto unavailable;
    if (send(sock, head, (size_t)n, MSG_NOSIGNAL) != n) goto unavailable;
    if (body_len && send(sock, req_body, body_len, MSG_NOSIGNAL) != (ssize_t)body_len) goto unavailable;
    for (;;) {
        ssize_t r = recv(sock, reply + got, WEBOS_REPLY_MAX - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        if (got >= WEBOS_REPLY_MAX) break;
    }
    reply[got] = 0;
    body = strstr(reply, "\r\n\r\n");
    if (!body || body[4] != '{') goto unavailable;
    f = send_json_start(fd, "200 OK");
    if (f) {
        fputs(body + 4, f);
        fputc('\n', f);
        fclose(f);
    }
    close(sock);
    free(reply);
    return;
unavailable:
    if (sock >= 0) close(sock);
    free(reply);
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"error\":\"The hub's LG webOS TV service (codex_webos) isn't answering. "
            "Restart the hub; if it keeps happening, reinstall Melodious.\"}\n", f);
        fclose(f);
    }
}

static void render_webos_proxy(int fd, const struct request *req, const char *method, const char *path) {
    size_t body_len = req->body ? req->body_len : 0;
    if (body_len > 4096) body_len = 4096;
    webos_relay(fd, method, path, req->body, body_len);
}

/* One device's Touch screen: deviceId, remove/dryRun, and optional hardKeys
   (a patch of key choices) or resetKeys.
   codexactivity builds the screen from the device's commands (or removes
   it), saves MapList with a new etag, reloads the engine and publishes, so
   the Touch pulls it. Its JSON reply is the response body. */
static void render_device_screen_json(int fd, const struct request *req) {
    char device_id[32], request_id[96], msg[768], reply[4096];
    const char *body = req->body ? req->body : "";
    const char *keys = json_top_member(body, "hardKeys");
    const char *keys_end = keys && *keys == '{' ? find_matching_json(keys, '{', '}') : NULL;
    size_t keys_len = keys_end ? (size_t)(keys_end - keys + 1) : 0;
    size_t request_size = 256 + keys_len;
    char *request;
    struct semantic_json_doc doc;
    int written, rc, dry_run, remove, reset_keys, root;
    FILE *f;
    if (json_top_string(body, "deviceId", device_id, sizeof(device_id)) != 1 || !safe_device_id(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain a numeric deviceId\"}\n", f);
            fclose(f);
        }
        return;
    }
    dry_run = json_top_bool(body, "dryRun", 0);
    remove = json_top_bool(body, "remove", 0);
    reset_keys = json_top_bool(body, "resetKeys", -1);
    root = semantic_json_parse(&doc, body, req->body_len);
    free(doc.nodes);
    if (root < 0 || (keys && !keys_end) || (reset_keys < 0 && json_top_member(body, "resetKeys"))) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"expected valid JSON with hardKeys as an object and resetKeys as a boolean, if supplied\"}\n", f);
            fclose(f);
        }
        return;
    }
    request = malloc(request_size);
    if (!request) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory to save the remote screen\"}\n", f);
            fclose(f);
        }
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%s",
        (long)getpid(), (long)time(NULL), device_id);
    written = snprintf(request, request_size,
        "{\"id\":\"%s\",\"op\":\"CommitDeviceScreen\",\"deviceId\":\"%s\",\"remove\":%s,"
        "\"dryRun\":%s,\"resetKeys\":%s%s%.*s}",
        request_id, device_id, remove ? "true" : "false", dry_run ? "true" : "false",
        reset_keys == 1 ? "true" : "false", keys ? ",\"hardKeys\":" : "", (int)keys_len, keys ? keys : "");
    if (!dry_run) backup_resources();
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    free(request);
    if (reply[0] == '{') {
        f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
        if (f) {
            fputs(reply, f);
            fputc('\n', f);
            fclose(f);
        }
    } else {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            json_write_string(f, msg[0] ? msg : "The Touch screen was not saved.");
            fputs("}\n", f);
            fclose(f);
        }
    }
}

/* Volatile Home Assistant device state (POST/GET /api/ha-state).
 * Stored only in /var/volatile (tmpfs, never flash) via temp file + rename.
 * codex_webui forks per request, so version, last receive time and per-IP
 * rate-limit timestamps live in the volatile file under an flock. */
static int parse_ha_states_array(
    const char *raw,
    const char **out_arr,
    size_t *out_len,
    int *out_count,
    char *msg,
    size_t msglen
) {
    const char *start = raw, *end = NULL, *trail, *field, *colon, *arr, *arr_end, *p;
    int count = 0;
    *out_arr = NULL;
    *out_len = 0;
    *out_count = 0;
    if (!raw || !raw[0]) {
        snprintf(msg, msglen, "body must be one JSON object with a states array");
        return -1;
    }
    while (*start && isspace((unsigned char)*start)) start++;
    if (*start != '{') {
        snprintf(msg, msglen, "body must be one JSON object with a states array");
        return -1;
    }
    end = find_matching_json(start, '{', '}');
    if (!end) {
        snprintf(msg, msglen, "body contains unbalanced JSON");
        return -1;
    }
    for (trail = end + 1; *trail; trail++) {
        if (!isspace((unsigned char)*trail)) {
            snprintf(msg, msglen, "body must be one JSON object with a states array");
            return -1;
        }
    }
    field = find_key_range(start, end, "states");
    colon = field ? strchr(field + 8, ':') : NULL;
    if (!colon || colon >= end) {
        snprintf(msg, msglen, "body is missing its states array");
        return -1;
    }
    arr = colon + 1;
    while (arr < end && isspace((unsigned char)*arr)) arr++;
    if (arr >= end || *arr != '[') {
        snprintf(msg, msglen, "states must be a JSON array");
        return -1;
    }
    arr_end = find_matching_json(arr, '[', ']');
    if (!arr_end || arr_end > end) {
        snprintf(msg, msglen, "states array contains unbalanced JSON");
        return -1;
    }
    p = arr + 1;
    while (p < arr_end) {
        while (p < arr_end && isspace((unsigned char)*p)) p++;
        if (p >= arr_end) break;
        if (*p != '{') {
            snprintf(msg, msglen, "each entry in states must be a JSON object");
            return -1;
        }
        const char *item_end = find_matching_json(p, '{', '}');
        if (!item_end || item_end >= arr_end) {
            snprintf(msg, msglen, "state entry contains unbalanced JSON");
            return -1;
        }
        count++;
        if (count > MAX_HA_STATES) {
            snprintf(msg, msglen, "at most %d states are accepted per push", MAX_HA_STATES);
            return -1;
        }
        p = item_end + 1;
        while (p < arr_end && isspace((unsigned char)*p)) p++;
        if (p < arr_end) {
            if (*p != ',') {
                snprintf(msg, msglen, "states array contains malformed JSON");
                return -1;
            }
            p++;
            while (p < arr_end && isspace((unsigned char)*p)) p++;
            if (p >= arr_end) {
                snprintf(msg, msglen, "states array contains trailing comma");
                return -1;
            }
        }
    }
    *out_arr = arr;
    *out_len = (size_t)(arr_end - arr) + 1;
    *out_count = count;
    return 0;
}

static void read_ha_state_snapshot(
    long *out_version,
    int *out_stale,
    char **out_states,
    size_t *out_states_len
) {
    char *raw = NULL;
    size_t raw_len = 0, arr_len = 0;
    const char *arr = NULL;
    int count = 0;
    char msg[128];
    long version = 0, received = 0, now = (long)time(NULL);
    *out_version = 0;
    *out_stale = 1;
    *out_states = NULL;
    *out_states_len = 0;
    raw = read_file_alloc(HA_STATE_FILE, MAX_HA_STATE_BODY + 4096, &raw_len);
    if (!raw) return;
    version = json_long_range(raw, raw + raw_len, "version", 0);
    received = json_long_range(raw, raw + raw_len, "received", 0);
    if (version > 0 && parse_ha_states_array(raw, &arr, &arr_len, &count, msg, sizeof(msg)) == 0) {
        char *copy = (char *)malloc(arr_len + 1);
        if (copy) {
            memcpy(copy, arr, arr_len);
            copy[arr_len] = 0;
            *out_version = version;
            *out_stale = (received <= 0 || now < received || (now - received) > HA_STATE_STALE_SECONDS) ? 1 : 0;
            *out_states = copy;
            *out_states_len = arr_len;
        }
    }
    free(raw);
}

static void send_rate_limited_json(int fd) {
    const char *body = "{\"ok\":false,\"error\":\"at most one state push per second is accepted\"}\n";
    char hdr[320];
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 429 Too Many Requests\r\n"
        "Content-Type: application/json\r\n"
        "Cache-Control: no-store\r\n"
        "Retry-After: 2\r\n"
        "Connection: close\r\n\r\n");
    send(fd, hdr, strlen(hdr), 0);
    send(fd, body, strlen(body), 0);
}

static void render_ha_state_post_json(int fd, const struct request *req) {
    const char *arr = NULL;
    size_t arr_len = 0, old_len = 0, stored_cap = 0;
    int count = 0, lock_fd = -1, turn;
    char msg[256], ip[64];
    char *old_raw = NULL, *stored = NULL;
    long version = 0, now_sec = (long)time(NULL);
    long long now_ms = now_unix_ms();
    struct rate_entry { char ip[64]; long long ms; } rates[8];
    int rate_count = 0, rate_idx = -1, i;
    FILE *f;

    if (req->body_len > MAX_HA_STATE_BODY) {
        f = send_json_start(fd, "413 Payload Too Large");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"state push exceeds 64 KiB\"}\n", f);
            fclose(f);
        }
        return;
    }
    msg[0] = 0;
    if (parse_ha_states_array(req->body, &arr, &arr_len, &count, msg, sizeof(msg)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, msg[0] ? msg : "invalid state payload");
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    peer_ip_string(fd, ip, sizeof(ip));
    lock_fd = open(HA_STATE_LOCK_FILE, O_RDWR | O_CREAT, 0600);
    if (lock_fd >= 0) {
        for (turn = 0; turn < 50; turn++) {
            if (flock(lock_fd, LOCK_EX | LOCK_NB) == 0) break;
            usleep(20 * 1000);
        }
    }
    old_raw = read_file_alloc(HA_STATE_FILE, MAX_HA_STATE_BODY + 4096, &old_len);
    if (old_raw) {
        const char *rfield = find_key_range(old_raw, old_raw + old_len, "rates");
        const char *rcolon = rfield ? strchr(rfield + 7, ':') : NULL;
        const char *rarr = rcolon ? strchr(rcolon + 1, '[') : NULL;
        const char *rend = rarr ? find_matching_json(rarr, '[', ']') : NULL;
        version = json_long_range(old_raw, old_raw + old_len, "version", 0);
        if (rarr && rend) {
            const char *p = strchr(rarr, '{');
            while (p && p < rend && rate_count < 8) {
                const char *e = find_matching_json(p, '{', '}');
                if (!e || e >= rend) break;
                rates[rate_count].ip[0] = 0;
                json_string_range(p, e, "ip", rates[rate_count].ip, sizeof(rates[rate_count].ip));
                const char *mfield = find_key_range(p, e, "ms");
                const char *mcolon = mfield ? strchr(mfield + 4, ':') : NULL;
                rates[rate_count].ms = mcolon ? strtoll(mcolon + 1, NULL, 10) : 0;
                if (rates[rate_count].ip[0]) {
                    if (strcmp(rates[rate_count].ip, ip) == 0) rate_idx = rate_count;
                    rate_count++;
                }
                p = strchr(e + 1, '{');
            }
        }
        free(old_raw);
    }
    if (rate_idx >= 0 && now_ms >= rates[rate_idx].ms &&
            (now_ms - rates[rate_idx].ms) < HA_STATE_RATE_LIMIT_MS) {
        if (lock_fd >= 0) close(lock_fd);
        send_rate_limited_json(fd);
        return;
    }
    if (rate_idx >= 0) {
        rates[rate_idx].ms = now_ms;
    } else if (rate_count < 8) {
        snprintf(rates[rate_count].ip, sizeof(rates[rate_count].ip), "%s", ip);
        rates[rate_count].ms = now_ms;
        rate_count++;
    } else {
        int oldest = 0;
        for (i = 1; i < rate_count; i++) {
            if (rates[i].ms < rates[oldest].ms) oldest = i;
        }
        snprintf(rates[oldest].ip, sizeof(rates[oldest].ip), "%s", ip);
        rates[oldest].ms = now_ms;
    }
    version = version > 0 ? version + 1 : 1;
    stored_cap = arr_len + 1024;
    stored = (char *)malloc(stored_cap);
    if (!stored) {
        if (lock_fd >= 0) close(lock_fd);
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"not enough memory for Home Assistant state\"}\n", f);
            fclose(f);
        }
        return;
    }
    {
        /* pos is clamped after every snprintf: snprintf returns the
           would-be length, so an unchecked += can push pos past
           stored_cap and turn the memcpy into a heap overflow (B8).
           Stored rate IPs are JSON-escaped for the same reason. */
        size_t pos = (size_t)snprintf(stored, stored_cap,
            "{\"version\":%ld,\"received\":%ld,\"rates\":[", version, now_sec);
        int fits = pos < stored_cap;
        for (i = 0; fits && i < rate_count; i++) {
            char *esc_ip = json_escape_alloc(rates[i].ip);
            if (!esc_ip) fits = 0;
            else {
                pos += (size_t)snprintf(stored + pos, stored_cap - pos,
                    "%s{\"ip\":%s,\"ms\":%lld}", i ? "," : "", esc_ip, rates[i].ms);
                free(esc_ip);
                if (pos >= stored_cap) fits = 0;
            }
        }
        if (fits) {
            pos += (size_t)snprintf(stored + pos, stored_cap - pos, "],\"states\":");
            if (pos >= stored_cap || arr_len > stored_cap - pos - 2) fits = 0;
        }
        if (!fits) {
            free(stored);
            if (lock_fd >= 0) close(lock_fd);
            f = send_json_start(fd, "503 Service Unavailable");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"not enough memory for Home Assistant state\"}\n", f);
                fclose(f);
            }
            return;
        }
        memcpy(stored + pos, arr, arr_len);
        pos += arr_len;
        stored[pos++] = '}';
        stored[pos] = 0;
        if (write_file_atomic(HA_STATE_FILE, stored, pos) != 0) {
            free(stored);
            if (lock_fd >= 0) close(lock_fd);
            f = send_json_start(fd, "503 Service Unavailable");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"could not store Home Assistant state\"}\n", f);
                fclose(f);
            }
            return;
        }
    }
    free(stored);
    if (lock_fd >= 0) close(lock_fd);
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"version\":%ld,\"stored\":%d}\n", version, count);
        fclose(f);
    }
}

static void render_ha_state_get_json(int fd, const struct request *req) {
    char since_str[32];
    long since = -1, version = 0;
    int stale = 1, changed = 1, code = 200, i;
    char *states = NULL;
    size_t states_len = 0;
    FILE *f;
    query_value(req->path, "since", since_str, sizeof(since_str));
    if (since_str[0]) {
        for (i = 0; since_str[i]; i++) {
            if (since_str[i] < '0' || since_str[i] > '9') break;
        }
        if (!since_str[i]) since = strtol(since_str, NULL, 10);
    }
    read_ha_state_snapshot(&version, &stale, &states, &states_len);
    if (since >= 0 && since == version && !stale) {
        changed = 0;
        code = 304;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"code\":%d,\"version\":%ld,\"changed\":%s,\"stale\":%s,\"states\":",
            code, version, changed ? "true" : "false", stale ? "true" : "false");
        if (states && states_len) fwrite(states, 1, states_len, f);
        else fputs("[]", f);
        fputs("}\n", f);
        fclose(f);
    }
    free(states);
}

static void render_activity_config_json(int fd) {
    char *activities, *maps, *functions, *devices, *ha_states = NULL;
    size_t activities_len = 0, maps_len = 0;
    size_t functions_len = 0, devices_len = 0, ha_states_len = 0;
    long ha_version = 0;
    int ha_stale = 1;
    char revision[40];
    FILE *f;
    activities = read_file_alloc(ACTIVITY_LIST, MAX_RESOURCE_FILE, &activities_len);
    maps = read_file_alloc(MAP_LIST, MAX_RESOURCE_FILE, &maps_len);
    functions = read_file_alloc(FUNCTION_LIST, MAX_RESOURCE_FILE, &functions_len);
    devices = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &devices_len);
    if (!activities || !maps || !functions || !devices) {
        free(activities); free(maps); free(functions); free(devices);
        f = send_json_start(fd, "503 Service Unavailable");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"ActivityList, MapList, FunctionList, or DeviceList is unavailable\"}\n", f);
        fclose(f);
        return;
    }
    activity_revision(
        activities, activities_len,
        maps, maps_len,
        functions, functions_len,
        revision, sizeof(revision));
    read_ha_state_snapshot(&ha_version, &ha_stale, &ha_states, &ha_states_len);
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(activities); free(maps); free(functions); free(devices); free(ha_states);
        return;
    }
    fputs("{\"ok\":true,\"revision\":", f);
    json_write_string(f, revision);
    fputs(",\"activityList\":", f);
    fwrite(activities, 1, activities_len, f);
    fputs(",\"mapList\":", f);
    fwrite(maps, 1, maps_len, f);
    fputs(",\"functionList\":", f);
    fwrite(functions, 1, functions_len, f);
    fputs(",\"deviceList\":", f);
    fwrite(devices, 1, devices_len, f);
    fprintf(f, ",\"haStateVersion\":%ld,\"haState\":{\"version\":%ld,\"stale\":%s,\"states\":",
        ha_version, ha_version, ha_stale ? "true" : "false");
    if (ha_states && ha_states_len) fwrite(ha_states, 1, ha_states_len, f);
    else fputs("[]", f);
    fputs("}}\n", f);
    fclose(f);
    free(activities); free(maps); free(functions); free(devices); free(ha_states);
}

static void render_activity_state_json(int fd) {
    char reply[8192];
    int rc = harmony_hbus_call("harmony.engine?getCurrentActivity", "{}", reply, sizeof(reply));
    FILE *f = send_json_start(fd, rc == 0 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"reply\":", rc == 0 ? "true" : "false");
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
}

static int engine_reply_code(const char *reply);
static int engine_reply_code_or(const char *reply, int missing);
static void write_send_problem(FILE *f, const char *device_id, const char *command, const char *reply, int bt_failed);
static const char *device_pairing_kind(const char *device_id);
static void pairing_marker_set(const char *device_id, const char *reason, const char *command);
static void pairing_marker_clear(const char *device_id, const char *command);

/* netservicestarter.lua answers a start inside the activity's time
 * restrictions with code 568 from its startactivity handler, in place of the
 * stock 200, so it is the answer codex_hbus prints. */
#define ENGINE_CODE_RESTRICTED 568

static void render_activity_run_json(int fd, const struct request *req) {
    char activity_id[64], params[192], reply[8192], engine_error[1024];
    int rc, engine_code = 200;
    FILE *f;
    form_value(req->body, "activityId", activity_id, sizeof(activity_id));
    if (!safe_activity_id(activity_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"activityId must be -1 or a non-negative integer\"}\n", f);
        fclose(f);
        return;
    }
    snprintf(params, sizeof(params),
        "{\"activityId\":\"%s\",\"timestamp\":%ld000}",
        activity_id, (long)time(NULL));
    rc = harmony_hbus_call("harmony.engine?startactivity", params, reply, sizeof(reply));
    if (rc == 0) engine_code = engine_reply_code(reply);
    if (rc == 0 && engine_code == ENGINE_CODE_RESTRICTED) {
        f = send_json_start(fd, "409 Conflict");
        if (!f) return;
        fputs("{\"ok\":false,\"restricted\":true,\"error\":"
            "\"This activity can't be started now: it has time restrictions.\",\"activityId\":", f);
        json_write_string(f, activity_id);
        fputs(",\"reply\":", f);
        json_write_string(f, reply);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    if (rc == 0 && engine_code != 200 &&
        (json_top_string(reply, "msg", engine_error, sizeof(engine_error)) != 1 || !engine_error[0])) {
        snprintf(engine_error, sizeof(engine_error),
            "Harmony activity engine returned code %d.", engine_code);
    }
    f = send_json_start(fd, rc == 0 && engine_code == 200 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s", rc == 0 && engine_code == 200 ? "true" : "false");
    if (rc == 0 && engine_code != 200) {
        fputs(",\"error\":", f);
        json_write_string(f, engine_error);
        write_send_problem(f, NULL, NULL, reply, 0);
    }
    fputs(",\"activityId\":", f);
    json_write_string(f, activity_id);
    fputs(",\"reply\":", f);
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
}

static void render_activity_sync_json(int fd) {
    char *activities = NULL, *maps = NULL, *functions = NULL;
    size_t activities_len = 0, maps_len = 0, functions_len = 0;
    char reply[32768], msg[768];
    int rc;
    FILE *f;
    msg[0] = 0;
    activities = read_file_alloc(ACTIVITY_LIST, MAX_RESOURCE_FILE, &activities_len);
    maps = read_file_alloc(MAP_LIST, MAX_RESOURCE_FILE, &maps_len);
    functions = read_file_alloc(FUNCTION_LIST, MAX_RESOURCE_FILE, &functions_len);
    if (!activities || !maps || !functions ||
        validate_resource_json(activities, activities_len,
            "Activities", msg, sizeof(msg)) != 0 ||
        validate_resource_json(maps, maps_len,
            "ButtonMaps", msg, sizeof(msg)) != 0 ||
        validate_resource_json(functions, functions_len,
            "FunctionMaps", msg, sizeof(msg)) != 0) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            json_write_string(f, msg[0] ? msg :
                "ActivityList, MapList, or FunctionList is unavailable.");
            fputs("}\n", f);
            fclose(f);
        }
        free(activities);
        free(maps);
        free(functions);
        return;
    }
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_activity_commit(
        activities, activities_len,
        maps, maps_len,
        functions, functions_len,
        0, 0, 0,
        reply, sizeof(reply), msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" : "503 Service Unavailable");
    if (f) {
        fprintf(f,
            "{\"ok\":%s,\"localOnly\":true,\"remoteRefreshed\":%s,"
            "\"syncQueued\":false,\"synced\":false",
            rc == 0 ? "true" : "false", rc == 0 ? "true" : "false");
        if (rc == 0) {
            fputs(",\"message\":"
                "\"The local activity engine and paired-remote configuration revision were refreshed.\"",
                f);
        } else {
            fputs(",\"error\":", f);
            json_write_string(f, msg[0] ? msg :
                "The local activity refresh failed.");
        }
        fputs(",\"reply\":", f);
        json_write_string(f, reply);
        fputs("}\n", f);
        fclose(f);
    }
    free(activities);
    free(maps);
    free(functions);
}

static void render_activity_save_json(int fd, const struct request *req) {
    char *activities = NULL, *maps = NULL, *functions = NULL;
    char *old_activities = NULL, *old_maps = NULL, *old_functions = NULL;
    char *saved_activities = NULL, *saved_maps = NULL, *saved_functions = NULL;
    size_t activities_len = 0, maps_len = 0, functions_len = 0;
    size_t old_activities_len = 0, old_maps_len = 0, old_functions_len = 0;
    size_t saved_activities_len = 0, saved_maps_len = 0, saved_functions_len = 0;
    char base_revision[64], current_revision[40], final_revision[40];
    char msg[768], commit_reply[32768], rollback_reply[32768], rollback_msg[768];
    int sync_remote, activity_changed, map_changed, function_changed;
    int commit_rc = 0, rollback_ok = 1, lock_fd = -1;
    FILE *f;
    if (!req->body || !req->body_len ||
        json_object_value_copy(req->body, "activityList", &activities, &activities_len) != 0 ||
        json_object_value_copy(req->body, "mapList", &maps, &maps_len) != 0 ||
        json_object_value_copy(req->body, "functionList", &functions, &functions_len) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain activityList, mapList, and functionList JSON objects\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    base_revision[0] = 0;
    json_string(req->body, "baseRevision", base_revision, sizeof(base_revision));
    sync_remote = json_bool(req->body, "syncRemote", 0);
    if (validate_resource_json(activities, activities_len, "Activities", msg, sizeof(msg)) != 0 ||
        validate_resource_json(maps, maps_len, "ButtonMaps", msg, sizeof(msg)) != 0 ||
        validate_resource_json(functions, functions_len, "FunctionMaps", msg, sizeof(msg)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":", f); json_write_string(f, msg); fputs("}\n", f);
            fclose(f);
        }
        goto out;
    }
    /* Hold the shared writer lock across revision comparison, commit, and
       read-back verification so no concurrent tab, Android save, or HA push
       can interleave between check and write. */
    lock_fd = offline_writer_lock();
    if (lock_fd < 0) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"another change is still being saved on the hub; try again\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    old_activities = read_file_alloc(ACTIVITY_LIST, MAX_RESOURCE_FILE, &old_activities_len);
    old_maps = read_file_alloc(MAP_LIST, MAX_RESOURCE_FILE, &old_maps_len);
    old_functions = read_file_alloc(FUNCTION_LIST, MAX_RESOURCE_FILE, &old_functions_len);
    if (!old_activities || !old_maps || !old_functions) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"current ActivityList, MapList, or FunctionList is unavailable\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    activity_revision(
        old_activities, old_activities_len,
        old_maps, old_maps_len,
        old_functions, old_functions_len,
        current_revision, sizeof(current_revision));
    if (!base_revision[0] || strcmp(base_revision, current_revision) != 0) {
        f = send_json_start(fd, "409 Conflict");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"activity resources changed since this editor loaded\",\"revision\":", f);
            json_write_string(f, current_revision);
            fputs("}\n", f);
            fclose(f);
        }
        goto out;
    }
    activity_changed = !json_semantically_matches(
        activities, activities_len, old_activities, old_activities_len);
    map_changed = !json_semantically_matches(
        maps, maps_len, old_maps, old_maps_len);
    function_changed = !json_semantically_matches(
        functions, functions_len, old_functions, old_functions_len);
    if (activity_changed || map_changed || function_changed) {
        backup_resources();
    }
    commit_reply[0] = 0;
    msg[0] = 0;
    if (activity_changed || map_changed || function_changed || sync_remote) {
        commit_rc = offline_activity_commit_locked(
            activities, activities_len,
            maps, maps_len,
            functions, functions_len,
            base_revision,
            activity_changed, map_changed, function_changed,
            commit_reply, sizeof(commit_reply), msg, sizeof(msg));
        if (commit_rc == OFFLINE_WRITER_NO_ANSWER) {
            /* The plugin may still finish this save, so a rollback now would
               land after it and undo it. Say so and leave both alone. */
            f = send_json_start(fd, "504 Gateway Timeout");
            if (f) {
                fputs("{\"ok\":false,\"saved\":false,\"pending\":true,\"localOnly\":true,"
                    "\"rolledBack\":false,\"error\":"
                    "\"the hub is still applying this save; reload in a minute to see whether it landed\"}\n", f);
                fclose(f);
            }
            goto out;
        }
        if (commit_rc != 0 && json_bool(commit_reply, "conflict", 0)) {
            char conflict_rev[64];
            conflict_rev[0] = 0;
            json_string(commit_reply, "revision", conflict_rev, sizeof(conflict_rev));
            f = send_json_start(fd, "409 Conflict");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"activity resources changed since this editor loaded\",\"revision\":", f);
                json_write_string(f, conflict_rev[0] ? conflict_rev : current_revision);
                fputs("}\n", f);
                fclose(f);
            }
            goto out;
        }
        if (commit_rc != 0) goto rollback;
    }
    saved_activities = read_file_alloc(ACTIVITY_LIST, MAX_RESOURCE_FILE, &saved_activities_len);
    saved_maps = read_file_alloc(MAP_LIST, MAX_RESOURCE_FILE, &saved_maps_len);
    saved_functions = read_file_alloc(FUNCTION_LIST, MAX_RESOURCE_FILE, &saved_functions_len);
    if (!saved_activities || !saved_maps || !saved_functions) {
        snprintf(msg, sizeof(msg), "saved activity resources could not be read back");
        goto rollback;
    }
    if (!json_semantically_matches(
            saved_activities, saved_activities_len, activities, activities_len) ||
        !json_semantically_matches(
            saved_maps, saved_maps_len, maps, maps_len) ||
        !json_semantically_matches(
            saved_functions, saved_functions_len, functions, functions_len)) {
        snprintf(msg, sizeof(msg),
            "the offline writer returned success, but its stored resources did not match");
        goto rollback;
    }
    activity_revision(
        saved_activities, saved_activities_len,
        saved_maps, saved_maps_len,
        saved_functions, saved_functions_len,
        final_revision, sizeof(final_revision));
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f,
            "{\"ok\":true,\"saved\":true,\"localOnly\":true,"
            "\"activityChanged\":%s,\"mapChanged\":%s,\"functionChanged\":%s,"
            "\"remoteRefreshed\":%s,\"synced\":false,\"syncQueued\":false,"
            "\"syncConflict\":false,\"revision\":",
            activity_changed ? "true" : "false",
            map_changed ? "true" : "false",
            function_changed ? "true" : "false",
            (activity_changed || map_changed || function_changed || sync_remote)
                ? "true" : "false");
        json_write_string(f, final_revision);
        fputs(",\"message\":", f);
        if (!activity_changed && !map_changed && !function_changed && !sync_remote) {
            json_write_string(f,
                "Activity resources already matched the Hub; no write was needed.");
        } else if (!activity_changed && !map_changed && !function_changed) {
            json_write_string(f,
                "The local activity engine and paired-remote configuration revision were refreshed.");
        } else {
            json_write_string(f,
                "Activities were saved locally, reloaded in the Hub engine, and published as a new paired-remote configuration revision.");
        }
        fputs(",\"reply\":", f);
        json_write_string(f, commit_reply);
        fputs("}\n", f);
        fclose(f);
    }
    goto out;

rollback:
    rollback_ok = written_resource_matches(
            ACTIVITY_LIST, old_activities, old_activities_len) &&
        written_resource_matches(MAP_LIST, old_maps, old_maps_len) &&
        written_resource_matches(
            FUNCTION_LIST, old_functions, old_functions_len);
    rollback_msg[0] = 0;
    if (!rollback_ok) {
        rollback_reply[0] = 0;
        rollback_ok = offline_activity_commit_locked(
                old_activities, old_activities_len,
                old_maps, old_maps_len,
                old_functions, old_functions_len,
                NULL,
                1, 1, 1,
                rollback_reply, sizeof(rollback_reply),
                rollback_msg, sizeof(rollback_msg)) == 0 &&
            written_resource_matches(
                ACTIVITY_LIST, old_activities, old_activities_len) &&
            written_resource_matches(MAP_LIST, old_maps, old_maps_len) &&
            written_resource_matches(
                FUNCTION_LIST, old_functions, old_functions_len);
    }
    f = send_json_start(fd, "500 Internal Server Error");
    if (f) {
        fprintf(f,
            "{\"ok\":false,\"saved\":false,\"localOnly\":true,"
            "\"rolledBack\":%s,\"error\":",
            rollback_ok ? "true" : "false");
        json_write_string(f, msg[0] ? msg :
            "The offline activity transaction failed.");
        if (!rollback_ok) {
            fputs(",\"rollbackError\":", f);
            json_write_string(f, rollback_msg[0] ? rollback_msg :
                "The previous activity resources could not be fully restored.");
        }
        fputs("}\n", f);
        fclose(f);
    }

out:
    if (lock_fd >= 0) close(lock_fd);
    free(activities); free(maps); free(functions);
    free(old_activities); free(old_maps); free(old_functions);
    free(saved_activities); free(saved_maps); free(saved_functions);
}

static int append_top_array_item(const char *path, const char *array_key, const char *item) {
    size_t len, prefix_len, suffix_len, item_len, out_len;
    char *raw, *out;
    const char *key, *arr, *arr_end, *scan;
    int empty = 1;
    raw = read_file_alloc(path, MAX_RESOURCE_FILE, &len);
    if (!raw) return -1;
    key = strstr(raw, array_key);
    arr = key ? strchr(key, '[') : NULL;
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) {
        free(raw);
        return -1;
    }
    for (scan = arr + 1; scan < arr_end; scan++) {
        if (!isspace((unsigned char)*scan)) {
            empty = 0;
            break;
        }
    }
    prefix_len = (size_t)(arr_end - raw);
    suffix_len = len - prefix_len;
    item_len = strlen(item);
    out_len = prefix_len + item_len + (empty ? 0 : 1) + suffix_len;
    out = (char *)malloc(out_len + 1);
    if (!out) {
        free(raw);
        return -1;
    }
    memcpy(out, raw, prefix_len);
    if (!empty) out[prefix_len++] = ',';
    memcpy(out + prefix_len, item, item_len);
    memcpy(out + prefix_len + item_len, raw + (arr_end - raw), suffix_len);
    out[out_len] = 0;
    free(raw);
    if (write_file_atomic(path, out, out_len) != 0) {
        free(out);
        return -1;
    }
    free(out);
    return 0;
}

static int builtin_protocol_index_by_id(int protocol_id) {
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        if (BUILTIN_PROTOCOLS[i].id == protocol_id) return i;
    }
    return -1;
}

static int builtin_protocol_index_by_name(const char *name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        if (strcmp(BUILTIN_PROTOCOLS[i].name, name) == 0) return i;
    }
    return -1;
}

static int protocol_list_has_id(const char *raw, int protocol_id) {
    const char *arr, *arr_end, *p;
    if (!raw || protocol_id <= 0) return 0;
    arr = strstr(raw, "\"Protocols\"");
    arr = arr ? strchr(arr, '[') : NULL;
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) return 0;
    p = arr + 1;
    while (p < arr_end) {
        const char *end, *val;
        long id = -1;
        while (p < arr_end && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= arr_end || *p != '{') break;
        end = find_matching_json(p, '{', '}');
        if (!end || end >= arr_end) break;
        val = find_top_level_key(p, end, "Id-");
        if (val && json_parse_strict_long(val, end, &id) && id == (long)protocol_id) return 1;
        p = end + 1;
    }
    return 0;
}

static int ensure_protocol_object(int protocol_id, const char *protocol_json) {
    char *raw = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    int present;
    if (!raw) return -1;
    present = protocol_list_has_id(raw, protocol_id);
    free(raw);
    if (present) return 0;
    return append_top_array_item(PROTOCOL_LIST, "\"Protocols\"", protocol_json);
}

static int ensure_builtin_protocol_for_id(int protocol_id) {
    int idx = builtin_protocol_index_by_id(protocol_id);
    if (idx >= 0) return ensure_protocol_object(BUILTIN_PROTOCOLS[idx].id, BUILTIN_PROTOCOLS[idx].json);
    return 0;
}

static int protocol_file_has_id(int protocol_id) {
    char *raw = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    int present;
    if (!raw) return -1;
    present = protocol_list_has_id(raw, protocol_id);
    free(raw);
    return present ? 1 : 0;
}

static int device_list_uses_protocol_id(const char *devices, int protocol_id) {
    char needle[32];
    size_t nlen;
    const char *p = devices;
    if (!devices || protocol_id <= 0) return 0;
    snprintf(needle, sizeof(needle), "\"ProtocolId\":%d", protocol_id);
    nlen = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        if (!isdigit((unsigned char)p[nlen])) return 1;
        p += nlen;
    }
    return 0;
}

static int repair_known_protocols_for_current_commands(void) {
    char *devices = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    int missing[BUILTIN_PROTOCOL_COUNT];
    int any_missing = 0;
    if (!devices) return -1;
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        missing[i] = 0;
        if (device_list_uses_protocol_id(devices, BUILTIN_PROTOCOLS[i].id)) {
            int present = protocol_file_has_id(BUILTIN_PROTOCOLS[i].id);
            if (present < 0) {
                free(devices);
                return -1;
            }
            if (!present) {
                missing[i] = 1;
                any_missing = 1;
            }
        }
    }
    free(devices);
    if (!any_missing) return 0;
    backup_resources();
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        if (missing[i] && ensure_builtin_protocol_for_id(BUILTIN_PROTOCOLS[i].id) != 0) return -1;
    }
    request_resource_reload();
    return 1;
}

static int find_device_command_array(const char *raw, const char *device_id, const char **arr, const char **arr_end) {
    const char *p = raw;
    char idneedle[64];
    snprintf(idneedle, sizeof(idneedle), "\"Id-\":%s", device_id);
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *cmd_key, *next_dev;
        if (!dev_obj || !dev_end) return -1;
        if (strstr(dev_obj, idneedle) && strstr(dev_obj, idneedle) < dev_end) {
            next_dev = strstr(dev_end + 1, "\"Device\":{");
            cmd_key = strstr(dev_end, "\"Commands\":[");
            if (cmd_key && next_dev && cmd_key > next_dev) cmd_key = NULL;
            *arr = cmd_key ? strchr(cmd_key, '[') : NULL;
            *arr_end = *arr ? find_matching_json(*arr, '[', ']') : NULL;
            return (*arr && *arr_end) ? 0 : -1;
        }
        p = dev_end + 1;
    }
    return -1;
}

static int append_command_to_device(const char *device_id, const char *command_json) {
    size_t len, prefix_len, suffix_len, item_len, out_len;
    char *raw, *out;
    const char *arr, *arr_end, *scan;
    int empty = 1;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) return -1;
    if (find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        return -1;
    }
    for (scan = arr + 1; scan < arr_end; scan++) {
        if (!isspace((unsigned char)*scan)) {
            empty = 0;
            break;
        }
    }
    prefix_len = (size_t)(arr_end - raw);
    suffix_len = len - prefix_len;
    item_len = strlen(command_json);
    out_len = prefix_len + item_len + (empty ? 0 : 1) + suffix_len;
    out = (char *)malloc(out_len + 1);
    if (!out) {
        free(raw);
        return -1;
    }
    memcpy(out, raw, prefix_len);
    if (!empty) out[prefix_len++] = ',';
    memcpy(out + prefix_len, command_json, item_len);
    memcpy(out + prefix_len + item_len, raw + (arr_end - raw), suffix_len);
    out[out_len] = 0;
    free(raw);
    if (write_file_atomic(DEVICE_LIST, out, out_len) != 0) {
        free(out);
        return -1;
    }
    free(out);
    return 0;
}

static int remove_json_span(char **pdata, size_t *plen, size_t start, size_t end) {
    char *raw = *pdata, *out;
    size_t newlen, before = start, after = end;
    while (before > 0 && isspace((unsigned char)raw[before - 1])) before--;
    while (after < *plen && isspace((unsigned char)raw[after])) after++;
    if (before > 0 && raw[before - 1] == ',') {
        start = before - 1;
    } else if (after < *plen && raw[after] == ',') {
        end = after + 1;
    }
    newlen = *plen - (end - start);
    out = (char *)malloc(newlen + 1);
    if (!out) return -1;
    memcpy(out, raw, start);
    memcpy(out + start, raw + end, *plen - end);
    out[newlen] = 0;
    free(raw);
    *pdata = out;
    *plen = newlen;
    return 0;
}

/* delete_ir_device() results besides 0 (deleted) and -1 (failed) */
#define DELETE_DEVICE_NOT_FOUND -2
#define DELETE_DEVICE_IN_USE -3

/* True when a resource text names device id through a "DeviceId-" key
 * (bare or quoted value).  codexactivity rejects every later activity save
 * while a role, button map, button action or function map names a device
 * that DeviceList no longer has. */
static int resource_references_device(const char *raw, long id) {
    const char *p = raw;
    while ((p = strstr(p, "\"DeviceId-\"")) != NULL) {
        p += strlen("\"DeviceId-\"");
        while (isspace((unsigned char)*p)) p++;
        if (*p != ':') continue;
        p++;
        while (isspace((unsigned char)*p)) p++;
        if (*p == '"') p++;
        if (isdigit((unsigned char)*p) && strtol(p, NULL, 10) == id) return 1;
    }
    return 0;
}

/* The screen generated for this device should go with it. Never bypass a
 * reference from an activity or from a map the user or Logitech manages. */
static int stage_auto_device_map_removal(const char *maps, size_t len, long id,
                                         char **updated, size_t *updated_len) {
    const char *pos = json_top_member(maps, "ButtonMaps");
    char expected[48];
    if (!pos || *pos++ != '[') return 0;
    snprintf(expected, sizeof(expected), "16417Device%ld", id);
    while (*pos) {
        const char *end;
        char identifier[48], type[32];
        while (isspace((unsigned char)*pos) || *pos == ',') pos++;
        if (*pos != '{') break;
        end = find_matching_json(pos, '{', '}');
        if (!end) break;
        if (json_top_bool(pos, "MelodiousAutoDeviceMap", 0) &&
            json_top_int(pos, "DeviceId-", 0) == id &&
            json_top_string(pos, "__type", type, sizeof(type)) == 1 && strcmp(type, "DeviceButtonMap") == 0 &&
            json_top_string(pos, "ButtonMapIdentifier", identifier, sizeof(identifier)) == 1 &&
            strcmp(identifier, expected) == 0) {
            *updated = strdup(maps);
            *updated_len = len;
            if (!*updated || remove_json_span(updated, updated_len, (size_t)(pos - maps),
                    (size_t)(end + 1 - maps)) != 0) return -1;
            return 1;
        }
        pos = end + 1;
    }
    return 0;
}

static int delete_ir_device(const char *device_id, char *msg, size_t msglen) {
    static const char *const referencing[] = { ACTIVITY_LIST, MAP_LIST, FUNCTION_LIST };
    char *raw = NULL, *old_maps = NULL, *new_maps = NULL, *end;
    const char *p;
    size_t len, i, old_maps_len = 0, new_maps_len = 0;
    int result = -1;
    long id;
    errno = 0;
    id = strtol(device_id, &end, 10);
    if (!device_id[0] || errno != 0 || *end != 0 || id <= 0) {
        snprintf(msg, msglen, "Device %s not found.", device_id);
        return DELETE_DEVICE_NOT_FOUND;
    }
    for (i = 0; i < sizeof(referencing) / sizeof(referencing[0]); i++) {
        int used;
        raw = read_file_alloc(referencing[i], MAX_RESOURCE_FILE, &len);
        if (!raw) {
            snprintf(msg, msglen, "Could not check where device %s is used.", device_id);
            goto done;
        }
        used = resource_references_device(raw, id);
        if (used && strcmp(referencing[i], MAP_LIST) == 0) {
            int staged = stage_auto_device_map_removal(raw, len, id, &new_maps, &new_maps_len);
            if (staged < 0) {
                snprintf(msg, msglen, "Could not prepare the device screen removal.");
                goto done;
            }
            if (staged) {
                old_maps = raw;
                old_maps_len = len;
                raw = NULL;
                used = resource_references_device(new_maps, id);
            }
        }
        free(raw);
        raw = NULL;
        if (used) {
            snprintf(msg, msglen,
                "Device %s is still used by an activity or a remote button map. "
                "Remove it from those first, then delete it.", device_id);
            result = DELETE_DEVICE_IN_USE;
            goto done;
        }
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) {
        snprintf(msg, msglen, "Failed to read DeviceList.");
        goto done;
    }
    p = raw;
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *item_start = p;
        const char *dev_obj = p + strlen("\"Device\":");
        const char *dev_end = find_matching_json(dev_obj, '{', '}');
        const char *item_end;
        while (item_start > raw && *item_start != '{') item_start--;
        item_end = find_matching_json(item_start, '{', '}');
        if (!item_end || !dev_end) break;
        if (json_long_range(dev_obj, dev_end, "Id-", 0) == id) {
            if (remove_json_span(&raw, &len, (size_t)(item_start - raw),
                    (size_t)(item_end + 1 - raw)) != 0) {
                snprintf(msg, msglen, "Failed to prepare device %s for deletion.", device_id);
                goto done;
            }
            backup_resources();
            if (new_maps && (!written_resource_matches(MAP_LIST, old_maps, old_maps_len) ||
                    write_file_atomic(MAP_LIST, new_maps, new_maps_len) != 0)) {
                snprintf(msg, msglen, "Could not remove the device screen. Try again.");
                goto done;
            }
            if (write_file_atomic(DEVICE_LIST, raw, len) != 0) {
                if (new_maps && written_resource_matches(MAP_LIST, new_maps, new_maps_len))
                    write_file_atomic(MAP_LIST, old_maps, old_maps_len);
                snprintf(msg, msglen, "Failed to delete device %s.", device_id);
                goto done;
            }
            if (new_maps) request_resource_reload_names("DeviceList\nFunctionList\nProtocolList\nMapList\n");
            else request_resource_reload();
            snprintf(msg, msglen, "Deleted device %s.", device_id);
            result = 0;
            goto done;
        }
        p = item_end + 1;
    }
    snprintf(msg, msglen, "Device %s not found.", device_id);
    result = DELETE_DEVICE_NOT_FOUND;
done:
    free(raw);
    free(old_maps);
    free(new_maps);
    return result;
}

static int delete_ir_command(const char *device_id, const char *command_name, char *msg, size_t msglen) {
    char *raw;
    size_t len;
    const char *arr, *arr_end, *cpos;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) {
        snprintf(msg, msglen, "Failed to read DeviceList.");
        return -1;
    }
    if (find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Device %s not found.", device_id);
        return -1;
    }
    cpos = arr + 1;
    while ((cpos = strchr(cpos, '{')) != NULL && cpos < arr_end) {
        char name[128];
        const char *obj_end = find_matching_json(cpos, '{', '}');
        if (!obj_end || obj_end > arr_end) break;
        json_string_range(cpos, obj_end, "Name", name, sizeof(name));
        if (strcmp(name, command_name) == 0) {
            backup_resources();
            if (remove_json_span(&raw, &len, (size_t)(cpos - raw), (size_t)(obj_end + 1 - raw)) != 0 ||
                write_file_atomic(DEVICE_LIST, raw, len) != 0) {
                free(raw);
                snprintf(msg, msglen, "Failed to delete command %s.", command_name);
                return -1;
            }
            free(raw);
            request_resource_reload();
            snprintf(msg, msglen, "Deleted command %s from device %s.", command_name, device_id);
            return 0;
        }
        cpos = obj_end + 1;
    }
    free(raw);
    snprintf(msg, msglen, "Command %s not found on device %s.", command_name, device_id);
    return -1;
}

static int replace_span(char **pdata, size_t *plen, size_t start, size_t end, const char *replacement);

static int clear_ir_commands(const char *device_id, char *msg, size_t msglen) {
    char *raw;
    size_t len;
    const char *arr, *arr_end;
    int count = 0;
    if (!safe_label(device_id)) {
        snprintf(msg, msglen, "Invalid device %s.", device_id ? device_id : "");
        return -1;
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) {
        snprintf(msg, msglen, "Failed to read DeviceList.");
        return -1;
    }
    if (find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Device %s not found.", device_id);
        return -1;
    }
    scan_command_array(arr, arr_end, &count, NULL);
    backup_resources();
    if (replace_span(&raw, &len, (size_t)(arr + 1 - raw), (size_t)(arr_end - raw), "") != 0 ||
        write_file_atomic(DEVICE_LIST, raw, len) != 0) {
        free(raw);
        snprintf(msg, msglen, "Failed to clear commands from device %s.", device_id);
        return -1;
    }
    free(raw);
    request_resource_reload();
    snprintf(msg, msglen, "Cleared %d commands from device %s.", count, device_id);
    return 0;
}

static int replace_span(char **pdata, size_t *plen, size_t start, size_t end, const char *replacement) {
    char *raw = *pdata, *out;
    size_t rlen = strlen(replacement);
    size_t newlen = *plen - (end - start) + rlen;
    out = (char *)malloc(newlen + 1);
    if (!out) return -1;
    memcpy(out, raw, start);
    memcpy(out + start, replacement, rlen);
    memcpy(out + start + rlen, raw + end, *plen - end);
    out[newlen] = 0;
    free(raw);
    *pdata = out;
    *plen = newlen;
    return 0;
}

static int update_device_string_field(char **pdata, size_t *plen, const char *device_id, const char *key, const char *value) {
    char idneedle[64];
    const char *raw = *pdata;
    const char *p = raw;
    char *escaped;
    snprintf(idneedle, sizeof(idneedle), "\"Id-\":%s", device_id);
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *field, *colon, *vstart, *vend;
        if (!dev_obj || !dev_end) return -1;
        if (!(strstr(dev_obj, idneedle) && strstr(dev_obj, idneedle) < dev_end)) {
            p = dev_end + 1;
            continue;
        }
        field = find_key_range(dev_obj, dev_end, key);
        if (!field) return -1;
        colon = strchr(field + strlen(key) + 2, ':');
        if (!colon || colon >= dev_end) return -1;
        vstart = colon + 1;
        while (*vstart && vstart < dev_end && isspace((unsigned char)*vstart)) vstart++;
        if (*vstart != '"') return -1;
        vend = vstart + 1;
        while (*vend && vend < dev_end) {
            if (*vend == '\\' && vend[1]) vend += 2;
            else if (*vend == '"') break;
            else vend++;
        }
        if (*vend != '"') return -1;
        escaped = json_escape_alloc(value);
        if (!escaped) return -1;
        if (replace_span(pdata, plen, (size_t)(vstart - raw), (size_t)(vend + 1 - raw), escaped) != 0) {
            free(escaped);
            return -1;
        }
        free(escaped);
        return 0;
    }
    return -1;
}

static int harmony_device_type_id(const char *type) {
    if (strcasecmp(type, "Amplifier") == 0) return 19;
    if (strcasecmp(type, "Television") == 0 || strcasecmp(type, "TV") == 0) return 2;
    if (strcasecmp(type, "Media Player") == 0) return 22;
    if (strcasecmp(type, "Game Console") == 0) return 32;
    if (strcasecmp(type, "HomeAppliance") == 0 || strcasecmp(type, "Home Appliance") == 0) return 44;
    return 44;
}

static int create_ir_device_ex(const char *name, const char *manufacturer, const char *model, const char *type, char *msg, size_t msglen, char *created_id, size_t created_id_len) {
    char *en = NULL, *em = NULL, *emo = NULL, *et = NULL, *item = NULL;
    long id, max_device_id = 0;
    int dtype;
    if (!safe_label(name) || !safe_label(manufacturer) || !safe_label(model) || !safe_label(type)) {
        snprintf(msg, msglen, "Device fields cannot be empty or contain control characters.");
        return -1;
    }
    scan_ir_resource_stats(NULL, NULL, &max_device_id, NULL);
    id = max_device_id + 1;
    if (id < 90000000) id = 90000000 + (long)(time(NULL) % 9000000);
    dtype = harmony_device_type_id(type);
    en = json_escape_alloc(name);
    em = json_escape_alloc(manufacturer);
    emo = json_escape_alloc(model);
    et = json_escape_alloc(type);
    item = (char *)malloc(4096);
    if (!en || !em || !emo || !et || !item) goto fail;
    snprintf(item, 4096,
        "{\"Device\":{\"DongleIndex\":0,\"InterDeviceDelay\":500,\"HoldInterKeyDelay\":100,\"DeviceType\":%d,"
        "\"RegisterSection\":null,\"ContentProfileKey\":%ld,\"DeviceOrder\":0,\"DeviceProfileUri\":\"\","
        "\"SetupState\":1,\"DeviceSearchType\":-1,\"GlobalDeviceVersionId-\":0,\"DeviceTypeDisplayName\":%s,"
        "\"FriendlyName\":null,\"Transport\":1,\"PressMinRepeats\":3,\"PrivateAddType\":1,\"RegionalCharset\":null,"
        "\"Tokens\":null,\"BTAddress\":null,\"DongleRFID\":0,\"AutoDetectedDevice\":null,\"GlobalLanguageVersionId-\":0,"
        "\"ParentDeviceId\":null,\"DecodedEdid\":null,\"DefaultPressMinRepeats\":3,\"ParentDeviceModel\":\"\","
        "\"RenewSection\":null,\"IsMultiCode\":false,\"GroupName\":null,\"DefaultInterDeviceDelay\":0,\"ParentDevice-\":0,"
        "\"DeviceAddedDate\":\"/Date(%ld000+0000)/\",\"ParentDeviceManufacturer\":%s,\"AppLaunchConfigs\":null,"
        "\"PictureId\":null,\"IsKeyboardAssociated\":false,\"IsScartCableSupported\":false,\"Manufacturer\":%s,"
        "\"Icon\":%d,\"Id-\":%ld,\"IsInterKeyDelayOptimized\":false,\"SuggestedDisplay\":\"DEFAULT\",\"ControlPort\":7,"
        "\"EncodedEdid\":null,\"InterKeyDelay\":300,\"DeviceClassification\":0,\"DeviceCapabilitiesWithPriority\":[],"
        "\"CopiedDeviceSource\":-1,\"State\":1,\"HoldInterDeviceDelay\":0,\"Name\":%s,\"Model\":%s,"
        "\"ActivityIds\":null,\"Characterization\":0,\"HoldMinRepeats\":-1,\"DefaultInterKeyDelay\":0},"
        "\"Commands\":[],\"DeviceFeatures\":[]}",
        dtype, id, et, (long)time(NULL), em, em, dtype, id, en, emo);
    backup_resources();
    if (append_top_array_item(DEVICE_LIST, "\"DevicesWithFeatures\"", item) != 0) goto fail;
    request_resource_reload();
    if (created_id && created_id_len) snprintf(created_id, created_id_len, "%ld", id);
    snprintf(msg, msglen, "Created IR device %s (%ld).", name, id);
    free(en); free(em); free(emo); free(et); free(item);
    return 0;
fail:
    free(en); free(em); free(emo); free(et); free(item);
    snprintf(msg, msglen, "Failed to create IR device.");
    return -1;
}

static int create_ir_device(const char *name, const char *manufacturer, const char *model, const char *type, char *msg, size_t msglen) {
    return create_ir_device_ex(name, manufacturer, model, type, msg, msglen, NULL, 0);
}

static int ensure_lab_target_device(char *device_id, size_t device_id_len, int *created, char *msg, size_t msglen) {
    const char *name = "Temporary IR Test";
    if (created) *created = 0;
    if (find_ir_device_by_name(name, device_id, device_id_len) == 0) {
        snprintf(msg, msglen, "Using existing %s (%s).", name, device_id);
        return 0;
    }
    if (create_ir_device_ex(name, "Local", "Command Sweep", "HomeAppliance", msg, msglen, device_id, device_id_len) == 0) {
        if (created) *created = 1;
        return 0;
    }
    return -1;
}

static int update_ir_device(const char *device_id, const char *name, const char *manufacturer, const char *model, const char *type, char *msg, size_t msglen) {
    char *raw;
    size_t len;
    if (!safe_label(device_id) || !safe_label(name) || !safe_label(manufacturer) || !safe_label(model) || !safe_label(type)) {
        snprintf(msg, msglen, "Device fields cannot be empty or contain control characters.");
        return -1;
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (!raw) {
        snprintf(msg, msglen, "Failed to read DeviceList.");
        return -1;
    }
    backup_resources();
    if (update_device_string_field(&raw, &len, device_id, "Name", name) != 0 ||
        update_device_string_field(&raw, &len, device_id, "Manufacturer", manufacturer) != 0 ||
        update_device_string_field(&raw, &len, device_id, "Model", model) != 0 ||
        update_device_string_field(&raw, &len, device_id, "DeviceTypeDisplayName", type) != 0) {
        free(raw);
        snprintf(msg, msglen, "Failed to update device %s.", device_id);
        return -1;
    }
    if (write_file_atomic(DEVICE_LIST, raw, len) != 0) {
        free(raw);
        snprintf(msg, msglen, "Failed to save DeviceList.");
        return -1;
    }
    free(raw);
    request_resource_reload();
    snprintf(msg, msglen, "Updated device %s.", device_id);
    return 0;
}

static int build_nec_keycode(const char *hex, int protocol_id, char *out, size_t outlen) {
    const char *p = hex;
    char clean[16];
    int n = 0;
    unsigned long value;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    while (*p && n < 8) {
        if (!isxdigit((unsigned char)*p)) return -1;
        clean[n++] = *p++;
    }
    if (*p || n == 0 || n > 8) return -1;
    clean[n] = 0;
    value = strtoul(clean, NULL, 16);
    if (protocol_id == 679) {
        snprintf(out, outlen, "G:MemorexO1 32 Bit:()(0x%08lX)():3", value & 0xffffffffUL);
    } else {
        snprintf(out, outlen, "G:Toshiba 32 Bit:(0x%08lX)(Repeat)():3", value & 0xffffffffUL);
    }
    return 0;
}

static int extract_harmony_keycode(const char *src, char *out, size_t outlen) {
    const char *p;
    size_t n = 0;
    if (!src || !outlen) return 0;
    p = strstr(src, "G:");
    if (!p) return 0;
    while (p[n] && p[n] != '"' && p[n] != '\'' && p[n] != '<' && p[n] != '>' &&
           p[n] != '\r' && p[n] != '\n' && n + 1 < outlen) {
        n++;
    }
    while (n && (isspace((unsigned char)p[n - 1]) || p[n - 1] == ',')) n--;
    if (n < 4) return 0;
    memcpy(out, p, n);
    out[n] = 0;
    return 1;
}

static int clean_hex_token(const char *src, char *out, size_t outlen) {
    const char *p;
    size_t n = 0;
    if (!src || !outlen) return 0;
    while (*src && isspace((unsigned char)*src)) src++;
    p = src;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    while (isxdigit((unsigned char)p[n]) && n < 8 && n + 1 < outlen) n++;
    if (n == 0 || n > 8) return 0;
    if (isxdigit((unsigned char)p[n])) return 0;
    while (p[n] && isspace((unsigned char)p[n])) n++;
    if (p[n]) return 0;
    p = src;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    n = 0;
    while (isxdigit((unsigned char)p[n]) && n < 8 && n + 1 < outlen) {
        out[n] = (char)toupper((unsigned char)p[n]);
        n++;
    }
    out[n] = 0;
    return 1;
}

static int extract_nec_hex(const char *src, char *out, size_t outlen) {
    const char *p;
    int hinted;
    if (!src || !outlen) return 0;
    if (clean_hex_token(src, out, outlen)) return 1;
    for (p = src; *p; p++) {
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            size_t i;
            p += 2;
            for (i = 0; i < 8 && isxdigit((unsigned char)p[i]); i++) {
                if (i + 1 < outlen) out[i] = (char)toupper((unsigned char)p[i]);
            }
            if (i == 8 && !isxdigit((unsigned char)p[i])) {
                out[8] = 0;
                return 1;
            }
            p--;
        }
    }
    hinted = contains_ci(src, "nec") || contains_ci(src, "samsung") ||
             contains_ci(src, "toshiba") || contains_ci(src, "memorex") ||
             contains_ci(src, "protocol") || contains_ci(src, "keycode");
    if (!hinted) return 0;
    for (p = src; *p; p++) {
        size_t i;
        if (isxdigit((unsigned char)*p) && (p == src || !isxdigit((unsigned char)p[-1]))) {
            for (i = 0; i < 8 && isxdigit((unsigned char)p[i]); i++) {
                if (i + 1 < outlen) out[i] = (char)toupper((unsigned char)p[i]);
            }
            if (i == 8 && !isxdigit((unsigned char)p[i])) {
                out[8] = 0;
                return 1;
            }
        }
    }
    return 0;
}

/* The Id- of the protocol whose own (top-level) Name is `name`: a segment
 * inside another protocol can carry the same name. */
static int protocol_id_in_list(const char *raw, const char *name) {
    const char *arr, *arr_end, *p;
    if (!raw || !name || !name[0] || strchr(name, '"') || strchr(name, '\\')) return -1;
    arr = strstr(raw, "\"Protocols\"");
    arr = arr ? strchr(arr, '[') : NULL;
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) return -1;
    p = arr + 1;
    while (p < arr_end) {
        const char *end, *nval, *ival;
        char pname[128];
        long id = -1;
        while (p < arr_end && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= arr_end || *p != '{') break;
        end = find_matching_json(p, '{', '}');
        if (!end || end >= arr_end) break;
        nval = find_top_level_key(p, end, "Name");
        if (nval && json_parse_string_val(nval, end, pname, sizeof(pname)) && strcmp(pname, name) == 0) {
            ival = find_top_level_key(p, end, "Id-");
            if (ival && json_parse_strict_long(ival, end, &id) && id > 0) return (int)id;
            return -1;
        }
        p = end + 1;
    }
    return -1;
}

/* A ProtocolList read once per import (bulk_import_irdb_commands /
 * bulk_import_catalog_commands), so a thousand KeyCodes don't read the
 * file a thousand times. */
static char *protocol_list_cache = NULL;

/* The ProtocolList Id- of the protocol named `name`, or -1.  The built-in
 * protocols the hub can add itself (ensure_builtin_protocol_for_id) count
 * as present. */
static int protocol_id_for_name(const char *name) {
    char *raw;
    int id, bidx;
    if (!name || !name[0]) return -1;
    if (protocol_list_cache) {
        id = protocol_id_in_list(protocol_list_cache, name);
    } else {
        raw = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
        id = protocol_id_in_list(raw, name);
        free(raw);
    }
    if (id > 0) return id;
    bidx = builtin_protocol_index_by_name(name);
    if (bidx >= 0) return BUILTIN_PROTOCOLS[bidx].id;
    return -1;
}

/* Extract `<protocol name>` from a Harmony KeyCode `"G:<protocol name>:..."`. */
static int extract_keycode_protocol_name(const char *keycode, char *out, size_t outlen) {
    const char *colon;
    size_t n;
    if (!keycode || strncmp(keycode, "G:", 2) != 0 || !out || !outlen) return 0;
    colon = strchr(keycode + 2, ':');
    if (!colon) return 0;
    n = (size_t)(colon - (keycode + 2));
    if (n == 0 || n >= outlen) return 0;
    memcpy(out, keycode + 2, n);
    out[n] = 0;
    return 1;
}

/* The protocol a KeyCode ("G:<protocol name>:...") is written for, or -1. */
static int keycode_protocol_id(const char *keycode) {
    char name[128];
    if (!extract_keycode_protocol_name(keycode, name, sizeof(name))) return -1;
    return protocol_id_for_name(name);
}

/* The protocol to store a KeyCode with: the one its G:<name>: names, which
 * the hub must have; `fallback` for a code without that prefix.  -1 (with
 * msg) when the named protocol isn't on this hub: stamping another one
 * would send the wrong signal. */
static int keycode_storage_protocol(const char *code, int fallback, char *msg, size_t msglen) {
    int id;
    if (!code || strncmp(code, "G:", 2) != 0) return fallback;
    id = keycode_protocol_id(code);
    if (id <= 0) snprintf(msg, msglen, "This KeyCode is for an IR protocol the hub doesn't have.");
    return id > 0 ? id : -1;
}

static int infer_capture_protocol(const char *raw_code, const char *keycode) {
    int id = keycode_protocol_id(keycode);
    if (id > 0) return id;
    if (contains_ci(keycode, "MemorexO1") || contains_ci(raw_code, "MemorexO1")) return 679;
    return 2;
}

static void analyze_capture_storage(const char *raw_code, const char *keycode_in, const char *nec_in, const char *protocol_text, char *mode_out, size_t mode_len, char *keycode_out, size_t keycode_len, char *nec_out, size_t nec_len, int *protocol_id_out, char *summary, size_t summary_len) {
    int protocol_id = protocol_text && protocol_text[0] ? atoi(protocol_text) : 2;
    if (protocol_id <= 0) protocol_id = 2;
    if (mode_out && mode_len) mode_out[0] = 0;
    if (keycode_out && keycode_len) keycode_out[0] = 0;
    if (nec_out && nec_len) nec_out[0] = 0;
    if (summary && summary_len) summary[0] = 0;
    if (extract_harmony_keycode(keycode_in, keycode_out, keycode_len) ||
        extract_harmony_keycode(raw_code, keycode_out, keycode_len)) {
        protocol_id = infer_capture_protocol(raw_code, keycode_out);
        copy_text(mode_out, mode_len, "keycode");
        copy_text(summary, summary_len, "Decoded Harmony KeyCode; storing compact protocol/keycode data.");
    } else if (extract_nec_hex(nec_in, nec_out, nec_len) ||
               extract_nec_hex(raw_code, nec_out, nec_len)) {
        /* A NEC value is always built as a Toshiba (or MemorexO1) KeyCode. */
        protocol_id = contains_ci(raw_code, "MemorexO1") ? 679 : 2;
        copy_text(mode_out, mode_len, "nec");
        if (build_nec_keycode(nec_out, protocol_id, keycode_out, keycode_len) == 0) {
            copy_text(summary, summary_len, "Decoded NEC-style 32-bit value; storing as compact Harmony KeyCode.");
        } else {
            copy_text(summary, summary_len, "Decoded a hex value, but it was not valid for compact storage.");
        }
    } else if (capture_reply_is_empty(raw_code)) {
        /* No usable signal: blank, the hub's no-payload wording, or the
         * timing-less {"cmd":"ir.cap",...} status envelope the websocket
         * path leaves behind (it drops hal's binary timing tail). */
        copy_text(mode_out, mode_len, "");
        copy_text(summary, summary_len, "No IR signal was captured; nothing was stored.");
    } else {
        copy_text(mode_out, mode_len, "raw");
        copy_text(summary, summary_len, "No supported protocol signature found; storing raw timing data.");
    }
    if (protocol_id_out) *protocol_id_out = protocol_id;
}

static unsigned int reverse8(unsigned int v) {
    v = ((v & 0xf0) >> 4) | ((v & 0x0f) << 4);
    v = ((v & 0xcc) >> 2) | ((v & 0x33) << 2);
    v = ((v & 0xaa) >> 1) | ((v & 0x55) << 1);
    return v & 0xff;
}

/* An IRDB row as a KeyCode on the Toshiba 32 Bit protocol (2): only NEC,
 * NEC1, NEC1-f16 and NEC2 have that frame.  NECx and Samsung32 (4.5 ms
 * leader) and Pioneer (40 kHz) don't, so they return -1; the web app sends
 * those as Raw (ir-encode.js). */
static int build_irdb_nec_keycode(const char *protocol, const char *device, const char *subdevice, const char *function, char *out, size_t outlen) {
    unsigned long d, s, fn, inv;
    unsigned long value;
    int nec2 = strcasecmp(protocol, "NEC2") == 0;
    if (!nec2 && strcasecmp(protocol, "NEC") != 0 && strcasecmp(protocol, "NEC1") != 0 &&
        strcasecmp(protocol, "NEC1-f16") != 0) return -1;
    d = strtoul(device, NULL, 10);
    s = (!subdevice[0] || strcmp(subdevice, "-1") == 0) ? (d ^ 0xff) : strtoul(subdevice, NULL, 10);
    fn = strtoul(function, NULL, 10);
    if (d > 255 || s > 255 || fn > 255) return -1;
    inv = (~fn) & 0xff;
    value = (reverse8((unsigned int)d) << 24) |
            (reverse8((unsigned int)s) << 16) |
            (reverse8((unsigned int)fn) << 8) |
            reverse8((unsigned int)inv);
    if (nec2) {
        /* NEC2 repeats the whole frame, not NEC1's short repeat. */
        snprintf(out, outlen, "G:Toshiba 32 Bit:(0x%08lX)(0x%08lX)():3", value & 0xffffffffUL, value & 0xffffffffUL);
    } else {
        snprintf(out, outlen, "G:Toshiba 32 Bit:(0x%08lX)(Repeat)():3", value & 0xffffffffUL);
    }
    return 0;
}

static char *build_ir_command_json(long id, const char *name, const char *mode, int protocol_id, const char *code, const char *raw_code) {
    char *ename = NULL, *ecode = NULL, *eraw = NULL, *cmd = NULL;
    size_t cap;
    ename = json_escape_alloc(name);
    ecode = json_escape_alloc(code);
    eraw = json_escape_alloc(raw_code);
    cap = (ename ? strlen(ename) : 0) + (ecode ? strlen(ecode) : 0) + (eraw ? strlen(eraw) : 0) + 1024;
    if (cap < 2048) cap = 2048;
    cmd = (char *)malloc(cap);
    if (!ename || !ecode || !eraw || !cmd) goto fail;
    if (strcmp(mode, "raw") == 0) {
        snprintf(cmd, cap,
            "{\"Raw\":%s,\"Id-\":%ld,\"KeyCode\":\"\",\"DateTaught\":\"/Date(%ld000+0000)/\","
            "\"FunctionId\":null,\"Parameters\":null,\"Name\":%s,\"FunctionGroupId\":0,\"TransportType\":1,"
            "\"ProtocolId\":null,\"CommandTypeId\":\"\",\"IsLearned\":true}",
            eraw, id, (long)time(NULL), ename);
    } else {
        snprintf(cmd, cap,
            "{\"Raw\":null,\"Id-\":%ld,\"KeyCode\":%s,\"DateTaught\":\"/Date(%ld000+0000)/\","
            "\"FunctionId\":null,\"Parameters\":null,\"Name\":%s,\"FunctionGroupId\":0,\"TransportType\":1,"
            "\"ProtocolId\":%d,\"CommandTypeId\":\"\",\"IsLearned\":true}",
            id, ecode, (long)time(NULL), ename, protocol_id);
    }
    free(ename); free(ecode); free(eraw);
    return cmd;
fail:
    free(ename); free(ecode); free(eraw); free(cmd);
    return NULL;
}

static int find_ir_command_span(const char *raw, const char *device_id, const char *command_name, const char **obj, const char **obj_end) {
    const char *arr, *arr_end, *cpos;
    if (find_device_command_array(raw, device_id, &arr, &arr_end) != 0) return -1;
    cpos = arr + 1;
    while ((cpos = strchr(cpos, '{')) != NULL && cpos < arr_end) {
        char name[128];
        const char *end = find_matching_json(cpos, '{', '}');
        if (!end || end > arr_end) break;
        json_string_range(cpos, end, "Name", name, sizeof(name));
        if (strcmp(name, command_name) == 0) {
            if (obj) *obj = cpos;
            if (obj_end) *obj_end = end;
            return 0;
        }
        cpos = end + 1;
    }
    return -1;
}

/* Home Assistant devices: the hub's melodious-ha- tag (codexactivity
 * CommitHaDevices), or a Home Assistant manufacturer on a device the other
 * melodious writers don't own. Must match isHaDevice() in the web app
 * (remote-model.js) and HubDevice.isHomeAssistant on Android. Transport
 * says nothing: every IP device has 64. */
static int device_is_home_assistant_in_raw(const char *raw, const char *device_id) {
    const char *p = raw;
    char *end = NULL;
    long want_id;
    if (!raw || !device_id || !device_id[0]) return 0;
    want_id = strtol(device_id, &end, 10);
    if (want_id <= 0 || !end || *end) return 0;
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        long id;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        if (id == want_id) {
            char auto_id[128] = "";
            char manufacturer[256] = "";
            const char *auto_key, *colon;
            int other_owner;
            (void)json_string_range(dev_obj, dev_end, "Manufacturer", manufacturer, sizeof(manufacturer));
            auto_key = find_key_range(dev_obj, dev_end, "AutoDetectedDevice");
            if (auto_key) {
                colon = strchr(auto_key + strlen("AutoDetectedDevice") + 2, ':');
                if (colon && colon < dev_end) {
                    const char *v = colon + 1;
                    while (v < dev_end && isspace((unsigned char)*v)) v++;
                    if (v < dev_end && *v == '{') {
                        const char *auto_end = find_matching_json(v, '{', '}');
                        if (auto_end && auto_end <= dev_end) {
                            (void)json_string_range(v, auto_end, "Id", auto_id, sizeof(auto_id));
                        }
                    }
                }
            }
            other_owner = strncmp(auto_id, "melodious-androidtv-", sizeof("melodious-androidtv-") - 1) == 0 ||
                strncmp(auto_id, "melodious-switch2-", sizeof("melodious-switch2-") - 1) == 0 ||
                strncmp(auto_id, "melodious-webos-", sizeof("melodious-webos-") - 1) == 0 ||
                strncmp(auto_id, "melodious-bt-", sizeof("melodious-bt-") - 1) == 0;
            if (strncmp(auto_id, "melodious-ha-", sizeof("melodious-ha-") - 1) == 0) return 1;
            if (!other_owner && contains_ci(manufacturer, "home assistant")) return 1;
            return 0;
        }
        p = dev_end + 1;
    }
    return 0;
}

/* Whether the engine sends this command as IR: Command.TransportType is the
 * Device.Transport bitmask (1 IR, 32 Bluetooth, 64 IP). Missing or null is IR,
 * as for the devices the hub creates; anything without the IR bit is not. */
static int command_sent_as_ir(const char *obj, const char *obj_end) {
    const char *p = find_key_range(obj, obj_end, "TransportType");
    char *end;
    long v;
    if (!p) return 1;
    p = strchr(p + strlen("\"TransportType\""), ':');
    if (!p || p >= obj_end) return 1;
    p++;
    while (p < obj_end && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "null", 4) == 0) return 1;
    if (!isdigit((unsigned char)*p)) return 1;
    v = strtol(p, &end, 10);
    return v <= 0 || (v & 1) != 0;
}

static int update_ir_command(const char *device_id, const char *old_name, const char *new_name, const char *mode, const char *protocol_text, const char *nec, const char *keycode, const char *raw_code, char *msg, size_t msglen) {
    char *raw;
    const char *arr, *arr_end, *obj, *obj_end;
    size_t len;
    long id;
    int protocol_id = atoi(protocol_text);
    char effective_mode[16];
    char code[512];
    char *cmd = NULL;
    if (!safe_label(device_id) || !safe_label(old_name) || !safe_label(new_name)) {
        snprintf(msg, msglen, "Device, current command name, and new command name are required.");
        return -1;
    }
    if (protocol_id <= 0) protocol_id = 2;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    if (raw && device_is_home_assistant_in_raw(raw, device_id)) {
        free(raw);
        snprintf(msg, msglen, "Commands for this device come from Home Assistant. Rename them there.");
        return -2;
    }
    if (!raw || find_device_command_array(raw, device_id, &arr, &arr_end) != 0 ||
        find_ir_command_span(raw, device_id, old_name, &obj, &obj_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Command %s was not found on device %s.", old_name, device_id);
        return -1;
    }
    if (strcmp(old_name, new_name) != 0 && command_array_has_name(arr, arr_end, new_name)) {
        free(raw);
        snprintf(msg, msglen, "Command %s already exists on device %s.", new_name, device_id);
        return -1;
    }
    /* A command the engine sends over the network or Bluetooth (a Roku's,
     * TransportType 64) has no IR code: rebuilding it here would store it as
     * an IR command and drop its network parameters (#324). Deleting it and
     * adding an IR code stays possible, on purpose. */
    if (!command_sent_as_ir(obj, obj_end)) {
        free(raw);
        snprintf(msg, msglen, "Command %s is sent over the network, not as IR, so it has no IR code to edit. "
                 "Delete it and learn or import an IR code to replace it.", old_name);
        return -1;
    }
    id = json_long_range(obj, obj_end, "Id-", 0);
    if (id <= 0) id = 39000000 + (long)(time(NULL) % 9000000);
    copy_text(effective_mode, sizeof(effective_mode), mode && mode[0] ? mode : "keycode");
    code[0] = 0;
    if (strcmp(effective_mode, "raw") == 0) {
        if (!raw_code[0]) {
            free(raw);
            snprintf(msg, msglen, "Raw command data is required.");
            return -1;
        }
        if (!is_harmony_raw(raw_code)) {
            free(raw);
            snprintf(msg, msglen, "That is not IR timing data, so it was not stored.");
            return -1;
        }
    } else if (strcmp(effective_mode, "nec") == 0) {
        if (build_nec_keycode(nec, protocol_id, code, sizeof(code)) != 0) {
            free(raw);
            snprintf(msg, msglen, "NEC value must be 1-8 hex digits.");
            return -1;
        }
    } else {
        copy_text(effective_mode, sizeof(effective_mode), "keycode");
        if (!keycode[0]) {
            free(raw);
            snprintf(msg, msglen, "Harmony compact code is required.");
            return -1;
        }
        copy_text(code, sizeof(code), keycode);
    }
    if (strcmp(effective_mode, "raw") != 0 &&
        (protocol_id = keycode_storage_protocol(code, protocol_id, msg, msglen)) < 0) {
        free(raw);
        return -1;
    }
    cmd = build_ir_command_json(id, new_name, effective_mode, protocol_id, code, raw_code);
    if (!cmd) {
        free(raw);
        snprintf(msg, msglen, "Failed to build updated command.");
        return -1;
    }
    backup_resources();
    if (strcmp(effective_mode, "raw") != 0 && ensure_builtin_protocol_for_id(protocol_id) != 0) {
        free(raw);
        free(cmd);
        snprintf(msg, msglen, "Failed to ensure IR protocol %d.", protocol_id);
        return -1;
    }
    if (replace_span(&raw, &len, (size_t)(obj - raw), (size_t)(obj_end + 1 - raw), cmd) != 0 ||
        write_file_atomic(DEVICE_LIST, raw, len) != 0) {
        free(raw);
        free(cmd);
        snprintf(msg, msglen, "Failed to save updated command %s.", new_name);
        return -1;
    }
    free(raw);
    free(cmd);
    request_resource_reload();
    snprintf(msg, msglen, "Updated command %s on device %s.", new_name, device_id);
    return 0;
}

static int add_ir_command(const char *device_id, const char *name, const char *mode, const char *protocol_text, const char *nec, const char *keycode, const char *raw_code, char *msg, size_t msglen) {
    char *raw;
    const char *arr, *arr_end;
    long id, max_command_id = 0;
    int protocol_id = atoi(protocol_text);
    int existing_commands = 0;
    char effective_mode[16];
    char effective_keycode[512];
    char effective_nec[64];
    char storage_note[160];
    char code[512];
    char *cmd = NULL;
    int auto_mode;
    if (!safe_label(device_id) || !safe_label(name)) {
        snprintf(msg, msglen, "Device and command name are required.");
        return -1;
    }
    if (protocol_id <= 0) protocol_id = 2;
    copy_text(effective_mode, sizeof(effective_mode), mode && mode[0] ? mode : "auto");
    copy_text(effective_keycode, sizeof(effective_keycode), keycode);
    copy_text(effective_nec, sizeof(effective_nec), nec);
    auto_mode = strcmp(effective_mode, "auto") == 0;
    if (auto_mode) {
        analyze_capture_storage(raw_code, keycode, nec, protocol_text, effective_mode, sizeof(effective_mode), effective_keycode, sizeof(effective_keycode), effective_nec, sizeof(effective_nec), &protocol_id, storage_note, sizeof(storage_note));
        if (!effective_mode[0]) {
            snprintf(msg, msglen, "No IR signal was captured; hold the remote closer and try again.");
            return -1;
        }
    }
    code[0] = 0;
    if (strcmp(effective_mode, "raw") == 0) {
        if (!raw_code[0]) {
            snprintf(msg, msglen, "Raw command data is required.");
            return -1;
        }
        if (!is_harmony_raw(raw_code)) {
            snprintf(msg, msglen, "That is not IR timing data, so it was not stored.");
            return -1;
        }
    } else if (strcmp(effective_mode, "keycode") == 0) {
        if (!effective_keycode[0]) {
            snprintf(msg, msglen, "KeyCode is required.");
            return -1;
        }
        strncpy(code, effective_keycode, sizeof(code) - 1);
        code[sizeof(code) - 1] = 0;
    } else {
        if (build_nec_keycode(effective_nec, protocol_id, code, sizeof(code)) != 0) {
            snprintf(msg, msglen, "NEC value must be 1-8 hex digits.");
            return -1;
        }
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    if (!raw || find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Device %s not found.", device_id);
        return -1;
    }
    scan_ir_resource_stats_from_raw(raw, NULL, NULL, NULL, &max_command_id);
    scan_command_array(arr, arr_end, &existing_commands, NULL);
    if (existing_commands >= MAX_IR_STORED_COMMANDS) {
        free(raw);
        snprintf(msg, msglen, "Device %s already has the local storage limit of %d commands.", device_id, MAX_IR_STORED_COMMANDS);
        return -1;
    }
    if (command_array_has_name(arr, arr_end, name)) {
        free(raw);
        snprintf(msg, msglen, "Command %s already exists on device %s.", name, device_id);
        return -1;
    }
    free(raw);
    if (strcmp(effective_mode, "raw") != 0 &&
        (protocol_id = keycode_storage_protocol(code, protocol_id, msg, msglen)) < 0) {
        return -1;
    }
    id = max_command_id + 1;
    if (id < 39000000) id = 39000000 + (long)(time(NULL) % 9000000);
    cmd = build_ir_command_json(id, name, effective_mode, protocol_id, code, raw_code);
    if (!cmd) goto fail;
    backup_resources();
    if (strcmp(effective_mode, "raw") != 0 && ensure_builtin_protocol_for_id(protocol_id) != 0) {
        snprintf(msg, msglen, "Failed to ensure IR protocol %d.", protocol_id);
        goto fail;
    }
    if (append_command_to_device(device_id, cmd) != 0) goto fail;
    request_resource_reload();
    if (auto_mode && storage_note[0]) snprintf(msg, msglen, "Saved command %s on device %s. %s", name, device_id, storage_note);
    else snprintf(msg, msglen, "Saved command %s on device %s.", name, device_id);
    free(cmd);
    return 0;
fail:
    free(cmd);
    if (!msg[0]) snprintf(msg, msglen, "Failed to save IR command.");
    return -1;
}

static int split_fields(char *line, char sep, char **fields, int max_fields) {
    int count = 0;
    char *p = line;
    while (count < max_fields) {
        fields[count++] = p;
        p = strchr(p, sep);
        if (!p) break;
        *p++ = 0;
    }
    return count;
}

static int safe_raw_import_value(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 4096) return 0;
    while (*p) {
        if (*p < 32 || *p == 127) return 0;
        p++;
    }
    return 1;
}

static int append_text(char **buf, size_t *len, size_t *cap, const char *text, int comma) {
    size_t n = strlen(text);
    size_t need = *len + n + (comma ? 1 : 0) + 1;
    char *next;
    if (need > *cap) {
        size_t newcap = *cap ? *cap : 4096;
        while (newcap < need) newcap *= 2;
        next = (char *)realloc(*buf, newcap);
        if (!next) return -1;
        *buf = next;
        *cap = newcap;
    }
    if (comma) (*buf)[(*len)++] = ',';
    memcpy(*buf + *len, text, n);
    *len += n;
    (*buf)[*len] = 0;
    return 0;
}

static void format_irdb_import_result(char *msg, size_t msglen, int submitted, int imported, int skipped_existing, int rejected) {
    if (imported > 0) {
        snprintf(msg, msglen, "Submitted: %d  Imported: %d  Skipped existing: %d  Rejected: %d",
            submitted, imported, skipped_existing, rejected);
    } else if (submitted <= 0) {
        snprintf(msg, msglen, "IRDB import payload was empty.");
    } else if (skipped_existing > 0 && rejected == 0) {
        snprintf(msg, msglen, "All submitted names already exist. Submitted: %d  Imported: 0  Skipped existing: %d  Rejected: 0",
            submitted, skipped_existing);
    } else if (skipped_existing == 0 && rejected > 0) {
        snprintf(msg, msglen, "Backend rejected malformed/raw commands. Submitted: %d  Imported: 0  Skipped existing: 0  Rejected: %d",
            submitted, rejected);
    } else {
        snprintf(msg, msglen, "No supported new IRDB commands were selected. Submitted: %d  Imported: 0  Skipped existing: %d  Rejected: %d",
            submitted, skipped_existing, rejected);
    }
}

/* Add `name` to a ", "-separated list once; a name that doesn't fit is
 * dropped rather than cut in half. */
static void add_missing_protocol_name(char *list, size_t listlen, const char *name) {
    size_t have = strlen(list), n = strlen(name);
    const char *p = list;
    while ((p = strstr(p, name)) != NULL) {
        if ((p == list || (p >= list + 2 && p[-2] == ',' && p[-1] == ' ')) &&
            (p[n] == 0 || p[n] == ',')) return;
        p += n;
    }
    if (have + (have ? 2 : 0) + n + 1 > listlen) return;
    if (have) { memcpy(list + have, ", ", 2); have += 2; }
    memcpy(list + have, name, n + 1);
}

/* A catalog import where some KeyCodes name a protocol this hub has no
 * record for (not on the hub, not built in, not validly bundled): say
 * which, rather than "malformed/raw". Current exporters bundle the
 * protocol with the device, so the fix is a fresh download. */
static void format_catalog_missing_protocol_result(char *msg, size_t msglen, const char *names,
                                                   int submitted, int imported, int skipped_existing, int rejected) {
    if (imported > 0) {
        snprintf(msg, msglen, "Submitted: %d  Imported: %d  Skipped existing: %d  Rejected: %d. "
            "Not imported: commands for %s, an IR protocol this hub doesn't have.",
            submitted, imported, skipped_existing, rejected, names[0] ? names : "an unknown protocol");
    } else {
        snprintf(msg, msglen, "This hub doesn't have the IR protocol %s that these commands need, so nothing was imported. "
            "Download the device from the Logitech catalog again with the current Melodious app; the protocol comes with it. "
            "Submitted: %d  Imported: 0  Skipped existing: %d  Rejected: %d",
            names[0] ? names : "(unnamed)", submitted, skipped_existing, rejected);
    }
}

static int bulk_import_irdb_commands(const char *device_id, char *payload, char *msg, size_t msglen) {
    char *line, *save, *joined = NULL, *raw, *out;
    const char *arr, *arr_end, *scan;
    size_t joined_len = 0, joined_cap = 0, raw_len, prefix_len, suffix_len, out_len;
    long next_id, max_command_id = 0;
    int imported = 0, empty = 1, remaining, submitted = 0, skipped_existing = 0, existing_commands = 0, rejected = 0;
    int used_builtin[BUILTIN_PROTOCOL_COUNT];
    memset(used_builtin, 0, sizeof(used_builtin));
    if (!safe_label(device_id)) {
        snprintf(msg, msglen, "Invalid device for IRDB import.");
        return -1;
    }
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &raw_len);
    if (!raw || find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Failed to locate device command list.");
        return -1;
    }
    scan_ir_resource_stats_from_raw(raw, NULL, NULL, NULL, &max_command_id);
    scan_command_array(arr, arr_end, &existing_commands, NULL);
    remaining = MAX_IR_STORED_COMMANDS - existing_commands;
    if (remaining <= 0) {
        free(raw);
        snprintf(msg, msglen, "Device %s already has the local storage limit of %d commands.", device_id, MAX_IR_STORED_COMMANDS);
        return -1;
    }
    next_id = max_command_id + 1;
    if (next_id < 39000000) next_id = 39000000 + (long)(time(NULL) % 9000000);
    protocol_list_cache = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    line = strtok_r(payload, "\n", &save);
    while (line) {
        char *fields[8], *name = NULL, *mode = "keycode", *keycode = NULL, *raw_code = NULL;
        char generated[512], why[96];
        char *cmd_json;
        int field_count, protocol_id = 0;
        line = trim_in_place(line);
        if (!line[0]) {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        if (strchr(line, '|')) {
            field_count = split_fields(line, '|', fields, 8);
            if (field_count >= 2) {
                name = trim_in_place(fields[0]);
                if (field_count >= 3) {
                    mode = trim_in_place(fields[1]);
                    if (strcasecmp(mode, "raw") == 0) {
                        raw_code = trim_in_place(fields[2]);
                    } else if (strcasecmp(mode, "keycode") == 0) {
                        keycode = trim_in_place(fields[2]);
                    } else {
                        keycode = trim_in_place(fields[1]);
                        mode = "keycode";
                    }
                } else {
                    keycode = trim_in_place(fields[1]);
                }
            }
        } else {
            field_count = split_fields(line, ',', fields, 8);
            if (field_count >= 5 && strcasecmp(trim_in_place(fields[0]), "functionname") != 0) {
                name = trim_in_place(fields[0]);
                if (build_irdb_nec_keycode(trim_in_place(fields[1]), trim_in_place(fields[2]), trim_in_place(fields[3]), trim_in_place(fields[4]), generated, sizeof(generated)) == 0) {
                    keycode = generated;
                }
            }
        }
        if (!name || !name[0]) {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        submitted++;
        if (!safe_label(name)) {
            rejected++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        if (command_array_has_name(arr, arr_end, name) || command_fragment_has_name(joined, name)) {
            skipped_existing++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        if (strcasecmp(mode, "raw") == 0 ? (!raw_code || !safe_raw_import_value(raw_code)) : (!keycode || !keycode[0])) {
            rejected++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        /* A KeyCode only plays right on the protocol it names: stamping
         * another one (it used to always be 2, NEC) sends the wrong signal.
         * Refuse KeyCodes for protocols this hub doesn't have. */
        if (strcasecmp(mode, "raw") != 0 &&
            (protocol_id = keycode_storage_protocol(keycode, 2, why, sizeof(why))) <= 0) {
            rejected++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        if (imported >= remaining) {
            rejected++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        cmd_json = strcasecmp(mode, "raw") == 0 ?
            build_ir_command_json(next_id++, name, "raw", 2, "", raw_code) :
            build_ir_command_json(next_id++, name, "keycode", protocol_id, keycode, "");
        if (!cmd_json || append_text(&joined, &joined_len, &joined_cap, cmd_json, imported > 0) != 0) {
            free(cmd_json);
            free(joined);
            free(raw);
            free(protocol_list_cache);
            protocol_list_cache = NULL;
            snprintf(msg, msglen, "Failed to stage IRDB commands.");
            return -1;
        }
        free(cmd_json);
        imported++;
        if (strcasecmp(mode, "raw") != 0) {
            int bidx = builtin_protocol_index_by_id(protocol_id);
            if (bidx >= 0) used_builtin[bidx] = 1;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(protocol_list_cache);
    protocol_list_cache = NULL;
    if (imported == 0) {
        free(joined);
        free(raw);
        format_irdb_import_result(msg, msglen, submitted, 0, skipped_existing, rejected);
        return -1;
    }
    for (scan = arr + 1; scan < arr_end; scan++) {
        if (!isspace((unsigned char)*scan)) {
            empty = 0;
            break;
        }
    }
    prefix_len = (size_t)(arr_end - raw);
    suffix_len = raw_len - prefix_len;
    out_len = prefix_len + joined_len + (empty ? 0 : 1) + suffix_len;
    out = (char *)malloc(out_len + 1);
    if (!out) {
        free(raw);
        free(joined);
        snprintf(msg, msglen, "Not enough memory to import IRDB commands.");
        return -1;
    }
    memcpy(out, raw, prefix_len);
    if (!empty) out[prefix_len++] = ',';
    memcpy(out + prefix_len, joined, joined_len);
    memcpy(out + prefix_len + joined_len, raw + (arr_end - raw), suffix_len);
    out[out_len] = 0;
    backup_resources();
    for (int b = 0; b < BUILTIN_PROTOCOL_COUNT; b++) {
        if (used_builtin[b] && ensure_builtin_protocol_for_id(BUILTIN_PROTOCOLS[b].id) != 0) {
            free(raw);
            free(joined);
            free(out);
            snprintf(msg, msglen, "Failed to add the IR protocol these commands need.");
            return -1;
        }
    }
    if (write_file_atomic(DEVICE_LIST, out, out_len) != 0) {
        free(raw);
        free(joined);
        free(out);
        snprintf(msg, msglen, "Failed to write imported IRDB commands.");
        return -1;
    }
    free(raw);
    free(joined);
    free(out);
    request_resource_reload();
    format_irdb_import_result(msg, msglen, submitted, imported, skipped_existing, rejected);
    return 0;
}

static int ir_cancel_path(const char *run_id, char *path, size_t pathlen) {
    if (!run_id || !run_id[0]) return 0;
    if (!safe_run_id(run_id)) return -1;
    snprintf(path, pathlen, "%s%s", IR_CANCEL_PREFIX, run_id);
    return 1;
}

/* One browser-parsed catalog command for the JSON importer.  The browser
 * keeps only importable rows, so by the time a command reaches here it has
 * already passed the strict KeyCode/Raw gate; the hub still re-checks every
 * field (the request body is not trusted input). */
struct catalog_command {
    char *name;
    char *keycode;
    char *raw_text;
};

/* One optional IrProtocol object carried alongside catalog commands when a
 * package bundles protocol definitions for an offline hub.  Validated before
 * staging and appended to ProtocolList.json only if its Id- is not already
 * present (append-only, never replaces an existing id). */
struct catalog_protocol {
    int id;
    char name[128];
    char *json;
    int used;
};

static int validate_protocol_object(const char *obj, const char *end,
                                    int *id_out, char *name_out, size_t name_len) {
    const char *v, *ir_end, *kc_end, *cs_end;
    char ptype[32], pname[128];
    long pid = 0, freq = 0;
    int has_segments = 0;
    if (!validate_json_balanced(obj, end)) return 0;
    v = find_top_level_key(obj, end, "__type");
    if (!v || !json_parse_string_val(v, end, ptype, sizeof(ptype)) ||
        strcmp(ptype, "IrProtocol") != 0) return 0;
    v = find_top_level_key(obj, end, "Id-");
    if (!v || !json_parse_strict_long(v, end, &pid) || pid <= 0 || pid > 999999) return 0;
    v = find_top_level_key(obj, end, "Name");
    if (!v || !json_parse_string_val(v, end, pname, sizeof(pname)) || !pname[0]) return 0;
    if (strchr(pname, ':') || strchr(pname, '"') || strchr(pname, '\\')) return 0;
    for (const char *s = pname; *s; s++) {
        if ((unsigned char)*s < 0x20 || (unsigned char)*s == 0x7f) return 0;
    }
    v = find_top_level_key(obj, end, "CarrierFrequency");
    if (!v || !json_parse_strict_long(v, end, &freq) || freq < 10000 || freq > 500000) return 0;
    v = find_top_level_key(obj, end, "KeyCode");
    if (!v || *v != '{') return 0;
    kc_end = find_matching_json(v, '{', '}');
    if (!kc_end || kc_end >= end) return 0;
    v = find_top_level_key(obj, end, "IRSegments");
    if (!v || *v != '[') return 0;
    ir_end = find_matching_json(v, '[', ']');
    if (!ir_end || ir_end >= end) return 0;
    if (json_array_has_object(v, ir_end)) has_segments = 1;
    v = find_top_level_key(obj, end, "CodeSegments");
    if (v && strncmp(v, "null", 4) != 0) {
        if (*v != '[') return 0;
        cs_end = find_matching_json(v, '[', ']');
        if (!cs_end || cs_end >= end) return 0;
        if (json_array_has_object(v, cs_end)) has_segments = 1;
    }
    if (!has_segments) return 0;
    if (id_out) *id_out = (int)pid;
    if (name_out && name_len) copy_text(name_out, name_len, pname);
    return 1;
}

static void free_catalog_commands(struct catalog_command *commands, int count) {
    if (!commands) return;
    for (int i = 0; i < count; i++) {
        free(commands[i].name); free(commands[i].keycode); free(commands[i].raw_text);
    }
    free(commands);
}

static void free_catalog_protocols(struct catalog_protocol *protocols, int count) {
    if (!protocols) return;
    for (int i = 0; i < count; i++) {
        free(protocols[i].json);
    }
    free(protocols);
}

/* Parse a JSON body of
 *   {"deviceId":"...","commands":[{name,keycode,raw}],"protocols":[{...}]}
 * into command and optional validated protocol structs.  KeyCodes keep their
 * own ProtocolId by name: the hub refuses any whose named protocol has no
 * ProtocolList record (existing, built-in, or validly bundled in `protocols`),
 * instead of stamping a wrong one. */
static int parse_catalog_import(const char *body, char *device_id, size_t device_id_len,
                                struct catalog_command **out_commands, int *out_count,
                                struct catalog_protocol **out_protocols, int *out_proto_count,
                                char *msg, size_t msglen) {
    const char *root, *root_end, *v, *cmd_arr, *cmd_end, *p;
    struct catalog_command *commands = NULL;
    struct catalog_protocol *protocols = NULL;
    int index = 0, proto_index = 0;
    *out_commands = NULL;
    *out_count = 0;
    *out_protocols = NULL;
    *out_proto_count = 0;
    if (!body || !body[0]) {
        snprintf(msg, msglen, "The request body was empty.");
        return -1;
    }
    root = body;
    while (*root && isspace((unsigned char)*root)) root++;
    if (*root != '{') {
        snprintf(msg, msglen, "Catalog import body must be a JSON object.");
        return -1;
    }
    root_end = find_matching_json(root, '{', '}');
    if (!root_end) {
        snprintf(msg, msglen, "Catalog import body was incomplete JSON.");
        return -1;
    }
    device_id[0] = 0;
    v = find_top_level_key(root, root_end, "deviceId");
    if (v) json_parse_string_val(v, root_end, device_id, device_id_len);
    if (!safe_label(device_id)) {
        snprintf(msg, msglen, "Invalid device for catalog import.");
        return -1;
    }
    cmd_arr = find_top_level_key(root, root_end, "commands");
    if (!cmd_arr || *cmd_arr != '[') {
        snprintf(msg, msglen, "Catalog import needs a commands list.");
        return -1;
    }
    cmd_end = find_matching_json(cmd_arr, '[', ']');
    if (!cmd_end || cmd_end >= root_end) {
        snprintf(msg, msglen, "Catalog import needs a commands list.");
        return -1;
    }
    commands = (struct catalog_command *)calloc(MAX_IR_BATCH_COMMANDS, sizeof(*commands));
    if (!commands) {
        snprintf(msg, msglen, "Not enough memory to receive catalog commands.");
        return -1;
    }
    p = cmd_arr + 1;
    while (p < cmd_end) {
        const char *end;
        char name[128], keycode[512], raw_text[2048];
        while (p < cmd_end && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (p >= cmd_end || *p != '{') break;
        end = find_matching_json(p, '{', '}');
        if (!end || end >= cmd_end) break;
        if (index >= MAX_IR_BATCH_COMMANDS) {
            free_catalog_commands(commands, index);
            snprintf(msg, msglen, "Catalog import holds too many commands for one request.");
            return -1;
        }
        json_string_range(p, end, "name", name, sizeof(name));
        json_string_range(p, end, "keycode", keycode, sizeof(keycode));
        json_string_range(p, end, "raw", raw_text, sizeof(raw_text));
        commands[index].name = strdup(name);
        commands[index].keycode = strdup(keycode);
        commands[index].raw_text = strdup(raw_text);
        if (!commands[index].name || !commands[index].keycode || !commands[index].raw_text) {
            free(commands[index].name); free(commands[index].keycode); free(commands[index].raw_text);
            free_catalog_commands(commands, index);
            snprintf(msg, msglen, "Not enough memory to receive catalog commands.");
            return -1;
        }
        index++;
        p = end + 1;
    }
    if (!index) {
        free_catalog_commands(commands, index);
        snprintf(msg, msglen, "Catalog import carried no commands.");
        return -1;
    }
    v = find_top_level_key(root, root_end, "protocols");
    if (v && *v == '[') {
        const char *proto_end = find_matching_json(v, '[', ']');
        if (proto_end && proto_end < root_end) {
            protocols = (struct catalog_protocol *)calloc(MAX_CATALOG_PROTOCOLS, sizeof(*protocols));
            if (!protocols) {
                free_catalog_commands(commands, index);
                snprintf(msg, msglen, "Not enough memory to receive catalog protocols.");
                return -1;
            }
            p = v + 1;
            while (p < proto_end && proto_index < MAX_CATALOG_PROTOCOLS) {
                const char *end;
                int pid = 0, dup = 0;
                char pname[128];
                while (p < proto_end && (isspace((unsigned char)*p) || *p == ',')) p++;
                if (p >= proto_end || *p != '{') break;
                end = find_matching_json(p, '{', '}');
                if (!end || end >= proto_end) break;
                if (validate_protocol_object(p, end, &pid, pname, sizeof(pname))) {
                    for (int k = 0; k < proto_index; k++) {
                        if (protocols[k].id == pid || strcmp(protocols[k].name, pname) == 0) {
                            dup = 1;
                            break;
                        }
                    }
                    if (!dup) {
                        size_t jlen = (size_t)(end - p + 1);
                        char *copy = (char *)malloc(jlen + 1);
                        if (!copy) {
                            free_catalog_protocols(protocols, proto_index);
                            free_catalog_commands(commands, index);
                            snprintf(msg, msglen, "Not enough memory to receive catalog protocols.");
                            return -1;
                        }
                        memcpy(copy, p, jlen);
                        copy[jlen] = 0;
                        protocols[proto_index].id = pid;
                        copy_text(protocols[proto_index].name, sizeof(protocols[proto_index].name), pname);
                        protocols[proto_index].json = copy;
                        protocols[proto_index].used = 0;
                        proto_index++;
                    }
                }
                p = end + 1;
            }
        }
    }
    *out_commands = commands;
    *out_count = index;
    *out_protocols = protocols;
    *out_proto_count = proto_index;
    return 0;
}

/* Import browser-parsed catalog rows (already KeyCode/Raw gated by the
 * browser; re-validated here).  Same write path as the pipe importer:
 * backup first, append any missing needed protocols (never replacing an
 * existing id), one atomic DeviceList write, then a reload request. */
static int bulk_import_catalog_commands(const char *device_id, struct catalog_command *commands,
                                        int count, struct catalog_protocol *protocols,
                                        int proto_count, char *msg, size_t msglen) {
    char *joined = NULL, *raw, *out;
    const char *arr, *arr_end, *scan;
    size_t joined_len = 0, joined_cap = 0, raw_len, prefix_len, suffix_len, out_len;
    long next_id, max_command_id = 0;
    int imported = 0, skipped_existing = 0, rejected = 0, submitted = 0;
    int empty = 1;
    int no_protocol = 0;
    char missing_names[256];
    int used_builtin[BUILTIN_PROTOCOL_COUNT];
    memset(used_builtin, 0, sizeof(used_builtin));
    missing_names[0] = 0;

    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &raw_len);
    if (!raw || find_device_command_array(raw, device_id, &arr, &arr_end) != 0) {
        free(raw);
        snprintf(msg, msglen, "Failed to locate device command list.");
        return -1;
    }
    scan_ir_resource_stats_from_raw(raw, NULL, NULL, NULL, &max_command_id);
    int existing_commands = 0;
    scan_command_array(arr, arr_end, &existing_commands, NULL);
    int remaining = MAX_IR_STORED_COMMANDS - existing_commands;
    if (remaining <= 0) {
        free(raw);
        snprintf(msg, msglen, "Device %s already has the local storage limit of %d commands.", device_id, MAX_IR_STORED_COMMANDS);
        return -1;
    }
    next_id = max_command_id + 1;
    if (next_id < 39000000) next_id = 39000000 + (long)(time(NULL) % 9000000);
    protocol_list_cache = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    for (int i = 0; i < count; i++) {
        struct catalog_command *row = &commands[i];
        int is_raw = row->raw_text[0] != 0;
        int protocol_id = 0;
        int bidx = -1, pidx = -1;
        char *cmd_json;
        submitted++;
        if (!safe_label(row->name)) { rejected++; continue; }
        if (command_array_has_name(arr, arr_end, row->name) ||
            command_fragment_has_name(joined, row->name)) { skipped_existing++; continue; }
        if (is_raw ? !safe_raw_import_value(row->raw_text) : !row->keycode[0]) { rejected++; continue; }
        if (!is_raw) {
            if (strncmp(row->keycode, "G:", 2) == 0) {
                char pname[128];
                if (!extract_keycode_protocol_name(row->keycode, pname, sizeof(pname))) {
                    rejected++;
                    continue;
                }
                if (protocol_list_cache) {
                    protocol_id = protocol_id_in_list(protocol_list_cache, pname);
                }
                if (protocol_id <= 0) {
                    bidx = builtin_protocol_index_by_name(pname);
                    if (bidx >= 0) protocol_id = BUILTIN_PROTOCOLS[bidx].id;
                }
                if (protocol_id <= 0 && protocols && proto_count > 0) {
                    for (int k = 0; k < proto_count; k++) {
                        if (strcmp(protocols[k].name, pname) == 0) {
                            if (!protocol_list_has_id(protocol_list_cache, protocols[k].id) &&
                                builtin_protocol_index_by_id(protocols[k].id) < 0) {
                                protocol_id = protocols[k].id;
                                pidx = k;
                            }
                            break;
                        }
                    }
                }
                if (protocol_id <= 0) {
                    rejected++;
                    no_protocol++;
                    add_missing_protocol_name(missing_names, sizeof(missing_names), pname);
                    continue;
                }
            } else {
                protocol_id = 2;
                bidx = builtin_protocol_index_by_id(2);
            }
        }
        if (imported >= remaining) { rejected++; continue; }
        cmd_json = is_raw ?
            build_ir_command_json(next_id++, row->name, "raw", 2, "", row->raw_text) :
            build_ir_command_json(next_id++, row->name, "keycode", protocol_id, row->keycode, "");
        if (!cmd_json || append_text(&joined, &joined_len, &joined_cap, cmd_json, imported > 0) != 0) {
            free(cmd_json); free(joined); free(raw);
            free(protocol_list_cache); protocol_list_cache = NULL;
            snprintf(msg, msglen, "Failed to stage catalog commands.");
            return -1;
        }
        free(cmd_json);
        imported++;
        if (bidx >= 0) used_builtin[bidx] = 1;
        if (pidx >= 0) protocols[pidx].used = 1;
    }
    free(protocol_list_cache);
    protocol_list_cache = NULL;
    if (imported == 0) {
        free(joined); free(raw);
        if (no_protocol > 0) format_catalog_missing_protocol_result(msg, msglen, missing_names, submitted, 0, skipped_existing, rejected);
        else format_irdb_import_result(msg, msglen, submitted, 0, skipped_existing, rejected);
        return -1;
    }
    for (scan = arr + 1; scan < arr_end; scan++) {
        if (!isspace((unsigned char)*scan)) { empty = 0; break; }
    }
    prefix_len = (size_t)(arr_end - raw);
    suffix_len = raw_len - prefix_len;
    out_len = prefix_len + joined_len + (empty ? 0 : 1) + suffix_len;
    out = (char *)malloc(out_len + 1);
    if (!out) {
        free(raw); free(joined);
        snprintf(msg, msglen, "Not enough memory to import catalog commands.");
        return -1;
    }
    memcpy(out, raw, prefix_len);
    if (!empty) out[prefix_len++] = ',';
    memcpy(out + prefix_len, joined, joined_len);
    memcpy(out + prefix_len + joined_len, raw + (arr_end - raw), suffix_len);
    out[out_len] = 0;
    backup_resources();
    for (int b = 0; b < BUILTIN_PROTOCOL_COUNT; b++) {
        if (used_builtin[b] && ensure_builtin_protocol_for_id(BUILTIN_PROTOCOLS[b].id) != 0) {
            free(raw); free(joined); free(out);
            snprintf(msg, msglen, "Failed to add the IR protocol these commands need.");
            return -1;
        }
    }
    for (int k = 0; k < proto_count; k++) {
        if (protocols[k].used && ensure_protocol_object(protocols[k].id, protocols[k].json) != 0) {
            free(raw); free(joined); free(out);
            snprintf(msg, msglen, "Failed to add the IR protocol these commands need.");
            return -1;
        }
    }
    if (write_file_atomic(DEVICE_LIST, out, out_len) != 0) {
        free(raw); free(joined); free(out);
        snprintf(msg, msglen, "Failed to write imported catalog commands.");
        return -1;
    }
    free(raw); free(joined); free(out);
    request_resource_reload();
    if (no_protocol > 0) format_catalog_missing_protocol_result(msg, msglen, missing_names, submitted, imported, skipped_existing, rejected);
    else format_irdb_import_result(msg, msglen, submitted, imported, skipped_existing, rejected);
    return 0;
}

static void render_catalog_import_json(int fd, const struct request *req) {
    char device_id[64], msg[512];
    struct catalog_command *commands = NULL;
    struct catalog_protocol *protocols = NULL;
    int count = 0, proto_count = 0;
    FILE *f;
    int rc;
    if (req->body_truncated) {
        f = send_json_start(fd, "413 Payload Too Large");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"Catalog import payload was too large\"}\n", f);
        fclose(f);
        return;
    }
    rc = parse_catalog_import(req->body, device_id, sizeof(device_id),
                              &commands, &count, &protocols, &proto_count,
                              msg, sizeof(msg));
    if (rc == 0) rc = bulk_import_catalog_commands(device_id, commands, count,
                                                   protocols, proto_count,
                                                   msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" : "400 Bad Request");
    if (f) {
        fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
        fputs(",\"message\":", f); json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
    }
    free_catalog_commands(commands, count);
    free_catalog_protocols(protocols, proto_count);
}

static int ir_run_canceled(const char *run_id) {
    char path[192];
    int ok = ir_cancel_path(run_id, path, sizeof(path));
    if (ok <= 0) return 0;
    return access(path, F_OK) == 0;
}

static int mark_ir_run_canceled(const char *run_id) {
    char path[192];
    FILE *f;
    int ok = ir_cancel_path(run_id, path, sizeof(path));
    if (ok <= 0) return -1;
    f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "%ld\n", (long)time(NULL));
    fclose(f);
    return 0;
}

static int cancelable_sleep_ms(int delay_ms, const char *run_id) {
    int slept = 0;
    while (slept < delay_ms) {
        int step = delay_ms - slept;
        if (ir_run_canceled(run_id)) return 1;
        if (step > 100) step = 100;
        usleep((useconds_t)step * 1000);
        slept += step;
    }
    return ir_run_canceled(run_id);
}

static void rotate_ir_event_log(void) {
    struct stat st;
    if (stat(IR_EVENT_LOG, &st) == 0 && st.st_size > IR_EVENT_MAX_BYTES) {
        unlink(IR_EVENT_LOG ".1");
        rename(IR_EVENT_LOG, IR_EVENT_LOG ".1");
    }
}

static void log_ir_event(const char *source, const char *run_id, const char *device_id, const char *command, const char *reply) {
    rotate_ir_event_log();
    FILE *f = fopen(IR_EVENT_LOG, "a");
    if (!f) return;
    fputs("{\"event\":\"ir_send\",\"ts\":", f);
    fprintf(f, "%ld", (long)time(NULL));
    fputs(",\"source\":", f); json_write_string(f, source ? source : "");
    fputs(",\"runId\":", f); json_write_string(f, run_id ? run_id : "");
    fputs(",\"deviceId\":", f); json_write_string(f, device_id ? device_id : "");
    fputs(",\"command\":", f); json_write_string(f, command ? command : "");
    fputs(",\"reply\":", f); json_write_string(f, reply ? reply : "");
    fputs("}\n", f);
    fclose(f);
}

static void log_ir_note_event(const char *event, const char *source, const char *run_id, const char *detail) {
    rotate_ir_event_log();
    FILE *f = fopen(IR_EVENT_LOG, "a");
    if (!f) return;
    fputs("{\"event\":", f); json_write_string(f, event ? event : "ir_note");
    fputs(",\"ts\":", f); fprintf(f, "%ld", (long)time(NULL));
    fputs(",\"source\":", f); json_write_string(f, source ? source : "");
    fputs(",\"runId\":", f); json_write_string(f, run_id ? run_id : "");
    fputs(",\"detail\":", f); json_write_string(f, detail ? detail : "");
    fputs("}\n", f);
    fclose(f);
}

/* One line per Bluetooth route call: what was asked for, whether a HID
   control daemon was already running (the app path starts one; a screen
   remote's own path does not), what hal answered, and what the link looked
   like before and after. #288 reports a Fire TV that drops the keyboard and a
   hub that then stops answering; these lines say which half happened. */
static void log_bt_route(const char *event, const char *action, const char *type,
                         const char *bdaddr, const char *detail) {
    struct stat st;
    FILE *f;
    if (stat(BT_ROUTE_LOG, &st) == 0 && st.st_size > BT_ROUTE_LOG_MAX_BYTES) {
        unlink(BT_ROUTE_LOG ".1");
        rename(BT_ROUTE_LOG, BT_ROUTE_LOG ".1");
    }
    f = fopen(BT_ROUTE_LOG, "a");
    if (!f) return;
    fputs("{\"ts\":", f); fprintf(f, "%ld", (long)time(NULL));
    fputs(",\"event\":", f); json_write_string(f, event ? event : "");
    fputs(",\"action\":", f); json_write_string(f, action ? action : "");
    fputs(",\"type\":", f); json_write_string(f, type ? type : "");
    fputs(",\"bdaddr\":", f); json_write_string(f, bdaddr ? bdaddr : "");
    fputs(",\"detail\":", f); json_write_string(f, detail ? detail : "");
    fputs("}\n", f);
    fclose(f);
}

static int find_ir_bluetooth_target(const char *device_id, char *address, size_t address_len) {
    char *raw, *id_end;
    const char *p;
    long wanted_id;
    if (!address || address_len == 0) return 0;
    address[0] = 0;
    if (!device_id || !device_id[0]) return 0;
    wanted_id = strtol(device_id, &id_end, 10);
    if (wanted_id <= 0 || *id_end) return 0;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    if (!raw) return 0;
    p = raw;
    while ((p = strstr(p, "\"Device\":{")) != NULL) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        long id;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        if (id == wanted_id) {
            int transport = (int)json_long_range(dev_obj, dev_end, "Transport", 1);
            if (transport == 32) {
                json_string_range(dev_obj, dev_end, "BTAddress", address, address_len);
                free(raw);
                return 1;
            }
            break;
        }
        p = dev_end + 1;
    }
    free(raw);
    return 0;
}

/* Connects the hub's HID profile to one target unless it already has an
   authenticated link: reload the link key, drop a stale unauthenticated
   ACL, ask HAL to connect, then wait for a stable link. profile NULL uses
   the saved profile. 0 = already connected, 1 = connected now, -1 = failed.
   label names the device in messages. */
static int ensure_bt_address_connection(const char *label, const char *address, const char *profile_in, char *detail, size_t detail_len) {
    char profile[40], params[160], reply[2048], connection[2048], command[160];
    int command_rc, native_code;
    if (detail && detail_len) detail[0] = 0;
    if (!safe_bt_addr(address) || strcmp(address, "00:00:00:00:00:00") == 0) {
        if (detail && detail_len) {
            snprintf(detail, detail_len,
                "Bluetooth device %s has no valid target address.", label);
        }
        return -1;
    }
    if (bt_connection_authenticated(address, connection, sizeof(connection))) return 0;

    if (profile_in && bt_type_allowed(profile_in)) {
        copy_text(profile, sizeof(profile), profile_in);
    } else {
        read_bthid_profile(profile, sizeof(profile));
    }
    ensure_bt_hid_control_runtime();
    load_bt_link_key(address);
    if (bt_connection_active(address, connection, sizeof(connection))) {
        snprintf(command, sizeof(command), "hcitool dc '%s' 2>&1", address);
        run_cmd_timed(command, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        usleep(500000);
    }
    snprintf(params, sizeof(params),
        "{\"type\":\"%s\",\"bdaddr\":\"%s\"}", profile, address);
    reply[0] = 0;
    command_rc = run_hal_json("bthid.connect", params, 10, reply, sizeof(reply));
    native_code = bt_native_code(reply);
    if (command_rc != 0 || native_code != 200) {
        if (detail && detail_len) {
            snprintf(detail, detail_len,
                "Could not connect Bluetooth device %s at %s (native code %d).",
                label, address, native_code);
        }
        return -1;
    }
    if (!wait_for_bt_connection(address, 10, connection, sizeof(connection))) {
        if (detail && detail_len) {
            snprintf(detail, detail_len,
                "Bluetooth device %s at %s did not establish a stable link.",
                label, address);
        }
        return -1;
    }
    save_bthid_profile(profile);
    save_bthid_target(profile, address);
    if (detail && detail_len) {
        snprintf(detail, detail_len,
            "Connected Bluetooth device %s at %s before sending the command.",
            label, address);
    }
    return 1;
}

static int ensure_ir_bluetooth_connection(const char *device_id, char *detail, size_t detail_len) {
    char address[32];
    if (detail && detail_len) detail[0] = 0;
    if (!find_ir_bluetooth_target(device_id, address, sizeof(address))) return 0;
    return ensure_bt_address_connection(device_id, address, NULL, detail, detail_len);
}

/* The holdaction "action" value: an IRCommand, as a JSON string inside the
 * params JSON (so its quotes are escaped). */
static void format_ir_action(char *buf, size_t len, const char *device_id, const char *command) {
    snprintf(buf, len, "{\\\"type\\\":\\\"IRCommand\\\",\\\"deviceId\\\":\\\"%s\\\",\\\"command\\\":\\\"%s\\\"}", device_id, command);
}


static int send_ir_command_action_ex(const char *device_id, const char *command, const char *source, const char *run_id, char *out, size_t outlen) {
    char hub_id[64];
    char action[512], params[768], esc_id[128], esc_params[1024], cmd[1400];
    char bt_detail[256];
    int bt_connection;
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(out, outlen, "Hub ID is missing. Re-run the root tool or reinstall with the numeric Hub ID printed as hub_id=...");
        log_ir_event(source, run_id, device_id, command, out);
        return SEND_NOT_SENT;
    }
    bt_connection = ensure_ir_bluetooth_connection(device_id, bt_detail, sizeof(bt_detail));
    if (bt_connection < 0) {
        snprintf(out, outlen, "%s", bt_detail[0] ? bt_detail :
            "Bluetooth target could not be connected before sending the command.");
        log_ir_event(source, run_id, device_id, command, out);
        return SEND_BT_FAILED;
    }
    if (bt_connection > 0) {
        log_ir_note_event("bt_preconnect", source, run_id, bt_detail);
    }
    format_ir_action(action, sizeof(action), device_id, command);
    snprintf(params, sizeof(params), "{\"status\":\"pressrelease\",\"count\":1,\"action\":\"%s\"}", action);
    shell_escape_single(hub_id, esc_id, sizeof(esc_id));
    shell_escape_single(params, esc_params, sizeof(esc_params));
    snprintf(cmd, sizeof(cmd), "/data/codex/bin/codex_hbus '%s' harmony.engine?holdaction '%s' 2>&1", esc_id, esc_params);
    run_cmd(cmd, out, outlen);
    log_ir_event(source, run_id, device_id, command, out && out[0] ? out : "no response");
    return send_result_of(out);
}

static void send_ir_command_action(const char *device_id, const char *command, char *out, size_t outlen) {
    send_ir_command_action_ex(device_id, command, "webui", "", out, outlen);
}

/* -- Hold-to-repeat -----------------------------------------------------------
 * The engine's holdaction takes status press (start the IR; the hardware
 * keeps repeating it), hold (a heartbeat: the hardware stops by itself if
 * none arrives within 500 ms) and release (finish).  These must reach the
 * engine in order, so one holder process per hold owns a single engine
 * WebSocket (the connection codex_hbus makes, kept open) and sends all three.
 * The browser only drives a lease:
 *   press    starts the holder, which does the same Bluetooth pre-connect and
 *            protocol repair as a tap, sends press and answers once it is out;
 *   hold     keeps the lease alive (a byte appended to the lease file, every
 *            200 ms); the holder sends the engine a heartbeat every 200 ms
 *            from 380 ms after the press, as the app does;
 *   release  ends it.  So does a lease left alone for 700 ms (closed tab,
 *            lost Wi-Fi) and a 30 s cap.  Release goes out at least 170 ms
 *            after press, the engine's own spacing for a tap.
 * A connection failure or an engine refusal comes back as 502 (left in
 * <id>.error when it happens mid-hold); a hold that has ended answers 410
 * with the reason (<id>.ended).  One hold at a time: a new press releases
 * any other, and a press taken over before it went out answers 410. */
#define HOLD_DIR "/var/volatile/codex-hold"
#define HOLD_REPEAT_AFTER_MS 380
#define HOLD_HEARTBEAT_MS 200
#define HOLD_LEASE_MS 700
#define HOLD_MAX_MS 30000
#define HOLD_MIN_PRESS_MS 170
#define HOLD_PRESS_WAIT_MS 15000
#define HOLD_REFUSAL_WAIT_MS 150

static long long hold_now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long)tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}

static int hold_id_valid(const char *id) {
    size_t n = strlen(id), i;
    if (n < 8 || n > 40) return 0;
    for (i = 0; i < n; i++) {
        if (!isalnum((unsigned char)id[i])) return 0;
    }
    return 1;
}

static void hold_path(char *out, size_t len, const char *id, const char *ext) {
    snprintf(out, len, "%s/%s.%s", HOLD_DIR, id, ext);
}

static int hold_file_exists(const char *id, const char *ext) {
    char path[160];
    struct stat st;
    hold_path(path, sizeof(path), id, ext);
    return stat(path, &st) == 0;
}

static void hold_write_file(const char *id, const char *ext, const char *text) {
    char path[160];
    FILE *f;
    hold_path(path, sizeof(path), id, ext);
    f = fopen(path, "a");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static long hold_file_size(const char *id, const char *ext) {
    char path[160];
    struct stat st;
    hold_path(path, sizeof(path), id, ext);
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static void hold_unlink(const char *id, const char *ext) {
    char path[160];
    hold_path(path, sizeof(path), id, ext);
    unlink(path);
}

/* Seconds since the hold file was last written, or -1 if it's missing. */
static long hold_file_age_s(const char *id, const char *ext) {
    char path[160];
    struct stat st;
    hold_path(path, sizeof(path), id, ext);
    return stat(path, &st) == 0 ? (long)(time(NULL) - st.st_mtime) : -1;
}

/* Is this hold's holder still running?  A holder killed mid-hold (a
 * restart of codex_webui kills its children) leaves its lease behind: that
 * one is cleaned up instead.  A lease without a pid yet is a holder still
 * starting, unless it is old. */
static int hold_live(const char *id) {
    char path[160], text[24] = "";
    FILE *f;
    long pid = 0;
    if (!hold_file_exists(id, "lease")) return 0;
    hold_path(path, sizeof(path), id, "pid");
    f = fopen(path, "r");
    if (f) {
        if (fgets(text, sizeof(text), f)) pid = atol(text);
        fclose(f);
    }
    if (pid > 0 ? kill((pid_t)pid, 0) == 0 || errno == EPERM : hold_file_age_s(id, "lease") <= 5) return 1;
    hold_unlink(id, "lease");
    hold_unlink(id, "release");
    hold_unlink(id, "pid");
    return 0;
}

/* A note no browser has come back for in 10 s. */
static int hold_file_stale(const char *id, const char *ext) {
    char path[160];
    struct stat st;
    hold_path(path, sizeof(path), id, ext);
    return stat(path, &st) == 0 && time(NULL) - st.st_mtime > 10;
}

/* Ask every other live hold to release, and drop stale notes.  Returns how
 * many holds are still live besides keep_id. */
static int hold_release_others(const char *keep_id) {
    DIR *d = opendir(HOLD_DIR);
    struct dirent *e;
    int live = 0;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        char id[64], *dot;
        snprintf(id, sizeof(id), "%s", e->d_name);
        dot = strrchr(id, '.');
        if (!dot) continue;
        *dot = 0;
        if (!hold_id_valid(id) || strcmp(id, keep_id) == 0) continue;
        if (strcmp(dot + 1, "lease") == 0) {
            if (!hold_live(id)) continue;
            if (!hold_file_exists(id, "release")) hold_write_file(id, "release", "other");
            live++;
        }
        else if (strcmp(dot + 1, "pid") == 0 && !hold_file_exists(id, "lease")) hold_unlink(id, "pid");
        else if ((strcmp(dot + 1, "error") == 0 || strcmp(dot + 1, "ended") == 0) && hold_file_stale(id, dot + 1)) hold_unlink(id, dot + 1);
        else if (strcmp(dot + 1, "release") == 0 && !hold_file_exists(id, "lease")) hold_unlink(id, "release");
    }
    closedir(d);
    return live;
}

/* -- Pairing status (GET /api/pairing, docs/API.md "Pairing status") ---------
 * Files only: no network probe, so a page may ask often. A failed send that
 * write_send_problem reports as needsPairing leaves a marker
 * <PAIRING_MARKER_DIR>/<deviceId> holding the reason; the next send that
 * works removes it. One file per device, so forked requests never race on a
 * shared file. The markers live in RAM and see only this web app's sends:
 * the paired remote's presses never pass through codex_webui. */
#ifndef PAIRING_MARKER_DIR
#define PAIRING_MARKER_DIR "/var/volatile/codex-pairing"
#endif
#ifndef ENGINE_COOKIES /* the engine's saved IP-device registrations */
#define ENGINE_COOKIES "/data/luaworks/harmonyengine/cookies"
#endif
#ifndef ENGINE_SETTINGS /* the engine's Bluetooth pairings: btAddresses */
#define ENGINE_SETTINGS "/data/luaworks/harmonyengine/settings"
#endif

static int pairing_marker_path(char *path, size_t len, const char *device_id) {
    const char *c;
    if (!device_id || !device_id[0] || strlen(device_id) > 32) return 0;
    for (c = device_id; *c; c++) if (!isdigit((unsigned char)*c)) return 0;
    snprintf(path, len, "%s/%s", PAIRING_MARKER_DIR, device_id);
    return 1;
}

/* A marker holds "<reason>\n<command>": the command that failed, or none
 * when an activity start reported the device. */
static void pairing_marker_set(const char *device_id, const char *reason, const char *command) {
    char path[160], tmp[192];
    FILE *f;
    if (!pairing_marker_path(path, sizeof(path), device_id)) return;
    mkdir(PAIRING_MARKER_DIR, 0700);
    /* Written aside and renamed, so a reader never sees half a marker. */
    snprintf(tmp, sizeof(tmp), "%s.%ld", path, (long)getpid());
    f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%s\n%s", reason, command && safe_label(command) ? command : "");
    if (fclose(f) != 0 || rename(tmp, path) != 0) unlink(tmp);
}

/* The reason a marker holds ("" when it holds none this code wrote), and the
 * command that failed; 0 when the device has no marker. */
static int pairing_marker_read_ex(const char *device_id, char *reason, size_t len, char *command, size_t command_len) {
    char path[160], text[192], *nl;
    FILE *f;
    size_t got;
    reason[0] = 0;
    if (command_len) command[0] = 0;
    if (!pairing_marker_path(path, sizeof(path), device_id)) return 0;
    f = fopen(path, "r");
    if (!f) return 0;
    got = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[got] = 0;
    nl = strchr(text, '\n');
    if (nl) {
        *nl = 0;
        if (command_len) snprintf(command, command_len, "%s", nl + 1);
    }
    /* Only the reasons write_send_problem writes. */
    if (strcmp(text, "ip-reauth") == 0 || strcmp(text, "bt-not-connected") == 0) snprintf(reason, len, "%s", text);
    return 1;
}

static int pairing_marker_read(const char *device_id, char *reason, size_t len) {
    return pairing_marker_read_ex(device_id, reason, len, NULL, 0);
}

/* A send worked: the marker goes when it was the command that failed, or
 * when the marker names none. Another command working proves little: a Sony
 * TV's IR commands keep working while its IP ones are refused. A Bluetooth
 * connect failure goes on any send that worked. */
static void pairing_marker_clear(const char *device_id, const char *command) {
    char path[160], reason[32], failed[128];
    if (!pairing_marker_read_ex(device_id, reason, sizeof(reason), failed, sizeof(failed))) return;
    /* Any send that got through proves the Bluetooth link works again (the
     * device was only off, say); an IP refusal is per command. */
    if (strcmp(reason, "bt-not-connected") != 0 && failed[0] && (!command || strcmp(failed, command) != 0)) return;
    if (pairing_marker_path(path, sizeof(path), device_id)) unlink(path);
}

/* The device was paired again: its marker goes, whatever failed. */
static void pairing_marker_remove(const char *device_id) {
    char path[160];
    if (pairing_marker_path(path, sizeof(path), device_id)) unlink(path);
}

/* Whether the engine holds a registration cookie for device_id: cookies is
 * {"cookie":{"<deviceId>":{"{cookie}":"auth=…","{renewpin}":"…"}}}. Only
 * presence is ever reported; the cookie and the PIN are credentials. */
static int engine_cookie_present(const char *cookies, const char *device_id) {
    const char *obj, *obj_end, *p;
    char needle[48];
    size_t nlen;
    if (!cookies || !device_id || !device_id[0]) return 0;
    obj = json_top_member(cookies, "cookie");
    if (!obj || *obj != '{') return 0;
    obj_end = find_matching_json(obj, '{', '}');
    if (!obj_end) return 0;
    snprintf(needle, sizeof(needle), "\"%s\"", device_id);
    nlen = strlen(needle);
    for (p = obj; (p = strstr(p, needle)) != NULL && p < obj_end; p += nlen) {
        const char *v = p + nlen, *v_end;
        char cookie[16];
        while (isspace((unsigned char)*v)) v++;
        if (*v != ':') continue; /* a value, not this device's key */
        v++;
        while (isspace((unsigned char)*v)) v++;
        if (*v != '{') return 0;
        v_end = find_matching_json(v, '{', '}');
        if (!v_end) return 0;
        return json_string_range(v, v_end, "{cookie}", cookie, sizeof(cookie));
    }
    return 0;
}

/* Device.Transport as a bitmask, read like the web app's: missing is IR (1);
 * anything but a plain positive whole number (text, a fraction) has no bits. */
static long transport_bits_range(const char *dev_obj, const char *dev_end) {
    const char *p = find_key_range(dev_obj, dev_end, "Transport");
    char *end;
    long v;
    if (!p) return 1;
    p = strchr(p + strlen("\"Transport\""), ':');
    if (!p || p >= dev_end) return 1;
    p++;
    while (p < dev_end && isspace((unsigned char)*p)) p++;
    if (strncmp(p, "null", 4) == 0) return 1;
    if (!isdigit((unsigned char)*p)) return 0;
    v = strtol(p, &end, 10);
    while (end < dev_end && isspace((unsigned char)*end)) end++;
    return (*end == ',' || *end == '}') && v > 0 ? v : 0;
}

/* One device's pairing kind and state from DeviceList and the files above;
 * kind NULL when the device pairs with nothing (IR, Home Assistant, Switch 2). */
static const char *pairing_kind_state_ex(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char *settings, const char **state, char *reason, size_t reason_len);

/* The address the engine paired device_id with ({"btAddresses":{"<id>":
 * "<addr>"}}), into out: 1 when it has one. */
static int engine_bt_address(const char *settings, const char *device_id, char *out, size_t len) {
    const char *obj = settings ? json_top_member(settings, "btAddresses") : NULL, *obj_end;
    if (len) out[0] = 0;
    if (!obj || *obj != '{' || !(obj_end = find_matching_json(obj, '{', '}'))) return 0;
    return json_string_range(obj, obj_end, device_id, out, len);
}

static const char *pairing_kind_state(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char **state, char *reason, size_t reason_len) {
    return pairing_kind_state_ex(dev_obj, dev_end, device_id, cookies, NULL, state, reason, reason_len);
}

static const char *pairing_kind_state_ex(const char *dev_obj, const char *dev_end, const char *device_id,
        const char *cookies, const char *settings, const char **state, char *reason, size_t reason_len) {
    char auto_id[96], bt_address[32];
    const char *kind = NULL, *auto_obj, *reg;
    long transport;
    int marker;
    auto_id[0] = 0;
    auto_obj = find_key_range(dev_obj, dev_end, "AutoDetectedDevice");
    if (auto_obj) {
        auto_obj = strchr(auto_obj + strlen("\"AutoDetectedDevice\""), ':');
        if (auto_obj) {
            auto_obj++;
            while (auto_obj < dev_end && isspace((unsigned char)*auto_obj)) auto_obj++;
        }
        if (auto_obj && auto_obj < dev_end && *auto_obj == '{') {
            const char *auto_end = find_matching_json(auto_obj, '{', '}');
            if (auto_end && auto_end <= dev_end) json_string_range(auto_obj, auto_end, "Id", auto_id, sizeof(auto_id));
        }
    }
    transport = transport_bits_range(dev_obj, dev_end);
    *state = "unknown";
    marker = pairing_marker_read(device_id, reason, reason_len) && reason[0];
    if (strncmp(auto_id, "melodious-androidtv-", 20) == 0) kind = "androidtv";
    else if (strncmp(auto_id, "melodious-webos-", 16) == 0) kind = "webos";
    else if (strncmp(auto_id, "melodious-bt-", 13) == 0) kind = "bt-keyboard";
    else if (strncmp(auto_id, "melodious-", 10) == 0) return NULL;
    else {
        /* A registration template is an object; null (a Roku) or anything
         * else isn't one, and such a device may still be Bluetooth. Same
         * rule as the web app's pairingKindOf. */
        int has_register = 0;
        if (transport > 0 && (transport & 64)) {
            reg = find_key_range(dev_obj, dev_end, "RegisterSection");
            if (reg) {
                reg = strchr(reg + strlen("\"RegisterSection\""), ':');
                if (reg) {
                    reg++;
                    while (reg < dev_end && isspace((unsigned char)*reg)) reg++;
                }
            }
            has_register = reg && reg < dev_end && *reg == '{';
        }
        if (has_register) {
            kind = "ip-register";
            *state = engine_cookie_present(cookies, device_id) ? "paired" : "not-paired";
        } else if (transport > 0 && (transport & 32)) {
            kind = "bluetooth";
            /* An address in DeviceList says the device was paired with some
             * hub, maybe the one this replaced: only a missing one is certain.
             * The engine's own record of pairing it (settings, not in a
             * backup) at that address says it's this hub. */
            char engine_addr[32];
            if (!json_string_range(dev_obj, dev_end, "BTAddress", bt_address, sizeof(bt_address)) ||
                strcmp(bt_address, "00:00:00:00:00:00") == 0) *state = "not-paired";
            else if (engine_bt_address(settings, device_id, engine_addr, sizeof(engine_addr)) &&
                strcasecmp(engine_addr, bt_address) == 0) *state = "paired";
        } else {
            return NULL;
        }
    }
    if (marker) *state = "needs-attention";
    else reason[0] = 0;
    return kind;
}

/* A device's own top-level string member (its Name, not AutoDetectedDevice's
 * or an app's): 1 with it in out. */
static int device_top_string(const char *dev_obj, const char *key, char *out, size_t len) {
    const char *v = json_top_member(dev_obj, key);
    size_t n = 0;
    if (len) out[0] = 0;
    if (!v || *v != '"' || !len) return 0;
    for (v++; *v && *v != '"' && n + 1 < len; v++) {
        if (*v == '\\' && v[1]) {
            v++;
            out[n++] = *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v;
        } else {
            out[n++] = *v;
        }
    }
    out[n] = 0;
    return n > 0;
}

static void render_pairing_json(int fd) {
    char *raw, *cookies, *settings;
    const char *p;
    FILE *f;
    int first = 1;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    cookies = read_file_alloc(ENGINE_COOKIES, 65536, NULL);
    settings = read_file_alloc(ENGINE_SETTINGS, 65536, NULL);
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(raw);
        free(cookies);
        free(settings);
        return;
    }
    fputs("{\"ok\":true,\"devices\":[", f);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *kind, *state;
        char device_id[24], reason[32], name[128];
        long id;
        if (!dev_obj || !dev_end) break;
        id = json_long_range(dev_obj, dev_end, "Id-", 0);
        p = dev_end + 1;
        if (id <= 0) continue;
        snprintf(device_id, sizeof(device_id), "%ld", id);
        kind = pairing_kind_state_ex(dev_obj, dev_end, device_id, cookies, settings, &state, reason, sizeof(reason));
        if (!kind) continue;
        device_top_string(dev_obj, "Name", name, sizeof(name));
        fprintf(f, "%s{\"deviceId\":\"%s\",\"kind\":\"%s\",\"state\":\"%s\"", first ? "" : ",", device_id, kind, state);
        if (reason[0]) fprintf(f, ",\"reason\":\"%s\"", reason);
        fputs(",\"name\":", f);
        json_write_string(f, name);
        fputs("}", f);
        first = 0;
    }
    fputs("]}\n", f);
    fclose(f);
    free(raw);
    free(cookies);
    free(settings);
}

/* -- Pairing a device the stock engine pairs (docs/API.md "Pairing") --------
 * Two kinds the stock engine keeps the pairing for, so these routes write
 * the engine's own files:
 *
 *   ip-register  A stock IP device whose DeviceList entry has a
 *                RegisterSection (a Sony Bravia). The hub sends that
 *                template itself: without a code the TV shows one; with
 *                "Authorization: Basic base64(':'+code)" it answers 200 and
 *                Set-Cookie auth=…. The cookie and the code go into the
 *                engine's cookies file (the engine renews the cookie with the
 *                code) and the engine reloads. The engine's own
 *                startippair/finishippair never finished (607, the TV 401).
 *   bluetooth    A stock Bluetooth profile (a Shield). The engine pairs it:
 *                bluetoothunpairing clears the old target, bluetoothpairing
 *                advertises "Harmony Keyboard" (401 = waiting for the person
 *                to pick it on the device), and once picked, bluetoothpairing
 *                again answers 200 with the address, which the engine saves.
 *
 * Each call stands alone (there is no long-lived process between start and
 * finish), so finish takes the address again and checks it again. Nothing
 * here returns or logs the cookie, the code or the Authorization header: the
 * code is a long-lived credential (the engine renews with it).
 */
#ifndef HUB_CLIENT_ID_FILE /* the engine registers with the Wi-Fi MAC */
#define HUB_CLIENT_ID_FILE "/sys/class/net/ath0/address"
#endif
#define IP_REGISTER_CLIENT_NAME "Logitech Harmony" /* what the engine sends */
#define IP_REGISTER_TIMEOUT_S 10
#define SSDP_WAIT_MS 2500
#ifndef BT_PAIRING_SESSION /* one Bluetooth pairing at a time; its time limit */
#define BT_PAIRING_SESSION "/var/volatile/codex-pairing-bt"
#endif
#ifndef BT_PAIRING_LIMIT_S
#define BT_PAIRING_LIMIT_S 180
#endif
#ifndef BT_DISCOVERABLE_OFF_CMD /* tests replace it: it changes the adapter */
#define BT_DISCOVERABLE_OFF_CMD \
    "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | " \
    "sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --dest=org.bluez " \
    "\"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; fi; hciconfig hci0 pscan 2>&1"
#endif

static int hold_send_all(int fd, const unsigned char *data, size_t len);
static void stop_bt_pair_agent(void);

struct pair_target {
    char device_id[24];
    char name[128];
    const char *kind;            /* pairing_kind_state's, or NULL */
    char url[512];               /* RegisterSection, still holding its tokens */
    char method[8];
    char header[1024];
    char body[2048];
    int too_long;                /* a field didn't fit: refuse, don't send half */
    char udn[96];                /* AutoDetectedDevice.Id: the TV's UPnP UDN */
    char search[128];            /* the SSDP search target from its USN */
    char bt_address[32];
};

/* The device's pairing details from DeviceList: 1 when found. */
static int pair_target_load(const char *device_id, struct pair_target *t) {
    char *raw;
    const char *p;
    char *end;
    long wanted;
    int found = 0;
    memset(t, 0, sizeof(*t));
    if (!device_id || !device_id[0] || strlen(device_id) >= sizeof(t->device_id)) return 0;
    wanted = strtol(device_id, &end, 10);
    if (wanted <= 0 || *end) return 0;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *state, *sub, *sub_end;
        char reason[32];
        if (!dev_obj || !dev_end) break;
        p = dev_end + 1;
        if (json_long_range(dev_obj, dev_end, "Id-", 0) != wanted) continue;
        found = 1;
        snprintf(t->device_id, sizeof(t->device_id), "%ld", wanted);
        device_top_string(dev_obj, "Name", t->name, sizeof(t->name));
        t->kind = pairing_kind_state(dev_obj, dev_end, t->device_id, NULL, &state, reason, sizeof(reason));
        json_string_range(dev_obj, dev_end, "BTAddress", t->bt_address, sizeof(t->bt_address));
        sub = find_key_range(dev_obj, dev_end, "RegisterSection");
        sub = sub ? strchr(sub + strlen("\"RegisterSection\""), ':') : NULL;
        if (sub) {
            sub++;
            while (sub < dev_end && isspace((unsigned char)*sub)) sub++;
            sub_end = *sub == '{' ? find_matching_json(sub, '{', '}') : NULL;
            if (sub_end && sub_end <= dev_end) {
                json_string_range(sub, sub_end, "Url", t->url, sizeof(t->url));
                json_string_range(sub, sub_end, "Method", t->method, sizeof(t->method));
                json_string_range(sub, sub_end, "Header", t->header, sizeof(t->header));
                json_string_range(sub, sub_end, "Body", t->body, sizeof(t->body));
                t->too_long = strlen(t->url) + 1 >= sizeof(t->url) || strlen(t->method) + 1 >= sizeof(t->method) ||
                    strlen(t->header) + 1 >= sizeof(t->header) || strlen(t->body) + 1 >= sizeof(t->body);
            }
        }
        sub = find_key_range(dev_obj, dev_end, "AutoDetectedDevice");
        sub = sub ? strchr(sub + strlen("\"AutoDetectedDevice\""), ':') : NULL;
        if (sub) {
            sub++;
            while (sub < dev_end && isspace((unsigned char)*sub)) sub++;
            sub_end = *sub == '{' ? find_matching_json(sub, '{', '}') : NULL;
            if (sub_end && sub_end <= dev_end) {
                char usn[256], *st;
                json_string_range(sub, sub_end, "Id", t->udn, sizeof(t->udn));
                /* USN is "uuid:<udn>::<search target>". */
                if (json_string_range(sub, sub_end, "USN", usn, sizeof(usn)) && (st = strstr(usn, "::")) != NULL &&
                    st[2] && strlen(st + 2) < sizeof(t->search) && !strpbrk(st + 2, "\r\n")) {
                    snprintf(t->search, sizeof(t->search), "%s", st + 2);
                }
            }
        }
        break;
    }
    free(raw);
    return found;
}

/* The device's pairing kind (pairing_kind_state's), or NULL. */
static const char *device_pairing_kind(const char *device_id) {
    struct pair_target t;
    return pair_target_load(device_id, &t) ? t.kind : NULL;
}

/* A dotted-quad address on a private network (RFC 1918): a TV on the LAN.
 * Pairing sends a request there, so nothing else is accepted. */
static int pairing_host_allowed(const char *host) {
    struct in_addr a;
    unsigned long v;
    int dots = 0;
    const char *c;
    if (!host || !host[0] || strlen(host) > 15) return 0;
    for (c = host; *c; c++) {
        if (*c == '.') dots++;
        else if (!isdigit((unsigned char)*c)) return 0;
    }
    if (dots != 3 || inet_pton(AF_INET, host, &a) != 1) return 0;
    v = ntohl(a.s_addr);
#ifdef PAIRING_ALLOW_LOOPBACK /* tools/pairing-engine-test's fake TV */
    if ((v >> 24) == 127) return 1;
#endif
    return (v >> 24) == 10 || (v >> 20) == 0xAC1 || (v >> 16) == 0xC0A8;
}

/* The hub's client id for registrations: its Wi-Fi MAC, as the engine sends
 * it (the TV binds the cookie to it, and the engine renews with it). */
static int hub_client_id(char *out, size_t len) {
    char mac[32];
    size_t i;
    mac[0] = 0;
    read_text(HUB_CLIENT_ID_FILE, mac, sizeof(mac));
    chomp(mac);
    if (strlen(mac) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i % 3 == 2 ? mac[i] != ':' : !isxdigit((unsigned char)mac[i])) return 0;
        mac[i] = (char)tolower((unsigned char)mac[i]);
    }
    snprintf(out, len, "%s", mac);
    return 1;
}

struct register_values {
    const char *ip, *client_id, *client_name, *authorization;
};

/* The template with its tokens filled, like the engine's ipmanager: plain
 * substitution; a token this doesn't know stays as it is. -1 when the result
 * doesn't fit. */
static int register_fill(const char *tpl, const struct register_values *v, char *out, size_t len) {
    static const char *names[] = {"{IP}", "{clientId}", "{clientName}", "{Authorization}"};
    const char *vals[4];
    size_t o = 0, i;
    vals[0] = v->ip; vals[1] = v->client_id; vals[2] = v->client_name; vals[3] = v->authorization;
    if (!len) return -1;
    while (*tpl) {
        const char *put = NULL;
        size_t skip = 1, plen;
        for (i = 0; i < 4; i++) {
            size_t nl = strlen(names[i]);
            if (strncmp(tpl, names[i], nl) == 0) {
                put = vals[i] ? vals[i] : "";
                skip = nl;
                break;
            }
        }
        if (!put) {
            if (o + 1 >= len) return -1;
            out[o++] = *tpl;
        } else {
            plen = strlen(put);
            if (o + plen >= len) return -1;
            memcpy(out + o, put, plen);
            o += plen;
        }
        tpl += skip;
    }
    out[o] = 0;
    return 0;
}

/* The URL template must send to the chosen address and nowhere else:
 * "http://{IP}" then an optional ":port", then the path. */
static int register_url_parts(const char *url_tpl, int *port, char *path, size_t path_len) {
    const char *p;
    long n = 80;
    char *end;
    if (strncmp(url_tpl, "http://{IP}", 11) != 0) return 0;
    p = url_tpl + 11;
    if (*p == ':') {
        n = strtol(p + 1, &end, 10);
        if (end == p + 1 || n < 1 || n > 65535) return 0;
        p = end;
    }
    if (*p != '/' || strlen(p) >= path_len) return 0;
    for (end = (char *)p; *end; end++) if ((unsigned char)*end <= ' ' || *end == 0x7f) return 0;
    *port = (int)n;
    snprintf(path, path_len, "%s", p);
    return 1;
}

/* The template's Header member is a JSON object of strings, such as
 * {"Authorization":"{Authorization}"}. Each filled header goes into out as
 * "Name: value\r\n"; one that fills to nothing is left out (no code yet).
 * 0 when the template isn't one this can send. */
static int register_headers(const char *tpl, const struct register_values *v, char *out, size_t len) {
    const char *p = tpl;
    size_t o = 0;
    out[0] = 0;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) return 1; /* no headers */
    if (*p++ != '{') return 0;
    for (;;) {
        char key[48], raw[256], val[256];
        size_t k = 0, r = 0, i;
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p == '}') return 1;
        if (*p++ != '"') return 0;
        while (*p && *p != '"' && k + 1 < sizeof(key)) key[k++] = *p++;
        key[k] = 0;
        if (*p++ != '"') return 0;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p++ != ':') return 0;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p++ != '"') return 0;
        while (*p && *p != '"' && r + 1 < sizeof(raw)) {
            if (*p == '\\') return 0;
            raw[r++] = *p++;
        }
        raw[r] = 0;
        if (*p++ != '"') return 0;
        if (!k) return 0;
        for (i = 0; i < k; i++) if (!isalnum((unsigned char)key[i]) && key[i] != '-') return 0;
        if (strcasecmp(key, "Host") == 0 || strcasecmp(key, "Content-Length") == 0 ||
            strcasecmp(key, "Connection") == 0 || strcasecmp(key, "Transfer-Encoding") == 0) continue;
        if (register_fill(raw, v, val, sizeof(val)) != 0 || strpbrk(val, "\r\n")) return 0;
        if (!val[0]) continue;
        if (o + k + strlen(val) + 5 >= len) return 0;
        o += (size_t)snprintf(out + o, len - o, "%s: %s\r\n", key, val);
    }
}

/* One HTTP request to the TV. The status code, or -1 when nothing answers at
 * that address (connection refused or timed out), -2 when the answer isn't
 * HTTP. The auth cookie from Set-Cookie ("auth=…") goes into cookie. */
static int register_http(const char *host, int port, const char *method, const char *path, const char *headers,
        const char *body, char *cookie, size_t cookie_len) {
    struct sockaddr_in addr;
    struct timeval tv = {IP_REGISTER_TIMEOUT_S, 0};
    char req[5120], resp[8192], hostport[32], *line;
    long long deadline;
    size_t got = 0, blen = body ? strlen(body) : 0;
    int fd, flags, n, status;
    fd_set wf;
    if (cookie_len) cookie[0] = 0;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) return -1;
    if (port == 80) snprintf(hostport, sizeof(hostport), "%s", host);
    else snprintf(hostport, sizeof(hostport), "%s:%d", host, port);
    n = snprintf(req, sizeof(req),
        "%s %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/json; charset=UTF-8\r\n%s"
        "Content-Length: %lu\r\nConnection: close\r\n\r\n",
        method, path, hostport, headers, (unsigned long)blen);
    if (n < 0 || (size_t)n + blen >= sizeof(req)) return -2;
    memcpy(req + n, body ? body : "", blen);
    n += (int)blen;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    /* Connect without blocking past the timeout: a TV that's off drops
     * packets instead of refusing. */
    flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = 0;
        socklen_t elen = sizeof(err);
        struct timeval ctv = {5, 0};
        if (errno != EINPROGRESS) { close(fd); return -1; }
        FD_ZERO(&wf);
        FD_SET(fd, &wf);
        if (select(fd + 1, NULL, &wf, NULL, &ctv) <= 0 ||
            getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) { close(fd); return -1; }
    }
    fcntl(fd, F_SETFL, flags);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (hold_send_all(fd, (const unsigned char *)req, (size_t)n) != 0) { close(fd); return -1; }
    /* One deadline for the whole answer: SO_RCVTIMEO restarts on every
     * read, and a device that sends a byte at a time would hold the child. */
    deadline = now_unix_ms() + IP_REGISTER_TIMEOUT_S * 1000LL;
    while (got < sizeof(resp) - 1 && now_unix_ms() < deadline) {
        ssize_t r = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
        resp[got] = 0;
        if (strstr(resp, "\r\n\r\n")) break; /* the status and headers are all this needs */
    }
    close(fd);
    resp[got] = 0;
    if (strncmp(resp, "HTTP/1.", 7) != 0 || got < 12) return -2;
    status = atoi(resp + 9);
    if (status < 100 || status > 599) return -2;
    for (line = strstr(resp, "\r\n"); line && line[2] && !(line[2] == '\r' && line[3] == '\n'); line = strstr(line + 2, "\r\n")) {
        const char *a = line + 2, *e;
        if (strncasecmp(a, "Set-Cookie:", 11) != 0) continue;
        /* The cookie named auth, first in the header; its value only
         * cookie characters (RFC 6265), so it goes into the engine's JSON
         * file as it is. Anything else is refused. */
        for (a += 11; *a == ' ' || *a == '\t'; a++) {}
        if (strncmp(a, "auth=", 5) != 0) continue;
        for (e = a + 5; *e > 0x20 && *e < 0x7f && *e != '"' && *e != ',' && *e != ';' && *e != '\\'; e++) {}
        if (e > a + 5 && (*e == ';' || *e == '\r' || *e == ' ' || *e == '\t') && (size_t)(e - a) < cookie_len) {
            memcpy(cookie, a, (size_t)(e - a));
            cookie[e - a] = 0;
        }
    }
    return status;
}

/* Stores the TV's cookie and code for device_id in the engine's cookies file,
 * keeping every other device's entry; the engine rewrites the file itself (a
 * renewal, or clearing a refused one), so it is read again right before
 * writing. 0 on success; -1 when the file holds something this won't
 * rewrite. */
static int engine_cookie_store(const char *device_id, const char *cookie, const char *pin) {
    char *raw, *esc_cookie, *esc_pin, *entry;
    const char *obj, *obj_end, *p;
    size_t len = 0, entry_len;
    char needle[48];
    int rc = -1;
    esc_cookie = json_escape_alloc(cookie);
    esc_pin = json_escape_alloc(pin);
    entry_len = strlen(device_id) + (esc_cookie ? strlen(esc_cookie) : 0) + (esc_pin ? strlen(esc_pin) : 0) + 64;
    entry = (char *)malloc(entry_len);
    if (!esc_cookie || !esc_pin || !entry) goto out;
    /* json_escape_alloc returns the string with its quotes. */
    snprintf(entry, entry_len, "\"%s\":{\"{cookie}\":%s,\"{renewpin}\":%s}", device_id, esc_cookie, esc_pin);
    errno = 0;
    raw = read_file_alloc(ENGINE_COOKIES, 65536, &len);
    if (!raw && access(ENGINE_COOKIES, F_OK) == 0) goto out; /* there, but unreadable or too big: keep it */
    if (!raw && errno != ENOENT) goto out;
    for (p = raw; p && *p && isspace((unsigned char)*p); p++) {}
    if (!raw || !*p) {
        char *fresh = (char *)malloc(entry_len + 16);
        free(raw);
        if (!fresh) goto out;
        snprintf(fresh, entry_len + 16, "{\"cookie\":{%s}}", entry);
        rc = write_credentials_atomic(ENGINE_COOKIES, fresh, strlen(fresh));
        free(fresh);
        goto out;
    }
    if (*p != '{' || !find_matching_json(p, '{', '}')) { free(raw); goto out; }
    obj = json_top_member(raw, "cookie");
    if (obj && *obj == '[') {
        /* The engine encodes an emptied table as [] (after clearing a refused
         * registration): that's an empty object. A non-empty array isn't. */
        const char *q = obj + 1, *close;
        while (*q && isspace((unsigned char)*q)) q++;
        if (*q != ']') { free(raw); goto out; }
        close = q;
        if (replace_span(&raw, &len, (size_t)(obj - raw), (size_t)(close + 1 - raw), "{}") != 0) { free(raw); goto out; }
        obj = json_top_member(raw, "cookie");
    }
    if (!obj) {
        /* Other members but no cookies yet: add the member first. */
        char *member = (char *)malloc(entry_len + 32);
        const char *q = p + 1;
        while (*q && isspace((unsigned char)*q)) q++;
        if (!member) { free(raw); goto out; }
        snprintf(member, entry_len + 32, "\"cookie\":{%s}%s", entry, *q == '}' ? "" : ",");
        rc = replace_span(&raw, &len, (size_t)(p + 1 - raw), (size_t)(p + 1 - raw), member);
        free(member);
    } else {
        if (*obj != '{' || !(obj_end = find_matching_json(obj, '{', '}'))) { free(raw); goto out; }
        int replaced = 0;
        snprintf(needle, sizeof(needle), "\"%s\"", device_id);
        for (p = obj + 1; (p = strstr(p, needle)) != NULL && p < obj_end; p += strlen(needle)) {
            const char *v = p + strlen(needle), *v_end;
            while (isspace((unsigned char)*v)) v++;
            if (*v != ':') continue;
            v++;
            while (isspace((unsigned char)*v)) v++;
            v_end = *v == '{' ? find_matching_json(v, '{', '}') : NULL;
            if (!v_end || v_end > obj_end) { free(raw); goto out; }
            /* Replace the whole member: its key and value. raw moves. */
            rc = replace_span(&raw, &len, (size_t)(p - raw), (size_t)(v_end + 1 - raw), entry);
            replaced = 1;
            break;
        }
        if (!replaced) {
            const char *q = obj + 1;
            char *member = (char *)malloc(entry_len + 4);
            while (*q && isspace((unsigned char)*q)) q++;
            if (!member) { free(raw); goto out; }
            snprintf(member, entry_len + 4, "%s%s", entry, *q == '}' ? "" : ",");
            rc = replace_span(&raw, &len, (size_t)(obj + 1 - raw), (size_t)(obj + 1 - raw), member);
            free(member);
        }
    }
    if (rc == 0) rc = write_credentials_atomic(ENGINE_COOKIES, raw, len);
    free(raw);
out:
    free(esc_cookie);
    free(esc_pin);
    free(entry);
    return rc;
}

/* The code the engine holds for device_id ({renewpin}), for a TV that
 * registered the hub again without showing one: 1 with it in pin. */
static int engine_cookie_pin(const char *device_id, char *pin, size_t len) {
    char *raw = read_file_alloc(ENGINE_COOKIES, 65536, NULL), needle[48];
    const char *obj, *obj_end, *p;
    int found = 0;
    pin[0] = 0;
    obj = raw ? json_top_member(raw, "cookie") : NULL;
    obj_end = obj && *obj == '{' ? find_matching_json(obj, '{', '}') : NULL;
    snprintf(needle, sizeof(needle), "\"%s\"", device_id);
    for (p = obj_end ? obj + 1 : NULL; p && (p = strstr(p, needle)) != NULL && p < obj_end; p += strlen(needle)) {
        const char *v = p + strlen(needle), *v_end;
        while (isspace((unsigned char)*v)) v++;
        if (*v != ':') continue;
        for (v++; isspace((unsigned char)*v); v++) {}
        v_end = *v == '{' ? find_matching_json(v, '{', '}') : NULL;
        found = v_end && json_string_range(v, v_end, "{renewpin}", pin, len);
        break;
    }
    free(raw);
    return found;
}

/* A Bluetooth address as aa:bb:cc:dd:ee:ff (either case), not all zeros. */
static int bt_address_ok(const char *a) {
    size_t i;
    if (!a || strlen(a) != 17 || strcmp(a, "00:00:00:00:00:00") == 0) return 0;
    for (i = 0; i < 17; i++) if (i % 3 == 2 ? a[i] != ':' : !isxdigit((unsigned char)a[i])) return 0;
    return 1;
}

/* DeviceList's BTAddress for the device, which the Bluetooth pre-connect
 * (find_ir_bluetooth_target) uses: set to the address the engine paired. */
static int device_bt_address_set(const char *device_id, const char *address) {
    char *raw, quoted[24];
    const char *p;
    size_t len;
    long wanted = strtol(device_id, NULL, 10);
    int rc = -1;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    for (p = raw; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *dev_obj = strchr(p, '{');
        const char *dev_end = dev_obj ? find_matching_json(dev_obj, '{', '}') : NULL;
        const char *k, *v, *v_end;
        if (!dev_obj || !dev_end) break;
        p = dev_end + 1;
        if (json_long_range(dev_obj, dev_end, "Id-", 0) != wanted) continue;
        k = find_key_range(dev_obj, dev_end, "BTAddress");
        v = k ? strchr(k + strlen("\"BTAddress\""), ':') : NULL;
        if (!v || v >= dev_end) break;
        for (v++; v < dev_end && isspace((unsigned char)*v); v++) {}
        if (strncmp(v, "null", 4) == 0) v_end = v + 4;
        else if (*v == '"' && (v_end = strchr(v + 1, '"')) != NULL && v_end < dev_end) v_end++;
        else break;
        snprintf(quoted, sizeof(quoted), "\"%s\"", address);
        backup_resources();
        if (replace_span(&raw, &len, (size_t)(v - raw), (size_t)(v_end - raw), quoted) == 0 &&
            (rc = write_file_atomic(DEVICE_LIST, raw, len)) == 0) request_resource_reload();
        break;
    }
    free(raw);
    return rc;
}

/* An engine Bluetooth pairing call for the device: its reply code (-1 when
 * the engine didn't answer), the reply in reply. */
static int engine_bt_call(const char *cmd, const char *device_id, char *reply, size_t len) {
    char params[64];
    snprintf(params, sizeof(params), "{\"deviceId\":\"%s\"}", device_id);
    if (harmony_hbus_call(cmd, params, reply, len) != 0 && !strstr(reply, "\"code\"")) return -1;
    return engine_reply_code_or(reply, -1);
}

/* Ends what start began: the hub stops being discoverable, and the time
 * limit below has nothing left to do. */
static void bt_discoverable_off(void) {
    char out[1024];
    unlink(BT_PAIRING_SESSION);
    run_cmd_timed(BT_DISCOVERABLE_OFF_CMD, out, sizeof(out), BT_CMD_TIMEOUT_MS);
}

static int spawn_detached(const char *cmd); /* no inherited descriptors */

/* A tab that closes or loses the network during "select" never cancels, so
 * start also leaves a timer: after BT_PAIRING_LIMIT_S it turns
 * discoverability off, unless finish, cancel or a newer start came first
 * (each replaces or removes the session file, which holds a token). */
static void bt_pairing_time_limit(void) {
    char token[48], cmd[1024];
    FILE *f;
    snprintf(token, sizeof(token), "%ld-%ld", (long)getpid(), (long)time(NULL));
    f = fopen(BT_PAIRING_SESSION, "w");
    if (!f) return;
    fputs(token, f);
    fclose(f);
    snprintf(cmd, sizeof(cmd),
        "sleep %d; if [ \"$(cat " BT_PAIRING_SESSION " 2>/dev/null)\" = '%s' ]; then rm -f " BT_PAIRING_SESSION "; "
        BT_DISCOVERABLE_OFF_CMD "; fi",
        BT_PAIRING_LIMIT_S, token);
    /* Detached, not "cmd &": a background shell would keep this request's
     * socket open, so the reply wouldn't end until the timer did. */
    (void)spawn_detached(cmd);
}

static void send_pairing_reply(int fd, const char *status, const char *step, const char *error, const char *extra) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":%s", error ? "false" : "true");
    if (step) fprintf(f, ",\"step\":\"%s\"", step);
    if (error) {
        fputs(",\"error\":", f);
        json_write_string(f, error);
    }
    if (extra) fputs(extra, f);
    fputs("}\n", f);
    fclose(f);
}

/* The device a pairing request names, as a pair target of a kind these
 * routes pair; 0 after answering the request when it isn't one. */
static int pairing_request_target(int fd, const struct request *req, struct pair_target *t) {
    char device_id[24];
    if (json_top_string(req->body ? req->body : "", "deviceId", device_id, sizeof(device_id)) != 1 || !device_id[0]) {
        send_pairing_reply(fd, "400 Bad Request", NULL, "Say which device: deviceId.", NULL);
        return 0;
    }
    if (!pair_target_load(device_id, t)) {
        send_pairing_reply(fd, "404 Not Found", NULL, "There's no such device on this hub.", NULL);
        return 0;
    }
    if (!t->kind || (strcmp(t->kind, "ip-register") != 0 && strcmp(t->kind, "bluetooth") != 0)) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device doesn't pair here. Network TVs and LG TVs pair from their own pages.", NULL);
        return 0;
    }
    return 1;
}

/* The ip-register request: code "" for the first one (the TV shows a code). */
static int ip_register_send(int fd, const struct pair_target *t, const char *host, const char *code, char *cookie, size_t cookie_len) {
    char client_id[24], auth[64], basic[32], path[512], filled[640], headers[1536], body[2560];
    struct register_values v;
    int port, status;
    if (t->too_long || !register_url_parts(t->url, &port, path, sizeof(path)) ||
        !(t->method[0] == 0 || strcmp(t->method, "POST") == 0 || strcmp(t->method, "GET") == 0)) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device's pairing details aren't a kind the hub can send.", NULL);
        return -3;
    }
    if (!hub_client_id(client_id, sizeof(client_id))) {
        send_pairing_reply(fd, "500 Internal Server Error", NULL, "The hub couldn't read its own network address.", NULL);
        return -3;
    }
    auth[0] = 0;
    if (code && code[0]) {
        char userpass[16];
        snprintf(userpass, sizeof(userpass), ":%s", code);
        base64_encode_text(userpass, basic, sizeof(basic));
        snprintf(auth, sizeof(auth), "Basic %s", basic);
    }
    v.ip = host;
    v.client_id = client_id;
    v.client_name = IP_REGISTER_CLIENT_NAME;
    v.authorization = auth;
    /* The path keeps the template's tokens until here. */
    if (register_fill(path, &v, filled, sizeof(filled)) != 0 || strpbrk(filled, " \r\n") ||
        register_fill(t->body, &v, body, sizeof(body)) != 0 ||
        !register_headers(t->header, &v, headers, sizeof(headers))) {
        send_pairing_reply(fd, "409 Conflict", NULL,
            "This device's pairing details aren't a kind the hub can send.", NULL);
        return -3;
    }
    status = register_http(host, port, t->method[0] ? t->method : "POST", filled, headers, body, cookie, cookie_len);
    memset(auth, 0, sizeof(auth));
    memset(basic, 0, sizeof(basic));
    return status;
}

static void ip_register_unreachable(int fd, const char *host, int status) {
    char msg[256];
    if (status == -1) {
        snprintf(msg, sizeof(msg), "Nothing answered at %s. Check that the TV is on and the address is right.", host);
    } else if (status == 403) {
        snprintf(msg, sizeof(msg), "The TV refused. Turn on its IP control: on a Sony, Settings, Network, Home network, "
            "IP control, then set Authentication to Normal (or Normal and Pre-Shared Key).");
    } else if (status == 404) {
        snprintf(msg, sizeof(msg), "The device at %s doesn't take pairing requests. Check the address is the TV's.", host);
    } else if (status < 100) {
        snprintf(msg, sizeof(msg), "The device at %s didn't answer like a TV. Check the address is the TV's.", host);
    } else if (status == 200) {
        snprintf(msg, sizeof(msg), "The TV accepted the hub but sent no registration back. Try again.");
    } else {
        snprintf(msg, sizeof(msg), "The TV answered %d. Check the address is the TV's, and try again.", status);
    }
    send_pairing_reply(fd, "502 Bad Gateway", NULL, msg, NULL);
}

/* The TV registered the hub: keep the cookie and code where the engine
 * reads them, and reload the engine so it does. */
static void ip_register_done(int fd, const struct pair_target *t, const char *cookie, const char *code) {
    if (engine_cookie_store(t->device_id, cookie, code) != 0) {
        send_pairing_reply(fd, "500 Internal Server Error", NULL,
            "The TV accepted the hub, but the hub couldn't save it. Try again.", NULL);
        return;
    }
    request_resource_reload_names("all\n");
    pairing_marker_remove(t->device_id);
    send_pairing_reply(fd, "200 OK", "done", NULL, ",\"reloading\":true");
}

/* The engine paired the device (bluetoothpairing answered 200 with its
 * address): DeviceList gets the address for the pre-connect, and the hub
 * stops being discoverable.
 *
 * #308: pairing again from Settings goes through bluetoothunpairing first.
 * That removes the engine's btAddresses entry but leaves properties.btAddress,
 * so bluetoothpairing connects to the same address, compares equal, and writes
 * nothing (device.lua:492-500). The entry the screen remotes need would stay
 * gone until the next reboot. Put it back now, after every successful pair. */
static int bt_link_key_present(const char *address);

/* bluetoothd can write linkkeys just after bluetoothpairing answers, and
 * repair_engine_bt_pairing_records() only records a device BlueZ has a key
 * for. Retry for a short, bounded time when the key is not there yet. The
 * child is detached: the pairing reply must not wait on the radio. */
static void bt_pairing_record_retry(const char *address) {
    static const unsigned char delays_s[] = {1, 2, 4};
    char peer[32];
    pid_t pid;
    size_t i;

    if (!bt_address_ok(address)) return;
    snprintf(peer, sizeof(peer), "%s", address);
    pid = fork();
    if (pid != 0) return;
    /* No request descriptors: the reply must end without this child. */
    setsid();
    for (i = 0; i < 256; i++) close((int)i);
    for (i = 0; i < sizeof(delays_s); i++) {
        sleep(delays_s[i]);
        if (bt_link_key_present(peer)) {
            repair_engine_bt_pairing_records();
            break;
        }
    }
    _exit(0);
}

/* Rebuild the record right after a successful engine pair. The reply carries
 * the address the engine connected to; the DeviceList address is the fallback
 * for a reply that leaves it out. */
static void bt_pairing_record_after_pair(const struct pair_target *t, const char *reply) {
    char address[32];
    const char *paired = t->bt_address;

    if (json_string_range(reply, NULL, "bdaddr", address, sizeof(address)) && bt_address_ok(address)) {
        paired = address;
    }
    repair_engine_bt_pairing_records();
    /* The engine wrote it, or it is already there, when BlueZ has the key.
     * Otherwise bluetoothd may not have saved linkkeys yet: retry. */
    if (bt_address_ok(paired) && !bt_link_key_present(paired)) bt_pairing_record_retry(paired);
}

static void bt_paired(int fd, const struct pair_target *t, const char *reply) {
    char address[32];
    if (json_string_range(reply, NULL, "bdaddr", address, sizeof(address)) && bt_address_ok(address) &&
        strcasecmp(address, t->bt_address) != 0) {
        device_bt_address_set(t->device_id, address);
    }
    bt_pairing_record_after_pair(t, reply);
    bt_discoverable_off();
    pairing_marker_remove(t->device_id);
    send_pairing_reply(fd, "200 OK", "done", NULL, NULL);
}

/* POST /api/pairing/start {deviceId, host?}: the device shows a code
 * (ip-register, "code") or offers "Harmony Keyboard" (bluetooth, "select"). */
static void render_pairing_start(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "ip-register") == 0) {
        char host[32], cookie[512];
        int status;
        if (json_top_string(req->body, "host", host, sizeof(host)) != 1 || !pairing_host_allowed(host)) {
            send_pairing_reply(fd, "400 Bad Request", NULL,
                "Give the TV's address on your network, four numbers such as 192.168.1.40.", NULL);
            return;
        }
        status = ip_register_send(fd, &t, host, "", cookie, sizeof(cookie));
        if (status == -3) return;
        if (status == 401) {
            send_pairing_reply(fd, "200 OK", "code", NULL, NULL);
        } else if (status == 200 && cookie[0]) {
            /* The TV registered the hub without a code: it knows this hub
             * already. The engine renews with the code it was paired with,
             * so keep that one; without one, the TV has to forget the hub. */
            char pin[16];
            if (engine_cookie_pin(t.device_id, pin, sizeof(pin))) {
                ip_register_done(fd, &t, cookie, pin);
            } else {
                send_pairing_reply(fd, "409 Conflict", NULL,
                    "The TV knows this hub already, so it shows no code, and the hub needs one to keep the TV "
                    "registered. On the TV, remove “Logitech Harmony” from its remote devices (on a Sony: "
                    "Settings, Network, Home network, Remote device settings, Deregister remote device), then "
                    "start again.", ",\"alreadyRegistered\":true");
            }
            memset(pin, 0, sizeof(pin));
        } else {
            ip_register_unreachable(fd, host, status);
        }
        memset(cookie, 0, sizeof(cookie));
        return;
    }
    /* bluetooth: clear the old target, then advertise. */
    stop_bt_pair_agent(); /* one pairing at a time on the radio */
    engine_bt_call("harmony.engine?bluetoothunpairing", t.device_id, reply, sizeof(reply));
    switch (engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply))) {
    case 401:
        bt_pairing_time_limit();
        send_pairing_reply(fd, "200 OK", "select", NULL, NULL);
        return;
    case 200: /* it connected at once */
        bt_paired(fd, &t, reply);
        return;
    default: {
        char extra[48];
        snprintf(extra, sizeof(extra), ",\"engineCode\":%d", engine_reply_code_or(reply, 0));
        bt_discoverable_off();
        send_pairing_reply(fd, "502 Bad Gateway", NULL, "The hub couldn't start Bluetooth pairing. Try again.", extra);
        return;
    }
    }
}

/* POST /api/pairing/finish {deviceId, host?, code?}: ip-register sends the
 * code; bluetooth asks the engine whether the device picked the hub. */
static void render_pairing_finish(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "ip-register") == 0) {
        char host[32], code[12], cookie[512];
        size_t i, n;
        int status;
        if (json_top_string(req->body, "host", host, sizeof(host)) != 1 || !pairing_host_allowed(host)) {
            send_pairing_reply(fd, "400 Bad Request", NULL,
                "Give the TV's address on your network, four numbers such as 192.168.1.40.", NULL);
            return;
        }
        n = json_top_string(req->body, "code", code, sizeof(code)) == 1 ? strlen(code) : 0;
        for (i = 0; i < n; i++) if (!isdigit((unsigned char)code[i])) n = 0;
        if (n < 4 || n > 8) {
            send_pairing_reply(fd, "400 Bad Request", NULL, "Type the code from the TV: 4 digits.", NULL);
            return;
        }
        status = ip_register_send(fd, &t, host, code, cookie, sizeof(cookie));
        if (status == -3) {
            memset(code, 0, sizeof(code));
            return;
        }
        if (status == 200 && cookie[0]) {
            ip_register_done(fd, &t, cookie, code);
        } else if (status == 200) {
            send_pairing_reply(fd, "502 Bad Gateway", NULL,
                "The TV accepted the code but sent no registration back. Try again.", NULL);
        } else if (status == 401) {
            /* A Sony shows a new code after a wrong one. */
            send_pairing_reply(fd, "409 Conflict", NULL,
                "The TV didn't accept that code. Ask for a new one and type it.", ",\"wrongCode\":true");
        } else {
            ip_register_unreachable(fd, host, status);
        }
        memset(code, 0, sizeof(code));
        memset(cookie, 0, sizeof(cookie));
        return;
    }
    switch (engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply))) {
    case 200:
        bt_paired(fd, &t, reply);
        return;
    case 401:
        send_pairing_reply(fd, "200 OK", "select", NULL, ",\"waiting\":true");
        return;
    default: {
        char extra[48];
        snprintf(extra, sizeof(extra), ",\"engineCode\":%d", engine_reply_code_or(reply, 0));
        bt_discoverable_off();
        send_pairing_reply(fd, "502 Bad Gateway", NULL, "The hub couldn't check the pairing. Try again.", extra);
        return;
    }
    }
}

/* POST /api/pairing/cancel {deviceId}: stop offering the hub over
 * Bluetooth. Start's bluetoothunpairing made the engine forget the device,
 * but the device keeps its bond: once the link is up, bluetoothpairing
 * answers 200 and the engine saves the address again. The link may still be
 * up; if not (the device went to sleep), the hub connects to the address in
 * DeviceList, as before a send, and asks again. So a cancelled pairing
 * loses nothing. Nothing to undo for ip-register. */
static void render_pairing_cancel(int fd, const struct request *req) {
    struct pair_target t;
    char reply[2048], detail[256];
    if (!pairing_request_target(fd, req, &t)) return;
    if (strcmp(t.kind, "bluetooth") == 0) {
        int code = engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply));
        if (code != 200 && bt_address_ok(t.bt_address) &&
            ensure_ir_bluetooth_connection(t.device_id, detail, sizeof(detail)) >= 0) {
            code = engine_bt_call("harmony.engine?bluetoothpairing", t.device_id, reply, sizeof(reply));
        }
        if (code == 200) {
            bt_paired(fd, &t, reply);
            return;
        }
        bt_discoverable_off();
    }
    send_pairing_reply(fd, "200 OK", NULL, NULL, NULL);
}

/* One SSDP answer: -1 when it isn't about the search target (some devices
 * answer every search), else 1 when its USN line carries the UDN, 0 when
 * not. buf is changed (the USN line is cut at its end). */
static int ssdp_answer_match(char *buf, const char *search, const char *udn) {
    char *usn, *eol;
    if (!ci_find(buf, search)) return -1;
    usn = (char *)ci_find(buf, "\nUSN:");
    if (!usn) return 0;
    eol = strpbrk(usn + 1, "\r\n");
    if (eol) *eol = 0;
    return ci_find(usn, udn) != NULL;
}

/* GET /api/pairing/find?deviceId=: where the device is on the network, by
 * an SSDP search for its search target, matched by its UDN. found lists
 * each private address that answered; match is true for the device's own.
 * searched is false when DeviceList says nothing to search for. */
static void render_pairing_find(int fd, const struct request *req) {
    struct pair_target t;
    char device_id[24], hosts[16][16];
    int matches[16], nhosts = 0, i, s = -1;
    FILE *f;
    const char *q = strchr(req->path, '?');
    device_id[0] = 0;
    if (q && strncmp(q + 1, "deviceId=", 9) == 0) {
        size_t n = strspn(q + 10, "0123456789");
        if (n > 0 && n < sizeof(device_id)) {
            memcpy(device_id, q + 10, n);
            device_id[n] = 0;
        }
    }
    if (!device_id[0] || !pair_target_load(device_id, &t)) {
        send_pairing_reply(fd, "404 Not Found", NULL, "There's no such device on this hub.", NULL);
        return;
    }
    if (t.search[0] && t.udn[0] && (s = socket(AF_INET, SOCK_DGRAM, 0)) >= 0) {
        char msg[512];
        struct sockaddr_in to;
        struct ifaddrs *ifs = NULL, *a;
        long long until;
        unsigned char ttl = 2;
        int n = snprintf(msg, sizeof(msg),
            "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: %s\r\n\r\n", t.search);
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(1900);
        inet_pton(AF_INET, "239.255.255.250", &to.sin_addr);
        setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        /* Ask on every LAN interface: the hub has no default route. */
        if (getifaddrs(&ifs) == 0) {
            for (a = ifs; a; a = a->ifa_next) {
                struct in_addr via;
                if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK) ||
                    !(a->ifa_flags & IFF_UP)) continue;
                via = ((struct sockaddr_in *)a->ifa_addr)->sin_addr;
                setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof(via));
                sendto(s, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
            }
            freeifaddrs(ifs);
        }
        sendto(s, msg, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to));
        until = now_unix_ms() + SSDP_WAIT_MS;
        while (nhosts < 16) {
            char buf[1536], host[16];
            int match;
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            long long left = until - now_unix_ms();
            struct timeval tv;
            fd_set rf;
            ssize_t got;
            int dup = 0;
            if (left <= 0) break;
            tv.tv_sec = (time_t)(left / 1000);
            tv.tv_usec = (suseconds_t)((left % 1000) * 1000);
            FD_ZERO(&rf);
            FD_SET(s, &rf);
            if (select(s + 1, &rf, NULL, NULL, &tv) <= 0) break;
            got = recvfrom(s, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &flen);
            if (got <= 0) continue;
            buf[got] = 0;
            if (!inet_ntop(AF_INET, &from.sin_addr, host, sizeof(host)) || !pairing_host_allowed(host)) continue;
            if ((match = ssdp_answer_match(buf, t.search, t.udn)) < 0) continue;
            for (i = 0; i < nhosts; i++) if (strcmp(hosts[i], host) == 0) dup = 1;
            if (dup) {
                for (i = 0; i < nhosts; i++)
                    if (strcmp(hosts[i], host) == 0 && match) matches[i] = 1;
                continue;
            }
            snprintf(hosts[nhosts], sizeof(hosts[nhosts]), "%s", host);
            matches[nhosts] = match;
            nhosts++;
        }
        close(s);
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"searched\":%s,\"found\":[", t.search[0] && t.udn[0] ? "true" : "false");
    for (i = 0; i < nhosts; i++)
        fprintf(f, "%s{\"host\":\"%s\",\"match\":%s}", i ? "," : "", hosts[i], matches[i] ? "true" : "false");
    fputs("]}\n", f);
    fclose(f);
}

static int hold_send_all(int fd, const unsigned char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

/* One masked text frame (client frames must be masked). */
static int hold_ws_send_text(int fd, const char *text) {
    unsigned char hdr[8], mask[4] = {0x5a, 0x21, 0x9c, 0x3e}, buf[2048];
    size_t len = strlen(text), hlen = 0, i;
    if (len > sizeof(buf)) return -1;
    hdr[hlen++] = 0x81;
    if (len < 126) {
        hdr[hlen++] = (unsigned char)(0x80 | len);
    } else {
        hdr[hlen++] = 0x80 | 126;
        hdr[hlen++] = (unsigned char)(len >> 8);
        hdr[hlen++] = (unsigned char)(len & 0xff);
    }
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;
    for (i = 0; i < len; i++) buf[i] = (unsigned char)text[i] ^ mask[i & 3];
    if (hold_send_all(fd, hdr, hlen) != 0) return -1;
    return hold_send_all(fd, buf, len);
}

static int hold_ws_open(const char *hub_id) {
    struct sockaddr_in addr;
    struct timeval tv = {2, 0};
    char req[512], resp[2048];
    size_t got = 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8088);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    /* The same upgrade request codex_hbus sends. */
    snprintf(req, sizeof(req),
        "GET /?domain=svcs.myharmony.com&hubId=%s HTTP/1.1\r\n"
        "Host: 127.0.0.1:8088\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n", hub_id);
    if (hold_send_all(fd, (const unsigned char *)req, strlen(req)) != 0) {
        close(fd);
        return -1;
    }
    while (got + 1 < sizeof(resp)) {
        ssize_t n = recv(fd, resp + got, 1, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
        if (got >= 4 && memcmp(resp + got - 4, "\r\n\r\n", 4) == 0) break;
    }
    resp[got] = 0;
    if (!strstr(resp, " 101 ")) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Incoming frames, read without ever blocking the hold loop: bytes are
 * buffered until a whole frame is there, and fragmented text messages are
 * put back together.  Messages up to HOLD_RX_MAX are inspected; anything
 * larger is skipped as it streams past. */
#define HOLD_RX_MAX 16384
struct hold_rx {
    unsigned char buf[HOLD_RX_MAX];
    size_t len;
    unsigned long long skip;
    char msg[HOLD_RX_MAX + 1];
    size_t msg_len;
    int msg_open, msg_dropped;
};

/* Inspect one complete text message. */
static int hold_rx_message(struct hold_rx *rx, const char *id_prefix, char *err, size_t errlen) {
    rx->msg[rx->msg_len] = 0;
    /* The engine only answers a hold request to refuse it. */
    if (strstr(rx->msg, id_prefix) && engine_reply_code(rx->msg) != 200) {
        snprintf(err, errlen, "%s", rx->msg);
        return -1;
    }
    return 0;
}

/* Read what is waiting.  Answers pings.  Returns -1 if the connection is gone
 * or the engine refused one of our requests (its message is copied into
 * err), else 0. */
static int hold_ws_drain(int fd, struct hold_rx *rx, const char *id_prefix, char *err, size_t errlen) {
    for (;;) {
        ssize_t got;
        size_t hlen, i, plen;
        unsigned long long wire;
        unsigned char op;
        int fin;
        if (rx->len < sizeof(rx->buf)) {
            got = recv(fd, rx->buf + rx->len, sizeof(rx->buf) - rx->len, MSG_DONTWAIT);
            if (got == 0) return -1;
            if (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;
            if (got > 0) rx->len += (size_t)got;
        }
        if (rx->skip) {
            size_t n = rx->skip < rx->len ? (size_t)rx->skip : rx->len;
            memmove(rx->buf, rx->buf + n, rx->len - n);
            rx->len -= n;
            rx->skip -= n;
            if (rx->skip) return 0;
            continue;
        }
        if (rx->len < 2) return 0;
        fin = (rx->buf[0] & 0x80) != 0;
        op = rx->buf[0] & 0x0f;
        wire = rx->buf[1] & 0x7f;
        hlen = 2;
        if (wire == 126) {
            if (rx->len < 4) return 0;
            wire = ((unsigned long long)rx->buf[2] << 8) | rx->buf[3];
            hlen = 4;
        } else if (wire == 127) {
            if (rx->len < 10) return 0;
            for (wire = 0, i = 0; i < 8; i++) wire = (wire << 8) | rx->buf[2 + i];
            hlen = 10;
        }
        if (rx->buf[1] & 0x80) hlen += 4;
        if (wire > 0x7fffffffULL) return -1; /* malformed */
        if (rx->len < hlen) return 0;
        if (op == 0x8) return -1;
        if (hlen + wire > sizeof(rx->buf)) {
            /* Too big to inspect (a large broadcast): let it stream past. */
            rx->skip = hlen + wire;
            if (op == 0x1 || op == 0x0) {
                rx->msg_dropped = 1;
                rx->msg_open = !fin;
            }
            continue;
        }
        plen = (size_t)wire;
        if (rx->len < hlen + plen) return 0;
        if (rx->buf[1] & 0x80) {
            for (i = 0; i < plen; i++) rx->buf[hlen + i] ^= rx->buf[hlen - 4 + (i & 3)];
        }
        if (op == 0x9 && plen <= 125) {
            /* A pong carries the ping's data back (masked with zeros). */
            unsigned char pong[6 + 125] = {0x8a, 0, 0, 0, 0, 0};
            pong[1] = (unsigned char)(0x80 | plen);
            memcpy(pong + 6, rx->buf + hlen, plen);
            hold_send_all(fd, pong, 6 + plen);
        } else if (op == 0x1 || (op == 0x0 && rx->msg_open)) {
            if (op == 0x1) {
                rx->msg_len = 0;
                rx->msg_dropped = 0;
            }
            if (rx->msg_len + plen > HOLD_RX_MAX) rx->msg_dropped = 1;
            if (!rx->msg_dropped) {
                memcpy(rx->msg + rx->msg_len, rx->buf + hlen, plen);
                rx->msg_len += plen;
            }
            rx->msg_open = !fin;
            if (fin && !rx->msg_dropped && hold_rx_message(rx, id_prefix, err, errlen) != 0) return -1;
        }
        memmove(rx->buf, rx->buf + hlen + plen, rx->len - hlen - plen);
        rx->len -= hlen + plen;
    }
}

static int hold_ws_request(int fd, const char *hub_id, const char *id_prefix, int seq, const char *status, const char *action) {
    char msg[1600];
    snprintf(msg, sizeof(msg),
        "{\"hubId\":\"%s\",\"timeout\":90,\"hbus\":{\"id\":\"%s-%d\",\"cmd\":\"harmony.engine?holdaction\","
        "\"params\":{\"status\":\"%s\",\"action\":\"%s\"}}}",
        hub_id, id_prefix, seq, status, action);
    return hold_ws_send_text(fd, msg);
}

/* True once this hold should not (or no longer) run: released, or its
 * lease gone. */
static int hold_cancelled(const char *hold_id) {
    return hold_file_exists(hold_id, "release") || !hold_file_exists(hold_id, "lease");
}

/* Released by a newer press (hold_release_others) rather than by its own
 * browser? */
static int hold_superseded(const char *hold_id) {
    char path[160], text[16] = "";
    FILE *f;
    hold_path(path, sizeof(path), hold_id, "release");
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(text, sizeof(text), f)) text[0] = 0;
    fclose(f);
    return strncmp(text, "other", 5) == 0;
}

/* The holder: runs detached, reports "ok", "error <text>" or (taken over by
 * a newer press before its own went out) "gone <text>" on report_fd once
 * the press is out, then holds until released.  A hold that ends by itself
 * leaves the reason in <id>.ended for the browser's next request. */
static void hold_run(const char *hold_id, const char *device_id, const char *command, int report_fd) {
    char hub_id[64], action[512], err[1024], id_prefix[64], bt_detail[256];
    long long pressed_at, last_beat = 0, last_change, now;
    long lease_size, size;
    const char *ended = NULL;
    struct hold_rx *rx = calloc(1, sizeof(*rx));
    int fd, seq = 0, bt, bt_failed = 0;
    err[0] = 0;
    snprintf(id_prefix, sizeof(id_prefix), "codex-hold-%s", hold_id);
    {
        char pid_text[24];
        snprintf(pid_text, sizeof(pid_text), "%ld", (long)getpid());
        hold_write_file(hold_id, "pid", pid_text);
    }
    if (!rx) {
        snprintf(err, sizeof(err), "Out of memory.");
        goto fail;
    }
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(err, sizeof(err), "Hub ID is missing.");
        goto fail;
    }
    bt = ensure_ir_bluetooth_connection(device_id, bt_detail, sizeof(bt_detail));
    if (bt < 0) {
        snprintf(err, sizeof(err), "%s", bt_detail[0] ? bt_detail : "Bluetooth target could not be connected.");
        bt_failed = 1;
        goto fail;
    }
    repair_known_protocols_for_current_commands();
    format_ir_action(action, sizeof(action), device_id, command);
    /* hold_start may have given up waiting, or a newer press taken over:
     * then never send this press. */
    if (hold_cancelled(hold_id)) {
        if (write(report_fd, "gone Another key took over.", 27) < 0) {}
        close(report_fd);
        free(rx);
        hold_unlink(hold_id, "lease");
        hold_unlink(hold_id, "release");
        hold_unlink(hold_id, "pid");
        return;
    }
    fd = hold_ws_open(hub_id);
    if (fd < 0) {
        snprintf(err, sizeof(err), "The hub's engine is not answering on its local bus.");
        goto fail;
    }
    if (hold_ws_request(fd, hub_id, id_prefix, ++seq, "press", action) != 0) {
        close(fd);
        snprintf(err, sizeof(err), "The engine connection closed before the press was sent.");
        goto fail;
    }
    pressed_at = last_change = hold_now_ms();
    log_ir_event("api-hold", hold_id, device_id, command, "press");
    /* An unknown command or device is refused at once: wait a moment for
     * that, so even a quick tap hears about it. */
    while (hold_now_ms() - pressed_at < HOLD_REFUSAL_WAIT_MS) {
        if (hold_ws_drain(fd, rx, id_prefix, err, sizeof(err)) != 0) {
            if (!err[0]) snprintf(err, sizeof(err), "The engine connection closed after the press.");
            break;
        }
        usleep(20000);
    }
    if (err[0]) {
        close(fd);
        goto fail;
    }
    if (write(report_fd, "ok", 2) < 0) {}
    close(report_fd);
    /* The browser starts renewing once it has this answer: start the lease
     * clock now, not at the press. */
    last_change = hold_now_ms();
    lease_size = hold_file_size(hold_id, "lease");
    for (;;) {
        usleep(80000);
        now = hold_now_ms();
        if (hold_ws_drain(fd, rx, id_prefix, err, sizeof(err)) != 0) {
            if (!err[0]) snprintf(err, sizeof(err), "The engine connection closed during the hold.");
            break;
        }
        size = hold_file_size(hold_id, "lease");
        if (size != lease_size) {
            lease_size = size;
            last_change = now;
        }
        if (hold_cancelled(hold_id)) {
            if (hold_superseded(hold_id)) ended = "Another key took over.";
            break;
        }
        if (now - last_change > HOLD_LEASE_MS) {
            ended = "Lost touch with the browser, so the hold stopped.";
            break;
        }
        if (now - pressed_at > HOLD_MAX_MS) {
            ended = "Stopped after 30 s.";
            break;
        }
        if (now - pressed_at >= HOLD_REPEAT_AFTER_MS && now - last_beat >= HOLD_HEARTBEAT_MS) {
            if (hold_ws_request(fd, hub_id, id_prefix, ++seq, "hold", action) != 0) {
                snprintf(err, sizeof(err), "The engine connection closed during the hold.");
                break;
            }
            last_beat = now;
        }
    }
    now = hold_now_ms();
    if (now - pressed_at < HOLD_MIN_PRESS_MS) usleep((useconds_t)((HOLD_MIN_PRESS_MS - (now - pressed_at)) * 1000));
    hold_ws_request(fd, hub_id, id_prefix, ++seq, "release", action);
    /* Give the release a moment to leave before closing; whatever the
     * engine says now is no longer the browser's concern. */
    usleep(100000);
    close(fd);
    free(rx);
    log_ir_event("api-hold", hold_id, device_id, command, err[0] ? err : "release");
    /* Only a hold that ran its course clears a marker: a refusal can come
     * after the press was answered. */
    if (!err[0]) pairing_marker_clear(device_id, command);
    if (err[0]) hold_write_file(hold_id, "error", err);
    else if (ended) hold_write_file(hold_id, "ended", ended);
    hold_unlink(hold_id, "lease");
    hold_unlink(hold_id, "release");
    hold_unlink(hold_id, "pid");
    return;
fail:
    free(rx);
    log_ir_event("api-hold", hold_id, device_id, command, err);
    if (write(report_fd, bt_failed ? "bterror " : "error ", bt_failed ? 8 : 6) < 0 ||
        write(report_fd, err, strlen(err)) < 0) {}
    close(report_fd);
    hold_unlink(hold_id, "lease");
    hold_unlink(hold_id, "release");
    hold_unlink(hold_id, "pid");
}

/* Start a hold: returns 0 once the press is out, -2 if a newer press took
 * over first (nothing was sent), -3 if the Bluetooth connect before it
 * failed, else -1 with the reason. */
static int hold_start(const char *hold_id, const char *device_id, const char *command, char *out, size_t outlen) {
    char lock_path[160];
    int pipefd[2], fd, lock_fd;
    size_t n = 0;
    long long deadline;
    pid_t pid;
    mkdir(HOLD_DIR, 0700);
    /* Release the others and claim this lease under one lock, so two
     * presses arriving together still leave a single hold. */
    snprintf(lock_path, sizeof(lock_path), "%s/lock", HOLD_DIR);
    lock_fd = open(lock_path, O_RDWR | O_CREAT, 0600);
    if (lock_fd >= 0) flock(lock_fd, LOCK_EX);
    /* The engine keeps one IR state for everyone: an older hold's release
     * arriving after this press would cancel it, so wait until those holders
     * have sent their release and gone (normally about 300 ms; a holder
     * still connecting can take up to 2 s more). */
    deadline = hold_now_ms() + 3000;
    while (hold_release_others(hold_id) > 0 && hold_now_ms() < deadline) usleep(20000);
    if (hold_file_exists(hold_id, "lease")) {
        if (lock_fd >= 0) close(lock_fd);
        snprintf(out, outlen, "This hold has already started.");
        return -1;
    }
    hold_unlink(hold_id, "error");
    hold_unlink(hold_id, "release");
    hold_write_file(hold_id, "lease", "");
    if (lock_fd >= 0) close(lock_fd);
    /* Only a negative result is a failure: Zig 0.16's MIPS pipe() returns
     * the first descriptor, not 0, when it succeeds. */
    if (pipe(pipefd) < 0) {
        snprintf(out, outlen, "Could not start the hold.");
        hold_unlink(hold_id, "lease");
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        hold_unlink(hold_id, "lease");
        snprintf(out, outlen, "Could not start the hold.");
        return -1;
    }
    if (pid == 0) {
        /* Detach: the HTTP child answers and exits; the holder lives on. */
        pid_t holder = fork();
        if (holder < 0) {
            if (write(pipefd[1], "error Could not start the hold.", 31) < 0) {}
            hold_unlink(hold_id, "lease");
            _exit(0);
        }
        if (holder != 0) _exit(0);
        setsid();
        /* Never hand the report pipe to a daemon the holder starts. */
        fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
        for (fd = 3; fd < 256; fd++) {
            if (fd != pipefd[1]) close(fd);
        }
        hold_run(hold_id, device_id, command, pipefd[1]);
        _exit(0);
    }
    close(pipefd[1]);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    deadline = hold_now_ms() + HOLD_PRESS_WAIT_MS;
    out[0] = 0;
    for (;;) {
        fd_set rfds;
        struct timeval tv;
        long long left = deadline - hold_now_ms();
        ssize_t got;
        if (left <= 0) break;
        FD_ZERO(&rfds);
        FD_SET(pipefd[0], &rfds);
        tv.tv_sec = (time_t)(left / 1000);
        tv.tv_usec = (suseconds_t)((left % 1000) * 1000);
        if (select(pipefd[0] + 1, &rfds, NULL, NULL, &tv) <= 0) {
            if (errno == EINTR) continue;
            break;
        }
        got = read(pipefd[0], out + n, outlen - n - 1);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        n += (size_t)got;
        out[n] = 0;
        if (n + 1 >= outlen || strcmp(out, "ok") == 0) break;
    }
    close(pipefd[0]);
    if (strncmp(out, "ok", 2) == 0) return 0;
    if (strncmp(out, "gone ", 5) == 0) {
        memmove(out, out + 5, strlen(out + 5) + 1);
        return -2;
    }
    if (strncmp(out, "bterror ", 8) == 0) {
        memmove(out, out + 8, strlen(out + 8) + 1);
        return -3;
    }
    if (strncmp(out, "error ", 6) == 0) {
        memmove(out, out + 6, strlen(out + 6) + 1);
    } else {
        /* Gave up waiting: make sure the holder never sends a late press. */
        hold_write_file(hold_id, "release", "1");
        snprintf(out, outlen, "The hold did not start in time.");
    }
    return -1;
}

/* Read and remove a note the holder left (<id>.error or <id>.ended). */
static int hold_take_note(const char *hold_id, const char *ext, char *out, size_t outlen) {
    char path[160];
    FILE *f;
    size_t got;
    hold_path(path, sizeof(path), hold_id, ext);
    f = fopen(path, "r");
    if (!f) return 0;
    got = fread(out, 1, outlen - 1, f);
    out[got] = 0;
    fclose(f);
    unlink(path);
    return 1;
}

/* A browser heartbeat: 0 while the hold runs; else -1 with why it ended
 * (gone: it ended normally, rather than failed). */
static int hold_keepalive(const char *hold_id, char *out, size_t outlen, int *gone) {
    char path[160];
    int fd;
    *gone = 0;
    out[0] = 0;
    if (hold_take_note(hold_id, "error", out, outlen)) return -1;
    *gone = 1;
    if (hold_take_note(hold_id, "ended", out, outlen)) return -1;
    /* Append only to a lease that still exists: a late heartbeat must not
     * bring back one the holder has already removed. */
    hold_path(path, sizeof(path), hold_id, "lease");
    fd = open(path, O_WRONLY | O_APPEND);
    if (fd < 0) {
        snprintf(out, outlen, "The hold has ended.");
        return -1;
    }
    if (write(fd, ".", 1) < 0) {}
    close(fd);
    *gone = 0;
    return 0;
}

static void hold_release(const char *hold_id) {
    if (hold_file_exists(hold_id, "lease")) hold_write_file(hold_id, "release", "1");
}

/* A stored Raw command is Harmony timing text: F<freqHex> then P/S<hex>
 * mark/space pairs, what harmonyRawFromTimings builds. Anything else –
 * notably an ir.cap status envelope {"cmd":"ir.cap",...} – can never fire,
 * so the store paths refuse it instead of saving a dead command. */
static int is_harmony_raw(const char *s) {
    size_t n, i;
    if (!s || s[0] != 'F') return 0;
    n = strlen(s);
    if (n < 4 || n > 4096) return 0;
    i = 1;
    while (i < n && isxdigit((unsigned char)s[i])) i++;
    if (i <= 1 || i >= n) return 0;
    while (i < n) {
        size_t start;
        char c = s[i];
        if (c != 'P' && c != 'S' && c != 'p' && c != 's') return 0;
        i++;
        start = i;
        while (i < n && isxdigit((unsigned char)s[i])) i++;
        if (i == start) return 0;
    }
    return 1;
}

/* True when an ir.cap reply carries no timing data: blank, the hub's
 * no-payload wording, an empty data envelope, or a status-only
 * {"cmd":"ir.cap","code":...} envelope. The websocket path drops hal's
 * binary timing tail, so a bare status envelope is all that path ever
 * delivers; it must never be stored as a Raw command. */
static int capture_reply_is_empty(const char *s) {
    if (!s) return 1;
    while (*s && isspace((unsigned char)*s)) s++;
    if (!*s) return 1;
    if (contains_ci(s, "no payload") || contains_ci(s, "returned no") ||
        contains_ci(s, "timeout") || contains_ci(s, "timed out")) return 1;
    if (is_harmony_raw(s)) return 0;
    if (strstr(s, "G:")) return 0;
    return 1;
}

/* Split a codex_hal_ltcp --bin-hex reply ("<json>\nBINHEX:<hex>\n", or plain
 * JSON when no binary arrived) into its parts. Returns 1 with binary hex,
 * 0 without, -1 on no reply. */
static int split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen) {
    const char *marker, *h;
    size_t n;
    if (json && jsonlen) json[0] = 0;
    if (hex && hexlen) hex[0] = 0;
    if (!reply) return -1;
    while (*reply && isspace((unsigned char)*reply)) reply++;
    if (!*reply) return -1;
    marker = strstr(reply, "BINHEX:");
    if (!marker) {
        if (json && jsonlen) copy_text(json, jsonlen, reply);
        return 0;
    }
    if (json && jsonlen) {
        n = (size_t)(marker - reply);
        while (n && isspace((unsigned char)reply[n - 1])) n--;
        if (n >= jsonlen) n = jsonlen - 1;
        memcpy(json, reply, n);
        json[n] = 0;
    }
    h = marker + 7;
    if (hex && hexlen) {
        size_t w = 0;
        while (*h && w + 1 < hexlen) {
            if (!isspace((unsigned char)*h)) hex[w++] = *h;
            h++;
        }
        hex[w] = 0;
    }
    return 1;
}

/* Decode hal's ir.cap u16 timing array into Harmony F...P/S... timing text.
 * Layout, from hal's ir_read (0x423fa4), its edge sampler (0x423250) and
 * update_symbol (0x423108); hal samples at 1500 ns per bit and scales every
 * duration to microseconds:
 *   word 0  first carrier pulse width (us)
 *   word 1  first mark (us)
 *   word 2  carrier pulses in the first mark (a count, not scaled)
 *   then    S0 M1 S1 M2 ... Mn Tail
 * Each Sk is mark k PLUS the gap after it (the sampler adds the gap run to
 * the mark's total), so the space is Sk - Mk. Tail is the bare trailing
 * silence. A value above 0x8000 goes out as 0x8000 chunks, each followed by
 * a flag word (0x0000 inside a space, 0x8000 inside a mark), then the
 * remainder. hal reports no carrier frequency; it is derived the way hal's
 * own loopback test does: pulses-1 periods span mark0 minus one pulse.
 * Returns 0 on success. */
static int hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen) {
    unsigned long vals[2100];
    size_t nvals = 0, wi, nwords, i, pos = 0, nraw = 0;
    unsigned long pulse_w, mark0, pulses, freq = 38000UL;
    unsigned long last_mark, pending = 0;
    int n;
    if (!bytes || !out || outlen < 8 || (len % 2) != 0) return -1;
    nwords = len / 2;
    if (nwords < 4 || nwords > 2050) return -1;
    pulse_w = ((unsigned long)bytes[0] << 8) | bytes[1];
    mark0 = ((unsigned long)bytes[2] << 8) | bytes[3];
    pulses = ((unsigned long)bytes[4] << 8) | bytes[5];
    if (mark0 == 0 || mark0 > 0xFFFFFUL) return -1;
    if (pulses > 1 && mark0 > pulse_w) {
        unsigned long long span = (unsigned long long)(mark0 - pulse_w);
        unsigned long long f = ((unsigned long long)(pulses - 1) * 1000000ULL + span / 2) / span;
        if (f >= 10000ULL && f <= 62500ULL) freq = (unsigned long)f;
    }
    vals[nvals++] = mark0;
    last_mark = mark0;
    /* Undo the 0x8000 chunking; after the header, durations alternate
     * space, mark, ..., ending on the tail (a space). A space is held until
     * the next mark proves it was an Sk, not the tail. */
    for (wi = 3; wi < nwords; wi++) {
        unsigned long acc = 0, w, dur;
        int is_mark = (nraw % 2) != 0;
        for (;;) {
            w = ((unsigned long)bytes[wi * 2] << 8) | bytes[wi * 2 + 1];
            if (w == 0x8000UL && wi + 2 < nwords) {
                unsigned long flag = ((unsigned long)bytes[wi * 2 + 2] << 8) | bytes[wi * 2 + 3];
                if (flag == (is_mark ? 0x8000UL : 0x0000UL)) {
                    acc += 0x8000UL;
                    wi += 2;
                    continue;
                }
            }
            break;
        }
        dur = acc + w;
        nraw++;
        if (!is_mark) {
            pending = dur;
            continue;
        }
        /* pending was S(k) = mark k + gap k. */
        if (pending <= last_mark) return -1;
        if (nvals + 2 > sizeof(vals) / sizeof(vals[0])) return -1;
        vals[nvals++] = pending - last_mark;
        vals[nvals++] = dur ? dur : 1;
        last_mark = dur;
    }
    /* S0 M1 ... Mn Tail: an odd count; the held space is the bare tail. */
    if ((nraw % 2) == 0) return -1;
    if (nvals >= sizeof(vals) / sizeof(vals[0])) return -1;
    vals[nvals++] = pending ? pending : 1;
    for (i = 0; i < nvals; i++) {
        if (vals[i] > 0xFFFFFUL) vals[i] = 0xFFFFFUL;
    }
    if ((nvals % 2) != 0) return -1;
    if (7 + nvals * 6 >= outlen || 7 + nvals * 6 > 4096) return -1;
    n = snprintf(out, outlen, "F%lX", freq);
    if (n < 0 || (size_t)n >= outlen) return -1;
    pos = (size_t)n;
    for (i = 0; i < nvals; i++) {
        n = snprintf(out + pos, outlen - pos, "%c%lX", (i % 2 == 0) ? 'P' : 'S', vals[i]);
        if (n < 0 || (size_t)n >= outlen - pos) return -1;
        pos += (size_t)n;
    }
    return 0;
}

/* Capture through hal directly: hal's binary timing tail never survives the
 * websocket path (its sendResponse drops response.data.binary), so ir.cap
 * over codex_hbus only ever returns the status envelope. Returns 0 with the
 * Harmony timing text in raw, or -1 when nothing usable arrived. */
static int capture_ir_via_hal(char *raw, size_t rawlen) {
    char reply[16384], json[512], hex[9000];
    unsigned char bytes[4100];
    size_t nbytes = 0, i;
    char cmd[256];
    int split;
    if (!raw || rawlen < 8) return -1;
    raw[0] = 0;
    snprintf(cmd, sizeof(cmd), CODEX_HAL_LTCP_BIN " 'ir.cap' '{\"timeout\":15000}' 20 --bin-hex 2>&1");
    run_cmd(cmd, reply, sizeof(reply));
    split = split_bin_hex_reply(reply, json, sizeof(json), hex, sizeof(hex));
    if (split < 0 || !hex[0] || (strlen(hex) & 1) != 0) return -1;
    if (strstr(json, "\"code\"") && json_int(json, "code", -1) != 200) return -1;
    for (i = 0; i < strlen(hex); i += 2) {
        int hi = hexval(hex[i]), lo = hexval(hex[i + 1]);
        if (hi < 0 || lo < 0 || nbytes >= sizeof(bytes)) return -1;
        bytes[nbytes++] = (unsigned char)((hi << 4) | lo);
    }
    if (hal_timings_to_raw(bytes, nbytes, raw, rawlen) != 0) return -1;
    return 0;
}

static void capture_ir_command_action(char *out, size_t outlen) {
    char hub_id[64];
    char esc_id[128], cmd[512];
    char hal_raw[4096];
    /* hal's binary timing tail never survives the websocket path (its
     * sendResponse drops response.data.binary), so ask hal directly first.
     * Only a real timing string counts: anything else falls through to the
     * old path for its diagnostic text, which the store path refuses. */
    if (capture_ir_via_hal(hal_raw, sizeof(hal_raw)) == 0 && hal_raw[0]) {
        copy_text(out, outlen, hal_raw);
        return;
    }
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(out, outlen, "Hub ID is missing. Re-run the root tool or reinstall with the numeric Hub ID printed as hub_id=...");
        return;
    }
    shell_escape_single(hub_id, esc_id, sizeof(esc_id));
    snprintf(cmd, sizeof(cmd), "/data/codex/bin/codex_hbus '%s' ir.cap '{\"hbusData\":{\"timeout\":15000}}' 2>&1", esc_id);
    run_cmd(cmd, out, outlen);
    if (!out[0]) {
        snprintf(out, outlen, "IR capture returned no payload. The HAL capture path is present, but it only replies when a frame is received during the transaction.");
    }
}

static int safe_bt_store_id(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 36) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != '_' && *p != '-') return 0;
        p++;
    }
    return 1;
}

static int safe_bt_script_text(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n >= MAX_BT_SCRIPT_LEN) return 0;
    while (*p) {
        if (*p < 32 && *p != '\n' && *p != '\r' && *p != '\t') return 0;
        if (*p == 127) return 0;
        p++;
    }
    return 1;
}

static void make_bt_device_id(char *out, size_t outlen) {
    snprintf(out, outlen, "bt_%ld_%d", (long)time(NULL), (int)(getpid() % 10000));
}

static int load_bt_inventory(struct bt_inventory *inv) {
    char *raw;
    const char *key, *arr, *arr_end, *dpos;
    memset(inv, 0, sizeof(*inv));
    raw = read_file_alloc(BT_DEVICE_STORE, MAX_RESOURCE_FILE, NULL);
    if (!raw) return 0;
    key = strstr(raw, "\"devices\"");
    arr = key ? strchr(key, '[') : NULL;
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) {
        free(raw);
        return 0;
    }
    dpos = arr + 1;
    while ((dpos = strchr(dpos, '{')) != NULL && dpos < arr_end && inv->device_count < MAX_BT_DEVICES) {
        struct bt_saved_device *dev = &inv->devices[inv->device_count];
        const char *dev_end = find_matching_json(dpos, '{', '}');
        const char *cmd_key, *cmd_arr, *cmd_end, *cpos;
        if (!dev_end || dev_end > arr_end) break;
        json_string_range(dpos, dev_end, "id", dev->id, sizeof(dev->id));
        json_string_range(dpos, dev_end, "name", dev->name, sizeof(dev->name));
        json_string_range(dpos, dev_end, "type", dev->type, sizeof(dev->type));
        json_string_range(dpos, dev_end, "bdaddr", dev->bdaddr, sizeof(dev->bdaddr));
        dev->harmony = json_bool_range(dpos, dev_end, "harmony", 0);
        if (!dev->id[0] || !dev->name[0]) {
            dpos = dev_end + 1;
            continue;
        }
        if (!dev->type[0]) strcpy(dev->type, "btkeyboard");
        cmd_key = strstr(dpos, "\"commands\"");
        cmd_arr = (cmd_key && cmd_key < dev_end) ? strchr(cmd_key, '[') : NULL;
        cmd_end = cmd_arr ? find_matching_json(cmd_arr, '[', ']') : NULL;
        if (cmd_arr && cmd_end && cmd_end < dev_end) {
            cpos = cmd_arr + 1;
            while ((cpos = strchr(cpos, '{')) != NULL && cpos < cmd_end && dev->command_count < MAX_BT_COMMANDS) {
                struct bt_saved_command *cmd = &dev->commands[dev->command_count];
                const char *obj_end = find_matching_json(cpos, '{', '}');
                if (!obj_end || obj_end > cmd_end) break;
                memset(cmd, 0, sizeof(*cmd));
                json_string_range(cpos, obj_end, "id", cmd->id, sizeof(cmd->id));
                if (cmd->id[0]) {
                    size_t idi;
                    for (idi = 0; cmd->id[idi]; idi++) {
                        if (!isalnum((unsigned char)cmd->id[idi])) {
                            cmd->id[0] = 0;
                            break;
                        }
                    }
                }
                json_string_range(cpos, obj_end, "name", cmd->name, sizeof(cmd->name));
                json_string_range(cpos, obj_end, "legacyName", cmd->legacy_name, sizeof(cmd->legacy_name));
                json_string_range(cpos, obj_end, "script", cmd->script, sizeof(cmd->script));
                cmd->retained = json_bool_range(cpos, obj_end, "retained", 0);
                cmd->delay_ms = (int)json_long_range(cpos, obj_end, "delayMs", 35);
                if (cmd->delay_ms < 15) cmd->delay_ms = 35;
                if (cmd->delay_ms > 5000) cmd->delay_ms = 5000;
                if (cmd->name[0] && cmd->script[0]) dev->command_count++;
                cpos = obj_end + 1;
            }
        }
        inv->device_count++;
        dpos = dev_end + 1;
    }
    free(raw);
    return 0;
}

static int save_bt_inventory(const struct bt_inventory *inv) {
    char tmp[256];
    FILE *f;
    int i, j;
    snprintf(tmp, sizeof(tmp), "%s.new", BT_DEVICE_STORE);
    f = fopen(tmp, "wb");
    if (!f) return -1;
    fputs("{\"version\":1,\"devices\":[", f);
    for (i = 0; i < inv->device_count; i++) {
        const struct bt_saved_device *dev = &inv->devices[i];
        if (i) fputc(',', f);
        fputs("{\"id\":", f); json_write_string(f, dev->id);
        fputs(",\"name\":", f); json_write_string(f, dev->name);
        fputs(",\"type\":", f); json_write_string(f, dev->type);
        fputs(",\"bdaddr\":", f); json_write_string(f, dev->bdaddr);
        if (dev->harmony) fputs(",\"harmony\":true", f);
        fputs(",\"commands\":[", f);
        for (j = 0; j < dev->command_count; j++) {
            const struct bt_saved_command *cmd = &dev->commands[j];
            if (j) fputc(',', f);
            fputc('{', f);
            if (cmd->id[0]) {
                fputs("\"id\":", f); json_write_string(f, cmd->id);
                fputc(',', f);
            }
            fputs("\"name\":", f); json_write_string(f, cmd->name);
            if (cmd->legacy_name[0]) {
                fputs(",\"legacyName\":", f); json_write_string(f, cmd->legacy_name);
            }
            fputs(",\"delayMs\":", f); fprintf(f, "%d", cmd->delay_ms);
            fputs(",\"script\":", f); json_write_string(f, cmd->script);
            if (cmd->retained) fputs(",\"retained\":true", f);
            fputc('}', f);
        }
        fputs("]}", f);
    }
    fputs("]}\n", f);
    if (fclose(f) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, BT_DEVICE_STORE) != 0) {
        unlink(tmp);
        return -1;
    }
    chmod(BT_DEVICE_STORE, 0644);
    sync();
    return 0;
}

static void bt_assign_command_id(const struct bt_saved_device *dev, char *out, size_t outlen) {
    static unsigned long seq = 0;
    unsigned long base = (unsigned long)time(NULL);
    int attempt;
    if (!out || outlen == 0) return;
    for (attempt = 0; attempt < 256; attempt++) {
        char cand[32];
        int i, dup = 0;
        seq++;
        snprintf(cand, sizeof(cand), "c%08lx%04lx",
            base & 0xffffffffUL, ((unsigned long)getpid() ^ (seq + (unsigned long)attempt)) & 0xffffUL);
        for (i = 0; dev && i < dev->command_count; i++) {
            if (strcmp(dev->commands[i].id, cand) == 0) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            copy_text(out, outlen, cand);
            return;
        }
    }
    copy_text(out, outlen, "");
}

static int bt_webhook_acquire_lock(char *err, size_t errlen) {
    int lock_fd = open(BT_WEBHOOK_LOCK_FILE, O_RDWR | O_CREAT, 0600);
    if (lock_fd < 0) {
        if (err && errlen) {
            snprintf(err, errlen, "could not open Bluetooth script lock: %s", strerror(errno));
        }
        return -1;
    }
    while (flock(lock_fd, LOCK_EX) < 0) {
        if (errno == EINTR) continue;
        if (err && errlen) {
            snprintf(err, errlen, "could not acquire Bluetooth script lock: %s", strerror(errno));
        }
        close(lock_fd);
        return -1;
    }
    return lock_fd;
}

static int find_bt_device_index(const struct bt_inventory *inv, const char *device_id) {
    int i;
    for (i = 0; i < inv->device_count; i++) {
        if (strcmp(inv->devices[i].id, device_id) == 0) return i;
    }
    return -1;
}

static int find_bt_command_index(const struct bt_saved_device *dev, const char *name) {
    int i;
    for (i = 0; i < dev->command_count; i++) {
        if (!dev->commands[i].retained && strcmp(dev->commands[i].name, name) == 0) return i;
    }
    return -1;
}

static void bt_harmony_sync_after_save(struct bt_inventory *inv, char *msg, size_t msglen) {
    char *reply = (char *)malloc(BT_HARMONY_REPLY);
    char note[512], err[256];
    int rc = reply ? bt_harmony_commit(inv, 0, reply, BT_HARMONY_REPLY, note, sizeof(note)) : -1;
    size_t used = strlen(msg);
    if (rc != 0) {
        err[0] = 0;
        if (reply && reply[0] == '{') json_string(reply, "error", err, sizeof(err));
        if (err[0]) {
            snprintf(msg + used, msglen - used,
                " The Harmony device was not updated (%s).", err);
        } else {
            snprintf(msg + used, msglen - used,
                " The Harmony device was not updated; save it again or remove it from Harmony.");
        }
    } else if (reply && strstr(reply, "\"retainedCommands\"") != NULL) {
        snprintf(msg + used, msglen - used,
            " Kept the previous command on the Harmony device because an activity or button still uses it.");
    }
    if (rc == 0 && reply) {
        int cleaned = bt_harmony_cleanup_retained(inv, reply);
        if (cleaned > 0) {
            backup_settings();
            if (save_bt_inventory(inv) != 0) {
                used = strlen(msg);
                snprintf(msg + used, msglen - used,
                    " The Harmony device was updated, but local retained-script cleanup could not be saved.");
            }
        }
    }
    free(reply);
}

static int upsert_bt_device(const char *device_id, const char *name, const char *type, const char *bdaddr, char *msg, size_t msglen) {
    struct bt_inventory inv;
    int idx;
    if (!safe_label(name) || !bt_type_allowed(type) || !safe_bt_addr(bdaddr)) {
        snprintf(msg, msglen, "Bluetooth device needs a name, supported keyboard type, and address.");
        return -1;
    }
    load_bt_inventory(&inv);
    if (device_id && device_id[0]) {
        if (!safe_bt_store_id(device_id)) {
            snprintf(msg, msglen, "Invalid Bluetooth device id.");
            return -1;
        }
        idx = find_bt_device_index(&inv, device_id);
        if (idx < 0) {
            snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
            return -1;
        }
    } else {
        if (inv.device_count >= MAX_BT_DEVICES) {
            snprintf(msg, msglen, "Bluetooth device limit reached.");
            return -1;
        }
        idx = inv.device_count++;
        memset(&inv.devices[idx], 0, sizeof(inv.devices[idx]));
        make_bt_device_id(inv.devices[idx].id, sizeof(inv.devices[idx].id));
    }
    if (inv.devices[idx].harmony && strcmp(type, "btkeyboard") != 0) {
        snprintf(msg, msglen,
            "Bluetooth device %s is a Harmony device; remove it from Harmony before changing its keyboard type.",
            inv.devices[idx].name);
        return -1;
    }
    copy_text(inv.devices[idx].name, sizeof(inv.devices[idx].name), name);
    copy_text(inv.devices[idx].type, sizeof(inv.devices[idx].type), type);
    copy_text(inv.devices[idx].bdaddr, sizeof(inv.devices[idx].bdaddr), bdaddr);
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to save Bluetooth devices.");
        return -1;
    }
    save_bthid_target(type, bdaddr);
    save_bthid_profile(type);
    snprintf(msg, msglen, "Saved Bluetooth device %s.", name);
    if (inv.devices[idx].harmony) {
        /* Keep the Harmony device's name in step. */
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int delete_bt_device(const char *device_id, char *msg, size_t msglen) {
    struct bt_inventory inv;
    int idx, i;
    if (!safe_bt_store_id(device_id)) {
        snprintf(msg, msglen, "Invalid Bluetooth device id.");
        return -1;
    }
    load_bt_inventory(&inv);
    idx = find_bt_device_index(&inv, device_id);
    if (idx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    if (inv.devices[idx].harmony) {
        snprintf(msg, msglen,
            "Bluetooth device %s is a Harmony device; remove it from Harmony first.",
            inv.devices[idx].name);
        return -1;
    }
    for (i = idx; i + 1 < inv.device_count; i++) inv.devices[i] = inv.devices[i + 1];
    inv.device_count--;
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to delete Bluetooth device.");
        return -1;
    }
    snprintf(msg, msglen, "Deleted Bluetooth device %s.", device_id);
    return 0;
}

static int upsert_bt_command(const char *device_id, const char *old_name, const char *name, const char *script, int delay_ms, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    int didx, cidx;
    if (!safe_bt_store_id(device_id) || !safe_label(name) || !safe_bt_script_text(script)) {
        snprintf(msg, msglen, "Bluetooth command needs a saved device, command name, and script.");
        return -1;
    }
    if (delay_ms < 15) delay_ms = 35;
    if (delay_ms > 5000) delay_ms = 5000;
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    if (old_name && old_name[0]) {
        if (!safe_label(old_name)) {
            snprintf(msg, msglen, "Invalid old Bluetooth command name.");
            return -1;
        }
        cidx = find_bt_command_index(dev, old_name);
        if (cidx < 0) {
            snprintf(msg, msglen, "Bluetooth command %s was not found.", old_name);
            return -1;
        }
        if (strcmp(old_name, name) != 0 && find_bt_command_index(dev, name) >= 0) {
            snprintf(msg, msglen, "Bluetooth command %s already exists.", name);
            return -1;
        }
    } else {
        if (find_bt_command_index(dev, name) >= 0) {
            snprintf(msg, msglen, "Bluetooth command %s already exists.", name);
            return -1;
        }
        if (dev->command_count >= MAX_BT_COMMANDS) {
            snprintf(msg, msglen, "Bluetooth command limit reached for this device.");
            return -1;
        }
        cidx = dev->command_count++;
        memset(&dev->commands[cidx], 0, sizeof(dev->commands[cidx]));
        bt_assign_command_id(dev, dev->commands[cidx].id, sizeof(dev->commands[cidx].id));
    }
    if (!dev->commands[cidx].id[0]) {
        /* Upgrading a legacy script must not orphan its already-published
           saved<old-name> token when its name changes. */
        copy_text(dev->commands[cidx].legacy_name, sizeof(dev->commands[cidx].legacy_name), old_name);
        bt_assign_command_id(dev, dev->commands[cidx].id, sizeof(dev->commands[cidx].id));
        if (!dev->commands[cidx].id[0]) {
            snprintf(msg, msglen, "Could not assign a stable Bluetooth command ID.");
            return -1;
        }
    }
    copy_text(dev->commands[cidx].name, sizeof(dev->commands[cidx].name), name);
    copy_text(dev->commands[cidx].script, sizeof(dev->commands[cidx].script), script);
    dev->commands[cidx].delay_ms = delay_ms;
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to save Bluetooth command.");
        return -1;
    }
    snprintf(msg, msglen, "Saved Bluetooth command %s.", name);
    if (dev->harmony) {
        if (!bt_harmony_name_publishable(name)) {
            size_t used = strlen(msg);
            snprintf(msg + used, msglen - used,
                " Not added to the Harmony device because the name has no ASCII letters or digits.");
        }
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int delete_bt_command(const char *device_id, const char *name, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    int didx, cidx, i;
    if (!safe_bt_store_id(device_id) || !safe_label(name)) {
        snprintf(msg, msglen, "Invalid Bluetooth command request.");
        return -1;
    }
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    cidx = find_bt_command_index(dev, name);
    if (cidx < 0) {
        snprintf(msg, msglen, "Bluetooth command %s was not found.", name);
        return -1;
    }
    if (dev->harmony) {
        /* Commits omit retained scripts, but keep their tokens executable until
           codexactivity confirms that no Harmony reference retains them. */
        dev->commands[cidx].retained = 1;
    } else {
        for (i = cidx; i + 1 < dev->command_count; i++) dev->commands[i] = dev->commands[i + 1];
        dev->command_count--;
    }
    backup_settings();
    if (save_bt_inventory(&inv) != 0) {
        snprintf(msg, msglen, "Failed to delete Bluetooth command.");
        return -1;
    }
    snprintf(msg, msglen, "Deleted Bluetooth command %s.", name);
    if (dev->harmony) {
        bt_harmony_sync_after_save(&inv, msg, msglen);
    }
    return 0;
}

static int send_bt_saved_command(const char *device_id, const char *name, char *msg, size_t msglen) {
    struct bt_inventory inv;
    struct bt_saved_device *dev;
    struct bt_saved_command *cmd;
    int didx, cidx, rc, lock_fd;
    char reply[8192];
    if (!safe_bt_store_id(device_id) || !safe_label(name)) {
        snprintf(msg, msglen, "Invalid Bluetooth command request.");
        return -1;
    }
    load_bt_inventory(&inv);
    didx = find_bt_device_index(&inv, device_id);
    if (didx < 0) {
        snprintf(msg, msglen, "Bluetooth device %s was not found.", device_id);
        return -1;
    }
    dev = &inv.devices[didx];
    cidx = find_bt_command_index(dev, name);
    if (cidx < 0) {
        snprintf(msg, msglen, "Bluetooth command %s was not found.", name);
        return -1;
    }
    cmd = &dev->commands[cidx];
    reply[0] = 0;
    lock_fd = bt_webhook_acquire_lock(reply, sizeof(reply));
    if (lock_fd < 0) {
        snprintf(msg, msglen, "Failed to send Bluetooth command %s on %s. %s",
            name, dev->name, reply);
        return -1;
    }
    rc = run_bt_saved_script(dev->type, dev->bdaddr, cmd->script, cmd->delay_ms, reply, sizeof(reply));
    close(lock_fd);
    snprintf(msg, msglen, "%s Bluetooth command %s on %s. %s",
        rc == 0 ? "Sent" : "Failed to send", name, dev->name, reply[0] ? reply : "");
    return rc;
}

#include "webui/sysconfig.c"
#include "webui/html_legacy.c"
static char *trim_payload(char *s) {
    char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = 0;
    return s;
}

static int looks_like_json_object(const char *s) {
    const char *end;
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s != '{') return 0;
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    return end > s && end[-1] == '}';
}

static const char *import_path_for_target(const char *target) {
    if (strcmp(target, "devices") == 0) return DEVICE_LIST;
    if (strcmp(target, "functions") == 0) return FUNCTION_LIST;
    if (strcmp(target, "protocols") == 0) return PROTOCOL_LIST;
    if (strcmp(target, "activities") == 0) return ACTIVITY_LIST;
    if (strcmp(target, "maps") == 0) return MAP_LIST;
    if (strcmp(target, "automation") == 0) return AUTOMATION_CONFIG;
    if (strcmp(target, "mqtt") == 0) return MQTT_CONFIG;
    if (strcmp(target, "wifi") == 0) return WPA_CONFIG;
    if (strcmp(target, "cloud") == 0) return CLOUD_BLOCKER_CONFIG;
    if (strcmp(target, "bluetooth") == 0) return BT_DEVICE_STORE;
    if (strcmp(target, "restrictions") == 0) return ACTIVITY_RESTRICTIONS;
    return NULL;
}

static const char *import_label_for_target(const char *target) {
    if (strcmp(target, "bundle") == 0) return "backup bundle";
    if (strcmp(target, "devices") == 0) return "DeviceList.json";
    if (strcmp(target, "functions") == 0) return "FunctionList.json";
    if (strcmp(target, "protocols") == 0) return "ProtocolList.json";
    if (strcmp(target, "activities") == 0) return "ActivityList.json";
    if (strcmp(target, "maps") == 0) return "MapList.json";
    if (strcmp(target, "automation") == 0) return "AutomationConfig.json";
    if (strcmp(target, "mqtt") == 0) return "MQTT config";
    if (strcmp(target, "wifi") == 0) return "Wi-Fi config";
    if (strcmp(target, "cloud") == 0) return "cloud blocker setting";
    if (strcmp(target, "bluetooth") == 0) return "Bluetooth devices";
    if (strcmp(target, "restrictions") == 0) return "time restrictions";
    return "import";
}

static int validate_import_payload(const char *target, const char *payload, char *msg, size_t msglen) {
    if (!payload[0]) {
        snprintf(msg, msglen, "Import payload is empty.");
        return -1;
    }
    if (strcmp(target, "bundle") == 0) {
        if (looks_like_json_object(payload) &&
            (strstr(payload, "harmony-owner-bundle-v1") || strstr(payload, "harmony-owner-bundle-v2") ||
             strstr(payload, "harmony-owner-bundle-v3")) &&
            strstr(payload, "\"DeviceList.json\"")) return 0;
        snprintf(msg, msglen, "Bundle import must be a harmony-owner-bundle-v1, v2 or v3 JSON export.");
        return -1;
    }
    if (strcmp(target, "wifi") == 0) {
        if (strstr(payload, "network={") && strstr(payload, "ssid=")) return 0;
        snprintf(msg, msglen, "Wi-Fi import must look like a wpa_supplicant config with a network block and ssid.");
        return -1;
    }
    if (strcmp(target, "cloud") == 0) {
        if (cloud_value_known(payload)) return 0;
        snprintf(msg, msglen, "Cloud blocker import must be 1, 0, on, off, true, false, enabled, or disabled.");
        return -1;
    }
    if (strcmp(target, "bluetooth") == 0) {
        if (looks_like_json_object(payload) && strstr(payload, "\"devices\"")) return 0;
        snprintf(msg, msglen, "Bluetooth devices import must be a JSON object with a devices list.");
        return -1;
    }
    if (strcmp(target, "restrictions") == 0) return import_restrictions(payload, 0, msg, msglen);
    if (!looks_like_json_object(payload)) {
        snprintf(msg, msglen, "%s import must be a JSON object.", import_label_for_target(target));
        return -1;
    }
    if (strcmp(target, "devices") == 0 && !strstr(payload, "\"DevicesWithFeatures\"")) {
        snprintf(msg, msglen, "DeviceList import must contain DevicesWithFeatures.");
        return -1;
    }
    if (strcmp(target, "functions") == 0 && !strstr(payload, "\"FunctionMaps\"")) {
        snprintf(msg, msglen, "FunctionList import must contain FunctionMaps.");
        return -1;
    }
    if (strcmp(target, "protocols") == 0 && !strstr(payload, "\"Protocols\"")) {
        snprintf(msg, msglen, "ProtocolList import must contain Protocols.");
        return -1;
    }
    if (strcmp(target, "activities") == 0 && !strstr(payload, "\"Activities\"")) {
        snprintf(msg, msglen, "ActivityList import must contain Activities.");
        return -1;
    }
    if (strcmp(target, "maps") == 0 && !strstr(payload, "\"ButtonMaps\"")) {
        snprintf(msg, msglen, "MapList import must contain ButtonMaps.");
        return -1;
    }
    if (strcmp(target, "mqtt") == 0 && (!strstr(payload, "\"broker\"") || !strstr(payload, "\"baseTopic\""))) {
        snprintf(msg, msglen, "MQTT import must contain broker and baseTopic.");
        return -1;
    }
    return 0;
}

/* Import readiness. /import writes resource files straight to /data/resources
 * and only then asks the codexactivity plugin to reload them. A file written
 * before the plugin's blank-hub check has run has no resource-index entry, so
 * the check takes the hub for one that was set up, never creates the entries,
 * and harmonyengine boots without an account: every command then answers 560
 * "Account config data is not available". The plugin's worker reports when
 * direct writes are safe (payload/activity/codexactivity.lua, configReady):
 * engine listening, no stock sync, blank-hub check done, no reload pending.
 * Its file carries the boot uptime it was written at; the worker rewrites it
 * about every 2 s, so a file that has not moved for CONFIG_READY_STALE_S
 * means the worker is stuck or gone (a save can hold it for over 45 s).
 * The form field force=1 restores anyway: the way out when the engine or the
 * plugin never comes up, which would otherwise block restores for good. */
#ifndef CONFIG_READY_FILE
#define CONFIG_READY_FILE "/var/volatile/codex-config-ready.json"
#endif
#ifndef CONFIG_READY_UPTIME_FILE
#define CONFIG_READY_UPTIME_FILE "/proc/uptime"
#endif
#define CONFIG_READY_STALE_S 150
#define CONFIG_READY_BOOT_GRACE_S 600
/* How long a bundle that turns cloud blocking on waits for the plugin to run
   its blank-hub check under the new setting (handle_import_bundle). */
#ifndef CONFIG_READY_MODE_WAIT_S
#define CONFIG_READY_MODE_WAIT_S 30
#endif
#define CONFIG_READY_STARTING_MSG \
    "The hub is still starting up. Restoring a backup is possible once its setup " \
    "engine is running, usually within two minutes of a reboot."
/* Appended to the result of a restore forced while the hub was not ready. */
#define CONFIG_READY_FORCED_NOTE \
    " The hub was not ready yet: reboot it and check that its devices respond."

static long boot_uptime_seconds(void) {
    char uptime[128];
    if (read_text(CONFIG_READY_UPTIME_FILE, uptime, sizeof(uptime)) <= 0) return -1;
    return atol(uptime);
}

/* The plugin's report when it exists and is fresh: 1 with its text in `text`,
 * 0 when there is none, -1 when it is stale (the worker is stuck or gone). */
static int config_ready_report(char *text, size_t text_len) {
    long now = boot_uptime_seconds(), stamp;
    if (read_text(CONFIG_READY_FILE, text, text_len) <= 0) return 0;
    stamp = json_top_int(text, "uptime", -1);
    if (now >= 0 && (stamp < 0 || stamp > now || now - stamp > CONFIG_READY_STALE_S)) return -1;
    return 1;
}

/* 1 when imports may run. Otherwise 0, with a stable reason code and a
 * sentence for the person importing. */
static int hub_config_ready(char *reason, size_t reason_len, char *message, size_t message_len) {
    char text[256], code[48];
    long now = boot_uptime_seconds();
    int report = config_ready_report(text, sizeof(text));
    code[0] = 0;
    if (report == 0) {
        if (now >= 0 && now < CONFIG_READY_BOOT_GRACE_S) {
            snprintf(reason, reason_len, "starting");
            snprintf(message, message_len, CONFIG_READY_STARTING_MSG);
        } else {
            snprintf(reason, reason_len, "plugin-not-running");
            snprintf(message, message_len,
                "The hub's activity plugin is not running, so a restored backup could not be "
                "loaded. Reboot the hub, wait two minutes and try again.");
        }
        return 0;
    }
    if (report < 0) {
        snprintf(reason, reason_len, "plugin-not-responding");
        snprintf(message, message_len,
            "The hub's activity plugin has not reported for a while: it may still be saving a "
            "large change. Try again in a minute, or reboot the hub if this persists.");
        return 0;
    }
    /* Top-level readers: the plugin's JSON encoder orders keys freely, and
       json_bool() would match "ready" inside "reason":"ready". */
    if (json_top_bool(text, "ready", 0)) {
        snprintf(reason, reason_len, "ready");
        if (message_len) message[0] = 0;
        return 1;
    }
    if (json_top_string(text, "reason", code, sizeof(code)) != 1 || strcmp(code, "ready") == 0) {
        snprintf(code, sizeof(code), "starting");
    }
    snprintf(reason, reason_len, "%s", code);
    if (strcmp(code, "resource-sync") == 0) {
        snprintf(message, message_len,
            "The hub is syncing its setup. Try again when the sync has finished.");
    } else if (strcmp(code, "blank-hub-check") == 0) {
        snprintf(message, message_len,
            "The hub is still preparing its configuration store (first start after an install "
            "or a reset). Try again in a minute.");
    } else if (strcmp(code, "store-setup-failed") == 0) {
        snprintf(message, message_len,
            "The hub could not prepare its configuration store on this start. Reboot the hub, "
            "wait two minutes and try again.");
    } else if (strcmp(code, "reload-pending") == 0) {
        snprintf(message, message_len,
            "The hub is still loading its last change. Try again in a few seconds.");
    } else {
        snprintf(message, message_len, CONFIG_READY_STARTING_MSG);
    }
    return 0;
}

/* Whether the plugin's fresh report says it runs in local mode (cloud
 * blocker on): 1 or 0, or -1 when there is no fresh report or no such field. */
static int config_ready_local_mode(void) {
    char text[256];
    if (config_ready_report(text, sizeof(text)) != 1) return -1;
    return json_top_bool(text, "localMode", -1);
}

/* Targets that land in /data/resources and need the engine to load them. The
 * settings targets (Wi-Fi, MQTT, cloud blocker, Bluetooth, time restrictions)
 * are read by their own services and are safe at any time. */
static int import_target_needs_ready_hub(const char *target) {
    return strcmp(target, "bundle") == 0 || strcmp(target, "devices") == 0 ||
        strcmp(target, "functions") == 0 || strcmp(target, "protocols") == 0 ||
        strcmp(target, "activities") == 0 || strcmp(target, "maps") == 0 ||
        strcmp(target, "automation") == 0;
}

/* GET /api/config-ready: what the Backup view polls before it unlocks a
 * restore. Read-only and cheap (one small RAM file and /proc/uptime). */
static void render_config_ready_json(int fd) {
    char reason[48], message[256];
    int ready = hub_config_ready(reason, sizeof(reason), message, sizeof(message));
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"ready\":%s,\"reason\":", ready ? "true" : "false");
    json_write_string(f, reason);
    fputs(",\"message\":", f);
    json_write_string(f, message);
    fputs("}\n", f);
    fclose(f);
}

/* After a bundle turned cloud blocking on for a hub in cloud mode: whether
 * the plugin reports local mode and ready within CONFIG_READY_MODE_WAIT_S,
 * which means its blank-hub check has run under the new setting. */
static int wait_for_local_mode_ready(void) {
    char reason[48], message[256];
    int i;
    for (i = 0; i <= CONFIG_READY_MODE_WAIT_S * 4; i++) {
        if (config_ready_local_mode() == 1 &&
            hub_config_ready(reason, sizeof(reason), message, sizeof(message))) {
            return 1;
        }
        if (i < CONFIG_READY_MODE_WAIT_S * 4) usleep(250000);
    }
    return 0;
}

static int request_same_origin_json(const struct request *req);
static void send_cross_site_refused(int fd);
static int import_lock_take(void);

/* ---- Restoring a backup -------------------------------------------------
 *
 * Both front doors (the legacy form POST /import and the raw JSON POST
 * /api/import) end here. A bundle is checked member by member before the
 * first write, then restored member by member: each one is decoded into its
 * own buffer, written, and freed, so the peak is the body plus the biggest
 * member rather than a buffer per member.                                  */

struct import_opts {
    int force;        /* restore although the hub is not ready yet */
    int accounts;     /* also bring the Logitech account files from another hub */
    int devices_only; /* a bundle: only devices, with their functions and protocols */
};

enum { IMPORT_SOURCE_UNKNOWN = 0, IMPORT_SOURCE_SAME, IMPORT_SOURCE_OTHER };

struct import_result {
    int status;      /* 200, or the HTTP status of the refusal */
    int relation;    /* IMPORT_SOURCE_* of a bundle */
    int forced;
    int reboot;      /* something restored only takes effect after a reboot */
    char msg[512];
    char restored[768]; /* what came back, one per line */
    char skipped[768];  /* what was left alone and why, one per line */
};

static void import_list_add(char *list, size_t cap, const char *item) {
    size_t n = strlen(list);
    if (n + 2 >= cap) return;
    if (n) list[n++] = '\n';
    snprintf(list + n, cap - n, "%s", item);
}

static void import_result_init(struct import_result *r) {
    memset(r, 0, sizeof(*r));
    r->status = 200;
}

/* Whether a restore into `target` has to wait for the hub: 1 with the
 * reason in `message`; otherwise 0, with *forced set when it goes ahead on
 * a hub that is not ready because the caller asked to. */
static int import_not_ready(const char *target, int force, int *forced, char *message, size_t message_len) {
    char reason[48];
    *forced = 0;
    if (!import_target_needs_ready_hub(target)) return 0;
    if (hub_config_ready(reason, sizeof(reason), message, message_len)) return 0;
    if (force) {
        *forced = 1;
        return 0;
    }
    return 1;
}

static void mkdir_parent(const char *path) {
    char dir[320];
    char *p;
    snprintf(dir, sizeof(dir), "%s", path);
    for (p = dir + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(dir, 0755);
            *p = '/';
        }
    }
}

/* ProtocolIds the device list's commands use, and whether this hub's
 * ProtocolList defines each (its "Id-"). The ones it does not are why a
 * devices-only restore leaves network and Home Assistant commands failing
 * until their protocols come too. Fills `out` with up to 6 of them. */
static int protocol_list_defines_id(const char *list, const char *id) {
    const char *p = list;
    size_t n = strlen(id);
    while (list && (p = strstr(p, "\"Id-\"")) != NULL) {
        p += 5;
        p = bundle_skip_ws(p);
        if (*p != ':') continue;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') p++;
        if (strncmp(p, id, n) == 0 && !isalnum((unsigned char)p[n])) return 1;
    }
    return 0;
}

static int devices_missing_protocols(const char *devices, char *out, size_t outlen) {
    char *list = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    char seen[64][24];
    int seen_count = 0, missing = 0, i;
    const char *p = devices;
    out[0] = 0;
    while ((p = strstr(p, "\"ProtocolId\"")) != NULL) {
        char id[24];
        size_t n = 0;
        p += 12;
        p = bundle_skip_ws(p);
        if (*p != ':') continue;
        p = bundle_skip_ws(p + 1);
        if (*p == '"') p++;
        while (isdigit((unsigned char)*p) && n < sizeof(id) - 1) id[n++] = *p++;
        id[n] = 0;
        if (!n) continue;
        for (i = 0; i < seen_count; i++) if (strcmp(seen[i], id) == 0) break;
        if (i < seen_count || seen_count >= 64) continue;
        snprintf(seen[seen_count++], sizeof(seen[0]), "%s", id);
        if (!protocol_list_defines_id(list, id)) {
            if (missing < 6) {
                size_t used = strlen(out);
                snprintf(out + used, outlen - used, "%s%s", used ? ", " : "", id);
            }
            missing++;
        }
    }
    free(list);
    return missing;
}

/* Text edits on a JSON object's top-level members, for the account files. */
static char *json_replace_top_member(const char *json, const char *key, const char *raw) {
    const char *start = json_top_member(json, key), *end;
    struct sbuf out = {NULL, 0, 0};
    if (!start) return NULL;
    end = bundle_skip_value(start);
    if (!end) return NULL;
    if (sbuf_append(&out, json, (size_t)(start - json)) != 0 ||
        sbuf_append(&out, raw, strlen(raw)) != 0 ||
        sbuf_append(&out, end, strlen(end)) != 0) {
        free(out.buf);
        return NULL;
    }
    return out.buf;
}

/* Every run of digits equal to `from` (not part of a longer number) becomes
 * `to`: the hub's own numeric id inside the source hub's account files. */
static char *replace_digit_run(const char *text, const char *from, const char *to) {
    struct sbuf out = {NULL, 0, 0};
    size_t flen = strlen(from);
    const char *p = text;
    if (!flen) return NULL;
    while (*p) {
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            while (isdigit((unsigned char)*q)) q++;
            if ((size_t)(q - p) == flen && strncmp(p, from, flen) == 0) {
                if (sbuf_append(&out, to, strlen(to)) != 0) { free(out.buf); return NULL; }
            } else if (sbuf_append(&out, p, (size_t)(q - p)) != 0) {
                free(out.buf);
                return NULL;
            }
            p = q;
        } else if (sbuf_append(&out, p, 1) != 0) {
            free(out.buf);
            return NULL;
        } else {
            p++;
        }
    }
    if (!out.buf) out.buf = strdup("");
    return out.buf;
}

/* The numeric remoteId inside a preferences file, "" when none. */
static void account_remote_id(const char *prefs, char *out, size_t outlen) {
    const char *v = json_top_member(prefs, "remoteId");
    size_t n = 0;
    out[0] = 0;
    if (!v) return;
    if (*v == '"') v++;
    while (isdigit((unsigned char)*v) && n + 1 < outlen) out[n++] = *v++;
    out[n] = 0;
}

/* One member as text in a new buffer (NULL when absent or empty). */
static char *bundle_member_text(const char *root, const char *key, size_t *len) {
    struct bspan s;
    if (!bundle_member(root, key, &s) || !s.n) return NULL;
    return bundle_decode(&s, len);
}

static int write_member_file(const char *root, const char *key, const char *path, int secret, int newline) {
    size_t len = 0;
    char *data = bundle_member_text(root, key, &len);
    int rc;
    if (!data) return -1;
    mkdir_parent(path);
    rc = write_file_atomic_ex(path, data, len, newline, secret ? 0600 : 0644);
    free(data);
    return rc;
}

static int bundle_has_member(const char *root, const char *key) {
    struct bspan s;
    return bundle_member(root, key, &s) && s.n > 0;
}

static int config_flag_text_ok(const char *text) {
    size_t n = 0;
    if (!text[0]) return 0;
    for (; text[n]; n++) {
        if (!isalnum((unsigned char)text[n]) && !isspace((unsigned char)text[n])) return 0;
    }
    return n < 32;
}

/* timezone.conf is two lines: the IANA name, then the POSIX rule. */
static int timezone_text_ok(const char *text) {
    char zone[80], posix[100];
    const char *nl = strchr(text, '\n');
    size_t zl = nl ? (size_t)(nl - text) : strlen(text);
    if (zl == 0 || zl >= sizeof(zone)) return 0;
    memcpy(zone, text, zl);
    zone[zl] = 0;
    snprintf(posix, sizeof(posix), "%s", nl ? nl + 1 : "");
    chomp(posix);
    return safe_tz_value(zone, "_+-/", 64) && safe_tz_value(posix, "<>+-,.:/", 80);
}

static int bundle_check_member(const char *root, const char *key, const char *target,
                               char *msg, size_t msglen) {
    struct bspan s;
    char *text;
    int rc;
    if (!bundle_member(root, key, &s) || !s.n) return 0;
    if (s.n > MAX_RESOURCE_FILE || (strcmp(target, "restrictions") == 0 && s.n > RESTRICTIONS_IMPORT_MAX)) {
        snprintf(msg, msglen, "%s in the bundle is too large.", key);
        return -1;
    }
    text = bundle_decode(&s, NULL);
    if (!text) {
        snprintf(msg, msglen, "Not enough memory to import bundle.");
        return -1;
    }
    rc = validate_import_payload(target, text, msg, msglen);
    free(text);
    return rc;
}

/* Checks the v3 members before anything is written, so a damaged image or
 * config can't leave a restore half done. Unknown names are ignored. */
static int bundle_check_extras(const char *root, int accounts_apply, char *msg, size_t msglen) {
    const char *cur = root;
    struct bspan key, val;
    while (bundle_next(&cur, &key, &val)) {
        char name[160], *text;
        int is_png = 0;
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        if (strcmp(name, "timezone.conf") == 0 || strcmp(name, "ntp_servers.conf") == 0 ||
            strcmp(name, "two_screen.conf") == 0 || strcmp(name, "multi_remote.conf") == 0) {
            if (!val.n) continue;
            text = bundle_decode(&val, NULL);
            if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
            if (strcmp(name, "timezone.conf") == 0 && !timezone_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's time zone is not valid.");
                free(text);
                return -1;
            }
            if (strcmp(name, "ntp_servers.conf") == 0) {
                char servers[NTP_SERVERS_MAX * (NTP_HOST_MAX + 1) + 1];
                if (normalize_ntp_servers(text, servers, sizeof(servers)) < 0) {
                    snprintf(msg, msglen, "The bundle's NTP servers are not valid.");
                    free(text);
                    return -1;
                }
            }
            if (name[0] == 't' && name[1] == 'w' && name[2] == 'o' && !config_flag_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's two-screen setting is not valid.");
                free(text);
                return -1;
            }
            if (name[0] == 'm' && !config_flag_text_ok(text)) {
                snprintf(msg, msglen, "The bundle's multi-remote setting is not valid.");
                free(text);
                return -1;
            }
            free(text);
        } else if (strncmp(name, BACKUP_RESOURCE_PREFIX, strlen(BACKUP_RESOURCE_PREFIX)) == 0) {
            const char *file = name + strlen(BACKUP_RESOURCE_PREFIX);
            if (!backup_resource_name_ok(file, &is_png) || !val.n) continue;
            if (val.n > MAX_RESOURCE_FILE * 4 / 3 + 16) {
                snprintf(msg, msglen, "%s in the bundle is too large.", name);
                return -1;
            }
            if (is_png) {
                size_t blen = 0;
                unsigned char *bin = bundle_decode_base64(val.p, val.n, &blen);
                int ok = bin && blen > 8 && memcmp(bin, "\x89PNG", 4) == 0;
                free(bin);
                if (!ok) {
                    snprintf(msg, msglen, "%s in the bundle is not a PNG image.", name);
                    return -1;
                }
            } else {
                text = bundle_decode(&val, NULL);
                if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
                if (!looks_like_json_object(text)) {
                    snprintf(msg, msglen, "%s in the bundle must be a JSON object.", name);
                    free(text);
                    return -1;
                }
                free(text);
            }
        } else if (accounts_apply && strncmp(name, BACKUP_ACCOUNT_PREFIX, strlen(BACKUP_ACCOUNT_PREFIX)) == 0) {
            if (!val.n) continue;
            text = bundle_decode(&val, NULL);
            if (!text) { snprintf(msg, msglen, "Not enough memory to import bundle."); return -1; }
            if (!looks_like_json_object(text)) {
                snprintf(msg, msglen, "%s in the bundle must be a JSON object.", name);
                free(text);
                return -1;
            }
            free(text);
        }
    }
    return 0;
}

/* The resource index is merged, never replaced: the engine keeps the list
 * entries (DeviceList, MapList, ...) in step with its own files, so only the
 * entries for files this restore wrote come from the backup. */
static int resource_index_eligible(const char *key) {
    char file[160];
    char path[320];
    int png = 0;
    if (strcmp(key, "index") == 0 || strlen(key) > 110) return 0;
    snprintf(file, sizeof(file), "%s.json", key);
    if (backup_resource_name_ok(file, &png)) {
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, file);
        return access(path, F_OK) == 0;
    }
    snprintf(file, sizeof(file), "%s.png", key);
    if (backup_resource_name_ok(file, &png)) {
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, file);
        return access(path, F_OK) == 0;
    }
    return 0;
}

static int merge_resource_index(const struct bspan *backup_index) {
    char index_path[320];
    char *src = bundle_decode(backup_index, NULL);
    char *dst;
    struct sbuf out = {NULL, 0, 0};
    const char *cur;
    struct bspan key, val;
    int count = 0, rc = -1;
    if (!src) return -1;
    snprintf(index_path, sizeof(index_path), "%s/index.json", RESOURCES_DIR);
    dst = read_file_alloc(index_path, MAX_RESOURCE_FILE, NULL);
    if (sbuf_append(&out, "{", 1) != 0) goto done;
    cur = dst ? bundle_skip_ws(dst) : "{}";
    while (bundle_next(&cur, &key, &val)) {
        char name[160];
        struct bspan other;
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        /* Replaced by the backup's entry when it has one for a file restored here. */
        if (resource_index_eligible(name) && bundle_member(src, name, &other)) continue;
        if ((count++ && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) goto done;
    }
    cur = bundle_skip_ws(src);
    while (bundle_next(&cur, &key, &val)) {
        char name[160];
        if (key.n >= sizeof(name)) continue;
        memcpy(name, key.p, key.n);
        name[key.n] = 0;
        if (!resource_index_eligible(name)) continue;
        if ((count++ && sbuf_append(&out, ",", 1) != 0) ||
            sbuf_append(&out, "\"", 1) != 0 || sbuf_append(&out, key.p, key.n) != 0 ||
            sbuf_append(&out, "\":\"", 3) != 0 || sbuf_append(&out, val.p, val.n) != 0 ||
            sbuf_append(&out, "\"", 1) != 0) goto done;
    }
    if (sbuf_append(&out, "}", 1) != 0) goto done;
    rc = write_file_atomic_ex(index_path, out.buf, out.len, 0, -1);
done:
    free(out.buf);
    free(dst);
    free(src);
    return rc;
}

/* "resources/..." members: the remote's settings, favourites, capabilities,
 * background images and the resource index (merged last). */
static void restore_extra_resources(const char *root, struct import_result *r) {
    const char *cur = root;
    struct bspan key, val, index_span = {NULL, 0};
    int count = 0, failed = 0;
    while (bundle_next(&cur, &key, &val)) {
        char name[160], path[320];
        int is_png = 0;
        size_t len = 0;
        char *data;
        if (key.n >= sizeof(name) || key.n <= strlen(BACKUP_RESOURCE_PREFIX) ||
            strncmp(key.p, BACKUP_RESOURCE_PREFIX, strlen(BACKUP_RESOURCE_PREFIX)) != 0) continue;
        memcpy(name, key.p + strlen(BACKUP_RESOURCE_PREFIX), key.n - strlen(BACKUP_RESOURCE_PREFIX));
        name[key.n - strlen(BACKUP_RESOURCE_PREFIX)] = 0;
        if (!backup_resource_name_ok(name, &is_png) || !val.n) continue;
        if (strcmp(name, "index.json") == 0) {
            index_span = val;
            continue;
        }
        data = is_png ? (char *)bundle_decode_base64(val.p, val.n, &len) : bundle_decode(&val, &len);
        if (!data) { failed++; continue; }
        snprintf(path, sizeof(path), "%s/%s", RESOURCES_DIR, name);
        mkdir_parent(path);
        if (write_file_atomic_ex(path, data, len, 0, -1) == 0) count++;
        else failed++;
        free(data);
    }
    if (index_span.p && merge_resource_index(&index_span) != 0) failed++;
    if (count) {
        import_list_add(r->restored, sizeof(r->restored), "Remote settings, favourites and backgrounds");
        r->reboot = 1;
    }
    if (failed) import_list_add(r->skipped, sizeof(r->skipped),
        "Some remote settings or backgrounds could not be written");
}

/* "account/..." members: the Logitech-era account files. Written 0600 and
 * never logged. Another hub's files keep this hub's own numeric id
 * (preferences' remoteId, and the id inside its cloudAuth, challengeSecret
 * and reqChannel), and policymgr.json must come with preferences or the
 * engine refuses every request offline with 401. */
static void restore_account_files(const char *root, int relation, const char *src_id, struct import_result *r) {
    char dst_id[64] = "";
    char path[320];
    char *text, *next;
    size_t len = 0;
    int have_policy, wrote = 0;
    int same = relation == IMPORT_SOURCE_SAME;
    struct bspan s;
    if (!load_hub_id(dst_id, sizeof(dst_id))) dst_id[0] = 0;
    /* policymgr.json first: preferences depend on it. */
    if (bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "policymgr.json")) {
        if (write_member_file(root, BACKUP_ACCOUNT_PREFIX "policymgr.json", ACCOUNT_POLICYMGR_FILE, 1, 0) == 0) wrote++;
    }
    snprintf(path, sizeof(path), "%s/Context.json", RESOURCES_DIR);
    if (bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "Context.json")) {
        if (write_member_file(root, BACKUP_ACCOUNT_PREFIX "Context.json", path, 1, 0) == 0) wrote++;
    }
    have_policy = access(ACCOUNT_POLICYMGR_FILE, F_OK) == 0;
    if (bundle_member(root, BACKUP_ACCOUNT_PREFIX "preferences", &s) && s.n) {
        if (!have_policy) {
            import_list_add(r->skipped, sizeof(r->skipped),
                "Logitech account preferences (no policymgr.json came with them: the engine would refuse every request offline)");
        } else if ((text = bundle_decode(&s, &len)) != NULL) {
            if (!same) {
                char source_remote[64];
                snprintf(source_remote, sizeof(source_remote), "%s", src_id);
                if (!source_remote[0]) account_remote_id(text, source_remote, sizeof(source_remote));
                if (!dst_id[0] || !source_remote[0]) {
                    import_list_add(r->skipped, sizeof(r->skipped),
                        "Logitech account preferences (this hub's id or the backup's is unknown)");
                    free(text);
                    text = NULL;
                } else {
                    char *moved = replace_digit_run(text, source_remote, dst_id);
                    free(text);
                    text = moved;
                    if (text) {
                        /* remoteId stays a number: the engine needs it numeric. */
                        next = json_replace_top_member(text, "remoteId", dst_id);
                        if (next) { free(text); text = next; }
                    }
                }
            }
            if (text) {
                mkdir_parent(ACCOUNT_PREFERENCES_FILE);
                if (write_file_atomic_ex(ACCOUNT_PREFERENCES_FILE, text, strlen(text), 0, 0600) == 0) wrote++;
                free(text);
            }
        }
    }
    if (bundle_member(root, BACKUP_ACCOUNT_PREFIX "statedigest", &s) && s.n &&
        (text = bundle_decode(&s, &len)) != NULL) {
        /* The backup's running activity is not running here: reset it. */
        static const struct { const char *key, *raw; } RESET[] = {
            {"activityId", "\"-1\""}, {"activityStatus", "0"}, {"runningZoneList", "[]"},
            {"runningActivityList", "\"\""},
        };
        size_t i;
        if (!same && dst_id[0] && src_id[0]) {
            char *moved = replace_digit_run(text, src_id, dst_id);
            if (moved) { free(text); text = moved; }
        }
        for (i = 0; i < sizeof(RESET) / sizeof(RESET[0]); i++) {
            next = json_replace_top_member(text, RESET[i].key, RESET[i].raw);
            if (next) { free(text); text = next; }
        }
        mkdir_parent(ACCOUNT_STATEDIGEST_FILE);
        if (write_file_atomic_ex(ACCOUNT_STATEDIGEST_FILE, text, strlen(text), 0, 0600) == 0) wrote++;
        free(text);
    }
    if (wrote) {
        import_list_add(r->restored, sizeof(r->restored), "Logitech account files");
        r->reboot = 1;
    }
}

static void bundle_restore(const char *bundle, const struct import_opts *o, struct import_result *r) {
    static const char *const REQUIRED[] = {
        "DeviceList.json", "FunctionList.json", "ProtocolList.json", "mqtt-config.json", "wpa_supplicant.conf",
    };
    const char *root = bundle_members_root(bundle);
    char format[48] = "", src_id[64] = "", dst_id[64] = "";
    char cloud[32] = "", *cloud_value;
    char refusal[256] = "";
    int version = json_top_int(bundle, "formatVersion", 0);
    int bundle_accounts, accounts_apply, accounts_omitted = 0, devices_only = o->devices_only, forced = 0;
    size_t i;
    struct bspan s;
    char *text, *mqtt_restored = NULL, *wifi_restored = NULL;
    const char *mqtt_out, *wifi_out;
    import_result_init(r);
    if (!version) {
        json_top_string(bundle, "format", format, sizeof(format));
        if (strstr(format, "-v3")) version = 3;
        else if (strstr(format, "-v2")) version = 2;
        else version = 1;
    }
    /* Which hub it was taken on. */
    {
        const char *source = json_top_member(bundle, "source");
        if (source && *source == '{') {
            const char *cur = source;
            struct bspan k, v;
            while (bundle_next(&cur, &k, &v)) {
                if (bundle_key_is(&k, "hubId") && v.n && v.n < sizeof(src_id)) {
                    memcpy(src_id, v.p, v.n);
                    src_id[v.n] = 0;
                }
            }
        }
    }
    if (src_id[0] && load_hub_id(dst_id, sizeof(dst_id))) {
        r->relation = strcmp(src_id, dst_id) == 0 ? IMPORT_SOURCE_SAME : IMPORT_SOURCE_OTHER;
    } else {
        r->relation = IMPORT_SOURCE_UNKNOWN;
    }
    bundle_accounts = bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "preferences") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "policymgr.json") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "statedigest") ||
        bundle_has_member(root, BACKUP_ACCOUNT_PREFIX "Context.json");
    accounts_apply = !devices_only && bundle_accounts && (r->relation == IMPORT_SOURCE_SAME || o->accounts);
    /* Exported with web sign-in off: the account files were left out on
       purpose (the marker says so), so name them as skipped. A bundle that
       carries the files anyway ignores the marker. */
    {
        char marker[32] = "";
        json_top_string(bundle, "accountFiles", marker, sizeof(marker));
        accounts_omitted = !bundle_accounts && strcmp(marker, "omitted-signin-off") == 0;
    }

    /* 1. Presence, without copying anything. */
    for (i = 0; i < sizeof(REQUIRED) / sizeof(REQUIRED[0]); i++) {
        if (!bundle_has_member(root, REQUIRED[i])) {
            r->status = 400;
            snprintf(r->msg, sizeof(r->msg), "Bundle is missing %s.", REQUIRED[i]);
            return;
        }
    }
    if (version >= 2 && (!bundle_has_member(root, "ActivityList.json") ||
            !bundle_has_member(root, "MapList.json") || !bundle_has_member(root, "AutomationConfig.json"))) {
        r->status = 400;
        snprintf(r->msg, sizeof(r->msg), "Version 2 bundle is missing ActivityList, MapList, or AutomationConfig.");
        return;
    }
    /* 2. Validation, one member at a time. */
    if (bundle_check_member(root, "DeviceList.json", "devices", refusal, sizeof(refusal)) != 0 ||
        bundle_check_member(root, "FunctionList.json", "functions", refusal, sizeof(refusal)) != 0 ||
        bundle_check_member(root, "ProtocolList.json", "protocols", refusal, sizeof(refusal)) != 0) goto invalid;
    if (!devices_only) {
        if (bundle_check_member(root, "mqtt-config.json", "mqtt", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "wpa_supplicant.conf", "wifi", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "ActivityList.json", "activities", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "MapList.json", "maps", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "AutomationConfig.json", "automation", refusal, sizeof(refusal)) != 0 ||
            bundle_check_member(root, "bt-devices.json", "bluetooth", refusal, sizeof(refusal)) != 0 ||
            /* Bundles from before time restrictions have no entry and leave them as they are. */
            bundle_check_member(root, "activity-restrictions.json", "restrictions", refusal, sizeof(refusal)) != 0) goto invalid;
        if (bundle_member(root, "cloud-blocker.conf", &s) && s.n) {
            text = bundle_decode(&s, NULL);
            if (text) {
                snprintf(cloud, sizeof(cloud), "%s", text);
                free(text);
            }
        }
        cloud_value = trim_payload(cloud);
        if (cloud_value[0] && validate_import_payload("cloud", cloud_value, refusal, sizeof(refusal)) != 0) goto invalid;
        if (bundle_check_extras(root, accounts_apply, refusal, sizeof(refusal)) != 0) goto invalid;
    } else {
        cloud_value = trim_payload(cloud);
    }
    /* 3. After the per-file checks, so a malformed bundle gets its own error;
       before any backup or write. */
    if (import_not_ready("bundle", o->force, &forced, refusal, sizeof(refusal))) {
        r->status = 503;
        snprintf(r->msg, sizeof(r->msg), "%s", refusal);
        return;
    }
    r->forced = forced;
    /* The blank-hub check only runs in local mode. A bundle that turns cloud
       blocking on for a hub in cloud mode saves the blocker first and waits
       for the plugin to run the check under it: with the blocker written
       last, the check would find the restored files, take the hub for one
       that was set up and leave them without index entries. */
    if (!devices_only && cloud_value[0] && cloud_value_enabled(cloud_value) && config_ready_local_mode() == 0) {
        if (save_cloud_blocker(1) != 0) {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Failed to save the cloud blocker setting; nothing was restored.");
            return;
        }
        if (!o->force && !wait_for_local_mode_ready()) {
            r->status = 503;
            snprintf(r->msg, sizeof(r->msg),
                "Cloud blocking is now on, as the backup asks, and the hub is preparing its local "
                "configuration store. Nothing else was restored yet: restore the backup again in a minute.");
            return;
        }
    }
    backup_resources();
    backup_settings();
    /* 4. Restore, one member at a time. */
    if (write_member_file(root, "DeviceList.json", DEVICE_LIST, 0, 0) != 0 ||
        write_member_file(root, "FunctionList.json", FUNCTION_LIST, 0, 0) != 0 ||
        write_member_file(root, "ProtocolList.json", PROTOCOL_LIST, 0, 0) != 0) goto write_failed;
    import_list_add(r->restored, sizeof(r->restored), "Devices, functions and protocols");
    if (devices_only) {
        if (accounts_omitted) import_list_add(r->skipped, sizeof(r->skipped), "Logitech account files (not in this backup)");
        request_resource_reload_names("all\n");
        snprintf(r->msg, sizeof(r->msg),
            "Devices restored with their functions and protocols. Everything else was left as it is.%s",
            forced ? CONFIG_READY_FORCED_NOTE : "");
        return;
    }
    if ((bundle_has_member(root, "ActivityList.json") &&
            write_member_file(root, "ActivityList.json", ACTIVITY_LIST, 0, 0) != 0) ||
        (bundle_has_member(root, "MapList.json") &&
            write_member_file(root, "MapList.json", MAP_LIST, 0, 0) != 0) ||
        (bundle_has_member(root, "AutomationConfig.json") &&
            write_member_file(root, "AutomationConfig.json", AUTOMATION_CONFIG, 0, 0) != 0)) goto write_failed;
    import_list_add(r->restored, sizeof(r->restored), "Activities, button maps and automation");
    /* A redacted backup (exported with sign-in off) keeps the secrets
       already stored on this hub instead of overwriting them. */
    text = bundle_member_text(root, "mqtt-config.json", NULL);
    if (!text) goto write_failed;
    mqtt_restored = mqtt_payload_with_restored_password(text);
    mqtt_out = mqtt_restored ? mqtt_restored : text;
    if (write_file_atomic_ex(MQTT_CONFIG, mqtt_out, strlen(mqtt_out), 0, 0600) != 0) {
        free(text);
        free(mqtt_restored);
        goto write_failed;
    }
    free(text);
    free(mqtt_restored);
    chmod(MQTT_CONFIG, 0600);
    import_list_add(r->restored, sizeof(r->restored), "MQTT settings");
    if (r->relation == IMPORT_SOURCE_OTHER) {
        import_list_add(r->skipped, sizeof(r->skipped), "Wi-Fi (this hub keeps its own network)");
    } else {
        text = bundle_member_text(root, "wpa_supplicant.conf", NULL);
        if (!text) goto write_failed;
        wifi_restored = wifi_payload_with_restored_psk(text);
        wifi_out = wifi_restored ? wifi_restored : text;
        if (write_file_atomic_ex(WPA_CONFIG, wifi_out, strlen(wifi_out), 0, 0600) != 0) {
            free(text);
            free(wifi_restored);
            goto write_failed;
        }
        free(text);
        free(wifi_restored);
        chmod(WPA_CONFIG, 0600);
        import_list_add(r->restored, sizeof(r->restored), "Wi-Fi");
    }
    if (bundle_has_member(root, "bt-devices.json")) {
        text = bundle_member_text(root, "bt-devices.json", NULL);
        if (r->relation == IMPORT_SOURCE_OTHER) {
            /* Link keys don't transfer: the other hub's pairings are wrong here. */
            import_list_add(r->skipped, sizeof(r->skipped), "Bluetooth devices (pairings do not transfer between hubs)");
        } else if (text && write_file_atomic_ex(BT_DEVICE_STORE, text, strlen(text), 0, 0644) != 0) {
            free(text);
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save Bluetooth devices.");
            return;
        } else if (text) {
            chmod(BT_DEVICE_STORE, 0644);
            import_list_add(r->restored, sizeof(r->restored), "Bluetooth devices");
        }
        free(text);
    }
    if (bundle_has_member(root, "activity-restrictions.json")) {
        text = bundle_member_text(root, "activity-restrictions.json", NULL);
        if (text && import_restrictions(text, 1, refusal, sizeof(refusal)) != 0) {
            free(text);
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save the time restrictions.");
            return;
        }
        free(text);
    }
    if (cloud_value[0] && save_cloud_blocker(cloud_value_enabled(cloud_value)) != 0) {
        r->status = 500;
        snprintf(r->msg, sizeof(r->msg), "Bundle imported most files, but failed to save the cloud blocker setting.");
        return;
    }
    /* v3 members. */
    if (bundle_has_member(root, "timezone.conf") &&
        write_member_file(root, "timezone.conf", TIMEZONE_CONFIG, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "Time zone");
    }
    if (bundle_has_member(root, "ntp_servers.conf") &&
        write_member_file(root, "ntp_servers.conf", NTP_SERVERS_CONFIG, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "NTP servers");
    }
    if (bundle_has_member(root, "two_screen.conf") &&
        write_member_file(root, "two_screen.conf", BACKUP_TWO_SCREEN_CONF, 0, 0) == 0) {
        import_list_add(r->restored, sizeof(r->restored), "Two-screen setting");
        r->reboot = 1;
    }
    if (bundle_has_member(root, "multi_remote.conf")) {
        /* Switching multi-remote off is refused while two remotes of one model
           are paired (the stock hal would hang its radio): never turn it off here. */
        char *want = bundle_member_text(root, "multi_remote.conf", NULL);
        char have[16] = "";
        read_text(BACKUP_MULTI_REMOTE_CONF, have, sizeof(have));
        chomp(have);
        if (want) chomp(want);
        if (want && strcmp(want, "0") == 0 && strcmp(have, "1") == 0) {
            import_list_add(r->skipped, sizeof(r->skipped), "Multi-remote off (left on: switch it off in Remotes)");
        } else if (write_member_file(root, "multi_remote.conf", BACKUP_MULTI_REMOTE_CONF, 0, 0) == 0) {
            import_list_add(r->restored, sizeof(r->restored), "Multi-remote setting");
            r->reboot = 1;
        }
        free(want);
    }
    restore_extra_resources(root, r);
    if (bundle_accounts) {
        if (accounts_apply) {
            restore_account_files(root, r->relation, src_id, r);
        } else {
            import_list_add(r->skipped, sizeof(r->skipped),
                "Logitech account files (tick \"Also bring the Logitech account files\" to include them)");
        }
    } else if (accounts_omitted) {
        import_list_add(r->skipped, sizeof(r->skipped), "Logitech account files (not in this backup)");
    }
    request_resource_reload_names("DeviceList\nFunctionList\nProtocolList\nActivityList\nMapList\nAutomationConfig\n");
    /* #308: an imported config brings BTAddress but not the engine's pairing
       record, so every remote with a screen refuses the device. Rebuild what
       is missing now rather than at the next restart. */
    repair_engine_bt_pairing_records();
    snprintf(r->msg, sizeof(r->msg), "Backup bundle imported. Reboot when ready if Wi-Fi settings changed.%s",
        forced ? CONFIG_READY_FORCED_NOTE : "");
    return;

invalid:
    r->status = 400;
    snprintf(r->msg, sizeof(r->msg), "%s", refusal[0] ? refusal : "Bundle import failed.");
    return;
write_failed:
    r->status = 500;
    snprintf(r->msg, sizeof(r->msg), "Failed to import owner bundle.");
}

/* One resource or setting from its own file (a target other than "bundle").
 * `payload` has been validated. */
static void import_single_target(const char *target, const char *payload, const struct import_opts *o,
                                 struct import_result *r) {
    const char *path = import_path_for_target(target);
    char msg[256];
    char *restored = NULL;
    const char *out = payload;
    int forced = 0;
    import_result_init(r);
    /* After validation, so a malformed file gets its own error; before any write. */
    if (import_not_ready(target, o->force, &forced, r->msg, sizeof(r->msg))) {
        r->status = 503;
        return;
    }
    r->forced = forced;
    if (strcmp(target, "restrictions") == 0) {
        /* Rewritten from the parsed values, never stored as uploaded. */
        backup_settings();
        if (import_restrictions(payload, 1, msg, sizeof(msg)) == 0) {
            snprintf(r->msg, sizeof(r->msg), "Time restrictions imported. They apply from the next activity start.");
        } else {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "%s", msg);
        }
        return;
    }
    /* A redacted export (taken with sign-in off) keeps the secret already
       stored on this hub instead of overwriting it with the placeholder. */
    if (strcmp(target, "wifi") == 0) restored = wifi_payload_with_restored_psk(payload);
    else if (strcmp(target, "mqtt") == 0) restored = mqtt_payload_with_restored_password(payload);
    if (restored) out = restored;
    if (strcmp(target, "devices") == 0 || strcmp(target, "functions") == 0 ||
        strcmp(target, "protocols") == 0 || strcmp(target, "activities") == 0 ||
        strcmp(target, "maps") == 0 || strcmp(target, "automation") == 0) {
        backup_resources();
    } else {
        backup_settings();
    }
    if (write_file_atomic(path, out, strlen(out)) != 0) {
        r->status = 500;
        snprintf(r->msg, sizeof(r->msg), "Failed to import %s.", import_label_for_target(target));
        free(restored);
        return;
    }
    free(restored);
    if (strcmp(target, "mqtt") == 0) {
        chmod(MQTT_CONFIG, 0600);
        trigger_mqtt_discover();
        snprintf(r->msg, sizeof(r->msg), "MQTT settings imported. The bridge will reconnect when it notices the config change.");
    } else if (strcmp(target, "wifi") == 0) {
        chmod(WPA_CONFIG, 0600);
        snprintf(r->msg, sizeof(r->msg), "Wi-Fi settings imported. Reboot when ready to use them.");
    } else if (strcmp(target, "cloud") == 0) {
        if (save_cloud_blocker(cloud_value_enabled(payload)) != 0) {
            r->status = 500;
            snprintf(r->msg, sizeof(r->msg), "Failed to import cloud blocker setting.");
        } else {
            snprintf(r->msg, sizeof(r->msg), "Cloud blocker setting imported and its egress mode applied.");
        }
    } else if (strcmp(target, "bluetooth") == 0) {
        chmod(BT_DEVICE_STORE, 0644);
        snprintf(r->msg, sizeof(r->msg), "Bluetooth devices imported.");
    } else {
        char missing[64] = "";
        int missing_count = 0;
        if (strcmp(target, "activities") == 0 || strcmp(target, "maps") == 0 ||
            strcmp(target, "automation") == 0) {
            request_resource_reload_names("ActivityList\nMapList\nAutomationConfig\n");
        } else {
            /* A device list is only as good as the protocols loaded with it:
               the engine reads devices first and the protocol table after, so a
               devices-only (or functions-only) restore asks for the whole,
               ordered load. Home Assistant and network commands, whose
               protocols are not the built-in IR ones, then work straight away. */
            request_resource_reload_names("all\n");
            if (strcmp(target, "devices") == 0) missing_count = devices_missing_protocols(payload, missing, sizeof(missing));
        }
        snprintf(r->msg, sizeof(r->msg), "Imported %s and requested a Harmony resource reload.%s",
            import_label_for_target(target), forced ? CONFIG_READY_FORCED_NOTE : "");
        if (missing_count) {
            size_t used = strlen(r->msg);
            snprintf(r->msg + used, sizeof(r->msg) - used,
                " %d protocol%s these devices use %s not on this hub (%s): restore ProtocolList.json too, "
                "or restore the full backup, or their commands will fail.",
                missing_count, missing_count == 1 ? "" : "s", missing_count == 1 ? "is" : "are", missing);
        }
    }
    import_list_add(r->restored, sizeof(r->restored), import_label_for_target(target));
}

static void import_run(const char *target, char *payload, const struct import_opts *o, struct import_result *r) {
    if (strcmp(target, "bundle") == 0) bundle_restore(payload, o, r);
    else import_single_target(target, payload, o, r);
}

static const char *import_relation_name(int relation) {
    return relation == IMPORT_SOURCE_SAME ? "same-hub" :
        relation == IMPORT_SOURCE_OTHER ? "other-hub" : "unknown";
}

/* The result as the summary line the legacy page and the apps show. */
static void import_result_summary(struct import_result *r) {
    size_t used = strlen(r->msg);
    if (r->status != 200) return;
    if (r->relation == IMPORT_SOURCE_OTHER && used + 4 < sizeof(r->msg)) {
        snprintf(r->msg + used, sizeof(r->msg) - used,
            " This backup came from a different hub: this hub kept its own identity and network.");
        used = strlen(r->msg);
    }
    if (r->skipped[0] && used + 4 < sizeof(r->msg)) {
        char *p;
        char list[sizeof(r->skipped)];
        snprintf(list, sizeof(list), "%s", r->skipped);
        for (p = list; *p; p++) if (*p == '\n') *p = ';';
        snprintf(r->msg + used, sizeof(r->msg) - used, " Skipped: %s.", list);
        used = strlen(r->msg);
    }
    if (r->reboot && used + 4 < sizeof(r->msg)) {
        snprintf(r->msg + used, sizeof(r->msg) - used,
            " Reboot the hub to load the restored remote settings, account files and two-screen setting.");
    }
}

static void json_write_lines(FILE *f, const char *lines) {
    const char *p = lines;
    int first = 1;
    fputc('[', f);
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (!first) fputc(',', f);
        json_write_string_strict(f, p, n);
        first = 0;
        p += n + (nl ? 1 : 0);
    }
    fputc(']', f);
}

static void import_api_status_line(int status, char *out, size_t outlen) {
    const char *text = status == 200 ? "200 OK" : status == 400 ? "400 Bad Request" :
        status == 503 ? "503 Service Unavailable" : "500 Internal Server Error";
    snprintf(out, outlen, "%s", text);
}

static void send_import_busy(int fd) {
    FILE *f = send_json_start(fd, "503 Service Unavailable");
    if (!f) return;
    fputs("{\"ok\":false,\"reason\":\"busy\",\"error\":\"Another restore is running. Try again in a minute.\"}\n", f);
    fclose(f);
}

/* POST /api/import?target=bundle[&force=1][&accounts=1][&only=devices]: the
 * backup is the raw request body (Content-Type: application/json), so it
 * needs no URL-encoding and fits MAX_IMPORT_BODY. Answers JSON. */
static void handle_api_import(int fd, const struct request *req) {
    char target[64], flag[8], only[16], status_line[40];
    struct import_opts o;
    struct import_result r;
    FILE *f;
    char *payload;
    memset(&o, 0, sizeof(o));
    if (!request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    if (req->import_busy) {
        send_import_busy(fd);
        return;
    }
    query_value(req->path, "target", target, sizeof(target));
    if (!target[0]) snprintf(target, sizeof(target), "bundle");
    query_value(req->path, "force", flag, sizeof(flag));
    o.force = strcmp(flag, "1") == 0;
    query_value(req->path, "accounts", flag, sizeof(flag));
    o.accounts = strcmp(flag, "1") == 0;
    query_value(req->path, "only", only, sizeof(only));
    o.devices_only = strcmp(only, "devices") == 0;
    if ((!import_path_for_target(target) && strcmp(target, "bundle") != 0) ||
        strcmp(target, "wifi") == 0 || strcmp(target, "cloud") == 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"Unknown or unsupported import target. Wi-Fi and the cloud blocker go through /import.\"}\n", f);
        fclose(f);
        return;
    }
    if (!req->body || !req->body_len) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The request has no backup in its body.\"}\n", f);
        fclose(f);
        return;
    }
    payload = trim_payload(req->body);
    if (validate_import_payload(target, payload, r.msg, sizeof(r.msg)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fputs("}\n", f);
        fclose(f);
        return;
    }
    import_run(target, payload, &o, &r);
    import_result_summary(&r);
    import_api_status_line(r.status, status_line, sizeof(status_line));
    f = send_json_start(fd, status_line);
    if (!f) return;
    if (r.status == 200) {
        fputs("{\"ok\":true,\"message\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fprintf(f, ",\"target\":\"%s\",\"source\":\"%s\",\"forced\":%s,\"rebootRecommended\":%s,\"restored\":",
            target, import_relation_name(r.relation), r.forced ? "true" : "false", r.reboot ? "true" : "false");
        json_write_lines(f, r.restored);
        fputs(",\"skipped\":", f);
        json_write_lines(f, r.skipped);
        fputs("}\n", f);
    } else {
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string_strict(f, r.msg, strlen(r.msg));
        fputs("}\n", f);
    }
    fclose(f);
}

static void handle_import(int fd, const struct request *req) {
    char target[64], msg[256], flag[8], only[16];
    char *payload_buf, *payload;
    struct import_opts o;
    struct import_result r;
    int lock;
    if (req->body_truncated) {
        render_page(fd, "Import payload was too large for this device-side form. Use a smaller file or import one resource at a time.");
        return;
    }
    memset(&o, 0, sizeof(o));
    form_value(req->body, "target", target, sizeof(target));
    form_value(req->body, "force", flag, sizeof(flag));
    o.force = strcmp(flag, "1") == 0;
    form_value(req->body, "accounts", flag, sizeof(flag));
    o.accounts = strcmp(flag, "1") == 0;
    form_value(req->body, "only", only, sizeof(only));
    o.devices_only = strcmp(only, "devices") == 0;
    if (!import_path_for_target(target) && strcmp(target, "bundle") != 0) {
        render_page(fd, "Unknown import target.");
        return;
    }
    payload_buf = (char *)malloc(MAX_REQUEST_BODY);
    if (!payload_buf) {
        render_page(fd, "Not enough memory to receive import payload.");
        return;
    }
    form_value(req->body, "payload", payload_buf, MAX_REQUEST_BODY);
    payload = trim_payload(payload_buf);
    if (validate_import_payload(target, payload, msg, sizeof(msg)) != 0) {
        render_page(fd, msg);
        free(payload_buf);
        return;
    }
    lock = import_lock_take();
    if (lock == IMPORT_LOCK_BUSY) {
        render_message(fd, "503 Service Unavailable", "Another restore is running. Try again in a minute.");
        free(payload_buf);
        return;
    }
    import_run(target, payload, &o, &r);
    if (lock >= 0) close(lock);
    import_result_summary(&r);
    if (r.status == 503) render_message(fd, "503 Service Unavailable", r.msg);
    else render_page(fd, r.msg[0] ? r.msg : "Import failed.");
    free(payload_buf);
}

static void handle_ir_send(int fd, const struct request *req) {
    char device_id[64], command[128], reply[4096], message[4608];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    if (!safe_label(device_id) || !safe_label(command)) {
        render_page(fd, "Invalid IR command request.");
        return;
    }
    repair_known_protocols_for_current_commands();
    send_ir_command_action(device_id, command, reply, sizeof(reply));
    snprintf(message, sizeof(message), "Sent %s to %s. Reply: %s", command, device_id, reply[0] ? reply : "no response");
    render_page(fd, message);
}

static void render_ir_send_json(int fd, const struct request *req) {
    char device_id[64], command[128], status[16], hold_id[48], reply[4096];
    int sent;
    FILE *f;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    form_value(req->body, "status", status, sizeof(status));
    form_value(req->body, "holdId", hold_id, sizeof(hold_id));
    if (!safe_label(device_id) || !safe_label(command) ||
        (status[0] && ((strcmp(status, "press") != 0 && strcmp(status, "hold") != 0 &&
                        strcmp(status, "release") != 0) || !hold_id_valid(hold_id)))) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid IR command request\"}\n", f);
        fclose(f);
        return;
    }
    if (status[0]) {
        /* Hold-to-repeat: see hold_run(). */
        int rc = 0, gone = 0;
        reply[0] = 0;
        if (strcmp(status, "press") == 0) {
            rc = hold_start(hold_id, device_id, command, reply, sizeof(reply));
            if (rc == -2) gone = 1;
        }
        else if (strcmp(status, "hold") == 0) rc = hold_keepalive(hold_id, reply, sizeof(reply), &gone);
        else hold_release(hold_id);
        f = send_json_start(fd, rc == 0 ? "200 OK" : gone ? "410 Gone" : "502 Bad Gateway");
        if (!f) return;
        fputs(rc == 0 ? "{\"ok\":true" : "{\"ok\":false,\"error\":", f);
        if (rc != 0) json_write_string(f, reply);
        if (rc != 0 && !gone) write_send_problem(f, device_id, command, reply, rc == -3);
        fputs(",\"status\":", f); json_write_string(f, status);
        fputs(",\"holdId\":", f); json_write_string(f, hold_id);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    repair_known_protocols_for_current_commands();
    sent = send_ir_command_action_ex(device_id, command, "api", "", reply, sizeof(reply));
    /* Always 200 and ok:true, as the apps expect (docs/API.md): "sent" and
     * the members write_send_problem adds tell whether it went out. */
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"deviceId\":", f); json_write_string(f, device_id);
    fputs(",\"command\":", f); json_write_string(f, command);
    fprintf(f, ",\"sent\":%s", sent == SEND_OK ? "true" : "false");
    if (sent == SEND_OK) pairing_marker_clear(device_id, command);
    if (sent != SEND_OK) write_send_problem(f, device_id, command, reply, sent == SEND_BT_FAILED);
    fputs(",\"reply\":", f); json_write_string(f, reply[0] ? reply : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Direct front-LED control.  The hub's hardware daemon drives the front LED
 * through sys.led {action:"<state>"}; the valid states are the exact names the
 * stock engine uses (confirmed against the hardware daemon).  We validate
 * against that set so only states the daemon accepts ever reach it. */
static int led_action_is_valid(const char *action) {
    static const char *const valid[] = {
        "config_success", "config_failure",
        "pairing_start", "pairing_stop",
        "sync_start", "sync_stop",
        "fire_command",
        "fw_download_start", "fw_download_stop",
        "extender_mode", "non_extender_mode",
        NULL
    };
    int i;
    if (!action || !action[0]) return 0;
    for (i = 0; valid[i]; i++) {
        if (strcmp(action, valid[i]) == 0) return 1;
    }
    return 0;
}

static void render_led_json(int fd, const struct request *req) {
    char action[64], params[128], reply[1024];
    int rc, code;
    FILE *f;
    form_value(req->body, "action", action, sizeof(action));
    if (!led_action_is_valid(action)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid LED action\"}\n", f);
        fclose(f);
        return;
    }
    snprintf(params, sizeof(params), "{\"action\":\"%s\"}", action);
    rc = run_hal_json("sys.led", params, 4, reply, sizeof(reply));
    code = json_int(reply, "code", -1);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":", f); fputs((rc == 0 && code == 200) ? "true" : "false", f);
    fputs(",\"action\":", f); json_write_string(f, action);
    fprintf(f, ",\"code\":%d", code);
    fputs(",\"reply\":", f); json_write_string(f, reply[0] ? reply : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Harmony RF remotes (Smart Control, Touch, Companion, Smart Keyboard). hal
 * pairs them on the hub with no cloud: rf.info lists the radio's 6 pairing
 * slots, rf.pairing opens its pairing window and rf.unpair frees a slot.
 * After a pair stock hal unpairs any older remote of the same kind (it keeps
 * one per EquadID); with multi-remote on (docs/MULTI_REMOTE.md) rcS.local has
 * bind-mounted a hal that keeps that rule only for remotes with a screen and
 * the keyboard.
 * Either way the pair reply carries the slot table from before and after the
 * window for the page to compare. While a window is open nothing here reads
 * rf.info: hal reads the same slot registers to decide what to unpair, and
 * two readers can take each other's answers. The lock is inherited by
 * codex_hal_ltcp, so it holds until the window closes even if this child dies
 * first. */
#define RF_PAIR_LOCK "/var/run/codex-rf-pair.lock"
#define RF_PAIR_DEFAULT_SECONDS 60
#define RF_PAIR_MIN_SECONDS 10
#define RF_PAIR_MAX_SECONDS 120

/* fd holding the lock, -1 while a window is open, -2 when the lock can't be made. */
static int rf_pair_lock(void) {
    int fd = open(RF_PAIR_LOCK, O_RDWR | O_CREAT, 0600);
    if (fd < 0) return -2;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void send_rf_pair_lock_error(int fd, int lock) {
    FILE *f = send_json_start(fd, lock == -1 ? "409 Conflict" : "500 Internal Server Error");
    if (!f) return;
    fputs(lock == -1
        ? "{\"ok\":false,\"pairing\":true,\"error\":\"A pairing window is already open on the hub.\"}\n"
        : "{\"ok\":false,\"error\":\"The hub couldn't create its pairing lock.\"}\n", f);
    fclose(f);
}

static int read_rf_info(char *out, size_t outlen) {
    int rc = run_hal_json("rf.info", "{}", 8, out, outlen);
    return rc == 0 && json_int(out, "code", -1) == 200 ? 0 : -1;
}

#define RF_SLOTS 6

/* 1 when the multi-remote hal runs: rcS.local bind-mounts it over
 * /usr/bin/hal, which shows in /proc/mounts as a mount on that path. */
static int multi_remote_active(void) {
    char line[512];
    int found = 0;
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    while (!found && fgets(line, sizeof(line), f)) {
        char *first = strchr(line, ' ');
        if (first && strncmp(first + 1, "/usr/bin/hal ", 13) == 0) found = 1;
    }
    fclose(f);
    return found;
}

/* 1 when rf.info's reply lists a remote in this slot. */
static int rf_slot_used(const char *info, int slot) {
    char want[32];
    snprintf(want, sizeof(want), "\"DeviceIndex\":\"%d\"", slot);
    return strstr(info, want) != NULL;
}

static void render_remotes_json(int fd) {
    char reply[4096];
    int lock, ok;
    FILE *f;
    lock = rf_pair_lock();
    if (lock == -1) {
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"pairing\":true}\n", f);
        fclose(f);
        return;
    }
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    ok = read_rf_info(reply, sizeof(reply)) == 0;
    close(lock);
    f = send_json_start(fd, ok ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"pairing\":false,\"multiRemote\":%s,\"slots\":%d",
        ok ? "true" : "false", multi_remote_active() ? "true" : "false", RF_SLOTS);
    if (!ok) fputs(",\"error\":\"The hub's radio didn't list its paired remotes.\"", f);
    fputs(",\"reply\":", f);
    json_write_string(f, reply[0] ? reply : "no response");
    fputs("}\n", f);
    fclose(f);
}

static void render_remote_pair_json(int fd, const struct request *req) {
    char before[4096], after[4096], pair[4096], cmd[160];
    int lock, seconds;
    long long started, elapsed;
    FILE *f;
    seconds = req->body ? json_int(req->body, "seconds", RF_PAIR_DEFAULT_SECONDS) : RF_PAIR_DEFAULT_SECONDS;
    if (seconds < RF_PAIR_MIN_SECONDS) seconds = RF_PAIR_MIN_SECONDS;
    if (seconds > RF_PAIR_MAX_SECONDS) seconds = RF_PAIR_MAX_SECONDS;
    lock = rf_pair_lock();
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    if (multi_remote_off_pending()) {
        close(lock);
        f = send_json_start(fd, "409 Conflict");
        if (!f) return;
        fputs("{\"ok\":false,\"restarting\":true,\"error\":\"The hub is about to restart to turn off multiple remotes of one model. Pair the remote after it restarts.\"}\n", f);
        fclose(f);
        return;
    }
    if (read_rf_info(before, sizeof(before)) != 0) {
        close(lock);
        f = send_json_start(fd, "502 Bad Gateway");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The hub's radio didn't list its paired remotes, so the pairing window didn't open.\",\"before\":", f);
        json_write_string(f, before[0] ? before : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    }
    /* codex_hal_ltcp waits as long as it is told for rf.pairing only; give it
       the window plus room for hal's post-pair clean-up. */
    snprintf(cmd, sizeof(cmd),
        "/data/codex/bin/codex_hal_ltcp 'rf.pairing' '{\"timeout\":%d}' %d 2>&1",
        seconds, seconds + 15);
    started = hold_now_ms();
    run_cmd(cmd, pair, sizeof(pair));
    elapsed = hold_now_ms() - started;
    sleep(1);
    if (read_rf_info(after, sizeof(after)) != 0) {
        sleep(2);
        read_rf_info(after, sizeof(after));
    }
    close(lock);
    /* Query and fill missing device maps in the Lua writer, after the RF
       window has closed. This also works when the caller disconnects. */
    int repair_fd = open(PAIRED_DEVICE_MAP_FLAG, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (repair_fd >= 0) close(repair_fd);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"seconds\":%d,\"elapsedMs\":%lld,\"pairCode\":%d,\"multiRemote\":%s,\"pair\":",
        seconds, elapsed, json_int(pair, "code", -1), multi_remote_active() ? "true" : "false");
    json_write_string(f, pair[0] ? pair : "no response");
    fputs(",\"before\":", f);
    json_write_string(f, before);
    fputs(",\"after\":", f);
    json_write_string(f, after[0] ? after : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Multiple remotes of one model (docs/MULTI_REMOTE.md), switched on and off
 * from Settings. Stock hal keeps one remote per model: it unpairs an older one
 * after every pair, and its key threads keep per-model state, so two remotes
 * of one model hang its radio dispatcher. The multi-remote hal is the hub's
 * own /usr/bin/hal with the edits below (payload/helpers/
 * hal_multiremote_patch.json; a test keeps the two identical). It is built
 * here, on the hub, only for the exact stock build and only if the result has
 * the exact expected md5; rcS.local bind-mounts it over /usr/bin/hal at boot
 * while multi_remote.conf says 1. hal starts once at boot, so a change reboots
 * the hub. Turning it off is refused while two remotes of one model are
 * paired: the stock hal would hang its radio on them. */
#define HAL_PATH "/usr/bin/hal"
#define HAL_MULTI_PATH "/data/codex/bin/hal_multiremote"
#define MULTI_REMOTE_CONF "/data/codex/multi_remote.conf"
#define MULTI_REMOTE_LOCK "/var/run/codex-multi-remote.lock"
#define HAL_SIZE 363640
#define HAL_STOCK_MD5 "a3fdd823440c43f36e235fe51c45f008"
#define HAL_MULTI_MD5 "cafdd7930309c7d74a6a41a87642f0c1"
/* Free flash the copy needs: its size plus a margin (jffs2 compresses it to about half). */
#define HAL_MULTI_FLASH_NEED (HAL_SIZE + 128 * 1024)

struct hal_edit { unsigned int offset; unsigned char stock[4], patched[4]; };
static const struct hal_edit HAL_MULTI_EDITS[] = {
    {0x07b04, {0x8c, 0x92, 0x00, 0x00}, {0x00, 0x80, 0x90, 0x21}},
    {0x07b60, {0x24, 0x02, 0x40, 0x1e}, {0x8f, 0xbc, 0x00, 0x18}},
    {0x07b64, {0x12, 0x42, 0x01, 0x8b}, {0x8f, 0x99, 0x85, 0xf0}},
    {0x07b68, {0x8f, 0xbc, 0x00, 0x18}, {0x03, 0x20, 0xf8, 0x09}},
    {0x07b6c, {0x24, 0x03, 0x40, 0x27}, {0x24, 0x04, 0x00, 0x5c}},
    {0x07b70, {0x12, 0x43, 0x01, 0x8b}, {0x8f, 0xbc, 0x00, 0x18}},
    {0x07b74, {0x3c, 0x06, 0x00, 0x46}, {0x00, 0x40, 0x88, 0x21}},
    {0x07b78, {0x24, 0x04, 0x40, 0x26}, {0x00, 0x10, 0x40, 0x80}},
    {0x07b7c, {0x12, 0x44, 0x01, 0x8a}, {0x3c, 0x09, 0x00, 0x46}},
    {0x07b80, {0x3c, 0x07, 0x00, 0x46}, {0x01, 0x28, 0x48, 0x21}},
    {0x07b84, {0x00, 0x00, 0x88, 0x21}, {0xad, 0x22, 0x3e, 0x00}},
    {0x08194, {0x3c, 0x11, 0x00, 0x46}, {0x00, 0x10, 0x40, 0x80}},
    {0x08198, {0x08, 0x10, 0x1e, 0xe2}, {0x3c, 0x09, 0x00, 0x46}},
    {0x0819c, {0x26, 0x31, 0x3d, 0xcc}, {0x01, 0x28, 0x48, 0x21}},
    {0x081a0, {0x08, 0x10, 0x1e, 0xe2}, {0x8d, 0x24, 0x3e, 0x00}},
    {0x081a4, {0x24, 0xd1, 0x3e, 0x28}, {0x14, 0x80, 0x03, 0x45}},
    {0x081a8, {0x08, 0x10, 0x1e, 0xe2}, {0xad, 0x20, 0x3e, 0x00}},
    {0x081ac, {0x24, 0xf1, 0x3e, 0x84}, {0x08, 0x10, 0x22, 0xde}},
    {0x08be0, {0x27, 0xde, 0x3e, 0xe8}, {0x27, 0xde, 0x3d, 0xcc}},
    {0x08ca0, {0x00, 0x00, 0xa0, 0x21}, {0x01, 0x40, 0xa0, 0x21}},
    {0x08cdc, {0x24, 0xe7, 0x3e, 0xe0}, {0x8c, 0xe7, 0x3e, 0xe0}},
    {0x08d50, {0x24, 0x14, 0x00, 0x01}, {0x03, 0x00, 0xa0, 0x21}},
    {0x08d6c, {0x24, 0x14, 0x00, 0x02}, {0x01, 0x40, 0xa0, 0x21}},
    {0x08e54, {0x00, 0x00, 0x80, 0x21}, {0x02, 0xa0, 0x80, 0x21}},
    {0x08e70, {0x24, 0xa3, 0x3e, 0xe8}, {0x24, 0xa3, 0x3d, 0xcc}},
    {0x08e9c, {0x26, 0xc7, 0x3e, 0xe0}, {0x8e, 0xc7, 0x3e, 0xe0}},
    {0x08eb0, {0x3c, 0x1e, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08eb4, {0x27, 0xc4, 0x3d, 0xcc}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08eb8, {0x00, 0x00, 0x80, 0x21}, {0x00, 0x00, 0x00, 0x00}},
    {0x08ee0, {0x25, 0x8b, 0x3e, 0xe8}, {0x25, 0x8b, 0x3d, 0xcc}},
    {0x08f30, {0x24, 0x10, 0x00, 0x01}, {0x02, 0x40, 0x80, 0x21}},
    {0x08f34, {0x3c, 0x04, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08f38, {0x24, 0x84, 0x3e, 0x84}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08f3c, {0x08, 0x10, 0x23, 0xaf}, {0x00, 0x00, 0x00, 0x00}},
    {0x08f40, {0x24, 0x10, 0x00, 0x01}, {0x00, 0x00, 0x00, 0x00}},
    {0x08f5c, {0x24, 0x10, 0x00, 0x02}, {0x01, 0xa0, 0x80, 0x21}},
    {0x08fa0, {0x3c, 0x17, 0x00, 0x46}, {0x08, 0x10, 0x20, 0x65}},
    {0x08fa4, {0x26, 0xe4, 0x3e, 0x28}, {0x8c, 0xf0, 0x00, 0x14}},
    {0x08fa8, {0x08, 0x10, 0x23, 0xaf}, {0x00, 0x00, 0x00, 0x00}},
    {0x08fac, {0x24, 0x10, 0x00, 0x02}, {0x00, 0x00, 0x00, 0x00}},
    {0x27cdc, {0x34, 0x06, 0x88, 0x0e}, {0x24, 0x66, 0xbf, 0xdf}},
    {0x27ce0, {0x10, 0x66, 0xff, 0xdb}, {0x2c, 0xc6, 0x00, 0x04}},
    {0x27ce4, {0x24, 0x42, 0x00, 0x18}, {0x10, 0xc0, 0xff, 0xd9}},
    {0x27ce8, {0x24, 0x02, 0x40, 0x21}, {0x30, 0x66, 0x00, 0x01}},
    {0x27cec, {0x14, 0x62, 0x00, 0x04}, {0x10, 0xc0, 0x00, 0x04}},
};

/* Set under the RF pairing lock once turning multi-remote off has checked the
 * slot table, until the reboot (it lives in RAM): /api/remote-pair refuses
 * while it's there, so no remote of an already-paired model can join between
 * the check and the stock hal starting. It lapses after 10 minutes in case
 * the reboot never comes. The installers write it the same way. */
#define MULTI_REMOTE_PENDING "/var/run/codex-multi-remote-pending"
#define MULTI_REMOTE_PENDING_SECONDS 600

static int multi_remote_off_pending(void) {
    struct stat st;
    long long age;
    if (stat(MULTI_REMOTE_PENDING, &st) != 0) return 0;
    age = (long long)time(NULL) - (long long)st.st_mtime;
    return age < MULTI_REMOTE_PENDING_SECONDS;
}

/* 0 once the guard is written and reads as active; -1 otherwise. */
static int mark_multi_remote_off_pending(void) {
    int fd = open(MULTI_REMOTE_PENDING, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int ok;
    if (fd < 0) return -1;
    ok = write(fd, "1\n", 2) == 2;
    if (close(fd) != 0) ok = 0;
    return ok && multi_remote_off_pending() ? 0 : -1;
}

static int multi_remote_enabled(void) {
    char raw[16];
    if (read_text(MULTI_REMOTE_CONF, raw, sizeof(raw)) <= 0) return 0;
    return raw[0] == '1';
}

/* Free bytes on the /data flash, or -1. */
static long long data_flash_free(void) {
    struct statvfs st;
    if (statvfs("/data", &st) != 0) return -1;
    return (long long)st.f_bavail * (long long)st.f_frsize;
}

/* Can this hub run the multi-remote hal? 1 = yes; 0 = no, with the reason. */
static int multi_remote_supported(char *hal_md5, size_t md5len, char *reason, size_t reasonlen) {
    hal_md5[0] = 0;
    reason[0] = 0;
    if (file_md5(HAL_PATH, hal_md5, md5len) != 0) {
        snprintf(reason, reasonlen, "The hub's hal (" HAL_PATH ") couldn't be read.");
        return 0;
    }
    if (strcmp(hal_md5, HAL_STOCK_MD5) == 0) return 1;
    if (strcmp(hal_md5, HAL_MULTI_MD5) == 0) return 1; /* already the multi-remote hal (bind-mounted) */
    snprintf(reason, reasonlen,
        "This hub's hal is not the build the multi-remote change was made for, so it can't be "
        "turned on safely. Its MD5 is %s; the change needs the Harmony Hub firmware 4.15.600 hal, "
        "MD5 " HAL_STOCK_MD5 ".", hal_md5);
    return 0;
}

/* Build HAL_MULTI_PATH from the hub's own hal; 0 on success, else -1 with the reason. */
static int build_multi_remote_hal(char *reason, size_t reasonlen) {
    char md5[40] = "", tmp[96];
    unsigned char *buf;
    size_t len = 0, i, k;
    FILE *f;
    long long avail;
    if (file_md5(HAL_MULTI_PATH, md5, sizeof(md5)) == 0 && strcmp(md5, HAL_MULTI_MD5) == 0) return 0;
    md5[0] = 0;
    avail = data_flash_free();
    if (avail >= 0 && avail < HAL_MULTI_FLASH_NEED) {
        snprintf(reason, reasonlen, "The hub's flash has %lld KB free; the multi-remote hal needs about %d KB.",
            avail / 1024, HAL_MULTI_FLASH_NEED / 1024);
        return -1;
    }
    buf = (unsigned char *)read_file_alloc(HAL_PATH, HAL_SIZE + 16, &len);
    if (!buf || len != HAL_SIZE) {
        free(buf);
        snprintf(reason, reasonlen, "The hub's hal couldn't be read whole.");
        return -1;
    }
    md5[0] = 0;
    if (file_md5(HAL_PATH, md5, sizeof(md5)) != 0) {
        free(buf);
        snprintf(reason, reasonlen, "The hub's hal's MD5 couldn't be read.");
        return -1;
    }
    if (strcmp(md5, HAL_STOCK_MD5) != 0) {
        /* Bind-mounted already: HAL_PATH is the multi-remote hal itself; copy it as is. */
        if (strcmp(md5, HAL_MULTI_MD5) != 0) {
            free(buf);
            snprintf(reason, reasonlen, "The hub's hal changed while it was being read.");
            return -1;
        }
    } else {
        for (i = 0; i < sizeof(HAL_MULTI_EDITS) / sizeof(HAL_MULTI_EDITS[0]); i++) {
            const struct hal_edit *e = &HAL_MULTI_EDITS[i];
            if (e->offset + 4 > len || memcmp(buf + e->offset, e->stock, 4) != 0) {
                free(buf);
                snprintf(reason, reasonlen, "The hub's hal has unexpected bytes at 0x%x.", e->offset);
                return -1;
            }
            for (k = 0; k < 4; k++) buf[e->offset + k] = e->patched[k];
        }
    }
    snprintf(tmp, sizeof(tmp), "%s.codex-new", HAL_MULTI_PATH);
    f = fopen(tmp, "wb");
    if (!f || fwrite(buf, 1, len, f) != len) {
        if (f) fclose(f);
        unlink(tmp);
        free(buf);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be written to flash.");
        return -1;
    }
    free(buf);
    if (fclose(f) != 0 || chmod(tmp, 0755) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be written to flash.");
        return -1;
    }
    sync();
    md5[0] = 0;
    if (file_md5(tmp, md5, sizeof(md5)) != 0 || strcmp(md5, HAL_MULTI_MD5) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The built multi-remote hal doesn't match its expected MD5 (%s), so it was discarded.",
            md5[0] ? md5 : "unreadable");
        return -1;
    }
    if (rename(tmp, HAL_MULTI_PATH) != 0) {
        unlink(tmp);
        snprintf(reason, reasonlen, "The multi-remote hal couldn't be put in place.");
        return -1;
    }
    sync();
    return 0;
}

/* Models without a screen paired more than once, as "16414 (slots 1, 2)" text; "" when none. */
static void rf_duplicate_models(const char *info, char *out, size_t outlen) {
    static const char *models[] = {"16414", "16422", "16423"};
    size_t m, used = 0;
    out[0] = 0;
    for (m = 0; m < sizeof(models) / sizeof(models[0]); m++) {
        char want[48], slots[32] = "";
        const char *p = info;
        int count = 0;
        snprintf(want, sizeof(want), "\"EquadID\":\"%s\"", models[m]);
        while ((p = strstr(p, want)) != NULL) {
            const char *obj = p, *end = strchr(p, '}'), *idx;
            while (obj > info && *obj != '{') obj--;
            idx = strstr(obj, "\"DeviceIndex\":\"");
            if (idx && end && idx < end) {
                size_t sl = strlen(slots);
                snprintf(slots + sl, sizeof(slots) - sl, "%s%c", count ? ", " : "", idx[15]);
            }
            count++;
            p += strlen(want);
        }
        if (count > 1 && used < outlen) {
            used += (size_t)snprintf(out + used, outlen - used, "%s%s (slots %s)", used ? "; " : "", models[m], slots);
        }
    }
}

static void multi_remote_reboot_soon(void) {
    system("(sleep 3; /sbin/reboot) >/dev/null 2>&1 &");
}

static void render_multi_remote_json(int fd) {
    char md5[40], reason[512];
    int supported = multi_remote_supported(md5, sizeof(md5), reason, sizeof(reason));
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"enabled\":%s,\"active\":%s,\"supported\":%s,\"halMd5\":",
        multi_remote_enabled() ? "true" : "false", multi_remote_active() ? "true" : "false",
        supported ? "true" : "false");
    json_write_string(f, md5);
    fputs(",\"stockMd5\":\"" HAL_STOCK_MD5 "\",\"patchedMd5\":\"" HAL_MULTI_MD5 "\",\"reason\":", f);
    json_write_string(f, reason);
    fputs("}\n", f);
    fclose(f);
}

static void send_multi_remote_error(int fd, const char *status, const char *error, const char *field, const char *value) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, error);
    if (field) {
        fprintf(f, ",\"%s\":", field);
        json_write_string(f, value ? value : "");
    }
    fputs("}\n", f);
    fclose(f);
}

static void render_multi_remote_set_json(int fd, const struct request *req) {
    char md5[40], reason[512], info[4096], dups[160], msg[384];
    int want, force, lock_fd, rf_lock, reboot;
    FILE *f;
    want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    /* "force" (off only): for a radio that has stopped answering, skip the slot
       table check and the pairing lock, and just write 0 and restart. */
    force = req->body ? json_top_bool(req->body, "force", -1) : -1;
    if (want < 0 || (force < 0 && req->body && json_top_member(req->body, "force"))) {
        send_multi_remote_error(fd, "400 Bad Request",
            "Send {\"enabled\": true} or {\"enabled\": false} (and optionally \"force\": true to turn it off).", NULL, NULL);
        return;
    }
    force = force == 1 && !want;
    lock_fd = open(MULTI_REMOTE_LOCK, O_RDWR | O_CREAT, 0600);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict", "The hub is already changing this setting.", NULL, NULL);
        return;
    }
    if (want) {
        if (!multi_remote_supported(md5, sizeof(md5), reason, sizeof(reason))) {
            close(lock_fd);
            send_multi_remote_error(fd, "409 Conflict", reason, "halMd5", md5);
            return;
        }
        if (build_multi_remote_hal(reason, sizeof(reason)) != 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", reason, NULL, NULL);
            return;
        }
        if (write_file_atomic(MULTI_REMOTE_CONF, "1", 1) != 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        reboot = !multi_remote_active();
    } else if (force) {
        /* The radio may be hung, so nothing here asks hal anything, and a pair
           stuck behind it may hold the pairing lock. The guard is best effort.
           If two remotes of one model are still paired the stock hal hangs too;
           turning this back on (which doesn't need the radio) recovers. */
        rf_lock = rf_pair_lock();
        if (multi_remote_active()) mark_multi_remote_off_pending();
        if (rf_lock >= 0) close(rf_lock);
        if (write_file_atomic(MULTI_REMOTE_CONF, "0", 1) != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        reboot = multi_remote_active();
        if (!reboot) {
            unlink(HAL_MULTI_PATH);
            sync();
        }
    } else {
        /* Stock hal hangs its radio on two remotes of one model: refuse until they're unpaired. */
        rf_lock = rf_pair_lock();
        if (rf_lock < 0) {
            close(lock_fd);
            send_multi_remote_error(fd, "409 Conflict", "A pairing window is open on the hub. Try again when it closes.", NULL, NULL);
            return;
        }
        if (read_rf_info(info, sizeof(info)) != 0) {
            close(rf_lock);
            close(lock_fd);
            send_multi_remote_error(fd, "502 Bad Gateway", "The hub's radio didn't list its paired remotes, so the setting wasn't changed.", NULL, NULL);
            return;
        }
        rf_duplicate_models(info, dups, sizeof(dups));
        if (dups[0]) {
            close(rf_lock);
            close(lock_fd);
            snprintf(msg, sizeof(msg), "More than one remote of the same model is paired (EquadID %s). "
                "The hub's stock software can't run two of one model, so unpair the extra ones first.", dups);
            send_multi_remote_error(fd, "409 Conflict", msg, "duplicates", dups);
            return;
        }
        /* Still holding the pairing lock: block pairing until the reboot, or don't go on. */
        if (multi_remote_active() && mark_multi_remote_off_pending() != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(rf_lock);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error",
                "The hub couldn't block new pairings until it restarts, so the setting wasn't changed.", NULL, NULL);
            return;
        }
        close(rf_lock);
        if (write_file_atomic(MULTI_REMOTE_CONF, "0", 1) != 0) {
            unlink(MULTI_REMOTE_PENDING);
            close(lock_fd);
            send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
            return;
        }
        /* While the copy is bind-mounted, deleting it leaves /usr/bin/hal a stale
           handle: rcS.local deletes it at the next boot instead, before hal starts. */
        reboot = multi_remote_active();
        if (!reboot) {
            unlink(HAL_MULTI_PATH);
            sync();
        }
    }
    close(lock_fd);
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"enabled\":%s,\"rebooting\":%s%s}\n", want ? "true" : "false", reboot ? "true" : "false",
            force ? ",\"forced\":true" : "");
        fclose(f);
    }
    if (reboot) {
        /* End the response now: the reboot job inherits this socket and would
           otherwise hold the close-delimited reply open until the hub goes down. */
        shutdown(fd, SHUT_WR);
        multi_remote_reboot_soon();
    }
}

/* -------------------------------------------------------------------------
 * USB Ethernet (docs/USB_ETHERNET.md): wired LAN over a self-powered OTG
 * micro-USB Ethernet adapter (Realtek r8152/r8153). Gated by
 * /data/codex/usb_eth.conf (ENABLED=0|1, default off); managed at runtime and
 * boot by /data/codex/usb_eth_service.sh and /data/codex/bin/codex_usbeth.
 * ------------------------------------------------------------------------- */
#define USB_ETH_CONF    "/data/codex/usb_eth.conf"
#define USB_ETH_LOCK    "/var/run/codex-usb-eth.lock"
#define USB_ETH_HELPER  "/data/codex/bin/codex_usbeth"
#define USB_ETH_SERVICE "/data/codex/usb_eth_service.sh"
#define USB_ETH_STATE   "/var/run/codex-usb-eth.state"
#define USB_ETH_NETSTATE "/var/run/codex-usb-eth-net.state"

struct usb_eth_state {
    char kernel[64];
    int kernel_compatible;
    int enabled;
    int gadget_loaded;
    int ehci_bound;
    int driver_loaded;
    char usb_device[32];
    char usb_product[64];
    char ifname[32];
    int carrier;
    char ipv4[32];
    int platform_registered;
    char helper_state[32];
    char service_state[32];
    char service_reason[48];
    char route_mode[16];
    /* Using the cable (usb_eth_service.sh status). */
    char lan_dev[16], wifi_ip[20], netmask[20], router[20], dns[128], ip_mode[8];
    int wifi_off, wifi_suspended, wifi_watchdog, gateway_lost;
    char wifi_off_blocked[16];
    int speed, full_duplex;
    char rx_bytes[24], tx_bytes[24];
};

static int usb_eth_conf_enabled(void) {
    char raw[64];
    if (read_text(USB_ETH_CONF, raw, sizeof(raw)) <= 0) return 0;
    if (strstr(raw, "ENABLED=1") != NULL) return 1;
    if (raw[0] == '1' && (raw[1] == '\0' || raw[1] == '\n' || raw[1] == '\r')) return 1;
    return 0;
}

/* A value with only safe characters kept (the service reads some from
 * sysfs and usbfs). */
static void usb_eth_sanitize(char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (!isalnum(c) && !strchr(" .:-_/()+,&", c)) *s = '?';
    }
}

/* `KEY=` from text (usb_eth.conf or a key=value listing), sanitized. */
static void usb_eth_value(const char *text, const char *key, char *out, size_t outlen) {
    config_line_value(text, key, out, outlen);
    usb_eth_sanitize(out);
}

/* Link speed and duplex from the driver (BusyBox has no ethtool); 0 when
 * the driver doesn't say. */
static void usb_eth_link(const char *iface, int *speed, int *full_duplex) {
    struct {
        unsigned int cmd, supported, advertising;
        unsigned short speed;
        unsigned char duplex, port, phy_address, transceiver, autoneg, mdio_support;
        unsigned int maxtxpkt, maxrxpkt;
        unsigned short speed_hi;
        unsigned char eth_tp_mdix, reserved2;
        unsigned int lp_advertising, reserved[2];
    } ecmd;
    struct ifreq ifr;
    int s;
    *speed = 0;
    *full_duplex = 0;
    if (!iface[0] || strlen(iface) >= sizeof(ifr.ifr_name)) return;
    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    memset(&ecmd, 0, sizeof(ecmd));
    memset(&ifr, 0, sizeof(ifr));
    ecmd.cmd = 1; /* ETHTOOL_GSET */
    snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", iface);
    ifr.ifr_data = (char *)&ecmd;
    if (ioctl(s, 0x8946 /* SIOCETHTOOL */, &ifr) == 0 && ecmd.speed != 0xffff && ecmd.speed != 0) {
        *speed = ecmd.speed | (ecmd.speed_hi << 16);
        *full_duplex = ecmd.duplex == 1;
    }
    close(s);
}

static void read_usb_eth_state(struct usb_eth_state *st) {
    char out[2048], *line, *save = NULL, path[96], num[24];
    const char *cmd;
    memset(st, 0, sizeof(*st));
    st->enabled = usb_eth_conf_enabled();
    if (access(USB_ETH_HELPER, X_OK) != 0) {
        snprintf(st->kernel, sizeof(st->kernel), "unknown");
        return;
    }
    /* The service's status is the helper's plus what the service knows
     * (how the cable is used); the helper's alone if the service is gone. */
    cmd = access(USB_ETH_SERVICE, X_OK) == 0 ? USB_ETH_SERVICE " status 2>/dev/null"
                                              : USB_ETH_HELPER " status 2>/dev/null";
    if (run_cmd(cmd, out, sizeof(out)) != 0 && !out[0]) {
        snprintf(st->kernel, sizeof(st->kernel), "unknown");
        return;
    }
    for (line = strtok_r(out, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (strcmp(k, "kernel") == 0) snprintf(st->kernel, sizeof(st->kernel), "%s", v);
        else if (strcmp(k, "kernel_compatible") == 0) st->kernel_compatible = atoi(v) != 0;
        else if (strcmp(k, "enabled") == 0) st->enabled = atoi(v) != 0;
        else if (strcmp(k, "gadget_loaded") == 0) st->gadget_loaded = atoi(v) != 0;
        else if (strcmp(k, "ehci_bound") == 0) st->ehci_bound = atoi(v) != 0;
        else if (strcmp(k, "driver_loaded") == 0) st->driver_loaded = atoi(v) != 0;
        else if (strcmp(k, "usb_device") == 0) snprintf(st->usb_device, sizeof(st->usb_device), "%s", v);
        else if (strcmp(k, "usb_product") == 0) snprintf(st->usb_product, sizeof(st->usb_product), "%s", v);
        else if (strcmp(k, "ifname") == 0) snprintf(st->ifname, sizeof(st->ifname), "%s", v);
        else if (strcmp(k, "carrier") == 0) st->carrier = atoi(v) != 0;
        else if (strcmp(k, "ipv4") == 0) snprintf(st->ipv4, sizeof(st->ipv4), "%s", v);
        else if (strcmp(k, "platform_registered") == 0) st->platform_registered = atoi(v) != 0;
        else if (strcmp(k, "state") == 0) snprintf(st->helper_state, sizeof(st->helper_state), "%s", v);
        else if (strcmp(k, "lan_dev") == 0) snprintf(st->lan_dev, sizeof(st->lan_dev), "%s", v);
        else if (strcmp(k, "wifi_ip") == 0) snprintf(st->wifi_ip, sizeof(st->wifi_ip), "%s", v);
        else if (strcmp(k, "netmask") == 0) snprintf(st->netmask, sizeof(st->netmask), "%s", v);
        else if (strcmp(k, "router") == 0) snprintf(st->router, sizeof(st->router), "%s", v);
        else if (strcmp(k, "dns") == 0) snprintf(st->dns, sizeof(st->dns), "%s", v);
        else if (strcmp(k, "ip_mode") == 0) snprintf(st->ip_mode, sizeof(st->ip_mode), "%s", v);
        else if (strcmp(k, "wifi_off") == 0) st->wifi_off = atoi(v) != 0;
        else if (strcmp(k, "wifi_suspended") == 0) st->wifi_suspended = atoi(v) != 0;
        else if (strcmp(k, "wifi_watchdog") == 0) st->wifi_watchdog = atoi(v) != 0;
        else if (strcmp(k, "gateway_lost") == 0) st->gateway_lost = atoi(v) != 0;
        else if (strcmp(k, "wifi_off_blocked") == 0) snprintf(st->wifi_off_blocked, sizeof(st->wifi_off_blocked), "%s", v);
    }
    usb_eth_sanitize(st->usb_product);
    usb_eth_sanitize(st->ifname);
    usb_eth_sanitize(st->lan_dev);
    usb_eth_sanitize(st->wifi_ip);
    usb_eth_sanitize(st->netmask);
    usb_eth_sanitize(st->router);
    usb_eth_sanitize(st->dns);
    /* The service worker owns startup progress and failure reasons; the
     * helper state is the instantaneous hardware view. The service state
     * wins for display when it exists. */
    char svc[512], *sline, *ssave = NULL;
    if (read_text(USB_ETH_STATE, svc, sizeof(svc)) > 0) {
        for (sline = strtok_r(svc, "\r\n", &ssave); sline; sline = strtok_r(NULL, "\r\n", &ssave)) {
            char *eq = strchr(sline, '=');
            if (!eq) continue;
            *eq = '\0';
            if (strcmp(sline, "state") == 0)
                snprintf(st->service_state, sizeof(st->service_state), "%s", eq + 1);
            else if (strcmp(sline, "reason") == 0)
                snprintf(st->service_reason, sizeof(st->service_reason), "%s", eq + 1);
        }
    }
    char net[512], *nline, *nsave = NULL;
    if (read_text(USB_ETH_NETSTATE, net, sizeof(net)) > 0) {
        for (nline = strtok_r(net, "\r\n", &nsave); nline; nline = strtok_r(NULL, "\r\n", &nsave)) {
            char *eq = strchr(nline, '=');
            if (!eq) continue;
            *eq = '\0';
            if (strcmp(nline, "route_mode") == 0)
                snprintf(st->route_mode, sizeof(st->route_mode), "%s", eq + 1);
        }
    }
    if (st->ifname[0] && strlen(st->ifname) < 32) {
        snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/rx_bytes", st->ifname);
        if (read_text(path, num, sizeof(num)) > 0) { num[strcspn(num, "\r\n")] = 0; snprintf(st->rx_bytes, sizeof(st->rx_bytes), "%s", num); }
        snprintf(path, sizeof(path), "/sys/class/net/%s/statistics/tx_bytes", st->ifname);
        if (read_text(path, num, sizeof(num)) > 0) { num[strcspn(num, "\r\n")] = 0; snprintf(st->tx_bytes, sizeof(st->tx_bytes), "%s", num); }
        if (st->carrier) usb_eth_link(st->ifname, &st->speed, &st->full_duplex);
    }
}

/* Effective display state: service progress/failure when known, else the
 * helper's instantaneous classification. */
static const char *usb_eth_effective_state(const struct usb_eth_state *st) {
    return st->service_state[0] ? st->service_state : st->helper_state;
}

static void json_write_opt_string(FILE *f, const char *name, const char *value) {
    fprintf(f, ",\"%s\":", name);
    if (value && value[0]) json_write_string(f, value);
    else fputs("null", f);
}

/* A whole non-negative number as JSON, or null. */
static void json_write_opt_number(FILE *f, const char *name, const char *value) {
    const char *p = value;
    fprintf(f, ",\"%s\":", name);
    if (!p || !*p) { fputs("null", f); return; }
    for (; *p; p++) if (!isdigit((unsigned char)*p)) { fputs("null", f); return; }
    fputs(value, f);
}

/* An integer (maybe negative) as JSON, or null. */
static void json_write_opt_int(FILE *f, const char *name, const char *value) {
    const char *p = value;
    fprintf(f, ",\"%s\":", name);
    if (p && *p == '-') p++;
    if (!p || !*p) { fputs("null", f); return; }
    for (; *p; p++) if (!isdigit((unsigned char)*p)) { fputs("null", f); return; }
    fputs(value, f);
}

/* A plain dotted quad (no leading zeros, nothing else) as a host-order number. */
static int parse_ipv4_strict(const char *s, unsigned long *out) {
    unsigned long v = 0;
    int part, digits, i;
    for (i = 0; i < 4; i++) {
        part = 0;
        digits = 0;
        if (s[0] == '0' && isdigit((unsigned char)s[1])) return 0;
        while (isdigit((unsigned char)*s)) {
            part = part * 10 + (*s++ - '0');
            if (++digits > 3 || part > 255) return 0;
        }
        if (!digits) return 0;
        v = (v << 8) | (unsigned long)part;
        if (i < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = v & 0xffffffffUL;
    return 1;
}

/* Space-separated addresses as a JSON array of strings. Only whole dotted
 * quads: a list cut short must not show "192.168". */
static void json_write_address_list(FILE *f, const char *list) {
    char copy[128], *tok, *save = NULL;
    unsigned long ignored;
    int first = 1;
    snprintf(copy, sizeof(copy), "%s", list ? list : "");
    fputc('[', f);
    for (tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        if (!parse_ipv4_strict(tok, &ignored)) continue;
        if (!first) fputc(',', f);
        json_write_string(f, tok);
        first = 0;
    }
    fputc(']', f);
}

static void write_usb_eth_json(FILE *f, const struct usb_eth_state *st) {
    char conf[512], v[64];
    const char *state = usb_eth_effective_state(st);
    int operational = strcmp(state, "operational") == 0;
    fprintf(f,
        "{\"ok\":true,\"enabled\":%s,\"supported\":%s,\"kernel\":",
        st->enabled ? "true" : "false",
        st->kernel_compatible ? "true" : "false");
    json_write_string(f, st->kernel);
    fprintf(f, ",\"ehciBound\":%s,\"driverLoaded\":%s,\"gadgetLoaded\":%s,\"usbDevice\":",
        st->ehci_bound ? "true" : "false",
        st->driver_loaded ? "true" : "false",
        st->gadget_loaded ? "true" : "false");
    json_write_string(f, st->usb_device);
    fputs(",\"usbProduct\":", f);
    json_write_string(f, st->usb_product);
    fputs(",\"ifname\":", f);
    json_write_string(f, st->ifname);
    fprintf(f, ",\"carrier\":%s,\"ipv4\":", st->carrier ? "true" : "false");
    json_write_string(f, st->ipv4);
    fprintf(f, ",\"platformRegistered\":%s,\"operational\":%s,\"state\":",
        st->platform_registered ? "true" : "false", operational ? "true" : "false");
    json_write_string(f, state);
    fputs(",\"reason\":", f);
    json_write_string(f, st->service_reason);
    fputs(",\"routeMode\":", f);
    json_write_string(f, st->route_mode);
    /* Using the cable. */
    if (st->speed > 0) fprintf(f, ",\"speedMbps\":%d,\"fullDuplex\":%s", st->speed, st->full_duplex ? "true" : "false");
    else fputs(",\"speedMbps\":null,\"fullDuplex\":null", f);
    json_write_opt_string(f, "netmask", st->netmask);
    json_write_opt_string(f, "router", st->router);
    fputs(",\"dns\":", f);
    json_write_address_list(f, st->dns);
    /* The saved address settings, for the form (kept while on DHCP too). */
    if (read_text(USB_ETH_CONF, conf, sizeof(conf)) <= 0) conf[0] = 0;
    fputs(",\"ipMode\":", f);
    json_write_string(f, strcmp(st->ip_mode, "static") == 0 ? "static" : "dhcp");
    fputs(",\"staticConfig\":{\"address\":", f);
    usb_eth_value(conf, "IP_ADDRESS", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"netmask\":", f);
    usb_eth_value(conf, "IP_NETMASK", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"gateway\":", f);
    usb_eth_value(conf, "IP_GATEWAY", v, sizeof(v)); json_write_string(f, v);
    fputs(",\"dns\":", f);
    usb_eth_value(conf, "IP_DNS", v, sizeof(v)); json_write_address_list(f, v);
    fputs("}", f);
    /* Working, but on another network than the gateway: an extra address. */
    fprintf(f, ",\"separateNetwork\":%s",
        operational && st->ifname[0] && st->lan_dev[0] && strcmp(st->lan_dev, st->ifname) != 0 ? "true" : "false");
    fprintf(f, ",\"gatewayUnreachable\":%s", st->gateway_lost ? "true" : "false");
    json_write_opt_string(f, "wifiIp", st->wifi_ip);
    fprintf(f, ",\"wifiOff\":%s,\"wifiSuspended\":%s,\"wifiNeedsRestart\":%s",
        st->wifi_off ? "true" : "false", st->wifi_suspended ? "true" : "false",
        st->wifi_off && !st->wifi_watchdog ? "true" : "false");
    /* Wi-Fi off wanted but impossible as things are: "noRouter" (cloud
     * blocker off and no default route through the cable). */
    fputs(",\"wifiOffBlocked\":", f);
    if (st->wifi_off && strcmp(st->wifi_off_blocked, "no_router") == 0) json_write_string(f, "noRouter");
    else fputs("null", f);
    json_write_opt_number(f, "rxBytes", st->rx_bytes);
    json_write_opt_number(f, "txBytes", st->tx_bytes);
    json_write_opt_string(f, "lanInterface", st->lan_dev);
    fputs("}\n", f);
}

static void render_usb_eth_json(int fd) {
    struct usb_eth_state st;
    FILE *f;
    read_usb_eth_state(&st);
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    write_usb_eth_json(f, &st);
    fclose(f);
}

/* GET /api/network-overview: Wi-Fi, both interfaces, the routing table and
 * DNS, from `usb_eth_service.sh overview` (read-only). Loaded by the Wired
 * Ethernet page when shown and every few seconds while open, not on every
 * status poll: it runs wpa_cli, iwconfig, ifconfig and route. */

/* One line's value with control characters dropped (an SSID keeps every
 * printable character; json_write_string escapes it). */
static void overview_text(const char *line, char *out, size_t outlen) {
    size_t n = 0;
    for (; *line && *line != '\n' && n + 1 < outlen; line++) {
        unsigned char c = (unsigned char)*line;
        if (c >= 0x20 && c != 0x7f) out[n++] = (char)c;
    }
    out[n] = 0;
}

/* A "|"-separated overview line's value, with the usual safe characters. */
static void overview_fields(const char *line, const char *key, char *out, size_t outlen) {
    char *p;
    config_line_value(line, key, out, outlen);
    for (p = out; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && !strchr(" .:-_/|", c)) *p = '?';
    }
}

/* The cable's link, from /sys/class/net/<iface>/carrier as codex_usbeth reads
 * it. Unreadable (the kernel refuses it while the interface is down) is no
 * link. "up" is only the administrative flag: an unplugged cable leaves it set. */
static int overview_carrier(const char *iface) {
    char path[64], v[4] = "";
    const char *p;
    FILE *cf;
    if (!iface[0] || iface[0] == '.' || strlen(iface) > 15) return 0;
    for (p = iface; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') return 0;
    snprintf(path, sizeof(path), "/sys/class/net/%s/carrier", iface);
    cf = fopen(path, "r");
    if (!cf) return 0;
    if (!fgets(v, sizeof(v), cf)) v[0] = 0;
    fclose(cf);
    return v[0] == '1';
}

/* "iface=name|kind|ip|mask|mac|up|rx|tx|rxerr|txerr" as a JSON object body. */
static void write_overview_iface(FILE *f, const char *line) {
    char copy[256], *field[10], *p;
    int i = 0, speed = 0, duplex = 0;
    overview_fields(line, "iface", copy, sizeof(copy));
    for (p = copy; i < 10; i++) {
        field[i] = p;
        p = strchr(p, '|');
        if (!p) { i++; break; }
        *p++ = 0;
    }
    for (; i < 10; i++) field[i] = "";
    fputs("{\"interface\":", f);
    json_write_string(f, field[0]);
    json_write_opt_string(f, "ip", field[2]);
    json_write_opt_string(f, "netmask", field[3]);
    json_write_opt_string(f, "mac", field[4]);
    fprintf(f, ",\"up\":%s", strcmp(field[5], "1") == 0 ? "true" : "false");
    json_write_opt_number(f, "rxBytes", field[6]);
    json_write_opt_number(f, "txBytes", field[7]);
    json_write_opt_number(f, "rxErrors", field[8]);
    json_write_opt_number(f, "txErrors", field[9]);
    if (strcmp(field[1], "wired") == 0) {
        int carrier = strcmp(field[5], "1") == 0 && overview_carrier(field[0]);
        fprintf(f, ",\"carrier\":%s", carrier ? "true" : "false");
        /* Without a link the driver may still report the last speed. */
        if (carrier) usb_eth_link(field[0], &speed, &duplex);
        if (speed > 0) fprintf(f, ",\"speedMbps\":%d,\"fullDuplex\":%s", speed, duplex ? "true" : "false");
        else fputs(",\"speedMbps\":null,\"fullDuplex\":null", f);
    }
}

static void render_network_overview_json(int fd) {
    enum { OVERVIEW_BYTES = 8192 };
    char *out = (char *)malloc(OVERVIEW_BYTES), v[160], ssid[160];
    const char *line, *wifi_line = NULL, *wired_line = NULL;
    static const char *wifi_text[][2] = {
        { "wifi_state", "state" }, { "wifi_bssid", "bssid" }, { "wifi_security", "security" },
        { "wifi_cipher", "cipher" }, { "wifi_standard", "standard" }, { "wifi_frequency", "frequencyGhz" },
        { "wifi_bit_rate", "bitRate" }, { "wifi_quality", "quality" },
    };
    static const char *wifi_int[][2] = {
        { "wifi_signal", "signalDbm" }, { "wifi_noise", "noiseDbm" }, { "wifi_tx_power", "txPowerDbm" },
    };
    size_t i;
    int first;
    FILE *f;
    if (!out) {
        send_multi_remote_error(fd, "500 Internal Server Error", "Out of memory.", NULL, NULL);
        return;
    }
    if (access(USB_ETH_SERVICE, X_OK) != 0) {
        free(out);
        f = send_json_start(fd, "200 OK");
        if (f) { fputs("{\"ok\":true,\"available\":false}\n", f); fclose(f); }
        return;
    }
    run_cmd(USB_ETH_SERVICE " overview 2>/dev/null", out, OVERVIEW_BYTES);
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, "iface=", 6) == 0) {
            if (strstr(line, "|wifi|") && !wifi_line) wifi_line = line;
            else if (strstr(line, "|wired|") && !wired_line) wired_line = line;
        }
    }
    f = send_json_start(fd, "200 OK");
    if (!f) { free(out); return; }
    fputs("{\"ok\":true,\"available\":true,\"wifi\":", f);
    if (wifi_line) {
        write_overview_iface(f, wifi_line);
        ssid[0] = 0;
        for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
            if (strncmp(line, "wifi_ssid=", 10) == 0) overview_text(line + 10, ssid, sizeof(ssid));
        json_write_opt_string(f, "ssid", ssid);
        for (i = 0; i < sizeof(wifi_text) / sizeof(wifi_text[0]); i++) {
            usb_eth_value(out, wifi_text[i][0], v, sizeof(v));
            json_write_opt_string(f, wifi_text[i][1], v);
        }
        for (i = 0; i < sizeof(wifi_int) / sizeof(wifi_int[0]); i++) {
            usb_eth_value(out, wifi_int[i][0], v, sizeof(v));
            json_write_opt_int(f, wifi_int[i][1], v);
        }
        usb_eth_value(out, "wifi_suspended", v, sizeof(v));
        fprintf(f, ",\"suspended\":%s}", strcmp(v, "1") == 0 ? "true" : "false");
    } else {
        fputs("null", f);
    }
    fputs(",\"wired\":", f);
    if (wired_line) {
        write_overview_iface(f, wired_line);
        usb_eth_value(out, "wired_mode", v, sizeof(v));
        fputs(",\"mode\":", f);
        json_write_string(f, strcmp(v, "static") == 0 ? "static" : "dhcp");
        fputs("}", f);
    } else {
        fputs("null", f);
    }
    fputs(",\"routes\":[", f);
    first = 1;
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        char copy[160], *field[6], *p;
        int n = 0;
        if (strncmp(line, "route=", 6) != 0) continue;
        overview_fields(line, "route", copy, sizeof(copy));
        for (p = copy; n < 6; n++) {
            field[n] = p;
            p = strchr(p, '|');
            if (!p) { n++; break; }
            *p++ = 0;
        }
        if (n < 6) continue;
        fputs(first ? "{\"destination\":" : ",{\"destination\":", f);
        first = 0;
        json_write_string(f, field[0]);
        fputs(",\"gateway\":", f); json_write_string(f, field[1]);
        fputs(",\"netmask\":", f); json_write_string(f, field[2]);
        fputs(",\"flags\":", f); json_write_string(f, field[3]);
        json_write_opt_int(f, "metric", field[4]);
        fputs(",\"interface\":", f); json_write_string(f, field[5]);
        fputs("}", f);
    }
    fputs("],\"dns\":[", f);
    first = 1;
    for (line = out; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncmp(line, "dns=", 4) != 0) continue;
        overview_text(line + 4, v, sizeof(v));
        if (!v[0]) continue;
        if (!first) fputc(',', f);
        json_write_string(f, v);
        first = 0;
    }
    fputs("]", f);
    usb_eth_value(out, "lan_dev", v, sizeof(v));
    json_write_opt_string(f, "lanInterface", v);
    usb_eth_value(out, "gateway", v, sizeof(v));
    json_write_opt_string(f, "gateway", v);
    usb_eth_value(out, "cloud_blocker", v, sizeof(v));
    fprintf(f, ",\"cloudBlocker\":%s}\n", strcmp(v, "1") == 0 ? "true" : "false");
    fclose(f);
    free(out);
}

/* Checks static settings the way usb_eth_service.sh's static_settings does.
 * On a problem: the message and the field it's about. */
static int usb_eth_static_ok(const char *address, const char *netmask, const char *gateway,
        const char *dns1, const char *dns2, const char **error, const char **field) {
    unsigned long a, m, g, d, net, bcast, host;
    const char *dns[2];
    int i, bits = 0;
    if (!parse_ipv4_strict(address, &a)) { *error = "The address must be four numbers 0-255, like 192.168.1.20."; *field = "address"; return 0; }
    if (!parse_ipv4_strict(netmask, &m)) { *error = "The subnet mask must be four numbers 0-255, like 255.255.255.0."; *field = "netmask"; return 0; }
    host = ~m & 0xffffffffUL;
    if ((host & (host + 1)) != 0) { *error = "That isn't a valid subnet mask."; *field = "netmask"; return 0; }
    /* Bounded: for mask 0.0.0.0 host is all ones (host + 1 wraps on the
     * hub's 32-bit unsigned long), and a shift by 32 is undefined; MIPS
     * shifts by 0 instead, so an unbounded loop never ends. */
    for (; bits < 32 && (host >> bits); bits++) {}
    if (bits < 2 || bits > 24) { *error = "Use a subnet mask from 255.0.0.0 (/8) to 255.255.255.252 (/30)."; *field = "netmask"; return 0; }
    net = a & m;
    bcast = net | host;
    if ((a >> 24) == 0 || (a >> 24) == 127 || (a >> 24) >= 224) { *error = "That address can't be used on a network."; *field = "address"; return 0; }
    if (a == net || a == bcast) { *error = "That's the subnet's network or broadcast address; pick another."; *field = "address"; return 0; }
    if (gateway[0]) {
        if (!parse_ipv4_strict(gateway, &g)) { *error = "The router address must be four numbers 0-255."; *field = "gateway"; return 0; }
        if ((g & m) != net || g == net || g == bcast) { *error = "The router must be on the same subnet as the address."; *field = "gateway"; return 0; }
        if (g == a) { *error = "The router can't have the hub's own address."; *field = "gateway"; return 0; }
    }
    dns[0] = dns1; dns[1] = dns2;
    for (i = 0; i < 2; i++) {
        if (!dns[i][0]) continue;
        if (!parse_ipv4_strict(dns[i], &d) || d == 0) { *error = "A DNS server must be four numbers 0-255."; *field = i ? "dns2" : "dns1"; return 0; }
    }
    return 1;
}

/* POST /api/usb-eth: any of "enabled" and "wifiOff" (top-level true/false)
 * and "ipMode" ("dhcp", or "static" with "address", "netmask", "gateway",
 * "dns1", "dns2"). The other settings in usb_eth.conf are kept; switching to
 * DHCP keeps the static values, for the form. The worker reads WIFI_OFF and
 * the address settings on its next pass; only "enabled" starts or stops it. */
static void render_usb_eth_set_json(int fd, const struct request *req) {
    struct usb_eth_state st;
    char out[512], old[512], conf[512], ip_mode[16];
    char en[8], woff[8], mode[16], address[20], netmask[20], gateway[20], dns[48], dns1[20], dns2[20];
    const char *error = NULL, *field = NULL;
    int want, wifi_off, has_mode, lock_fd, i;
    FILE *f;
    want = req->body ? json_top_bool(req->body, "enabled", -1) : -1;
    wifi_off = req->body ? json_top_bool(req->body, "wifiOff", -1) : -1;
    has_mode = req->body ? json_top_string(req->body, "ipMode", ip_mode, sizeof(ip_mode)) : 0;
    if ((want < 0 && wifi_off < 0 && has_mode == 0) ||
        (want < 0 && req->body && json_top_member(req->body, "enabled")) ||
        (wifi_off < 0 && req->body && json_top_member(req->body, "wifiOff")) ||
        has_mode < 0 || (has_mode && strcmp(ip_mode, "dhcp") != 0 && strcmp(ip_mode, "static") != 0)) {
        send_multi_remote_error(fd, "400 Bad Request",
            "Send {\"enabled\": true|false}, {\"wifiOff\": true|false} and/or {\"ipMode\": \"dhcp\"|\"static\", ...}.", NULL, NULL);
        return;
    }
    if (has_mode && strcmp(ip_mode, "static") == 0) {
        static const char *keys[] = { "address", "netmask", "gateway", "dns1", "dns2" };
        char *vals[] = { address, netmask, gateway, dns1, dns2 };
        for (i = 0; i < 5; i++) {
            if (json_top_string(req->body, keys[i], vals[i], sizeof(address)) < 0) {
                send_multi_remote_error(fd, "400 Bad Request", "Address fields must be plain strings.", "field", keys[i]);
                return;
            }
        }
        if (!usb_eth_static_ok(address, netmask, gateway, dns1, dns2, &error, &field)) {
            send_multi_remote_error(fd, "400 Bad Request", error, "field", field);
            return;
        }
    }
    /* Close-on-exec, like the client socket below: the service's worker,
     * started from here, lives on, and must hold neither (an inherited lock
     * refuses every later change; an inherited socket never ends the reply). */
    lock_fd = open(USB_ETH_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd < 0 || flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict", "The hub is already changing this setting.", NULL, NULL);
        return;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    read_usb_eth_state(&st);
    if (want == 1 && !st.kernel_compatible) {
        close(lock_fd);
        send_multi_remote_error(fd, "409 Conflict",
            "This hub's kernel is not the build USB Ethernet was made for (2.6.31-g89d565c).",
            "kernel", st.kernel);
        return;
    }
    /* The whole file, from what's there and what changes. */
    if (read_text(USB_ETH_CONF, old, sizeof(old)) <= 0) old[0] = 0;
    snprintf(en, sizeof(en), "%d", want >= 0 ? want : usb_eth_conf_enabled());
    usb_eth_value(old, "WIFI_OFF", woff, sizeof(woff));
    if (wifi_off >= 0) snprintf(woff, sizeof(woff), "%d", wifi_off);
    if (strcmp(woff, "1") != 0) snprintf(woff, sizeof(woff), "0");
    usb_eth_value(old, "IP_MODE", mode, sizeof(mode));
    if (strcmp(mode, "static") != 0) snprintf(mode, sizeof(mode), "dhcp");
    if (has_mode && strcmp(ip_mode, "static") == 0) {
        snprintf(mode, sizeof(mode), "static");
        snprintf(dns, sizeof(dns), "%s%s%s", dns1, (dns1[0] && dns2[0]) ? " " : "", dns2);
    } else {
        if (has_mode) snprintf(mode, sizeof(mode), "dhcp");
        usb_eth_value(old, "IP_ADDRESS", address, sizeof(address));
        usb_eth_value(old, "IP_NETMASK", netmask, sizeof(netmask));
        usb_eth_value(old, "IP_GATEWAY", gateway, sizeof(gateway));
        usb_eth_value(old, "IP_DNS", dns, sizeof(dns));
    }
    snprintf(conf, sizeof(conf), "ENABLED=%s\nWIFI_OFF=%s\nIP_MODE=%s\nIP_ADDRESS=%s\nIP_NETMASK=%s\nIP_GATEWAY=%s\nIP_DNS=%s",
        en, woff, mode, address, netmask, gateway, dns);
    if (write_file_atomic(USB_ETH_CONF, conf, strlen(conf)) != 0) {
        close(lock_fd);
        send_multi_remote_error(fd, "500 Internal Server Error", "The setting couldn't be saved.", NULL, NULL);
        return;
    }
    if (want == 1 && access(USB_ETH_SERVICE, X_OK) == 0)
        run_cmd(USB_ETH_SERVICE " start --force >/dev/null 2>&1", out, sizeof(out));
    read_usb_eth_state(&st);
    f = send_json_start(fd, "200 OK");
    if (f) {
        write_usb_eth_json(f, &st);
        fclose(f);
    }
    close(lock_fd);
    /* After the reply: stopping removes the wired address, and a browser
     * connected through it (with Wi-Fi off) would otherwise never get the
     * answer. */
    if (want == 0 && access(USB_ETH_SERVICE, X_OK) == 0)
        (void)spawn_detached("sleep 2; " USB_ETH_SERVICE " stop-if-disabled");
}

/* Activity time restrictions: when an activity can't be started.
 * netservicestarter.lua reads ACTIVITY_RESTRICTIONS on every start and
 * refuses a start inside one of an activity's windows. The file is always
 * written here, in one fixed shape, from parsed and checked values:
 *   {"version":1,"activities":{"<id>":[{"days":["sat","sun"],"start":"06:00","end":"09:00"}]}}
 * An activity with no windows has no entry; with none at all there is no file. */
#define RESTRICTION_MAX_WINDOWS 8
#define RESTRICTION_MAX_ACTIVITIES 64

static const char *const restriction_days[7] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};

struct restriction_window {
    int days; /* bit i = restriction_days[i] */
    char start[6];
    char end[6];
};

struct restriction_entry {
    char id[24];
    int count;
    struct restriction_window windows[RESTRICTION_MAX_WINDOWS];
};

/* A plain (unescaped) JSON string node equal to s. */
static int restriction_node_is(const struct semantic_json_doc *doc, int node, const char *s) {
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t len = strlen(s);
    return n->type == SEMANTIC_JSON_STRING && n->end - n->start == len &&
        memcmp(doc->text + n->start, s, len) == 0;
}

/* Copy a string node made only of the characters in allowed. */
static int restriction_node_copy(const struct semantic_json_doc *doc, int node, const char *allowed,
                                 char *out, size_t outlen) {
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t len = n->end - n->start, i;
    if (n->type != SEMANTIC_JSON_STRING || len == 0 || len >= outlen) return -1;
    for (i = 0; i < len; i++) {
        char c = doc->text[n->start + i];
        if (!isdigit((unsigned char)c) && !strchr(allowed, c)) return -1;
    }
    memcpy(out, doc->text + n->start, len);
    out[len] = 0;
    return 0;
}

/* The value node of key in an object node, or -1. */
static int restriction_member(const struct semantic_json_doc *doc, int object, const char *key) {
    int k;
    if (doc->nodes[object].type != SEMANTIC_JSON_OBJECT) return -1;
    for (k = doc->nodes[object].first_child; k >= 0; k = doc->nodes[doc->nodes[k].next_sibling].next_sibling) {
        if (restriction_node_is(doc, k, key)) return doc->nodes[k].next_sibling;
    }
    return -1;
}

/* An activity id: digits only (PowerOff, -1, is never restricted). */
static int restriction_id_ok(const char *id) {
    size_t i, n = strlen(id);
    if (n == 0 || n > 20) return 0;
    for (i = 0; i < n; i++) {
        if (!isdigit((unsigned char)id[i])) return 0;
    }
    return 1;
}

/* "HH:MM" to minutes; 24:00 only as an end. */
static int restriction_clock(const char *s, int is_end) {
    int minutes;
    if (strlen(s) != 5 || !isdigit((unsigned char)s[0]) || !isdigit((unsigned char)s[1]) || s[2] != ':' ||
        !isdigit((unsigned char)s[3]) || !isdigit((unsigned char)s[4])) return -1;
    if ((s[3] - '0') > 5) return -1;
    minutes = ((s[0] - '0') * 10 + (s[1] - '0')) * 60 + (s[3] - '0') * 10 + (s[4] - '0');
    if (minutes < 1440 || (is_end && minutes == 1440)) return minutes;
    return -1;
}

static int restriction_parse_window(const struct semantic_json_doc *doc, int node, struct restriction_window *w,
                                    char *err, size_t errlen, int number) {
    int days = restriction_member(doc, node, "days");
    int start = restriction_member(doc, node, "start");
    int end = restriction_member(doc, node, "end");
    int d, i, from, to;
    memset(w, 0, sizeof(*w));
    if (days < 0 || doc->nodes[days].type != SEMANTIC_JSON_ARRAY) {
        snprintf(err, errlen, "Time %d needs its days.", number);
        return -1;
    }
    for (d = doc->nodes[days].first_child; d >= 0; d = doc->nodes[d].next_sibling) {
        for (i = 0; i < 7 && !restriction_node_is(doc, d, restriction_days[i]); i++) {}
        if (i == 7) {
            snprintf(err, errlen, "Time %d has a day that isn't mon, tue, wed, thu, fri, sat or sun.", number);
            return -1;
        }
        w->days |= 1 << i;
    }
    if (!w->days) {
        snprintf(err, errlen, "Pick at least one day for time %d.", number);
        return -1;
    }
    if (start < 0 || end < 0 ||
        restriction_node_copy(doc, start, ":", w->start, sizeof(w->start)) != 0 ||
        restriction_node_copy(doc, end, ":", w->end, sizeof(w->end)) != 0 ||
        (from = restriction_clock(w->start, 0)) < 0 || (to = restriction_clock(w->end, 1)) < 0) {
        snprintf(err, errlen, "Time %d needs a start and an end, as HH:MM.", number);
        return -1;
    }
    if (from == to) {
        snprintf(err, errlen, "Time %d starts and ends at the same time.", number);
        return -1;
    }
    return 0;
}

static int restriction_parse_windows(const struct semantic_json_doc *doc, int node, struct restriction_entry *e,
                                     char *err, size_t errlen) {
    int w;
    e->count = 0;
    if (node < 0 || doc->nodes[node].type != SEMANTIC_JSON_ARRAY) {
        snprintf(err, errlen, "Send the activity's times as a list.");
        return -1;
    }
    for (w = doc->nodes[node].first_child; w >= 0; w = doc->nodes[w].next_sibling) {
        if (e->count == RESTRICTION_MAX_WINDOWS) {
            snprintf(err, errlen, "An activity can have up to %d times.", RESTRICTION_MAX_WINDOWS);
            return -1;
        }
        if (restriction_parse_window(doc, w, &e->windows[e->count], err, errlen, e->count + 1) != 0) return -1;
        e->count++;
    }
    return 0;
}

/* A restrictions file's activities. Lenient (the hub's own file): what can't
 * be read is skipped, as the hub fails open the same way. Strict (an import):
 * the first problem is an error in err and the result is -1. An activity with
 * an empty list has no entry either way. */
static int parse_restrictions(const char *data, size_t len, struct restriction_entry *entries, int strict,
                              char *err, size_t errlen) {
    struct semantic_json_doc doc;
    char werr[160];
    int root, activities, k, a, count = 0;
    root = semantic_json_parse(&doc, data, len);
    if (root < 0) {
        snprintf(err, errlen, "Time restrictions import must be a JSON object.");
        return strict ? -1 : 0;
    }
    activities = restriction_member(&doc, root, "activities");
    if (activities < 0 || doc.nodes[activities].type != SEMANTIC_JSON_OBJECT) {
        free(doc.nodes);
        snprintf(err, errlen, "Time restrictions import must contain an activities object.");
        return strict ? -1 : 0;
    }
    for (k = doc.nodes[activities].first_child; k >= 0; k = doc.nodes[doc.nodes[k].next_sibling].next_sibling) {
        struct restriction_entry *e = &entries[count];
        if (count == RESTRICTION_MAX_ACTIVITIES) {
            if (!strict) break;
            snprintf(err, errlen, "Up to %d activities can have time restrictions.", RESTRICTION_MAX_ACTIVITIES);
            free(doc.nodes);
            return -1;
        }
        if (restriction_node_copy(&doc, k, "", e->id, sizeof(e->id)) != 0 || !restriction_id_ok(e->id)) {
            if (!strict) continue;
            snprintf(err, errlen, "Time restrictions import has an activity id that isn't digits.");
            free(doc.nodes);
            return -1;
        }
        for (a = 0; a < count && strcmp(entries[a].id, e->id) != 0; a++) {}
        if (a < count) {
            if (!strict) continue;
            snprintf(err, errlen, "Time restrictions import lists activity %s twice.", e->id);
            free(doc.nodes);
            return -1;
        }
        if (restriction_parse_windows(&doc, doc.nodes[k].next_sibling, e, werr, sizeof(werr)) != 0) {
            if (!strict) continue;
            snprintf(err, errlen, "Activity %s: %s", e->id, werr);
            free(doc.nodes);
            return -1;
        }
        if (e->count) count++;
    }
    free(doc.nodes);
    return count;
}

/* Every activity's windows from the hub's file; missing or unreadable counts
 * as no restriction. */
static int load_restrictions(struct restriction_entry *entries) {
    char err[160];
    size_t len = 0;
    char *data = read_file_alloc(ACTIVITY_RESTRICTIONS, 256 * 1024, &len);
    int count;
    if (!data) return 0;
    count = parse_restrictions(data, len, entries, 0, err, sizeof(err));
    free(data);
    return count;
}

static void send_restrictions_error(int fd, const char *status, const char *error) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, error);
    fputs("}\n", f);
    fclose(f);
}

/* The activities object. Every value in it was checked (digits, day names,
 * HH:MM), so nothing needs escaping. */
static int restrictions_json(struct sbuf *sb, const struct restriction_entry *entries, int count) {
    char part[64];
    int a, w, d, first;
    if (sbuf_append(sb, "{", 1) != 0) return -1;
    for (a = 0; a < count; a++) {
        snprintf(part, sizeof(part), "%s\"%s\":[", a ? "," : "", entries[a].id);
        if (sbuf_append(sb, part, strlen(part)) != 0) return -1;
        for (w = 0; w < entries[a].count; w++) {
            const struct restriction_window *win = &entries[a].windows[w];
            snprintf(part, sizeof(part), "%s{\"days\":[", w ? "," : "");
            if (sbuf_append(sb, part, strlen(part)) != 0) return -1;
            for (d = 0, first = 1; d < 7; d++) {
                if (!(win->days & (1 << d))) continue;
                snprintf(part, sizeof(part), "%s\"%s\"", first ? "" : ",", restriction_days[d]);
                if (sbuf_append(sb, part, strlen(part)) != 0) return -1;
                first = 0;
            }
            snprintf(part, sizeof(part), "],\"start\":\"%s\",\"end\":\"%s\"}", win->start, win->end);
            if (sbuf_append(sb, part, strlen(part)) != 0) return -1;
        }
        if (sbuf_append(sb, "]", 1) != 0) return -1;
    }
    return sbuf_append(sb, "}", 1);
}

/* The whole file: {"version":1,"activities":{...}}. */
static int restrictions_file_text(struct sbuf *sb, const struct restriction_entry *entries, int count) {
    if (sbuf_append(sb, "{\"version\":1,\"activities\":", 26) != 0 ||
        restrictions_json(sb, entries, count) != 0) return -1;
    return sbuf_append(sb, "}", 1);
}

static int save_restrictions(const struct restriction_entry *entries, int count) {
    struct sbuf sb = {0};
    int rc = -1;
    if (count == 0) {
        if (unlink(ACTIVITY_RESTRICTIONS) != 0 && errno != ENOENT) return -1;
        sync();
        return 0;
    }
    if (restrictions_file_text(&sb, entries, count) == 0) {
        rc = write_file_atomic(ACTIVITY_RESTRICTIONS, sb.buf, sb.len);
        if (rc == 0) chmod(ACTIVITY_RESTRICTIONS, 0644);
    }
    free(sb.buf);
    return rc;
}

/* The file as a backup carries it: always the full shape, so restoring a
 * backup taken without restrictions lifts the ones set since. */
static char *restrictions_backup_text(void) {
    struct sbuf sb = {0};
    struct restriction_entry *entries = calloc(RESTRICTION_MAX_ACTIVITIES, sizeof(*entries));
    if (!entries) return NULL;
    if (restrictions_file_text(&sb, entries, load_restrictions(entries)) != 0) {
        free(sb.buf);
        sb.buf = NULL;
    }
    free(entries);
    return sb.buf;
}

static void send_restrictions_download(int fd) {
    char hdr[512];
    char *text = restrictions_backup_text();
    const char *body = text ? text : "{\"version\":1,\"activities\":{}}";
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %lu\r\n"
        "Cache-Control: no-store\r\nContent-Disposition: attachment; filename=\"activity-restrictions.json\"\r\nConnection: close\r\n\r\n",
        (unsigned long)strlen(body));
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, body, strlen(body));
    free(text);
}

/* Check a restrictions file from a backup; with save, also replace the hub's
 * file with it (rewritten in the one shape). */
static int import_restrictions(const char *payload, int save, char *msg, size_t msglen) {
    struct restriction_entry *entries = calloc(RESTRICTION_MAX_ACTIVITIES, sizeof(*entries));
    int count, lock_fd, rc = 0;
    if (!entries) {
        snprintf(msg, msglen, "Not enough memory to import time restrictions.");
        return -1;
    }
    count = parse_restrictions(payload, strlen(payload), entries, 1, msg, msglen);
    if (count < 0) {
        free(entries);
        return -1;
    }
    if (save) {
        lock_fd = open(ACTIVITY_RESTRICTIONS_LOCK, O_RDWR | O_CREAT, 0600);
        if (lock_fd >= 0) flock(lock_fd, LOCK_EX);
        rc = save_restrictions(entries, count);
        if (lock_fd >= 0) close(lock_fd);
        if (rc != 0) snprintf(msg, msglen, "Failed to import time restrictions.");
    }
    free(entries);
    return rc;
}

static void send_restrictions(int fd, const struct restriction_entry *entries, int count) {
    struct sbuf sb = {0};
    FILE *f;
    if (restrictions_json(&sb, entries, count) != 0) {
        free(sb.buf);
        send_restrictions_error(fd, "500 Internal Server Error", "The hub is out of memory.");
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (f) {
        fprintf(f, "{\"ok\":true,\"activities\":%s}\n", sb.buf);
        fclose(f);
    }
    free(sb.buf);
}

static void render_activity_restrictions_json(int fd) {
    struct restriction_entry *entries = calloc(RESTRICTION_MAX_ACTIVITIES, sizeof(*entries));
    if (!entries) {
        send_restrictions_error(fd, "500 Internal Server Error", "The hub is out of memory.");
        return;
    }
    send_restrictions(fd, entries, load_restrictions(entries));
    free(entries);
}

/* Replace one activity's windows: {"activityId":"<id>","windows":[...]}.
 * An empty list lifts its restrictions. */
static void render_activity_restrictions_set_json(int fd, const struct request *req) {
    struct semantic_json_doc doc;
    struct restriction_entry *entries, update;
    char err[160];
    int root, id_node, lock_fd, count, a;
    memset(&update, 0, sizeof(update));
    root = req->body ? semantic_json_parse(&doc, req->body, req->body_len) : -1;
    if (root < 0) {
        send_restrictions_error(fd, "400 Bad Request", "Send {\"activityId\": \"<id>\", \"windows\": [...]}.");
        return;
    }
    id_node = restriction_member(&doc, root, "activityId");
    if (id_node < 0 || restriction_node_copy(&doc, id_node, "", update.id, sizeof(update.id)) != 0 ||
        !restriction_id_ok(update.id)) {
        free(doc.nodes);
        send_restrictions_error(fd, "400 Bad Request", "Give the activity's id.");
        return;
    }
    if (restriction_parse_windows(&doc, restriction_member(&doc, root, "windows"), &update, err, sizeof(err)) != 0) {
        free(doc.nodes);
        send_restrictions_error(fd, "400 Bad Request", err);
        return;
    }
    free(doc.nodes);
    entries = calloc(RESTRICTION_MAX_ACTIVITIES, sizeof(*entries));
    if (!entries) {
        send_restrictions_error(fd, "500 Internal Server Error", "The hub is out of memory.");
        return;
    }
    lock_fd = open(ACTIVITY_RESTRICTIONS_LOCK, O_RDWR | O_CREAT, 0600);
    if (lock_fd >= 0) flock(lock_fd, LOCK_EX);
    count = load_restrictions(entries);
    for (a = 0; a < count && strcmp(entries[a].id, update.id) != 0; a++) {}
    if (update.count) {
        if (a == count && count == RESTRICTION_MAX_ACTIVITIES) {
            if (lock_fd >= 0) close(lock_fd);
            free(entries);
            send_restrictions_error(fd, "409 Conflict", "Up to 64 activities can have time restrictions.");
            return;
        }
        entries[a] = update;
        if (a == count) count++;
    } else if (a < count) {
        memmove(&entries[a], &entries[a + 1], (size_t)(count - a - 1) * sizeof(*entries));
        count--;
    }
    if (save_restrictions(entries, count) != 0) {
        if (lock_fd >= 0) close(lock_fd);
        free(entries);
        send_restrictions_error(fd, "500 Internal Server Error", "The hub couldn't save the time restrictions.");
        return;
    }
    if (lock_fd >= 0) close(lock_fd);
    send_restrictions(fd, entries, count);
    free(entries);
}

/* Unpair the remote in one radio slot (rf.unpair). Refused while a pairing
 * window is open, for an empty slot, and outside 1..6 (hal's own range). */
static void render_remote_unpair_json(int fd, const struct request *req) {
    char before[4096], after[4096], reply[1024], params[48];
    int lock, slot, code;
    FILE *f;
    slot = req->body ? json_top_int(req->body, "slot", 0) : 0;
    if (slot < 1 || slot > RF_SLOTS) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"Give the remote's slot, 1 to 6.\"}\n", f);
        fclose(f);
        return;
    }
    lock = rf_pair_lock();
    if (lock < 0) {
        send_rf_pair_lock_error(fd, lock);
        return;
    }
    if (read_rf_info(before, sizeof(before)) != 0) {
        close(lock);
        f = send_json_start(fd, "502 Bad Gateway");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"The hub's radio didn't list its paired remotes, so nothing was unpaired.\"}\n", f);
        fclose(f);
        return;
    }
    if (!rf_slot_used(before, slot)) {
        close(lock);
        f = send_json_start(fd, "404 Not Found");
        if (!f) return;
        fprintf(f, "{\"ok\":false,\"error\":\"No remote is paired in slot %d.\",\"before\":", slot);
        json_write_string(f, before);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    snprintf(params, sizeof(params), "{\"deviceIdx\":%d}", slot);
    run_hal_json("rf.unpair", params, 10, reply, sizeof(reply));
    code = json_int(reply, "code", -1);
    if (read_rf_info(after, sizeof(after)) != 0) {
        sleep(1);
        read_rf_info(after, sizeof(after));
    }
    close(lock);
    f = send_json_start(fd, code == 200 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"slot\":%d,\"code\":%d", code == 200 ? "true" : "false", slot, code);
    if (code != 200) fputs(",\"error\":\"The hub's radio didn't unpair that remote.\"", f);
    fputs(",\"reply\":", f);
    json_write_string(f, reply[0] ? reply : "no response");
    fputs(",\"before\":", f);
    json_write_string(f, before);
    fputs(",\"after\":", f);
    json_write_string(f, after[0] ? after : "no response");
    fputs("}\n", f);
    fclose(f);
}

/* Remote backgrounds (docs/REMOTE_BACKGROUNDS.md). The hub keeps the paired
 * screen remote's own settings in the Settings resource, its background among
 * them. The web app frames and scales a picture itself and sends two base64
 * PNGs: the 240x320 background and the 60x80 thumbnail the remote's settings
 * page shows. They are checked here, staged in RAM under this process's id and
 * handed to codexactivity (CommitRemoteBackground), which saves them as images
 * in the resource store and updates Settings; netservicestarter.lua answers
 * the remote's own image fetches from there. */
#define REMOTE_SETTINGS "/data/resources/Settings.json"
#define MAX_REMOTE_SETTINGS (64 * 1024)
#define MAX_REMOTE_BACKGROUND (512 * 1024)

/* A picture's base name in the resource store: letters, digits, _ and -. */
static int remote_image_name_ok(const char *name) {
    size_t i, n = strlen(name);
    if (n == 0 || n > 96) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (!isalnum(c) && c != '_' && c != '-') return 0;
    }
    return 1;
}

static int png_dimensions(const unsigned char *d, size_t len, unsigned long *w, unsigned long *h) {
    if (len < 24 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) != 0 || memcmp(d + 12, "IHDR", 4) != 0) return -1;
    *w = ((unsigned long)d[16] << 24) | ((unsigned long)d[17] << 16) |
        ((unsigned long)d[18] << 8) | (unsigned long)d[19];
    *h = ((unsigned long)d[20] << 24) | ((unsigned long)d[21] << 16) |
        ((unsigned long)d[22] << 8) | (unsigned long)d[23];
    return 0;
}

/* GET: the remote's settings as the hub holds them ({"settings":null} before
   a remote with a screen has synced with this hub); remote-background-model.js
   reads them. */
static void render_remote_background_json(int fd) {
    size_t len = 0;
    char *settings = read_file_alloc(REMOTE_SETTINGS, MAX_REMOTE_SETTINGS, &len);
    FILE *f = send_json_start(fd, "200 OK");
    if (f) {
        fputs("{\"ok\":true,\"settings\":", f);
        if (settings && len && settings[0] == '{') fwrite(settings, 1, len, f);
        else fputs("null", f);
        fputs("}\n", f);
        fclose(f);
    }
    free(settings);
}

/* GET ?name=<name>: one image saved on the hub, for the web app's previews.
   cacheable: let the browser keep it for a day (a remote image's name never
   gets other content); a missing image is never cached. */
static void render_remote_image(int fd, const struct request *req, int cacheable) {
    char name[128], path[192], hdr[256];
    char *data;
    size_t len = 0;
    query_value(req->path, "name", name, sizeof(name));
    if (!remote_image_name_ok(name)) {
        send_text(fd, "400 Bad Request", "Give a picture name: letters, digits, _ and -.\n");
        return;
    }
    snprintf(path, sizeof(path), "/data/resources/%s.png", name);
    data = read_file_alloc(path, MAX_REMOTE_BACKGROUND, &len);
    if (!data || len < 8 || memcmp(data, "\x89PNG\r\n\x1a\n", 8) != 0) {
        free(data);
        send_text(fd, "404 Not Found", "That picture isn't saved on this hub.\n");
        return;
    }
    snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: %lu\r\n"
        "Cache-Control: %s\r\nConnection: close\r\n\r\n", (unsigned long)len,
        cacheable ? "private, max-age=86400" : "no-store");
    send_all(fd, hdr, strlen(hdr));
    send_all(fd, data, len);
    free(data);
}

static void render_remote_background_image(int fd, const struct request *req) {
    render_remote_image(fd, req, 0);
}

/* Largest side of an image stored for the remote at any size (activity icons
   and channel logos the desktop app downloaded from Logitech). */
#define MAX_REMOTE_IMAGE_SIDE 512UL

/* One base64 PNG (a data: URL is fine), decoded, checked and staged at path.
   want_w/want_h 0: any size up to MAX_REMOTE_IMAGE_SIDE a side.
   0, or -1 with msg set. */
static int stage_png_text(
    const char *text,
    unsigned long want_w,
    unsigned long want_h,
    const char *path,
    const char *what,
    char *msg,
    size_t msg_len
) {
    char *bytes = (char *)malloc(MAX_REMOTE_BACKGROUND + 2);
    const char *b64;
    unsigned long w = 0, h = 0;
    int n, rc = -1;
    if (!bytes) {
        snprintf(msg, msg_len, "Not enough memory on the hub for the %s.", what);
        goto out;
    }
    if (!text || !text[0]) {
        snprintf(msg, msg_len, "The %s is missing.", what);
        goto out;
    }
    b64 = text;
    if (strncmp(b64, "data:", 5) == 0) {
        b64 = strchr(b64, ',');
        if (!b64) {
            snprintf(msg, msg_len, "The %s isn't base64.", what);
            goto out;
        }
        b64++;
    }
    if (strlen(b64) / 4 * 3 > MAX_REMOTE_BACKGROUND + 3) {
        snprintf(msg, msg_len, "The %s is larger than 512 KB.", what);
        goto out;
    }
    n = base64_decode_text(b64, bytes, MAX_REMOTE_BACKGROUND + 2);
    if (n <= 0 || (size_t)n > MAX_REMOTE_BACKGROUND) {
        snprintf(msg, msg_len, "The %s isn't base64, or is larger than 512 KB.", what);
        goto out;
    }
    if (png_dimensions((const unsigned char *)bytes, (size_t)n, &w, &h) != 0) {
        snprintf(msg, msg_len, "The %s isn't a PNG.", what);
        goto out;
    }
    if (want_w && (w != want_w || h != want_h)) {
        snprintf(msg, msg_len, "The %s must be %lux%lu pixels, not %lux%lu.", what, want_w, want_h, w, h);
        goto out;
    }
    if (!want_w && (w < 1 || h < 1 || w > MAX_REMOTE_IMAGE_SIDE || h > MAX_REMOTE_IMAGE_SIDE)) {
        snprintf(msg, msg_len, "The %s must be at most %lux%lu pixels, not %lux%lu.", what,
            MAX_REMOTE_IMAGE_SIDE, MAX_REMOTE_IMAGE_SIDE, w, h);
        goto out;
    }
    if (write_file_atomic_binary(path, bytes, (size_t)n) != 0) {
        snprintf(msg, msg_len, "The hub couldn't hold the %s for saving.", what);
        goto out;
    }
    chmod(path, 0600);
    rc = 0;
out:
    free(bytes);
    return rc;
}

/* One base64 PNG top-level member of the request, staged like
   stage_png_text(). */
static int stage_remote_png(
    const struct request *req,
    const char *key,
    unsigned long want_w,
    unsigned long want_h,
    const char *path,
    const char *what,
    char *msg,
    size_t msg_len
) {
    char *text = (char *)malloc(req->body_len + 1);
    int rc;
    if (!text) {
        snprintf(msg, msg_len, "Not enough memory on the hub for the %s.", what);
        return -1;
    }
    if (json_top_string(req->body, key, text, req->body_len + 1) != 1) text[0] = 0;
    rc = stage_png_text(text, want_w, want_h, path, what, msg, msg_len);
    free(text);
    return rc;
}

/* POST {"action":"upload","image":<base64>,"thumbnail":<base64>},
   {"action":"select","image":"<name>.png"} or {"action":"default"}. */
static void render_remote_background_set_json(int fd, const struct request *req) {
    char action[16], image[128], base[128], request[768], request_id[96], msg[768], reply[4096];
    char image_file[96], thumb_file[96];
    const char *status;
    size_t image_len;
    int staged = 0, written, rc;
    FILE *f;
    action[0] = image[0] = msg[0] = reply[0] = 0;
    image_file[0] = thumb_file[0] = 0;
    if (!req->body || req->body_truncated ||
        json_top_string(req->body, "action", action, sizeof(action)) != 1) {
        snprintf(msg, sizeof(msg), "Send {\"action\":\"upload\"|\"select\"|\"default\"} as JSON.");
        goto refuse;
    }
    if (strcmp(action, "upload") == 0) {
        snprintf(image_file, sizeof(image_file), "/var/volatile/codex-remote-background-%ld.png", (long)getpid());
        snprintf(thumb_file, sizeof(thumb_file), "/var/volatile/codex-remote-background-%ld-small.png", (long)getpid());
        staged = 1;
        if (stage_remote_png(req, "image", 240, 320, image_file, "picture", msg, sizeof(msg)) != 0 ||
            stage_remote_png(req, "thumbnail", 60, 80, thumb_file, "thumbnail", msg, sizeof(msg)) != 0) {
            goto refuse;
        }
    } else if (strcmp(action, "select") == 0) {
        image_len = 0;
        if (json_top_string(req->body, "image", image, sizeof(image)) == 1) image_len = strlen(image);
        if (image_len > 4 && strcmp(image + image_len - 4, ".png") == 0) {
            memcpy(base, image, image_len - 4);
            base[image_len - 4] = 0;
        } else {
            base[0] = 0;
        }
        if (!remote_image_name_ok(base)) {
            snprintf(msg, sizeof(msg), "Give the picture to use, as <name>.png.");
            goto refuse;
        }
    } else if (strcmp(action, "default") != 0) {
        snprintf(msg, sizeof(msg), "The action must be upload, select or default.");
        goto refuse;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    if (staged) {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"upload\","
            "\"imageFile\":\"%s\",\"thumbnailFile\":\"%s\"}",
            request_id, image_file, thumb_file);
    } else if (image[0]) {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"select\",\"image\":\"%s\"}",
            request_id, image);
    } else {
        written = snprintf(request, sizeof(request),
            "{\"id\":\"%s\",\"op\":\"CommitRemoteBackground\",\"action\":\"default\"}", request_id);
    }
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, sizeof(reply), msg, sizeof(msg));
    if (staged) {
        unlink(image_file);
        unlink(thumb_file);
    }
    status = rc == 0 ? "200 OK" : (reply[0] ? "422 Unprocessable Entity" : "503 Service Unavailable");
    f = send_json_start(fd, status);
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"saved\":%s,\"localOnly\":true",
        rc == 0 ? "true" : "false", rc == 0 ? "true" : "false");
    if (rc == 0) {
        fputs(",\"message\":\"Saved. Sync the remote to see it.\"", f);
    } else {
        fputs(",\"error\":", f);
        json_write_string(f, msg[0] ? msg : "The background was not saved.");
    }
    fputs(",\"reply\":", f);
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
    return;
refuse:
    if (staged) {
        unlink(image_file);
        unlink(thumb_file);
    }
    f = send_json_start(fd, "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* Remote images (docs/REMOTE_IMAGES.md): activity icons and favorite
 * channel logos a screen remote fetches through the hub. codexactivity lists
 * the ones the hub's own data asks for (RemoteImages), stores synced ones
 * from that list (CommitRemoteImages) and stores a new activity icon under a
 * fresh name (CommitActivityIcon); netservicestarter.lua answers the remote's
 * fetches from the resource store. The hub never fetches an image itself. */
#define REMOTE_IMAGE_REPLY 32768
#define MAX_REMOTE_IMAGES_PER_REQUEST 64

static void send_image_refusal(int fd, const char *msg) {
    FILE *f = send_json_start(fd, "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* GET: every image the hub's activities and favorites use, and which ones
   the hub holds: {"ok","images":[{kind,name,uri,stored,...}],"missing",
   "total","truncated","offset","contentImageHost"}. */
static void render_remote_images_json(int fd, const struct request *req) {
    char request[192], request_id[96], msg[512], offset_text[16];
    char *reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    int written, rc, offset;
    msg[0] = 0;
    /* ?offset=N skips the first N missing images (ones a caller could not
       sync), so it can reach the ones after them. */
    query_value(req->path, "offset", offset_text, sizeof(offset_text));
    offset = atoi(offset_text);
    if (offset < 0 || offset > 100000) offset = 0;
    if (!reply) {
        send_text(fd, "503 Service Unavailable", "Not enough memory on the hub.\n");
        return;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-images", (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"RemoteImages\",\"offset\":%d}",
        request_id, offset);
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    send_writer_reply(fd, rc, reply, msg, "The hub couldn't list its images.");
    free(reply);
}

/* POST {"images":[{"name":"<name>","image":<base64 PNG>},...]}: store
   synced images. Only names from the GET list are accepted (codexactivity
   checks); each PNG may be up to 512x512 and 512 KB. One revision follows. */
static void render_remote_images_set_json(int fd, const struct request *req) {
    char files[MAX_REMOTE_IMAGES_PER_REQUEST][96];
    char name[128], msg[768], request_id[96];
    char *request = NULL, *reply = NULL, *text = NULL;
    const char *p, *end, *obj, *obj_end, *v, *v_end;
    size_t used = 0, cap = 64 + MAX_REMOTE_IMAGES_PER_REQUEST * 256;
    int count = 0, i, rc, depth;
    msg[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"images\":[{\"name\":...,\"image\":...}]} as JSON, at most 1 MB.");
        return;
    }
    p = json_top_member(req->body, "images");
    if (!p || *p != '[') {
        send_image_refusal(fd, "Send {\"images\":[{\"name\":...,\"image\":...}]} as JSON.");
        return;
    }
    end = req->body + req->body_len;
    request = (char *)malloc(cap);
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    text = (char *)malloc(req->body_len + 1);
    if (!request || !reply || !text) {
        snprintf(msg, sizeof(msg), "Not enough memory on the hub for the images.");
        goto refuse;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    used = (size_t)snprintf(request, cap,
        "{\"id\":\"%s\",\"op\":\"CommitRemoteImages\",\"images\":[", request_id);
    /* Walk the array's objects. Names and base64 hold no braces or quotes,
       so the next '}' ends the object. */
    for (p++; p < end; p++) {
        if (*p == ']') break;
        if (*p != '{') continue;
        obj = p;
        for (depth = 0, obj_end = p; obj_end < end; obj_end++) {
            if (*obj_end == '{') depth++;
            else if (*obj_end == '}' && --depth == 0) break;
        }
        if (obj_end >= end) break;
        if (count >= MAX_REMOTE_IMAGES_PER_REQUEST) {
            snprintf(msg, sizeof(msg), "At most %d images in one request.", MAX_REMOTE_IMAGES_PER_REQUEST);
            goto refuse;
        }
        if (!json_plain_string_in(obj, obj_end, "name", &v, &v_end) ||
                (size_t)(v_end - v) >= sizeof(name)) {
            snprintf(msg, sizeof(msg), "Image %d has no name.", count + 1);
            goto refuse;
        }
        memcpy(name, v, (size_t)(v_end - v));
        name[v_end - v] = 0;
        if (!remote_image_name_ok(name)) {
            snprintf(msg, sizeof(msg), "Image %d: a name is letters, digits, _ and -.", count + 1);
            goto refuse;
        }
        if (!json_plain_string_in(obj, obj_end, "image", &v, &v_end)) {
            snprintf(msg, sizeof(msg), "Image %s has no image.", name);
            goto refuse;
        }
        memcpy(text, v, (size_t)(v_end - v));
        text[v_end - v] = 0;
        snprintf(files[count], sizeof(files[count]), "/var/volatile/codex-remote-image-%ld-%d.png",
            (long)getpid(), count);
        if (stage_png_text(text, 0, 0, files[count], "image", msg, sizeof(msg)) != 0) {
            count++; /* staging may have left a partial file */
            goto refuse;
        }
        count++;
        used += (size_t)snprintf(request + used, cap - used, "%s{\"name\":\"%s\",\"file\":\"%s\"}",
            count > 1 ? "," : "", name, files[count - 1]);
        p = obj_end;
    }
    if (count == 0) {
        snprintf(msg, sizeof(msg), "No images were sent.");
        goto refuse;
    }
    used += (size_t)snprintf(request + used, cap - used, "]}");
    rc = offline_writer_request(request, used, request_id, reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    for (i = 0; i < count; i++) unlink(files[i]);
    send_writer_reply(fd, rc, reply, msg, "The images were not saved.");
    free(request);
    free(reply);
    free(text);
    return;
refuse:
    for (i = 0; i < count; i++) unlink(files[i]);
    free(request);
    free(reply);
    free(text);
    send_image_refusal(fd, msg);
}

/* POST {"image":<base64 70x70 PNG>,"thumbnail":<base64 38x38 PNG>}: store a
   new activity icon. The answer's imageKey goes into the activity's ImageKey
   with the next activity save. */
static void render_activity_icon_set_json(int fd, const struct request *req) {
    char image_file[96], thumb_file[96], request[512], request_id[96], msg[768], reply[2048];
    int written, rc;
    msg[0] = reply[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"image\":...,\"thumbnail\":...} as JSON.");
        return;
    }
    snprintf(image_file, sizeof(image_file), "/var/volatile/codex-activity-icon-%ld.png", (long)getpid());
    snprintf(thumb_file, sizeof(thumb_file), "/var/volatile/codex-activity-icon-%ld-small.png", (long)getpid());
    if (stage_remote_png(req, "image", 70, 70, image_file, "icon", msg, sizeof(msg)) != 0 ||
            stage_remote_png(req, "thumbnail", 38, 38, thumb_file, "icon thumbnail", msg, sizeof(msg)) != 0) {
        unlink(image_file);
        unlink(thumb_file);
        send_image_refusal(fd, msg);
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    written = snprintf(request, sizeof(request),
        "{\"id\":\"%s\",\"op\":\"CommitActivityIcon\",\"imageFile\":\"%s\",\"thumbnailFile\":\"%s\"}",
        request_id, image_file, thumb_file);
    rc = offline_writer_request(request, (size_t)written, request_id, reply, sizeof(reply), msg, sizeof(msg));
    unlink(image_file);
    unlink(thumb_file);
    send_writer_reply(fd, rc, reply, msg, "The icon was not saved.");
}

/* Favorite channels (docs/REMOTE_IMAGES.md): the channels a screen remote
 * lists for an activity's channel changing device, each with a number, a
 * name and a logo. codexactivity reads and replaces a device's list
 * (Favorites, CommitFavorites); logos are remote images named ci_<uuid>. */
#define MAX_FAVORITE_LOGOS 64
#define MAX_FAVORITE_POSITIONS_TEXT (48 * 1024)
#define FAVORITE_LOGO_FILE_FORMAT "/var/volatile/codex-favorite-logo-%ld-%d.png"

/* A device id as the hub writes it: 1 to 12 digits. */
static int favorites_device_ok(const char *id) {
    size_t n = 0;
    if (!id) return 0;
    for (; id[n]; n++) {
        if (!isdigit((unsigned char)id[n]) || n >= 12) return 0;
    }
    return n > 0;
}

/* The request a favorites POST becomes for codexactivity: deviceId, the
   etag and positions exactly as sent, and the staged logo files. Returns the
   length written, or -1 with msg when the body isn't a favorites request.
   *logos is set to the body's logos array, or NULL when it has none. */
static int favorites_commit_request(const char *body, const char *request_id,
        long pid, int logo_count,
        char *out, size_t outlen, char *msg, size_t msg_len) {
    char device[16];
    const char *etag = json_top_member(body, "etag");
    const char *etag_end = NULL;
    const char *positions = json_top_member(body, "positions");
    const char *positions_end;
    size_t used;
    int i;
    if (json_top_string(body, "deviceId", device, sizeof(device)) != 1 || !favorites_device_ok(device)) {
        snprintf(msg, msg_len, "deviceId must be a device's number, as a string.");
        return -1;
    }
    if (!positions || *positions != '[' || !(positions_end = find_matching_json(positions, '[', ']'))) {
        snprintf(msg, msg_len, "Send {\"deviceId\":...,\"positions\":[...]} as JSON.");
        return -1;
    }
    if ((size_t)(positions_end - positions) > MAX_FAVORITE_POSITIONS_TEXT) {
        snprintf(msg, msg_len, "The list of favorites is too long.");
        return -1;
    }
    if (etag && *etag == '"') {
        etag_end = json_string_close(etag);
        if (!etag_end || etag_end - etag > 160) {
            snprintf(msg, msg_len, "etag must be the one the hub gave with the list.");
            return -1;
        }
    }
    used = (size_t)snprintf(out, outlen, "{\"id\":\"%s\",\"op\":\"CommitFavorites\",\"deviceId\":\"%s\"",
        request_id, device);
    if (etag_end && used < outlen) {
        used += (size_t)snprintf(out + used, outlen - used, ",\"etag\":%.*s", (int)(etag_end - etag + 1), etag);
    }
    if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, ",\"logoFiles\":[");
    for (i = 0; i < logo_count && used < outlen; i++) {
        used += (size_t)snprintf(out + used, outlen - used, "%s\"", i ? "," : "");
        if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, FAVORITE_LOGO_FILE_FORMAT, pid, i);
        if (used < outlen) used += (size_t)snprintf(out + used, outlen - used, "\"");
    }
    if (used < outlen) {
        used += (size_t)snprintf(out + used, outlen - used, "],\"positions\":%.*s}",
            (int)(positions_end - positions + 1), positions);
    }
    if (used >= outlen) {
        snprintf(msg, msg_len, "The list of favorites is too long.");
        return -1;
    }
    return (int)used;
}

/* GET ?deviceId=<id>: {"ok","deviceId","exists","canCreate","reason",
   "serviceId","etag","count","max","positions":[{number,name,station,image,
   logo,stored}]}. positions is left out when the device has no favorites. */
static void render_favorites_json(int fd, const struct request *req) {
    char request[192], request_id[96], msg[512], device[32];
    char *reply;
    int written, rc;
    msg[0] = 0;
    query_value(req->path, "deviceId", device, sizeof(device));
    if (!favorites_device_ok(device)) {
        send_image_refusal(fd, "deviceId must be a device's number.");
        return;
    }
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    if (!reply) {
        send_text(fd, "503 Service Unavailable", "Not enough memory on the hub.\n");
        return;
    }
    reply[0] = 0;
    snprintf(request_id, sizeof(request_id), "%ld-%ld-favorites", (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"Favorites\",\"deviceId\":\"%s\"}",
        request_id, device);
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    send_writer_reply(fd, rc, reply, msg, "The hub couldn't list the favorites.");
    free(reply);
}

/* POST {"deviceId":"<id>","etag":<from GET>,"positions":[{"number","name",
   "station"?,"image"?,"logo"?}],"logos":[<base64 PNG>,...]}: replace the
   device's favorites. "station" and "image" keep an entry and its logo;
   "logo" is a place (from 0) in logos, an uploaded PNG of up to 512x512 and
   512 KB that is stored under a fresh name. The answer is the new list. */
static void render_favorites_set_json(int fd, const struct request *req) {
    char file[96], msg[768], request_id[96];
    char *request = NULL, *reply = NULL, *text = NULL;
    const char *p, *close;
    size_t cap;
    int count = 0, i, rc, used;
    msg[0] = 0;
    if (!req->body || req->body_truncated) {
        send_image_refusal(fd, "Send {\"deviceId\":...,\"positions\":[...]} as JSON, at most 1 MB.");
        return;
    }
    cap = 512 + MAX_FAVORITE_POSITIONS_TEXT + MAX_FAVORITE_LOGOS * 96;
    request = (char *)malloc(cap);
    reply = (char *)malloc(REMOTE_IMAGE_REPLY);
    text = (char *)malloc(req->body_len + 1);
    if (!request || !reply || !text) {
        snprintf(msg, sizeof(msg), "Not enough memory on the hub for the favorites.");
        goto refuse;
    }
    reply[0] = 0;
    /* Stage the logos: plain base64 strings, so a quote ends each one. */
    p = json_top_member(req->body, "logos");
    if (p && *p == '[') {
        for (p++; *p && *p != ']'; p++) {
            if (*p != '"') {
                if (*p == ',' || isspace((unsigned char)*p)) continue;
                snprintf(msg, sizeof(msg), "logos must be a list of PNG images.");
                goto refuse;
            }
            close = strchr(p + 1, '"');
            if (!close || memchr(p + 1, '\\', (size_t)(close - p - 1))) {
                snprintf(msg, sizeof(msg), "Logo %d isn't an image.", count + 1);
                goto refuse;
            }
            if (count >= MAX_FAVORITE_LOGOS) {
                snprintf(msg, sizeof(msg), "At most %d new logos in one request.", MAX_FAVORITE_LOGOS);
                goto refuse;
            }
            memcpy(text, p + 1, (size_t)(close - p - 1));
            text[close - p - 1] = 0;
            snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), count);
            count++; /* counted first: staging may leave a partial file */
            if (stage_png_text(text, 0, 0, file, "logo", msg, sizeof(msg)) != 0) goto refuse;
            p = close;
        }
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(req->body, req->body_len));
    used = favorites_commit_request(req->body, request_id, (long)getpid(), count,
        request, cap, msg, sizeof(msg));
    if (used < 0) goto refuse;
    rc = offline_writer_request(request, (size_t)used, request_id, reply, REMOTE_IMAGE_REPLY, msg, sizeof(msg));
    for (i = 0; i < count; i++) {
        snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), i);
        unlink(file);
    }
    send_writer_reply(fd, rc, reply, msg, "The favorites were not saved.");
    free(request);
    free(reply);
    free(text);
    return;
refuse:
    for (i = 0; i < count; i++) {
        snprintf(file, sizeof(file), FAVORITE_LOGO_FILE_FORMAT, (long)getpid(), i);
        unlink(file);
    }
    free(request);
    free(reply);
    free(text);
    send_image_refusal(fd, msg);
}

/* Cheap state poll.  connect.statedigest?get returns 304 unless the hub's
 * stateVersion has moved past the client's current_version, so the UI can poll
 * this often without a full engine round-trip and re-pull detail only when the
 * state actually changes.  version must be numeric (it is embedded in the hbus
 * JSON); a missing/invalid version forces a full fetch. */
static int safe_version(const char *s) {
    int i = 0;
    if (!s || !s[0]) return 0;
    if (s[0] == '-') i = 1;
    if (!s[i]) return 0;
    for (; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
    }
    return 1;
}

static void render_state_json(int fd, const struct request *req) {
    char version[32], params[96], reply[8192];
    int rc, code;
    FILE *f;
    query_value(req->path, "version", version, sizeof(version));
    if (!safe_version(version)) {
        snprintf(version, sizeof(version), "-1");
    }
    snprintf(params, sizeof(params),
        "{\"current_version\":\"%s\",\"format\":\"json\"}", version);
    rc = harmony_hbus_call("connect.statedigest?get", params, reply, sizeof(reply));
    code = json_int(reply, "code", -1);
    f = send_json_start(fd, rc == 0 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"code\":%d,\"changed\":%s,\"reply\":",
        rc == 0 ? "true" : "false", code, (rc == 0 && code == 200) ? "true" : "false");
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
}

static void render_ir_batch_send_json(int fd, const struct request *req) {
    char device_id[64], delay_text[32], dry_text[16], run_id[128], reply[1024], last_reply[1024];
    char *commands, *line, *save;
    int delay_ms, dry_run, sent = 0, skipped = 0, attempted = 0, failed = 0, canceled = 0;
    struct timeval start, end;
    FILE *f;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "delayMs", delay_text, sizeof(delay_text));
    form_value(req->body, "dryRun", dry_text, sizeof(dry_text));
    form_value(req->body, "runId", run_id, sizeof(run_id));
    if (!safe_label(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid IR batch device\"}\n", f);
        fclose(f);
        return;
    }
    if (run_id[0] && !safe_run_id(run_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid IR run id\"}\n", f);
        fclose(f);
        return;
    }
    dry_run = strcmp(dry_text, "1") == 0 || strcasecmp(dry_text, "true") == 0;
    delay_ms = atoi(delay_text);
    if (delay_ms < 40) delay_ms = 40;
    if (delay_ms > 10000) delay_ms = 10000;
    if (!dry_run) repair_known_protocols_for_current_commands();
    commands = (char *)malloc(MAX_REQUEST_BODY);
    if (!commands) {
        f = send_json_start(fd, "500 Internal Server Error");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"not enough memory for IR batch\"}\n", f);
        fclose(f);
        return;
    }
    form_value(req->body, "commands", commands, MAX_REQUEST_BODY);
    gettimeofday(&start, NULL);
    last_reply[0] = 0;
    line = strtok_r(commands, "\n", &save);
    while (line && attempted < MAX_IR_BATCH_COMMANDS) {
        char *cmd_name = trim_in_place(line);
        size_t n = strlen(cmd_name);
        if (ir_run_canceled(run_id)) {
            canceled = 1;
            break;
        }
        while (n && cmd_name[n - 1] == '\r') cmd_name[--n] = 0;
        if (!cmd_name[0] || !safe_label(cmd_name)) {
            skipped++;
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        attempted++;
        if (!dry_run) {
            send_ir_command_action_ex(device_id, cmd_name, "api-batch", run_id, reply, sizeof(reply));
            copy_text(last_reply, sizeof(last_reply), reply[0] ? reply : "no response");
            if (strstr(reply, "\"code\":500") || strstr(reply, "Invalid command")) failed++;
            if (delay_ms > 0 && cancelable_sleep_ms(delay_ms, run_id)) {
                canceled = 1;
                sent++;
                break;
            }
        }
        sent++;
        line = strtok_r(NULL, "\n", &save);
    }
    while (line) {
        skipped++;
        line = strtok_r(NULL, "\n", &save);
    }
    gettimeofday(&end, NULL);
    free(commands);
    if (sent == 0 && !canceled) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"no valid commands selected\"}\n", f);
        fclose(f);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"deviceId\":", f); json_write_string(f, device_id);
    fputs(",\"runId\":", f); json_write_string(f, run_id);
    fprintf(f, ",\"dryRun\":%s,\"canceled\":%s,\"sent\":%d,\"skipped\":%d,\"attempted\":%d,\"failed\":%d,\"delayMs\":%d,\"elapsedMs\":%ld,\"lastReply\":",
        dry_run ? "true" : "false", canceled ? "true" : "false", sent, skipped, attempted, failed, delay_ms,
        (long)((end.tv_sec - start.tv_sec) * 1000L + (end.tv_usec - start.tv_usec) / 1000L));
    json_write_string(f, last_reply);
    fputs("}\n", f);
    fclose(f);
}

static void render_ir_cancel_json(int fd, const struct request *req) {
    char run_id[128];
    FILE *f;
    form_value(req->body, "runId", run_id, sizeof(run_id));
    if (!safe_run_id(run_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"invalid IR run id\"}\n", f);
        fclose(f);
        return;
    }
    if (mark_ir_run_canceled(run_id) != 0) {
        f = send_json_start(fd, "500 Internal Server Error");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"unable to mark IR run canceled\"}\n", f);
        fclose(f);
        return;
    }
    log_ir_note_event("ir_cancel", "api", run_id, "cancel requested");
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"runId\":", f); json_write_string(f, run_id);
    fputs(",\"canceled\":true}\n", f);
    fclose(f);
}

static void render_ir_lab_target_json(int fd) {
    char device_id[64], msg[512];
    int created = 0;
    int rc = ensure_lab_target_device(device_id, sizeof(device_id), &created, msg, sizeof(msg));
    FILE *f = send_json_start(fd, rc == 0 ? "200 OK" : "500 Internal Server Error");
    if (!f) return;
    fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
    fputs(",\"deviceId\":", f); json_write_string(f, rc == 0 ? device_id : "");
    fputs(",\"name\":\"Temporary IR Test\",\"created\":", f); fputs(created ? "true" : "false", f);
    fputs(",\"message\":", f); json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

static void render_ir_lab_clear_json(int fd, const struct request *req) {
    char device_id[64], lab_id[64], msg[512];
    int rc;
    FILE *f;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    rc = ensure_lab_target_device(lab_id, sizeof(lab_id), NULL, msg, sizeof(msg));
    if (rc != 0) {
        f = send_json_start(fd, "500 Internal Server Error");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":", f); json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    if (!device_id[0]) copy_text(device_id, sizeof(device_id), lab_id);
    if (strcmp(device_id, lab_id) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"clear only supports the temporary sweep device\"}\n", f);
        fclose(f);
        return;
    }
    rc = clear_ir_commands(device_id, msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" : "500 Internal Server Error");
    if (!f) return;
    fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
    fputs(",\"deviceId\":", f); json_write_string(f, device_id);
    fputs(",\"message\":", f); json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

static int safe_bt_addr(const char *s) {
    int i;
    if (strlen(s) != 17) return 0;
    for (i = 0; i < 17; i++) {
        if (i == 2 || i == 5 || i == 8 || i == 11 || i == 14) {
            if (s[i] != ':') return 0;
        } else if (!isxdigit((unsigned char)s[i])) {
            return 0;
        }
    }
    return 1;
}

static int safe_bt_token(const char *s, size_t maxlen) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > maxlen) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != '_' && *p != '-') return 0;
        p++;
    }
    return 1;
}

static int safe_bt_pin(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    if (strlen(s) > 16) return 0;
    while (*p) {
        if (!isdigit(*p)) return 0;
        p++;
    }
    return 1;
}

static int safe_bt_name(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 48) return 0;
    while (*p) {
        if (!isalnum(*p) && *p != ' ' && *p != '_' && *p != '-' && *p != '.') return 0;
        p++;
    }
    return 1;
}

static int extract_bt_addr_from_text(const char *text, char *out, size_t outlen) {
    const char *p = text;
    if (!text || !out || outlen < 18) return 0;
    out[0] = 0;
    while (*p) {
        int i;
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcmp(candidate, "00:00:00:00:00:00") != 0) {
                snprintf(out, outlen, "%s", candidate);
                return 1;
            }
        }
        p++;
    }
    return 0;
}

static int detect_connected_bt_addr(char *out, size_t outlen, char *raw, size_t rawlen) {
    char reply[2048];
    if (!out || outlen < 18) return 0;
    out[0] = 0;
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) {
        snprintf(raw, rawlen, "%s", reply);
    }
    return extract_bt_addr_from_text(reply, out, outlen);
}

static int bt_text_has_addr(const char *text, const char *wanted) {
    const char *p = text;
    if (!text || !safe_bt_addr(wanted)) return 0;
    while (*p) {
        if (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) &&
            p[2] == ':' && isxdigit((unsigned char)p[3]) && isxdigit((unsigned char)p[4])) {
            char candidate[18];
            int i;
            for (i = 0; i < 17 && p[i]; i++) candidate[i] = (char)toupper((unsigned char)p[i]);
            candidate[17] = 0;
            if (safe_bt_addr(candidate) && strcasecmp(candidate, wanted) == 0) return 1;
        }
        p++;
    }
    return 0;
}

static int bt_connection_active(const char *wanted, char *raw, size_t rawlen) {
    char reply[2048], detected[32];
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) snprintf(raw, rawlen, "%s", reply);
    if (wanted && safe_bt_addr(wanted) && strcmp(wanted, "00:00:00:00:00:00") != 0) {
        return bt_text_has_addr(reply, wanted);
    }
    return extract_bt_addr_from_text(reply, detected, sizeof(detected));
}

static int bt_connection_authenticated(const char *wanted, char *raw, size_t rawlen) {
    char reply[2048];
    const char *line;

    if (!wanted || !safe_bt_addr(wanted) ||
        strcmp(wanted, "00:00:00:00:00:00") == 0) {
        return 0;
    }
    reply[0] = 0;
    run_cmd_timed("hcitool con 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
    if (raw && rawlen) snprintf(raw, rawlen, "%s", reply);
    line = reply;
    while (*line) {
        const char *end = strchr(line, '\n');
        char sample[512];
        size_t length = end ? (size_t)(end - line) : strlen(line);
        if (length >= sizeof(sample)) length = sizeof(sample) - 1;
        memcpy(sample, line, length);
        sample[length] = 0;
        if (bt_text_has_addr(sample, wanted) &&
            strstr(sample, "AUTH") && strstr(sample, "ENCRYPT")) {
            return 1;
        }
        if (!end) break;
        line = end + 1;
    }
    return 0;
}

/* Five consecutive authenticated samples, 250 ms apart, count as a stable
   link. The bound is wall clock: each sample runs hcitool, which is itself
   bounded, so counting only the 250 ms sleeps let a slow radio stretch an
   8 second wait into minutes (#288). */
static int wait_for_bt_connection(const char *bdaddr, int timeout_seconds, char *raw, size_t rawlen) {
    int stable_samples = 0;
    char sample[2048];
    long long deadline;
    if (timeout_seconds < 1) timeout_seconds = 1;
    if (timeout_seconds > 30) timeout_seconds = 30;
    deadline = now_unix_ms() + (long long)timeout_seconds * 1000LL;
    while (now_unix_ms() < deadline) {
        int active = bt_connection_authenticated(bdaddr, sample, sizeof(sample));
        if (raw && rawlen) snprintf(raw, rawlen, "%s", sample);
        if (active) {
            stable_samples++;
            if (stable_samples >= 5) return 1;
        } else {
            stable_samples = 0;
        }
        if (now_unix_ms() + 250 >= deadline) break;
        usleep(250000);
    }
    return 0;
}

static void ensure_bt_hid_control_runtime(void) {
    char reply[512];
    run_cmd_timed(
        "if [ -x " BT_PAIR_AGENT_BIN " ]; then "
        "running=0; pid=$(cat " BT_HID_CONTROL_PID " 2>/dev/null); "
        "if [ -n \"$pid\" ] && kill -0 \"$pid\" 2>/dev/null; then "
        "if tr '\\000' ' ' < /proc/$pid/cmdline 2>/dev/null | "
        "grep 'hid-control-daemon' >/dev/null 2>&1; then running=1; fi; "
        "fi; "
        "if [ \"$running\" != 1 ]; then "
        "rm -f " BT_HID_CONTROL_PID "; "
        BT_PAIR_AGENT_BIN " btkeyboard 600 --hid-control-daemon </dev/null "
        "> " BT_HID_CONTROL_LOG " 2>&1 & "
        "echo $! > " BT_HID_CONTROL_PID "; "
        "fi; "
        "fi",
        reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

static int load_bt_link_key(const char *bdaddr) {
    char cmd[256], reply[512];
    if (!safe_bt_addr(bdaddr) ||
        strcmp(bdaddr, "00:00:00:00:00:00") == 0) {
        return -1;
    }
    snprintf(cmd, sizeof(cmd),
        "hciconfig hci0 putkey '%s' 2>&1", bdaddr);
    return run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

/* ---- #308: the engine's stock Bluetooth pairing record ------------------
 * A remote with a screen asks setup.content?getbtsettings before every press
 * on a Bluetooth device and refuses ("You have to use the Harmony App to pair
 * this device") unless the engine's own settings file carries a btAddresses
 * entry for that device. The engine writes that entry in bluetoothPairing
 * only when the connect answers with an address different from the one the
 * device already had, and a device imported from a Logitech account already
 * has one (DeviceList's BTAddress). So an imported or offline-set-up device
 * never gets the record, even with the BlueZ link key in place and the web
 * app driving the device fine.
 *
 * This rebuilds only the missing records from what the hub knows: a device
 * with a BTAddress on a Bluetooth transport, a BlueZ link key for that
 * address, and no entry yet. No entry is removed or changed, nothing else in
 * the file is touched, and the file is copied aside first.
 */
#ifndef ENGINE_BT_SETTINGS
#define ENGINE_BT_SETTINGS "/data/luaworks/harmonyengine/settings"
#endif
#ifndef BT_LINKKEYS_ROOT
#define BT_LINKKEYS_ROOT "/var/lib/bluetooth"
#endif
/* Transport is a bitmask (#312). 8 is the classic Bluetooth profile (PS3,
 * Wii), 32 the HID one (btkeyboard, Fire TV); 40 is the mask the engine's own
 * Bluetooth command lookup tests. */
#define BT_TRANSPORT_MASK 40
#define MAX_BT_PAIRING_REPAIRS 32
#define ENGINE_BT_BACKUP_PREFIX "engine-bt-settings-"
#define ENGINE_BT_BACKUP_KEEP 4

struct bt_pairing_repair {
    char id[24];
    char address[24];
};

/* BlueZ keeps a link key per adapter in <root>/<adapter>/linkkeys, one peer
 * address per line. Any adapter's file counts: the hub has one radio. */
static int bt_link_key_present(const char *address) {
    DIR *dir;
    struct dirent *entry;
    int found = 0;
    if (!safe_bt_addr(address)) return 0;
    dir = opendir(BT_LINKKEYS_ROOT);
    if (!dir) return 0;
    while (!found && (entry = readdir(dir)) != NULL) {
        char path[320], line[256], peer[32];
        FILE *f;
        if (entry->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s/linkkeys", BT_LINKKEYS_ROOT, entry->d_name);
        f = fopen(path, "r");
        if (!f) continue;
        while (fgets(line, sizeof(line), f)) {
            peer[0] = 0;
            if (sscanf(line, "%31s", peer) != 1) continue;
            if (safe_bt_addr(peer) && strcasecmp(peer, address) == 0) {
                found = 1;
                break;
            }
        }
        fclose(f);
    }
    closedir(dir);
    return found;
}

/* Is "key" a member name of the JSON object spanning [open, close]? A value
   that merely contains the text does not count: the name has to be followed
   by a colon. */
static int json_object_has_key(const char *open, const char *close, const char *key) {
    char needle[64];
    const char *p = open;
    if (!open || !close || open >= close) return 0;
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    while (p && p < close) {
        p = strstr(p, needle);
        if (!p || p >= close) return 0;
        p += strlen(needle);
        while (p < close && isspace((unsigned char)*p)) p++;
        if (p < close && *p == ':') return 1;
    }
    return 0;
}

static int json_object_has_members(const char *open, const char *close) {
    const char *p;
    if (!open || !close || open >= close) return 0;
    p = open + 1;
    while (p < close && isspace((unsigned char)*p)) p++;
    return p < close && *p != '}';
}

/* The newest few backups of the engine's settings file, so a repair can be
   undone. Timestamped names sort, so the oldest go first. */
static void prune_engine_bt_backups(void) {
    char names[ENGINE_BT_BACKUP_KEEP + 8][64];
    int count = 0, i, j;
    DIR *d = opendir(RESOURCE_BACKUP_DIR);
    struct dirent *de;
    if (!d) return;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, ENGINE_BT_BACKUP_PREFIX, strlen(ENGINE_BT_BACKUP_PREFIX)) != 0) continue;
        if (count < (int)(sizeof(names) / sizeof(names[0]))) {
            snprintf(names[count], sizeof(names[count]), "%s", de->d_name);
            count++;
        }
    }
    closedir(d);
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (strcmp(names[j], names[i]) < 0) {
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "%s", names[i]);
                snprintf(names[i], sizeof(names[i]), "%s", names[j]);
                snprintf(names[j], sizeof(names[j]), "%s", tmp);
            }
        }
    }
    for (i = 0; i < count - ENGINE_BT_BACKUP_KEEP; i++) {
        char path[320];
        snprintf(path, sizeof(path), "%s/%s", RESOURCE_BACKUP_DIR, names[i]);
        unlink(path);
    }
}

static int backup_engine_bt_settings(const char *data, size_t len) {
    char path[320];
    time_t now = time(NULL);
    struct tm tm;
    FILE *f;
    if (!localtime_r(&now, &tm)) return -1;
    mkdir(RESOURCE_BACKUP_DIR, 0755);
    snprintf(path, sizeof(path), "%s/%s%04d%02d%02d_%02d%02d%02d.json",
        RESOURCE_BACKUP_DIR, ENGINE_BT_BACKUP_PREFIX,
        tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
        tm.tm_hour, tm.tm_min, tm.tm_sec);
    f = fopen(path, "wb");
    if (!f) return -1;
    if (len && fwrite(data, 1, len, f) != len) {
        fclose(f);
        unlink(path);
        return -1;
    }
    fclose(f);
    prune_engine_bt_backups();
    return 0;
}

/* Adds the records the engine is missing. Returns how many it added, or -1
   when it could not write the file (the hub is then left exactly as it was). */
static int repair_engine_bt_pairing_records(void) {
    struct bt_pairing_repair want[MAX_BT_PAIRING_REPAIRS];
    int want_count = 0, i, added = 0;
    char *devices, *settings = NULL, *out = NULL;
    size_t devices_len = 0, settings_len = 0, out_cap, out_len = 0, entries_len = 0;
    char entries[1024];
    const char *p, *s_obj = NULL, *s_end = NULL;
    const char *b_open = NULL, *b_close = NULL, *b_value = NULL;

    devices = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &devices_len);
    if (!devices) return 0;
    settings = read_file_alloc(ENGINE_BT_SETTINGS, MAX_RESOURCE_FILE, &settings_len);

    /* Where the engine's btAddresses map is, when the file already has one. */
    if (settings) {
        p = settings;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '{') {
            s_obj = p;
            s_end = find_matching_json(s_obj, '{', '}');
        }
        if (s_obj && s_end) {
            const char *k = find_key_range(s_obj, s_end, "btAddresses");
            const char *v = k ? strchr(k + strlen("\"btAddresses\""), ':') : NULL;
            if (v && v < s_end) {
                v++;
                while (v < s_end && isspace((unsigned char)*v)) v++;
                if (v < s_end) {
                    b_value = v;
                    if (*v == '{') {
                        b_open = v;
                        b_close = find_matching_json(b_open, '{', '}');
                    }
                }
            }
        }
    }

    /* The key is there but its value isn't an object with its closing brace:
     * malformed JSON. Adding a second key would leave the engine with two
     * and hide the problem. Leave the file exactly as it is and say so.
     * Same when the outer object has no closing brace: the file cannot be
     * read, so do not guess at it (and never truncate it). */
    if ((s_obj && !s_end) ||
        (b_value && !(b_open && b_close && b_close < s_end))) {
        log_bt_route("pairing_record_unreadable", "repair", "engine", "",
            "engine settings has btAddresses without a closing brace; file left untouched");
        free(devices);
        free(settings);
        return 0;
    }

    for (p = devices; p && (p = strstr(p, "\"Device\":{")) != NULL;) {
        const char *obj = strchr(p, '{');
        const char *end = obj ? find_matching_json(obj, '{', '}') : NULL;
        char address[32], id[24];
        long device_id, transport;
        if (!obj || !end) break;
        p = end + 1;
        device_id = json_long_range(obj, end, "Id-", 0);
        if (device_id <= 0) continue;
        transport = json_long_range(obj, end, "Transport", 0);
        if ((transport & BT_TRANSPORT_MASK) == 0) continue;
        if (!json_string_range(obj, end, "BTAddress", address, sizeof(address))) continue;
        if (!safe_bt_addr(address) || strcmp(address, "00:00:00:00:00:00") == 0) continue;
        snprintf(id, sizeof(id), "%ld", device_id);
        if (b_open && b_close && json_object_has_key(b_open, b_close, id)) continue;
        if (!bt_link_key_present(address)) continue;
        if (want_count >= MAX_BT_PAIRING_REPAIRS) break;
        snprintf(want[want_count].id, sizeof(want[want_count].id), "%s", id);
        snprintf(want[want_count].address, sizeof(want[want_count].address), "%s", address);
        want_count++;
    }
    free(devices);
    if (want_count == 0) {
        free(settings);
        return 0;
    }

    entries[0] = 0;
    for (i = 0; i < want_count; i++) {
        int n = snprintf(entries + entries_len, sizeof(entries) - entries_len,
            "%s\"%s\":\"%s\"", i ? "," : "", want[i].id, want[i].address);
        if (n < 0 || (size_t)n >= sizeof(entries) - entries_len) {
            free(settings);
            return 0; /* too many to stage; leave the hub alone */
        }
        entries_len += (size_t)n;
    }

    out_cap = (settings ? settings_len : 0) + entries_len + 64;
    out = (char *)malloc(out_cap);
    if (!out) {
        free(settings);
        return -1;
    }

    if (!s_obj || !s_end) {
        /* No file, or not an object: start one. */
        out_len = (size_t)snprintf(out, out_cap, "{\"btAddresses\":{%s}}", entries);
        added = want_count;
    } else if (b_open && b_close) {
        /* Put the entries just inside the map the engine already keeps. */
        size_t head = (size_t)(b_close - settings);
        int comma = json_object_has_members(b_open, b_close);
        memcpy(out, settings, head);
        out_len = head;
        if (comma) out[out_len++] = ',';
        memcpy(out + out_len, entries, entries_len);
        out_len += entries_len;
        memcpy(out + out_len, b_close, settings_len - head);
        out_len += settings_len - head;
        added = want_count;
    } else {
        /* An object without the map: add it as the first member. */
        size_t head = (size_t)(s_obj + 1 - settings);
        int comma = json_object_has_members(s_obj, s_end);
        memcpy(out, settings, head);
        out_len = head;
        out_len += (size_t)snprintf(out + out_len, out_cap - out_len,
            "\"btAddresses\":{%s}%s", entries, comma ? "," : "");
        memcpy(out + out_len, settings + head, settings_len - head);
        out_len += settings_len - head;
        added = want_count;
    }

    if (backup_engine_bt_settings(settings ? settings : "", settings_len) != 0 ||
        write_file_atomic(ENGINE_BT_SETTINGS, out, out_len) != 0) {
        free(out);
        free(settings);
        return -1;
    }
    free(out);
    free(settings);
    for (i = 0; i < want_count; i++) {
        char note[96];
        snprintf(note, sizeof(note), "device %s -> %s", want[i].id, want[i].address);
        log_bt_route("pairing_record_rebuilt", "repair", "engine", want[i].address, note);
    }
    return added;
}

static int start_bt_pair_agent(const char *type, char *reply, size_t replylen) {
    char cmd[1024];
    if (!bt_type_allowed(type) ||
        access(BT_PAIR_AGENT_BIN, X_OK) != 0) {
        if (reply && replylen) {
            snprintf(reply, replylen,
                "local Bluetooth pairing helper is not installed");
        }
        return -1;
    }
    snprintf(cmd, sizeof(cmd),
        "oldpid=$(cat " BT_PAIR_AGENT_PID " 2>/dev/null); "
        "if [ -n \"$oldpid\" ]; then kill \"$oldpid\" 2>/dev/null; fi; "
        "rm -f " BT_PAIR_AGENT_PID "; "
        BT_PAIR_AGENT_BIN " '%s' 600 </dev/null "
        ">> " BT_PAIR_AGENT_LOG " 2>&1 & "
        "newpid=$!; echo $newpid > " BT_PAIR_AGENT_PID "; "
        "sleep 1; kill -0 \"$newpid\" 2>/dev/null",
        type);
    return run_cmd_timed(cmd, reply, replylen, BT_CMD_TIMEOUT_MS);
}

static void stop_bt_pair_agent(void) {
    char reply[256];
    run_cmd_timed(
        "oldpid=$(cat " BT_PAIR_AGENT_PID " 2>/dev/null); "
        "if [ -n \"$oldpid\" ]; then kill \"$oldpid\" 2>/dev/null; fi; "
        "rm -f " BT_PAIR_AGENT_PID,
        reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
}

static int bt_type_allowed(const char *type) {
    return strcmp(type, "fire") == 0 ||
        strcmp(type, "btkeyboard") == 0 ||
        strcmp(type, "btkeyboard-nexus") == 0 ||
        strcmp(type, "ps3") == 0 ||
        strcmp(type, "wii") == 0;
}

static void read_bthid_profile(char *type, size_t typelen) {
    char raw[128], *value;
    if (!type || typelen == 0) return;
    snprintf(type, typelen, "btkeyboard");
    if (read_text(BT_PROFILE_FILE, raw, sizeof(raw)) <= 0) return;
    chomp(raw);
    value = strncmp(raw, "type=", 5) == 0 ? raw + 5 : raw;
    chomp(value);
    if (bt_type_allowed(value)) snprintf(type, typelen, "%s", value);
}

static void save_bthid_target(const char *type, const char *bdaddr) {
    char buf[128];
    if (!bt_type_allowed(type) || !safe_bt_addr(bdaddr) || strcmp(bdaddr, "00:00:00:00:00:00") == 0) return;
    snprintf(buf, sizeof(buf), "type=%s\nbdaddr=%s\n", type, bdaddr);
    write_file_atomic(BT_TARGET_FILE, buf, strlen(buf));
    chmod(BT_TARGET_FILE, 0644);
}

static void save_bthid_profile(const char *type) {
    char buf[80];
    if (!bt_type_allowed(type)) return;
    snprintf(buf, sizeof(buf), "type=%s\n", type);
    if (write_file_atomic(BT_PROFILE_FILE, buf, strlen(buf)) == 0) chmod(BT_PROFILE_FILE, 0644);
}

static int bt_native_code(const char *reply) {
    return json_int(reply, "code", -1);
}

static int bt_native_reply_ok(const char *reply) {
    return bt_native_code(reply) == 200;
}

static void append_reply_note(char *reply, size_t replylen, const char *note) {
    size_t used;
    if (!reply || !replylen || !note || !note[0]) return;
    used = strlen(reply);
    if (used && used + 1 < replylen) reply[used++] = '\n';
    if (used < replylen) snprintf(reply + used, replylen - used, "%s", note);
}

static int bt_hex_payload_from_input(const char *s, char *out, size_t outlen) {
    const char *p = s;
    int saw_prefix = 0, saw_separator = 0;
    size_t n = 0, digits = 0;
    if (!s || !out || outlen < 3) return 0;
    out[0] = 0;
    if (strncasecmp(p, "hex:", 4) == 0) {
        saw_prefix = 1;
        p += 4;
    }
    while (*p) {
        if (*p == ' ' || *p == ':' || *p == '-' || *p == '\t' || *p == '\r' || *p == '\n') {
            saw_separator = 1;
            p++;
            continue;
        }
        if (*p == '0' && (p[1] == 'x' || p[1] == 'X')) {
            saw_prefix = 1;
            p += 2;
            continue;
        }
        if (!isxdigit((unsigned char)*p)) return 0;
        if (n + 2 >= outlen) return 0;
        out[n++] = (char)toupper((unsigned char)*p);
        digits++;
        p++;
    }
    out[n] = 0;
    if (!digits || (digits & 1)) return 0;
    if (!saw_prefix && !saw_separator && digits < 8) return 0;
    if (digits > 64) return 0;
    return 1;
}

static int bt_key_usage(const char *key) {
    if (!key || !key[0]) return -1;
    if (strlen(key) == 1) {
        if (key[0] >= 'a' && key[0] <= 'z') return 0x04 + (key[0] - 'a');
        if (key[0] >= '1' && key[0] <= '9') return 0x1e + (key[0] - '1');
        if (key[0] == '0') return 0x27;
    }
    if (strncmp(key, "number", 6) == 0 && key[6] && !key[7]) {
        if (key[6] >= '1' && key[6] <= '9') return 0x1e + (key[6] - '1');
        if (key[6] == '0') return 0x27;
    }
    if (key[0] == 'f' && isdigit((unsigned char)key[1])) {
        int n = atoi(key + 1);
        if (n >= 1 && n <= 12) return 0x3a + (n - 1);
    }
    if (strcmp(key, "enter") == 0 || strcmp(key, "return") == 0) return 0x28;
    if (strcmp(key, "escape") == 0 || strcmp(key, "esc") == 0 || strcmp(key, "back") == 0) return 0x29;
    if (strcmp(key, "backspace") == 0) return 0x2a;
    if (strcmp(key, "tab") == 0) return 0x2b;
    if (strcmp(key, "space") == 0) return 0x2c;
    if (strcmp(key, "minus") == 0 || strcmp(key, "dash") == 0) return 0x2d;
    if (strcmp(key, "equal") == 0 || strcmp(key, "equals") == 0) return 0x2e;
    if (strcmp(key, "leftbracket") == 0 || strcmp(key, "openbracket") == 0) return 0x2f;
    if (strcmp(key, "rightbracket") == 0 || strcmp(key, "closebracket") == 0) return 0x30;
    if (strcmp(key, "backslash") == 0) return 0x31;
    if (strcmp(key, "semicolon") == 0) return 0x33;
    if (strcmp(key, "apostrophe") == 0 || strcmp(key, "quote") == 0) return 0x34;
    if (strcmp(key, "grave") == 0 || strcmp(key, "graveaccent") == 0) return 0x35;
    if (strcmp(key, "comma") == 0) return 0x36;
    if (strcmp(key, "period") == 0 || strcmp(key, "dot") == 0) return 0x37;
    if (strcmp(key, "slash") == 0) return 0x38;
    if (strcmp(key, "capslock") == 0) return 0x39;
    if (strcmp(key, "printscreen") == 0) return 0x46;
    if (strcmp(key, "scrolllock") == 0) return 0x47;
    if (strcmp(key, "pause") == 0) return 0x48;
    if (strcmp(key, "insert") == 0) return 0x49;
    if (strcmp(key, "home") == 0) return 0x4a;
    if (strcmp(key, "pageup") == 0 || strcmp(key, "pgup") == 0) return 0x4b;
    if (strcmp(key, "delete") == 0 || strcmp(key, "del") == 0) return 0x4c;
    if (strcmp(key, "end") == 0) return 0x4d;
    if (strcmp(key, "pagedown") == 0 || strcmp(key, "pgdn") == 0) return 0x4e;
    if (strcmp(key, "directionright") == 0 || strcmp(key, "right") == 0) return 0x4f;
    if (strcmp(key, "directionleft") == 0 || strcmp(key, "left") == 0) return 0x50;
    if (strcmp(key, "directiondown") == 0 || strcmp(key, "down") == 0) return 0x51;
    if (strcmp(key, "directionup") == 0 || strcmp(key, "up") == 0) return 0x52;
    if (strcmp(key, "menu") == 0 || strcmp(key, "application") == 0) return 0x65;
    return -1;
}

/* Consumer page (0x0C) keys. The stock btkeyboard HID report descriptor
   declares report ID 3 as a Consumer Control collection with two 16-bit
   usages, 0x001-0x2FF, so these need no re-pairing. Every name here goes out
   in report 3, whatever its usage number; the keyboard-page names in
   bt_key_usage() (home, menu, escape, ...) keep their keyboard reports.
   achome/acback are what the Chromecast with Google TV remote sends; the
   rest are standard usages that Android's Generic.kl maps, so a host
   without its own key layout (the hub's keyboard is vendor 0xFFFF) still
   gets Home, Back, OK and the media keys. The tv* names are the ones the
   hub's Bluetooth Harmony devices send (see BT_HARMONY_COMMANDS). "consumer"
   plus a hex usage sends any other one. */
static int bt_consumer_usage(const char *key) {
    static const struct { const char *name; int usage; } keys[] = {
        {"achome", 0x223},      /* AC Home */
        {"tvhome", 0x223}, {"homepage", 0x223},
        {"acback", 0x224},      /* AC Back */
        {"tvback", 0x224},
        {"acmenu", 0x040},      /* Menu */
        {"tvmenu", 0x040},
        {"acsearch", 0x221},    /* AC Search */
        {"acguide", 0x08d},     /* Media Select Program Guide */
        {"acinfo", 0x1bd},      /* AL OEM Features/Tips/Tutorial Browser */
        {"acsettings", 0x096},  /* Media Select Tape (Google TV SETTINGS) */
        {"acexit", 0x204},      /* AC Exit */
        {"acvoice", 0x0cf},     /* Voice Command */
        {"acpanel", 0x2a2},     /* AC Desktop Show All Applications */
        {"select", 0x041}, {"ok", 0x041},   /* Menu Pick: DPAD_CENTER */
        /* Power. HAL's system-control collection (report 4) carries only
           System Sleep (0x01/0x82), not System Wake Up (0x01/0x83), so
           waking uses AC Home: any key press over Bluetooth wakes an
           Android TV box, and Home is harmless when it is already on. */
        {"tvwake", 0x223},                  /* AC Home: wake */
        {"tvsleep", 0x032}, {"sleep", 0x032},   /* Sleep: KEY_SLEEP, discrete standby */
        {"tvpower", 0x030}, {"power", 0x030},   /* Power: KEY_POWER, toggles */
        {"playpause", 0x0cd},
        {"stop", 0x0b7}, {"mediastop", 0x0b7},
        {"nexttrack", 0x0b5}, {"next", 0x0b5},
        {"previoustrack", 0x0b6}, {"previous", 0x0b6},
        {"fastforward", 0x0b3},
        {"rewind", 0x0b4},
        {"channelup", 0x09c},
        {"channeldown", 0x09d},
        {"mute", 0x0e2},
        {"volumeup", 0x0e9},
        {"volumedown", 0x0ea},
    };
    size_t i;
    if (!key || !key[0]) return -1;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strcmp(key, keys[i].name) == 0) return keys[i].usage;
    }
    if (strncmp(key, "consumer", 8) == 0) {
        const char *hex = key + 8;
        char *end = NULL;
        long usage;
        if (hex[0] == '0' && hex[1] == 'x') hex += 2;
        if (!hex[0] || strlen(hex) > 3) return -1;
        usage = strtol(hex, &end, 16);
        if (end && !*end && usage >= 0x001 && usage <= 0x2ff) return (int)usage;
    }
    return -1;
}

static int bt_keyboard_report_hex(const char *input, char *press, size_t presslen, char *release, size_t releaselen, char *err, size_t errlen) {
    char norm[80], key[80];
    const char *p = input;
    size_t n = 0;
    unsigned int mod = 0;
    int usage;

    if (!input || !input[0]) {
        snprintf(err, errlen, "missing Bluetooth HID command");
        return -1;
    }
    if (bt_hex_payload_from_input(input, press, presslen)) {
        release[0] = 0;
        return 0;
    }
    while (*p && n + 1 < sizeof(norm)) {
        if (isalnum((unsigned char)*p)) norm[n++] = (char)tolower((unsigned char)*p);
        p++;
    }
    norm[n] = 0;
    copy_text(key, sizeof(key), norm);
    while (key[0]) {
        if (strncmp(key, "control", 7) == 0) {
            mod |= 0x01;
            memmove(key, key + 7, strlen(key + 7) + 1);
        } else if (strncmp(key, "ctrl", 4) == 0) {
            mod |= 0x01;
            memmove(key, key + 4, strlen(key + 4) + 1);
        } else if (strncmp(key, "shift", 5) == 0) {
            mod |= 0x02;
            memmove(key, key + 5, strlen(key + 5) + 1);
        } else if (strncmp(key, "altgr", 5) == 0) {
            mod |= 0x40;
            memmove(key, key + 5, strlen(key + 5) + 1);
        } else if (strncmp(key, "alt", 3) == 0) {
            mod |= 0x04;
            memmove(key, key + 3, strlen(key + 3) + 1);
        } else if (strncmp(key, "windows", 7) == 0) {
            mod |= 0x08;
            memmove(key, key + 7, strlen(key + 7) + 1);
        } else if (strncmp(key, "win", 3) == 0) {
            mod |= 0x08;
            memmove(key, key + 3, strlen(key + 3) + 1);
        } else if (strncmp(key, "cmd", 3) == 0 || strncmp(key, "meta", 4) == 0) {
            mod |= 0x08;
            memmove(key, key + (key[0] == 'm' ? 4 : 3), strlen(key + (key[0] == 'm' ? 4 : 3)) + 1);
        } else {
            break;
        }
    }
    usage = bt_consumer_usage(key);
    if (usage > 0) {
        if (mod) {
            snprintf(err, errlen, "TV and media keys take no modifiers: %s", input);
            return -1;
        }
        /*
         * Consumer Control report ID 3: A1 (HID DATA input) + 03 + two
         * 16-bit usages = 6 bytes.  The descriptor's second usage field is
         * zero (one key at a time).  Do not add padding: the report is
         * exactly 4 payload bytes after the report ID.  The usage decides
         * nothing here: Menu (0x040) is a Consumer key as much as Home
         * (0x223) is.
         */
        snprintf(press, presslen, "A103%02X%02X0000",
            usage & 0xff, (usage >> 8) & 0xff);
        snprintf(release, releaselen, "A10300000000");
        return 0;
    }
    usage = bt_key_usage(key);
    if (usage < 0) {
        snprintf(err, errlen, "unsupported Bluetooth keyboard command: %s", input);
        return -1;
    }
    /* Keyboard report ID 1: A1 + 01 + modifier + reserved + 6 keys. */
    snprintf(press, presslen, "A101%02X00%02X0000000000", mod & 0xff, usage & 0xff);
    snprintf(release, releaselen, "A1010000000000000000");
    return 0;
}

static int bt_sequence_add_code(const char *input, char **seq, size_t *seq_len, size_t *seq_cap, int *keys, char *err, size_t errlen) {
    char code[128], press[96], release[32];
    char *clean;
    copy_text(code, sizeof(code), input);
    clean = trim_in_place(code);
    while (*clean && clean[strlen(clean) - 1] == '\r') clean[strlen(clean) - 1] = 0;
    if (!clean[0]) return 0;
    if (bt_keyboard_report_hex(clean, press, sizeof(press), release, sizeof(release), err, errlen) != 0) {
        return -1;
    }
    /* Keep press and release on one sequence line. The HAL sequencer uses
       '|' for the short intra-key release delay, then newline for the gap
       before the next key. */
    if (append_text(seq, seq_len, seq_cap, press, 0) != 0 ||
        (release[0] && (append_text(seq, seq_len, seq_cap, "|", 0) != 0 ||
        append_text(seq, seq_len, seq_cap, release, 0) != 0)) ||
        append_text(seq, seq_len, seq_cap, "\n", 0) != 0) {
        snprintf(err, errlen, "not enough memory for Bluetooth report sequence");
        return -1;
    }
    if (keys) (*keys)++;
    return 0;
}

static int bthid_status_runtime_alive(const char *raw) {
    int pid;
    if (!raw || !json_bool(raw, "runtime", 0)) return 0;
    pid = json_int(raw, "pid", 0);
    if (pid <= 0) {
        char ps[256];
        return run_cmd("ps | grep '[c]odex_bthid_keyboard'", ps, sizeof(ps)) == 0 && ps[0] != 0;
    }
    if (kill((pid_t)pid, 0) == 0) return 1;
    return errno == EPERM;
}

static void write_bthid_missing_status(FILE *f, const char *state, const char *message, int sent, int skipped) {
    fputs("{\"ok\":true,\"runtime\":false,\"state\":", f);
    json_write_string(f, state ? state : "missing");
    fputs(",\"target\":\"\",\"sent\":", f);
    fprintf(f, "%d", sent);
    fputs(",\"skipped\":", f);
    fprintf(f, "%d", skipped);
    fputs(",\"error\":", f);
    json_write_string(f, message ? message : "Bluetooth FIFO runtime is not running");
    fputs("}\n", f);
}

static int write_bt_text_fifo(const char *text, char *err, size_t errlen) {
    int fd, idle_waits = 0, max_idle_waits;
    size_t len, off = 0;
    char status[1024], state[48], target[64];
    if (!text || !text[0]) {
        snprintf(err, errlen, "missing Bluetooth text");
        return -1;
    }
    len = strlen(text);
    if (len > MAX_BT_SEQUENCE_BODY) {
        snprintf(err, errlen, "Bluetooth text is too large");
        return -1;
    }
    status[0] = 0;
    state[0] = 0;
    target[0] = 0;
    if (read_text(BT_TEXT_STATUS, status, sizeof(status)) <= 0 ||
        !bthid_status_runtime_alive(status)) {
        snprintf(err, errlen, "Bluetooth text runtime is not running");
        return -1;
    }
    json_string(status, "state", state, sizeof(state));
    json_string(status, "target", target, sizeof(target));
    if (strcmp(state, "listening") != 0 || !safe_bt_addr(target) ||
        !bt_connection_authenticated(target, NULL, 0)) {
        snprintf(err, errlen, "no live Bluetooth HID connection; reconnect the paired target first");
        return -1;
    }
    fd = open(BT_TEXT_FIFO, O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        char status[512];
        if (read_text(BT_TEXT_STATUS, status, sizeof(status)) > 0 && strstr(status, "\"runtime\":true")) {
            if (!bthid_status_runtime_alive(status)) {
                snprintf(err, errlen, "Bluetooth text runtime status is stale; restart bthid_keyboard");
            } else if (strstr(status, "\"state\":\"no_target\"")) {
                snprintf(err, errlen, "Bluetooth text runtime is waiting for a paired target");
            } else {
                snprintf(err, errlen, "Bluetooth text runtime is not ready for FIFO writes");
            }
        } else {
            snprintf(err, errlen, "Bluetooth text FIFO is not available; start bthid_keyboard first");
        }
        return -1;
    }
    max_idle_waits = 600 + (int)(len / 16);
    if (max_idle_waits > 6000) max_idle_waits = 6000;
    while (off < len) {
        ssize_t n = write(fd, text + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            idle_waits = 0;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            fd_set wfds;
            struct timeval tv;
            if (idle_waits++ >= max_idle_waits) {
                snprintf(err, errlen, "Bluetooth FIFO write timed out after %lu/%lu bytes; target may be disconnected or busy",
                    (unsigned long)off, (unsigned long)len);
                close(fd);
                return -1;
            }
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            tv.tv_sec = 0;
            tv.tv_usec = 10000;
            select(fd + 1, NULL, &wfds, NULL, &tv);
            continue;
        }
        snprintf(err, errlen, "Bluetooth FIFO write failed at byte %lu: %s", (unsigned long)off, strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static void append_run_status(char *out, size_t outlen, const char *text) {
    size_t used;
    if (!out || !outlen || !text || !text[0]) return;
    used = strlen(out);
    if (used + 2 >= outlen) return;
    snprintf(out + used, outlen - used, "%s%s", used ? "\n" : "", text);
}

static int flush_bt_saved_sequence(const char *type, const char *bdaddr, char **seq, size_t *seq_len, size_t *seq_cap, int *chunk_keys, int gap_ms, int *total_keys, char *out, size_t outlen) {
    char params[256], reply[2048], note[256];
    char *jt = NULL, *ja = NULL;
    int rc;
    if (!seq || !*seq || !seq_len || *seq_len == 0 || !chunk_keys || *chunk_keys <= 0) return 0;
    jt = json_escape_alloc(type);
    ja = json_escape_alloc(bdaddr);
    if (!jt || !ja) {
        free(jt); free(ja);
        append_run_status(out, outlen, "not enough memory to send Bluetooth key sequence");
        return -1;
    }
    snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
    free(jt);
    free(ja);
    reply[0] = 0;
    rc = run_hal_json_binary_sequence("bthid.report", params, *seq, 8, gap_ms, reply, sizeof(reply));
    if (rc != 0 || !bt_native_reply_ok(reply)) {
        snprintf(note, sizeof(note), "key sequence rejected after %d keys (native code %d): %s",
            total_keys ? *total_keys : 0, bt_native_code(reply), reply[0] ? reply : "no response");
        append_run_status(out, outlen, note);
        free(*seq);
        *seq = NULL;
        *seq_len = 0;
        *seq_cap = 0;
        *chunk_keys = 0;
        return -1;
    }
    if (total_keys) *total_keys += *chunk_keys;
    snprintf(note, sizeof(note), "sent %d key%s", *chunk_keys, *chunk_keys == 1 ? "" : "s");
    append_run_status(out, outlen, note);
    free(*seq);
    *seq = NULL;
    *seq_len = 0;
    *seq_cap = 0;
    *chunk_keys = 0;
    return 0;
}

static void bt_sleep_ms(int ms) {
    struct timespec req, rem;
    if (ms <= 0) return;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
}

/* After a fresh BT reconnect, codex_bthid_keyboard may still be in its 1-2 s
   poll sleep before switching /tmp/bthid_status from no_target to listening.
   Wait briefly when the runtime is alive and the link is already authenticated. */
static void wait_for_bt_text_fifo_ready(const char *bdaddr) {
    char status[1024], state[48], target[64];
    int attempt;
    for (attempt = 0; attempt < 10; attempt++) {
        status[0] = 0;
        state[0] = 0;
        target[0] = 0;
        if (read_text(BT_TEXT_STATUS, status, sizeof(status)) <= 0 ||
            !bthid_status_runtime_alive(status)) {
            return;
        }
        json_string(status, "state", state, sizeof(state));
        json_string(status, "target", target, sizeof(target));
        if (strcmp(state, "listening") == 0 && safe_bt_addr(target) &&
            (!bdaddr || !bdaddr[0] || strcasecmp(target, bdaddr) == 0)) {
            return;
        }
        bt_sleep_ms(250);
    }
}

static int run_bt_saved_script(const char *type, const char *bdaddr, const char *script, int gap_ms, char *out, size_t outlen) {
    char *copy, *line, *save;
    char *seq = NULL;
    size_t seq_len = 0, seq_cap = 0, script_len;
    int chunk_keys = 0, total_keys = 0, text_bytes = 0, waits = 0;
    char err[256], note[256];
    if (out && outlen) out[0] = 0;
    if (!bt_type_allowed(type) || !safe_bt_addr(bdaddr)) {
        snprintf(out, outlen, "saved Bluetooth device has an invalid keyboard type or address");
        return -1;
    }
    if (!safe_bt_script_text(script)) {
        snprintf(out, outlen, "saved Bluetooth script is empty or contains unsupported control characters");
        return -1;
    }
    if (gap_ms < 15) gap_ms = 35;
    if (gap_ms > 5000) gap_ms = 5000;
    if (!bt_connection_authenticated(bdaddr, NULL, 0)) {
        snprintf(out, outlen, "saved Bluetooth target has no authenticated encrypted connection");
        return -1;
    }
    save_bthid_profile(type);
    save_bthid_target(type, bdaddr);
    script_len = strlen(script);
    copy = (char *)malloc(script_len + 1);
    if (!copy) {
        snprintf(out, outlen, "not enough memory to run Bluetooth script");
        return -1;
    }
    memcpy(copy, script, script_len + 1);
    line = strtok_r(copy, "\n", &save);
    while (line) {
        char *clean = trim_in_place(line);
        char *arg = clean;
        while (*clean && clean[strlen(clean) - 1] == '\r') clean[strlen(clean) - 1] = 0;
        if (!clean[0] || clean[0] == '#') {
            line = strtok_r(NULL, "\n", &save);
            continue;
        }
        while (*arg && !isspace((unsigned char)*arg)) arg++;
        if (*arg) {
            *arg++ = 0;
            while (*arg == ' ' || *arg == '\t') arg++;
        }
        if (strcasecmp(clean, "WAIT") == 0 || strcasecmp(clean, "SLEEP") == 0) {
            int ms = atoi(arg);
            if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, &total_keys, out, outlen) != 0) {
                free(copy);
                return -1;
            }
            if (ms < 0) ms = 0;
            if (ms > 60000) ms = 60000;
            bt_sleep_ms(ms);
            waits++;
        } else if (strcasecmp(clean, "TEXT") == 0 || strcasecmp(clean, "TYPE") == 0) {
            size_t chars = strlen(arg);
            int settle_ms;
            if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, &total_keys, out, outlen) != 0) {
                free(copy);
                return -1;
            }
            if (!chars) {
                snprintf(out, outlen, "TEXT step needs text after the command");
                free(copy);
                return -1;
            }
            wait_for_bt_text_fifo_ready(bdaddr);
            if (write_bt_text_fifo(arg, err, sizeof(err)) != 0) {
                snprintf(out, outlen, "Bluetooth text helper failed: %s", err);
                free(copy);
                return -1;
            }
            text_bytes += (int)chars;
            settle_ms = 100 + (int)chars * (gap_ms + 5);
            if (settle_ms > 120000) settle_ms = 120000;
            bt_sleep_ms(settle_ms);
            snprintf(note, sizeof(note), "typed %lu text byte%s", (unsigned long)chars, chars == 1 ? "" : "s");
            append_run_status(out, outlen, note);
        } else {
            const char *key = clean;
            if (strcasecmp(clean, "KEY") == 0 || strcasecmp(clean, "SEND") == 0 ||
                strcasecmp(clean, "PRESS") == 0 || strcasecmp(clean, "COMBO") == 0 ||
                strcasecmp(clean, "HOTKEY") == 0) {
                key = arg;
            }
            if (!key || !key[0] || bt_sequence_add_code(key, &seq, &seq_len, &seq_cap, &chunk_keys, err, sizeof(err)) != 0) {
                snprintf(out, outlen, "%s", err[0] ? err : "unsupported Bluetooth keyboard script line");
                free(seq);
                free(copy);
                return -1;
            }
            if (chunk_keys >= 64 || seq_len > 12000) {
                if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, &total_keys, out, outlen) != 0) {
                    free(copy);
                    return -1;
                }
            }
        }
        line = strtok_r(NULL, "\n", &save);
    }
    if (flush_bt_saved_sequence(type, bdaddr, &seq, &seq_len, &seq_cap, &chunk_keys, gap_ms, &total_keys, out, outlen) != 0) {
        free(copy);
        return -1;
    }
    snprintf(note, sizeof(note), "script complete: %d key%s, %d text byte%s, %d wait%s",
        total_keys, total_keys == 1 ? "" : "s",
        text_bytes, text_bytes == 1 ? "" : "s",
        waits, waits == 1 ? "" : "s");
    append_run_status(out, outlen, note);
    free(copy);
    return 0;
}

static void render_bluetooth_text_json(int fd, const struct request *req) {
    char text[MAX_BT_SEQUENCE_BODY], err[256];
    FILE *f;
    form_value(req->body, "text", text, sizeof(text));
    if (write_bt_text_fifo(text, err, sizeof(err)) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":", f); json_write_string(f, err);
        fputs("}\n", f);
        fclose(f);
        return;
    }
    f = send_json_start(fd, "200 OK");
    if (!f) return;
    fputs("{\"ok\":true,\"path\":\"/api/bt-text\",\"bytes\":", f);
    fprintf(f, "%lu", (unsigned long)strlen(text));
    fputs("}\n", f);
    fclose(f);
}

static void render_bluetooth_text_status_json(int fd) {
    char raw[1024];
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    if (read_text(BT_TEXT_STATUS, raw, sizeof(raw)) > 0 && raw[0] == '{') {
        if (bthid_status_runtime_alive(raw)) {
            fputs(raw, f);
            if (raw[strlen(raw) - 1] != '\n') fputc('\n', f);
        } else {
            write_bthid_missing_status(f, "stale", "Bluetooth FIFO runtime status is stale; restart bthid_keyboard",
                json_int(raw, "sent", 0), json_int(raw, "skipped", 0));
        }
    } else {
        write_bthid_missing_status(f, "missing", "Bluetooth FIFO runtime is not running", 0, 0);
    }
    fclose(f);
}

static void render_bluetooth_call_json(int fd, const struct request *req) {
    char action[32], type[40], bdaddr[32], pin[24], code[MAX_BT_SEQUENCE_BODY], name[64], timeout_text[24], gap_text[24];
    char params[768], reply[8192], profile_reply[2048], pair_agent_reply[2048], error[256], cmd[2048], esc_name[128], *jt = NULL, *ja = NULL, *jp = NULL;
    char detected_addr[32], connection_raw[2048], profile_probe_raw[2048];
    const char *cmd_name = NULL;
    int timeout, call_timeout, gap_ms, auto_detected_addr = 0, command_rc = 0;
    int connected = 0, native_code = -1, profile_settle_ms = 0;
    FILE *f;

    form_value(req->body, "action", action, sizeof(action));
    form_value(req->body, "type", type, sizeof(type));
    form_value(req->body, "bdaddr", bdaddr, sizeof(bdaddr));
    form_value(req->body, "pin", pin, sizeof(pin));
    form_value(req->body, "code", code, sizeof(code));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "timeout", timeout_text, sizeof(timeout_text));
    form_value(req->body, "gapMs", gap_text, sizeof(gap_text));
    chomp(action);
    chomp(type);
    chomp(bdaddr);
    chomp(pin);
    chomp(code);
    chomp(name);
    if (!type[0]) strcpy(type, "btkeyboard");
    if (!name[0]) strcpy(name, "Harmony Keyboard");
    log_bt_route("request", action, type, bdaddr, NULL);
    timeout = atoi(timeout_text);
    if (timeout < 1) timeout = 2;
    if (timeout > 20) timeout = 20;
    gap_ms = atoi(gap_text);
    if (gap_ms < 15) gap_ms = 35;
    if (gap_ms > 5000) gap_ms = 5000;
    params[0] = 0;
    error[0] = 0;
    detected_addr[0] = 0;
    connection_raw[0] = 0;
    profile_probe_raw[0] = 0;

    if (strcmp(action, "adapter_status") == 0) {
        reply[0] = 0;
        run_cmd_timed("echo '--- adapter ---'; hciconfig hci0 -a 2>&1; echo; echo '--- connections ---'; hcitool con 2>&1; echo; echo '--- bluez ---'; adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; else echo 'BlueZ adapter not found'; fi", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        connected = detect_connected_bt_addr(detected_addr, sizeof(detected_addr),
            connection_raw, sizeof(connection_raw));
        if (connected) {
            connected = bt_connection_authenticated(detected_addr,
                connection_raw, sizeof(connection_raw));
        }
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"adapter_status\",\"params\":\"\",\"connected\":", f);
        fputs(connected ? "true" : "false", f);
        if (connected) {
            fputs(",\"detectedAddress\":", f);
            json_write_string(f, detected_addr);
        }
        fputs(",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "pairing_on") == 0) {
        if (!safe_bt_name(name) || !bt_type_allowed(type)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"invalid Bluetooth display name or keyboard type\"}\n", f);
            fclose(f);
            return;
        }
        shell_escape_single(name, esc_name, sizeof(esc_name));
        snprintf(cmd, sizeof(cmd),
            "echo '--- preparing keyboard adapter ---'; "
            "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); "
            "if [ -n \"$adapter\" ]; then "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; "
            "fi; "
            "hciconfig hci0 up 2>&1; "
            "hciconfig hci0 name '%s' 2>&1; "
            "hciconfig hci0 class 0x002540 2>&1; "
            "hciconfig hci0 pscan 2>&1",
            esc_name);
        reply[0] = 0;
        command_rc = run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        ensure_bt_hid_control_runtime();
        snprintf(params, sizeof(params), "{\"type\":\"%s\"}", type);
        profile_reply[0] = 0;
        if (command_rc == 0) {
            command_rc = run_hal_json("bthid.connect", params, 4, profile_reply, sizeof(profile_reply));
        }
        native_code = bt_native_code(profile_reply);
        if (command_rc != 0 || native_code != 200) {
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Harmony could not register the selected Bluetooth HID profile before pairing\",\"profile\":", f);
            json_write_string(f, type);
            fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
            fputs(",\"responseRaw\":", f); json_write_string(f, profile_reply[0] ? profile_reply : reply);
            fputs("}\n", f);
            fclose(f);
            return;
        }
        pair_agent_reply[0] = 0;
        if (start_bt_pair_agent(type, pair_agent_reply,
                sizeof(pair_agent_reply)) != 0) {
            run_cmd_timed("hciconfig hci0 pscan 2>&1", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Local Bluetooth pairing helper could not start\",\"profile\":", f);
            json_write_string(f, type);
            fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
            fputs(",\"profileResponse\":", f); json_write_string(f, profile_reply);
            fputs(",\"responseRaw\":", f);
            json_write_string(f, pair_agent_reply[0] ? pair_agent_reply : "pairing helper exited during startup");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        usleep(750000);
        profile_settle_ms = 1750;
        profile_probe_raw[0] = 0;
        run_cmd_timed("hcitool con 2>&1", profile_probe_raw, sizeof(profile_probe_raw), BT_CMD_TIMEOUT_MS);
        save_bthid_profile(type);
        snprintf(cmd, sizeof(cmd),
            "echo '--- enabling keyboard pairing mode ---'; "
            "hciconfig hci0 name '%s' 2>&1; "
            "adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); "
            "if [ -n \"$adapter\" ]; then "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Pairable variant:boolean:true 2>&1; "
            "dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:true 2>&1; "
            "fi; "
            "hciconfig hci0 piscan 2>&1; "
            "echo; echo '--- adapter ---'; hciconfig hci0 -a 2>&1; "
            "echo; echo '--- bluez ---'; if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; fi",
            esc_name);
        reply[0] = 0;
        command_rc = run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        if (command_rc != 0) {
            stop_bt_pair_agent();
            run_cmd_timed("hciconfig hci0 pscan 2>&1", profile_probe_raw,
                sizeof(profile_probe_raw), BT_CMD_TIMEOUT_MS);
            f = send_json_start(fd, "502 Bad Gateway");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Bluetooth adapter could not enter pairing mode\",\"responseRaw\":", f);
            json_write_string(f, reply[0] ? reply : "no response");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"pairing_on\",\"params\":", f); json_write_string(f, name);
        fputs(",\"profile\":", f); json_write_string(f, type);
        fputs(",\"profileRegistered\":true,\"profileSettled\":true,\"profileSettleMs\":", f);
        fprintf(f, "%d", profile_settle_ms);
        fputs(",\"pairAgent\":true,\"connected\":false,\"profileResponse\":", f);
        json_write_string(f, profile_reply);
        fputs(",\"pairAgentResponse\":", f);
        json_write_string(f, pair_agent_reply[0] ? pair_agent_reply : "local pairing helper running");
        fputs(",\"profileProbeRaw\":", f);
        json_write_string(f, profile_probe_raw[0] ? profile_probe_raw : "Connections:\n");
        fputs(",\"responseRaw\":", f); json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "pairing_off") == 0) {
        stop_bt_pair_agent();
        reply[0] = 0;
        run_cmd_timed("echo '--- disabling discoverable mode ---'; adapter=$(dbus-send --system --print-reply --dest=org.bluez / org.bluez.Manager.DefaultAdapter 2>/dev/null | sed -n 's/.*object path \"\\(.*\\)\".*/\\1/p'); if [ -n \"$adapter\" ]; then dbus-send --system --dest=org.bluez \"$adapter\" org.bluez.Adapter.SetProperty string:Discoverable variant:boolean:false 2>&1; fi; hciconfig hci0 pscan 2>&1; echo; echo '--- adapter ---'; hciconfig hci0 -a 2>&1; echo; echo '--- bluez ---'; if [ -n \"$adapter\" ]; then dbus-send --system --print-reply --dest=org.bluez \"$adapter\" org.bluez.Adapter.GetProperties 2>&1; fi", reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"pairing_off\",\"params\":\"\",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else if (strcmp(action, "scan") == 0) {
        cmd_name = "bt.lediscovery";
        snprintf(params, sizeof(params), "{\"timeout\":%d}", timeout);
        call_timeout = timeout + 3;
    } else if (strcmp(action, "classic_scan") == 0) {
        reply[0] = 0;
        run_cmd_timed("hcitool scan 2>&1", reply, sizeof(reply), BT_SCAN_TIMEOUT_MS);
        f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"action\":", f); json_write_string(f, action);
        fputs(",\"cmd\":\"hcitool scan\",\"params\":\"\",\"responseRaw\":", f);
        json_write_string(f, reply[0] ? reply : "no response");
        fputs("}\n", f);
        fclose(f);
        return;
    } else {
        if (!bt_type_allowed(type)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"unsupported Bluetooth HID type\"}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "status") == 0) {
            if (bdaddr[0] && !safe_bt_addr(bdaddr)) {
                f = send_json_start(fd, "400 Bad Request");
                if (!f) return;
                fputs("{\"ok\":false,\"error\":\"invalid Bluetooth address\"}\n", f);
                fclose(f);
                return;
            }
            if (bdaddr[0]) {
                connected = bt_connection_authenticated(bdaddr,
                    connection_raw, sizeof(connection_raw));
            } else {
                int detected = detect_connected_bt_addr(
                    detected_addr, sizeof(detected_addr), connection_raw, sizeof(connection_raw));
                connected = detected && bt_connection_authenticated(detected_addr,
                    connection_raw, sizeof(connection_raw));
                if (detected) {
                    copy_text(bdaddr, sizeof(bdaddr), detected_addr);
                    auto_detected_addr = 1;
                }
            }
            f = send_json_start(fd, "200 OK");
            if (!f) return;
            fputs("{\"ok\":true,\"action\":\"status\",\"cmd\":\"hcitool con\",\"connected\":", f);
            fputs(connected ? "true" : "false", f);
            if (connected && bdaddr[0]) {
                fputs(",\"detectedAddress\":", f);
                json_write_string(f, bdaddr);
            }
            fputs(",\"responseRaw\":", f);
            json_write_string(f, connection_raw[0] ? connection_raw : "Connections:\n");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        if (!bdaddr[0] && (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0 || strcmp(action, "disconnect") == 0)) {
            auto_detected_addr = detect_connected_bt_addr(detected_addr, sizeof(detected_addr), connection_raw, sizeof(connection_raw));
            if (auto_detected_addr) copy_text(bdaddr, sizeof(bdaddr), detected_addr);
        }
        if (!bdaddr[0] && (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"no connected Bluetooth target found; pair the target, click Adapter Status, or enter the paired target address\"}\n", f);
            fclose(f);
            return;
        }
        if (!safe_bt_addr(bdaddr) || !safe_bt_pin(pin)) {
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"invalid Bluetooth address or PIN\"}\n", f);
            fclose(f);
            return;
        }
        if ((strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) &&
            !bt_connection_authenticated(bdaddr, connection_raw, sizeof(connection_raw))) {
            f = send_json_start(fd, "409 Conflict");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"Bluetooth target is not on an authenticated encrypted HID link; no report was sent\",\"connected\":false,\"responseRaw\":", f);
            json_write_string(f, connection_raw[0] ? connection_raw : "Connections:\n");
            fputs("}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "connect") == 0) {
            ensure_bt_hid_control_runtime();
            load_bt_link_key(bdaddr);
            if (bt_connection_active(bdaddr, connection_raw,
                    sizeof(connection_raw)) &&
                !bt_connection_authenticated(bdaddr, connection_raw,
                    sizeof(connection_raw))) {
                snprintf(cmd, sizeof(cmd), "hcitool dc '%s' 2>&1", bdaddr);
                run_cmd_timed(cmd, reply, sizeof(reply), BT_CMD_TIMEOUT_MS);
                usleep(500000);
            }
        }
        jt = json_escape_alloc(type);
        ja = json_escape_alloc(bdaddr);
        jp = json_escape_alloc(pin);
        if (!jt || !ja || !jp) {
            free(jt); free(ja); free(jp);
            f = send_json_start(fd, "500 Internal Server Error");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"not enough memory for Bluetooth command\"}\n", f);
            fclose(f);
            return;
        }
        if (strcmp(action, "connect") == 0) {
            cmd_name = "bthid.connect";
            if (pin[0]) snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s,\"pin\":%s}", jt, ja, jp);
            else snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        } else if (strcmp(action, "disconnect") == 0) {
            cmd_name = "bthid.disconnect";
            snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        } else if (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) {
            cmd_name = "bthid.report";
            snprintf(params, sizeof(params), "{\"type\":%s,\"bdaddr\":%s}", jt, ja);
        }
        free(jt); free(ja); free(jp);
        call_timeout = 8;
    }

    if (!cmd_name) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"unknown Bluetooth action\"}\n", f);
        fclose(f);
        return;
    }

    reply[0] = 0;
    if (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0) {
        char *seq = NULL, *line, *save;
        size_t seq_len = 0, seq_cap = 0;
        int sent_keys = 0;
        char report_err[160];
        if (strcmp(action, "report") == 0) {
            if (bt_sequence_add_code(code, &seq, &seq_len, &seq_cap, &sent_keys, report_err, sizeof(report_err)) != 0) {
                free(seq);
                f = send_json_start(fd, "400 Bad Request");
                if (!f) return;
                fputs("{\"ok\":false,\"error\":", f); json_write_string(f, report_err);
                fputs("}\n", f);
                fclose(f);
                return;
            }
        } else {
            line = strtok_r(code, "\n", &save);
            while (line) {
                if (bt_sequence_add_code(line, &seq, &seq_len, &seq_cap, &sent_keys, report_err, sizeof(report_err)) != 0) {
                    free(seq);
                    f = send_json_start(fd, "400 Bad Request");
                    if (!f) return;
                    fputs("{\"ok\":false,\"error\":", f); json_write_string(f, report_err);
                    fputs("}\n", f);
                    fclose(f);
                    return;
                }
                line = strtok_r(NULL, "\n", &save);
            }
        }
        if (!seq || sent_keys <= 0) {
            free(seq);
            f = send_json_start(fd, "400 Bad Request");
            if (!f) return;
            fputs("{\"ok\":false,\"error\":\"no Bluetooth keyboard reports to send\"}\n", f);
            fclose(f);
            return;
        }
        command_rc = run_hal_json_binary_sequence(cmd_name, params, seq, call_timeout, gap_ms, reply, sizeof(reply));
        free(seq);
        {
            size_t used = strlen(reply);
            snprintf(reply + used, sizeof(reply) - used, "\nkeys=%d gapMs=%d", sent_keys, gap_ms);
        }
    } else {
        command_rc = run_hal_json(cmd_name, params, call_timeout, reply, sizeof(reply));
    }
    native_code = bt_native_code(reply);
    if (command_rc == RUN_CMD_TIMED_OUT) {
        /* The radio or hal never answered. Say so instead of reporting a
           generic failure, and never let the wait run on (#288). */
        command_rc = -1;
        snprintf(error, sizeof(error),
            "%s did not answer within its time limit; the Bluetooth command was abandoned", cmd_name);
        append_reply_note(reply, sizeof(reply), "timed out: the command was killed, the hub is still serving");
        log_bt_route("timeout", action, type, bdaddr, cmd_name);
    } else if (command_rc == 0 && native_code != 200) {
        command_rc = -1;
        snprintf(error, sizeof(error), "Harmony HAL rejected %s (native code %d)", cmd_name, native_code);
    }
    log_bt_route("hal_reply", action, type, bdaddr, reply);
    if (command_rc == 0 && strcmp(action, "connect") == 0) {
        connected = wait_for_bt_connection(bdaddr, call_timeout, connection_raw, sizeof(connection_raw));
        if (!connected) {
            command_rc = -1;
            snprintf(error, sizeof(error),
                "Harmony accepted the connect request but no stable Bluetooth HID link formed");
            append_reply_note(reply, sizeof(reply),
                "connection verification failed: hcitool never showed a stable target link");
        } else {
            save_bthid_profile(type);
            save_bthid_target(type, bdaddr);
        }
    } else if (command_rc == 0 &&
        (strcmp(action, "report") == 0 || strcmp(action, "reportseq") == 0)) {
        connected = bt_connection_authenticated(bdaddr, connection_raw,
            sizeof(connection_raw));
        save_bthid_profile(type);
        save_bthid_target(type, bdaddr);
    } else if (strcmp(action, "disconnect") == 0) {
        connected = bt_connection_active(bdaddr, connection_raw, sizeof(connection_raw));
        if (command_rc == 0 && connected) {
            command_rc = -1;
            snprintf(error, sizeof(error), "Harmony accepted disconnect but the Bluetooth link is still active");
        } else if (command_rc == 0) {
            unlink(BT_TARGET_FILE);
        }
    }
    if (command_rc != 0 && !error[0]) {
        snprintf(error, sizeof(error), "%s failed before Harmony returned a valid success response", cmd_name);
    }
    /* The link state after the call, so a report that went out and then lost
       the link (the Fire TV's "disconnecting the keyboard") is visible. */
    log_bt_route(connected ? "link_up" : "link_down", action, type, bdaddr, connection_raw);
    f = send_json_start(fd, command_rc == 0 ? "200 OK" :
        (strcmp(action, "connect") == 0 ? "409 Conflict" : "502 Bad Gateway"));
    if (!f) return;
    fputs("{\"ok\":", f); fputs(command_rc == 0 ? "true" : "false", f);
    fputs(",\"action\":", f); json_write_string(f, action);
    fputs(",\"cmd\":", f); json_write_string(f, cmd_name);
    fputs(",\"params\":", f); json_write_string(f, params);
    fputs(",\"exitCode\":", f); fprintf(f, "%d", command_rc);
    fputs(",\"nativeCode\":", f); fprintf(f, "%d", native_code);
    fputs(",\"connected\":", f); fputs(connected ? "true" : "false", f);
    if (error[0]) {
        fputs(",\"error\":", f);
        json_write_string(f, error);
    }
    fputs(",\"responseRaw\":", f); json_write_string(f, reply[0] ? reply : "no response");
    if (auto_detected_addr) {
        fputs(",\"detectedAddress\":", f); json_write_string(f, detected_addr);
        fputs(",\"connectionRaw\":", f); json_write_string(f, connection_raw);
    } else if (connection_raw[0]) {
        fputs(",\"connectionRaw\":", f); json_write_string(f, connection_raw);
    }
    fputs("}\n", f);
    fclose(f);
}

static void render_ir_test_learned_json(int fd, const struct request *req) {
    char device_id[64], name[128], mode[32], protocol[32], nec[64], keycode[512], raw[2048];
    char temp_name[128], add_msg[512], cleanup_msg[512], reply[4096], run_id[128];
    int add_rc, cleanup_rc = -1;
    FILE *f;

    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "mode", mode, sizeof(mode));
    form_value(req->body, "protocol", protocol, sizeof(protocol));
    form_value(req->body, "nec", nec, sizeof(nec));
    form_value(req->body, "keycode", keycode, sizeof(keycode));
    form_value(req->body, "raw", raw, sizeof(raw));
    if (!mode[0]) strcpy(mode, "auto");
    if (!protocol[0]) strcpy(protocol, "2");
    if (!safe_label(device_id)) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"choose a device before testing\"}\n", f);
        fclose(f);
        return;
    }
    if (!raw[0] && !keycode[0] && !nec[0]) {
        f = send_json_start(fd, "400 Bad Request");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"learn or enter a signal before testing\"}\n", f);
        fclose(f);
        return;
    }
    snprintf(temp_name, sizeof(temp_name), "Signal Test %ld %d", (long)time(NULL), (int)(getpid() % 10000));
    add_rc = add_ir_command(device_id, temp_name, mode, protocol, nec, keycode, raw, add_msg, sizeof(add_msg));
    reply[0] = 0;
    if (add_rc == 0) {
        snprintf(run_id, sizeof(run_id), "learn_%ld_%d", (long)time(NULL), (int)(getpid() % 10000));
        usleep(800000);
        send_ir_command_action_ex(device_id, temp_name, "api-learn-test", run_id, reply, sizeof(reply));
        cleanup_rc = delete_ir_command(device_id, temp_name, cleanup_msg, sizeof(cleanup_msg));
    } else {
        cleanup_msg[0] = 0;
    }
    f = send_json_start(fd, add_rc == 0 ? "200 OK" : "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":", f); fputs(add_rc == 0 ? "true" : "false", f);
    fputs(",\"deviceId\":", f); json_write_string(f, device_id);
    fputs(",\"tempCommand\":", f); json_write_string(f, add_rc == 0 ? temp_name : "");
    fputs(",\"addMessage\":", f); json_write_string(f, add_msg);
    fputs(",\"reply\":", f); json_write_string(f, reply[0] ? reply : "");
    fputs(",\"cleanupOk\":", f); fputs(cleanup_rc == 0 ? "true" : "false", f);
    fputs(",\"cleanupMessage\":", f); json_write_string(f, cleanup_msg);
    fputs("}\n", f);
    fclose(f);
}

static void handle_ir_device(int fd, const struct request *req) {
    char device_id[64], name[128], manufacturer[128], model[128], type[80], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "manufacturer", manufacturer, sizeof(manufacturer));
    form_value(req->body, "model", model, sizeof(model));
    form_value(req->body, "type", type, sizeof(type));
    update_ir_device(device_id, name, manufacturer, model, type, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_ir_new_device(int fd, const struct request *req) {
    char name[128], manufacturer[128], model[128], type[80], msg[512];
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "manufacturer", manufacturer, sizeof(manufacturer));
    form_value(req->body, "model", model, sizeof(model));
    form_value(req->body, "type", type, sizeof(type));
    create_ir_device(name, manufacturer, model, type, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_ir_command(int fd, const struct request *req) {
    char device_id[64], name[128], mode[32], protocol[32], nec[64], keycode[512], raw[2048], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "mode", mode, sizeof(mode));
    form_value(req->body, "protocol", protocol, sizeof(protocol));
    form_value(req->body, "nec", nec, sizeof(nec));
    form_value(req->body, "keycode", keycode, sizeof(keycode));
    form_value(req->body, "raw", raw, sizeof(raw));
    if (!mode[0]) strcpy(mode, "auto");
    add_ir_command(device_id, name, mode, protocol, nec, keycode, raw, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_ir_update_command(int fd, const struct request *req) {
    char device_id[64], old_name[128], name[128], mode[32], protocol[32], nec[64], keycode[512], raw[2048], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "oldName", old_name, sizeof(old_name));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "mode", mode, sizeof(mode));
    form_value(req->body, "protocol", protocol, sizeof(protocol));
    form_value(req->body, "nec", nec, sizeof(nec));
    form_value(req->body, "keycode", keycode, sizeof(keycode));
    form_value(req->body, "raw", raw, sizeof(raw));
    if (!mode[0]) strcpy(mode, "keycode");
    if (update_ir_command(device_id, old_name, name, mode, protocol, nec, keycode, raw, msg, sizeof(msg)) == -2) {
        /* Home Assistant commands are owned by the integration: refuse so no
         * client can rewrite one as IR (the web app shows no editor). */
        render_message(fd, "400 Bad Request", msg);
    } else {
        render_page(fd, msg);
    }
}

static void handle_irdb_import(int fd, const struct request *req) {
    char device_id[64], msg[512];
    char *payload;
    if (req->body_truncated) {
        render_page(fd, "IRDB import payload was too large.");
        return;
    }
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    payload = (char *)malloc(MAX_REQUEST_BODY);
    if (!payload) {
        render_page(fd, "Not enough memory to receive IRDB import.");
        return;
    }
    form_value(req->body, "payload", payload, MAX_REQUEST_BODY);
    if (bulk_import_irdb_commands(device_id, payload, msg, sizeof(msg)) != 0) {
        render_page(fd, msg);
    } else {
        render_page(fd, msg);
    }
    free(payload);
}

static void render_irdb_import_json(int fd, const struct request *req) {
    char device_id[64], msg[512];
    char *payload;
    FILE *f;
    int rc;
    if (req->body_truncated) {
        f = send_json_start(fd, "413 Payload Too Large");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"IRDB import payload was too large\"}\n", f);
        fclose(f);
        return;
    }
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    payload = (char *)malloc(MAX_REQUEST_BODY);
    if (!payload) {
        f = send_json_start(fd, "500 Internal Server Error");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"not enough memory to receive IRDB import\"}\n", f);
        fclose(f);
        return;
    }
    form_value(req->body, "payload", payload, MAX_REQUEST_BODY);
    rc = bulk_import_irdb_commands(device_id, payload, msg, sizeof(msg));
    if (rc != 0) {
        f = send_json_start(fd, "400 Bad Request");
    } else {
        f = send_json_start(fd, "200 OK");
    }
    if (f) {
        fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
        fputs(",\"message\":", f); json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
    }
    free(payload);
}

static void handle_ir_capture(int fd, const struct request *req) {
    char reply[4096], msg[4608];
    (void)req;
    capture_ir_command_action(reply, sizeof(reply));
    snprintf(msg, sizeof(msg), "Capture result: %s", reply);
    render_page(fd, msg);
}

static void handle_ir_delete_device(int fd, const struct request *req) {
    char device_id[64], msg[512];
    int rc;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    rc = delete_ir_device(device_id, msg, sizeof(msg));
    if (rc == 0) {
        render_page(fd, msg);
    } else {
        render_message(fd,
            rc == DELETE_DEVICE_IN_USE ? "409 Conflict" :
            rc == DELETE_DEVICE_NOT_FOUND ? "404 Not Found" : "500 Internal Server Error",
            msg);
    }
}

static void handle_ir_delete_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    delete_ir_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_bt_device(int fd, const struct request *req) {
    char device_id[64], name[128], type[40], bdaddr[32], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "type", type, sizeof(type));
    form_value(req->body, "bdaddr", bdaddr, sizeof(bdaddr));
    if (!type[0]) strcpy(type, "btkeyboard");
    upsert_bt_device(device_id, name, type, bdaddr, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_bt_delete_device(int fd, const struct request *req) {
    char device_id[64], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    delete_bt_device(device_id, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_bt_command(int fd, const struct request *req) {
    char device_id[64], old_name[128], name[128], delay_text[24], msg[512];
    char *script;
    int delay_ms;
    if (req->body_truncated) {
        render_page(fd, "Bluetooth script was too large.");
        return;
    }
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "oldName", old_name, sizeof(old_name));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "delayMs", delay_text, sizeof(delay_text));
    script = (char *)malloc(MAX_BT_SCRIPT_LEN);
    if (!script) {
        render_page(fd, "Not enough memory to save Bluetooth command.");
        return;
    }
    form_value(req->body, "script", script, MAX_BT_SCRIPT_LEN);
    delay_ms = atoi(delay_text);
    upsert_bt_command(device_id, old_name, name, script, delay_ms, msg, sizeof(msg));
    render_page(fd, msg);
    free(script);
}

static void handle_bt_delete_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    delete_bt_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

static void handle_bt_send_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[1024];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    send_bt_saved_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

static void render_bt_saved_command_json(int fd, const struct request *req) {
    char device_id[64], command[128], msg[1024];
    int rc;
    FILE *f;
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    rc = send_bt_saved_command(device_id, command, msg, sizeof(msg));
    f = send_json_start(fd, rc == 0 ? "200 OK" : "400 Bad Request");
    if (!f) return;
    fputs("{\"ok\":", f); fputs(rc == 0 ? "true" : "false", f);
    fputs(",\"message\":", f); json_write_string(f, msg);
    fputs("}\n", f);
    fclose(f);
}

/* The saved Bluetooth devices marked "harmony" become Harmony devices: IP
   devices whose protocol posts to /api/bt-webhook on this hub, so a
   Harmony remote, the Touch and activities can use them like any other
   device. codexactivity (CommitBtDevices) owns them, separately from the
   Home Assistant devices. Each gets this fixed Android TV command set; the
   value is the key name bt_keyboard_report_hex() understands. Play and
   Pause both send Play/Pause, as Logitech's own Android TV devices do.
   Power is discrete (PowerFeature on/off, so the device can take an
   activity role): PowerOff sends Sleep, PowerOn wakes it with AC Home, and
   PowerToggle (Power) is there for a button, not for activities. */
static const struct {
    const char *name;
    const char *key;
} BT_HARMONY_COMMANDS[] = {
    {"PowerOn", "tvwake"}, {"PowerOff", "tvsleep"}, {"PowerToggle", "tvpower"},
    {"DirectionUp", "directionup"}, {"DirectionDown", "directiondown"},
    {"DirectionLeft", "directionleft"}, {"DirectionRight", "directionright"},
    {"Select", "select"}, {"Back", "tvback"}, {"Home", "tvhome"}, {"Menu", "tvmenu"},
    {"PlayPause", "playpause"}, {"Play", "playpause"}, {"Pause", "playpause"},
    {"Stop", "stop"}, {"NextTrack", "nexttrack"}, {"PreviousTrack", "previoustrack"},
    {"FastForward", "fastforward"}, {"Rewind", "rewind"},
    {"ChannelUp", "channelup"}, {"ChannelDown", "channeldown"},
    {"Mute", "mute"}, {"VolumeUp", "volumeup"}, {"VolumeDown", "volumedown"},
    {"0", "number0"}, {"1", "number1"}, {"2", "number2"}, {"3", "number3"},
    {"4", "number4"}, {"5", "number5"}, {"6", "number6"}, {"7", "number7"},
    {"8", "number8"}, {"9", "number9"},
};
#define BT_HARMONY_MODEL "Android TV keyboard"
#define BT_HARMONY_MAX_COMMANDS 128

/* Transliterate UTF-8 Latin letters (Latin-1 Supplement + Latin Extended-A)
   to ASCII so accented saved-command names become readable Harmony command
   names (e.g. "Déverrouiller" -> "Deverrouiller") instead of losing letters.
   NFD combining marks (U+0300..U+036F) are dropped; dashes map to '-'; other
   non-ASCII code points become spaces so words stay separated. */
static void bt_transliterate_utf8(const char *in, char *out, size_t outlen) {
    static const char *const LATIN1[64] = {
        "A","A","A","A","A","A","AE","C",  /* C0..C7 */
        "E","E","E","E","I","I","I","I",   /* C8..CF */
        "D","N","O","O","O","O","O"," ",   /* D0..D7 */
        "O","U","U","U","U","Y","TH","ss", /* D8..DF */
        "a","a","a","a","a","a","ae","c",  /* E0..E7 */
        "e","e","e","e","i","i","i","i",   /* E8..EF */
        "d","n","o","o","o","o","o"," ",   /* F0..F7 */
        "o","u","u","u","u","y","th","y",  /* F8..FF */
    };
    static const char *const LATIN_EXT_A[128] = {
        "A","a","A","a","A","a","C","c",   /* 100..107 */
        "C","c","C","c","C","c","D","d",   /* 108..10F */
        "D","d","E","e","E","e","E","e",   /* 110..117 */
        "E","e","E","e","G","g","G","g",   /* 118..11F */
        "G","g","G","g","H","h","H","h",   /* 120..127 */
        "I","i","I","i","I","i","I","i",   /* 128..12F */
        "I","i","IJ","ij","J","j","K","k", /* 130..137 */
        "k","L","l","L","l","L","l","L",   /* 138..13F */
        "l","L","l","N","n","N","n","N",   /* 140..147 */
        "n","n","N","n","O","o","O","o",   /* 148..14F */
        "O","o","OE","oe","R","r","R","r", /* 150..157 */
        "R","r","S","s","S","s","S","s",   /* 158..15F */
        "S","s","T","t","T","t","T","t",   /* 160..167 */
        "U","u","U","u","U","u","U","u",   /* 168..16F */
        "U","u","U","u","W","w","Y","y",   /* 170..177 */
        "Y","Z","z","Z","z","Z","z","s",   /* 178..17F */
    };
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    size_t w = 0;
    if (!out || outlen == 0) return;
    while (*p && w + 1 < outlen) {
        const char *rep = NULL;
        if (*p < 0x80) {
            out[w++] = (char)*p++;
            continue;
        }
        if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            unsigned int cp = ((unsigned int)(p[0] & 0x1f) << 6) | (unsigned int)(p[1] & 0x3f);
            p += 2;
            if (cp == 0x00a0) rep = " ";
            else if (cp >= 0x00c0 && cp <= 0x00ff) rep = LATIN1[cp - 0x00c0];
            else if (cp >= 0x0100 && cp <= 0x017f) rep = LATIN_EXT_A[cp - 0x0100];
            else if (cp >= 0x0300 && cp <= 0x036f) rep = "";
            else rep = " ";
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            unsigned int cp = ((unsigned int)(p[0] & 0x0f) << 12) |
                ((unsigned int)(p[1] & 0x3f) << 6) | (unsigned int)(p[2] & 0x3f);
            p += 3;
            if (cp >= 0x2010 && cp <= 0x2015) rep = "-";
            else rep = " ";
        } else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 &&
                   (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            p += 4;
            rep = " ";
        } else {
            p++;
            rep = " ";
        }
        while (*rep && w + 1 < outlen) out[w++] = *rep++;
    }
    out[w] = 0;
}

static int bt_harmony_name_publishable(const char *raw) {
    char trans[256];
    size_t i;
    bt_transliterate_utf8(raw, trans, sizeof(trans));
    for (i = 0; trans[i]; i++) {
        if (isalnum((unsigned char)trans[i])) return 1;
    }
    return 0;
}

static int bt_harmony_is_fixed_name(const char *name) {
    size_t i;
    for (i = 0; i < sizeof(BT_HARMONY_COMMANDS) / sizeof(BT_HARMONY_COMMANDS[0]); i++) {
        if (strcasecmp(BT_HARMONY_COMMANDS[i].name, name) == 0) return 1;
    }
    return 0;
}

static int bt_harmony_name_taken(const char *name, char (*used)[52], size_t used_count) {
    size_t i;
    for (i = 0; i < used_count; i++) {
        if (strcasecmp(used[i], name) == 0) return 1;
    }
    return 0;
}

static void bt_harmony_with_suffix(const char *base, const char *suffix, char *out, size_t outlen) {
    size_t slen = strlen(suffix);
    size_t max_base = slen < 48 ? 48 - slen : 0;
    size_t blen = strlen(base);
    if (blen > max_base) blen = max_base;
    while (blen > 0 && base[blen - 1] == ' ') blen--;
    if (blen + slen + 1 > outlen) {
        if (outlen > 0) out[0] = 0;
        return;
    }
    memcpy(out, base, blen);
    memcpy(out + blen, suffix, slen + 1);
}

/* Produce a unique Harmony command name matching ^[A-Za-z0-9][A-Za-z0-9 _.+-]*$
   with length <= 48, mirroring planBtHarmonyCommands() in bluetooth-model.js.
   Returns 0 on success, -1 if raw has no ASCII alphanumerics after transliteration. */
static int bt_harmony_resolve_name(const char *raw, char (*used)[52], size_t used_count, char *out, size_t outlen) {
    char trans[256], clean[256], base[52], cand[52], suffix[24];
    size_t i, w = 0, start = 0, len;
    int last_space = 0, n;
    bt_transliterate_utf8(raw, trans, sizeof(trans));
    for (i = 0; trans[i] && w + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)trans[i];
        if (isalnum(c) || c == '_' || c == '.' || c == '+' || c == '-') {
            clean[w++] = (char)c;
            last_space = 0;
        } else {
            if (!last_space) {
                clean[w++] = ' ';
                last_space = 1;
            }
        }
    }
    clean[w] = 0;
    while (clean[start] && !isalnum((unsigned char)clean[start])) start++;
    len = strlen(clean + start);
    while (len > 0 && clean[start + len - 1] == ' ') len--;
    if (len > 48) len = 48;
    while (len > 0 && clean[start + len - 1] == ' ') len--;
    if (len == 0) return -1;
    memcpy(base, clean + start, len);
    base[len] = 0;
    if (!bt_harmony_name_taken(base, used, used_count)) {
        copy_text(out, outlen, base);
        return 0;
    }
    if (bt_harmony_is_fixed_name(base)) {
        bt_harmony_with_suffix(base, " Saved", cand, sizeof(cand));
        if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
            copy_text(out, outlen, cand);
            return 0;
        }
        for (n = 2; n <= 99; n++) {
            snprintf(suffix, sizeof(suffix), " Saved %d", n);
            bt_harmony_with_suffix(base, suffix, cand, sizeof(cand));
            if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
                copy_text(out, outlen, cand);
                return 0;
            }
        }
        return -1;
    }
    for (n = 2; n <= 99; n++) {
        snprintf(suffix, sizeof(suffix), " %d", n);
        bt_harmony_with_suffix(base, suffix, cand, sizeof(cand));
        if (cand[0] && !bt_harmony_name_taken(cand, used, used_count)) {
            copy_text(out, outlen, cand);
            return 0;
        }
    }
    return -1;
}

/* Value for a saved Bluetooth script command: "saved" + lowercase hex of raw_name
   when <= 45 UTF-8 bytes (total <= 95 <= codexactivity's 96-byte value cap), else
   "savedh" + 16-hex FNV-1a-64 + 4-hex byte length (26 alphanumeric chars). */
static void bt_harmony_encode_saved_value(const char *raw_name, char *out, size_t outlen) {
    static const char HEX[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)(raw_name ? raw_name : "");
    size_t len = strlen((const char *)p), i;
    if (!out || outlen == 0) return;
    out[0] = 0;
    if (len == 0) return;
    if (len <= 45) {
        if (5 + len * 2 + 1 > outlen) return;
        memcpy(out, "saved", 5);
        for (i = 0; i < len; i++) {
            out[5 + i * 2] = HEX[(p[i] >> 4) & 0x0f];
            out[5 + i * 2 + 1] = HEX[p[i] & 0x0f];
        }
        out[5 + len * 2] = 0;
    } else {
        uint64_t h = 0xcbf29ce484222325ULL;
        for (i = 0; i < len; i++) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001b3ULL;
        }
        snprintf(out, outlen, "savedh%016llx%04x",
            (unsigned long long)h, (unsigned)(len & 0xffff));
    }
}

static void bt_harmony_encode_command_value(const struct bt_saved_command *cmd, char *out, size_t outlen) {
    if (!out || outlen == 0) return;
    out[0] = 0;
    if (!cmd) return;
    if (cmd->id[0]) {
        snprintf(out, outlen, "savedid%s", cmd->id);
        return;
    }
    bt_harmony_encode_saved_value(cmd->name, out, outlen);
}

/* Resolve a "saved..." webhook key back to the saved command on dev.
   Sets *syntax_ok = 1 when key has valid savedid<id>, saved<hex>, or savedh<20hex> syntax. */
static const struct bt_saved_command *bt_harmony_find_saved_command(const struct bt_saved_device *dev, const char *key, int *syntax_ok) {
    int i;
    if (syntax_ok) *syntax_ok = 0;
    if (!dev || !key || strncmp(key, "saved", 5) != 0) return NULL;
    if (strncmp(key, "savedid", 7) == 0) {
        const char *id = key + 7;
        size_t idlen = strlen(id), j;
        if (idlen == 0 || idlen >= 32) return NULL;
        for (j = 0; j < idlen; j++) {
            if (!isalnum((unsigned char)id[j])) return NULL;
        }
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (dev->commands[i].id[0] && strcmp(dev->commands[i].id, id) == 0) {
                return &dev->commands[i];
            }
        }
        return NULL;
    }
    if (key[5] == 'h') {
        char expected[40];
        if (strlen(key) != 26) return NULL;
        for (i = 6; i < 26; i++) {
            if (!isxdigit((unsigned char)key[i])) return NULL;
        }
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (strlen(dev->commands[i].name) > 45) {
                bt_harmony_encode_saved_value(dev->commands[i].name, expected, sizeof(expected));
                if (strcasecmp(key, expected) == 0) return &dev->commands[i];
            }
            if (dev->commands[i].legacy_name[0] && strlen(dev->commands[i].legacy_name) > 45) {
                bt_harmony_encode_saved_value(dev->commands[i].legacy_name, expected, sizeof(expected));
                if (strcasecmp(key, expected) == 0) return &dev->commands[i];
            }
        }
        return NULL;
    }
    {
        const char *hex = key + 5;
        size_t hlen = strlen(hex), j;
        char decoded[128];
        if (hlen < 2 || (hlen & 1) != 0 || hlen / 2 >= sizeof(decoded)) return NULL;
        for (j = 0; j < hlen; j += 2) {
            int hi = hexval(hex[j]), lo = hexval(hex[j + 1]);
            if (hi < 0 || lo < 0) return NULL;
            decoded[j / 2] = (char)((hi << 4) | lo);
        }
        decoded[hlen / 2] = 0;
        if (syntax_ok) *syntax_ok = 1;
        for (i = 0; i < dev->command_count; i++) {
            if (strcmp(dev->commands[i].name, decoded) == 0 ||
                (dev->commands[i].legacy_name[0] && strcmp(dev->commands[i].legacy_name, decoded) == 0)) {
                return &dev->commands[i];
            }
        }
        return NULL;
    }
}

/* Match retainedCommands by saved-device entity and Harmony token, rather than
   by a display name that may have been transliterated or disambiguated. */
static int bt_harmony_reply_retains(const char *reply, const struct bt_saved_device *dev,
        const struct bt_saved_command *cmd, int *valid) {
    const char *key, *arr, *arr_end, *pos;
    char wanted[104], legacy[104];
    *valid = 1;
    wanted[0] = 0;
    legacy[0] = 0;
    bt_harmony_encode_command_value(cmd, wanted, sizeof(wanted));
    if (cmd->legacy_name[0]) {
        bt_harmony_encode_saved_value(cmd->legacy_name, legacy, sizeof(legacy));
    }
    key = strstr(reply, "\"retainedCommands\"");
    if (!key) return 0;
    arr = strchr(key, '[');
    arr_end = arr ? find_matching_json(arr, '[', ']') : NULL;
    if (!arr || !arr_end) {
        *valid = 0;
        return 0;
    }
    pos = arr + 1;
    while ((pos = strchr(pos, '{')) != NULL && pos < arr_end) {
        const char *end = find_matching_json(pos, '{', '}');
        char entity[48], value[104];
        if (!end || end > arr_end) {
            *valid = 0;
            return 0;
        }
        entity[0] = 0;
        value[0] = 0;
        json_string_range(pos, end, "entity", entity, sizeof(entity));
        json_string_range(pos, end, "value", value, sizeof(value));
        if (!entity[0] || !value[0]) {
            *valid = 0;
            return 0;
        }
        if (strcmp(entity, dev->id) == 0 &&
            ((wanted[0] && strcmp(value, wanted) == 0) ||
             (legacy[0] && strcmp(value, legacy) == 0))) {
            return 1;
        }
        pos = end + 1;
    }
    return 0;
}

/* A successful writer response lists every referenced retained token. Remove
   hidden records it no longer lists; never erase one on a malformed response. */
static int bt_harmony_cleanup_retained(struct bt_inventory *inv, const char *reply) {
    int i, j, changed = 0;
    if (!inv || !reply || reply[0] != '{') return -1;
    for (i = 0; i < inv->device_count; i++) {
        struct bt_saved_device *dev = &inv->devices[i];
        int kept = 0;
        for (j = 0; j < dev->command_count; j++) {
            struct bt_saved_command *cmd = &dev->commands[j];
            int valid = 1;
            if (cmd->retained && !bt_harmony_reply_retains(reply, dev, cmd, &valid)) {
                if (!valid) return -1;
                changed++;
                continue;
            }
            if (kept != j) dev->commands[kept] = *cmd;
            kept++;
        }
        dev->command_count = kept;
    }
    return changed;
}

/* {"devices":[...]} for every saved btkeyboard device marked harmony. */
static char *bt_harmony_set_json(const struct bt_inventory *inv) {
    char *out;
    char (*used_names)[52];
    size_t cap = 512, used = 0;
    size_t fixed_count = sizeof(BT_HARMONY_COMMANDS) / sizeof(BT_HARMONY_COMMANDS[0]);
    int i, k, first = 1;
    size_t j;
    for (i = 0; i < inv->device_count; i++) {
        /* escaped id and name (<= 6 bytes per char) plus fixed and saved commands */
        cap += 2048 + fixed_count * 64 + (size_t)inv->devices[i].command_count * 256;
    }
    out = (char *)malloc(cap);
    used_names = (char (*)[52])calloc(BT_HARMONY_MAX_COMMANDS, sizeof(*used_names));
    if (!out || !used_names) {
        free(out);
        free(used_names);
        return NULL;
    }
    used += (size_t)snprintf(out + used, cap - used, "{\"devices\":[");
    for (i = 0; i < inv->device_count; i++) {
        const struct bt_saved_device *dev = &inv->devices[i];
        char *name, *id;
        size_t name_count = 0;
        if (!dev->harmony || strcmp(dev->type, "btkeyboard") != 0) continue;
        name = json_escape_alloc(dev->name);
        id = json_escape_alloc(dev->id);
        if (!name || !id) {
            free(name);
            free(id);
            free(out);
            free(used_names);
            return NULL;
        }
        used += (size_t)snprintf(out + used, cap - used,
            "%s{\"entity\":%s,\"name\":%s,\"model\":\"" BT_HARMONY_MODEL "\","
            "\"power\":{\"on\":\"PowerOn\",\"off\":\"PowerOff\"},\"commands\":[",
            first ? "" : ",", id, name);
        free(name);
        free(id);
        for (j = 0; j < fixed_count && name_count < BT_HARMONY_MAX_COMMANDS; j++) {
            used += (size_t)snprintf(out + used, cap - used,
                "%s{\"name\":\"%s\",\"value\":\"%s\"}", j ? "," : "",
                BT_HARMONY_COMMANDS[j].name, BT_HARMONY_COMMANDS[j].key);
            copy_text(used_names[name_count++], sizeof(used_names[0]), BT_HARMONY_COMMANDS[j].name);
        }
        for (k = 0; k < dev->command_count && name_count < BT_HARMONY_MAX_COMMANDS; k++) {
            char cmd_name[52], cmd_value[104];
            if (dev->commands[k].retained) continue;
            if (bt_harmony_resolve_name(dev->commands[k].name, used_names, name_count,
                    cmd_name, sizeof(cmd_name)) != 0) {
                continue;
            }
            bt_harmony_encode_command_value(&dev->commands[k], cmd_value, sizeof(cmd_value));
            if (!cmd_value[0]) continue;
            used += (size_t)snprintf(out + used, cap - used,
                ",{\"name\":\"%s\",\"value\":\"%s\"}", cmd_name, cmd_value);
            copy_text(used_names[name_count++], sizeof(used_names[0]), cmd_name);
        }
        used += (size_t)snprintf(out + used, cap - used, "]}");
        first = 0;
    }
    snprintf(out + used, cap - used, "]}");
    free(used_names);
    return out;
}

/* Ask codexactivity to make the Bluetooth Harmony devices match inv.
   0 = the writer answered ok; reply holds its JSON answer either way. */
static int bt_harmony_commit(const struct bt_inventory *inv, int dry_run, char *reply, size_t reply_len, char *msg, size_t msg_len) {
    char request_id[96];
    char *set, *request;
    size_t request_len;
    int written, rc;
    reply[0] = 0;
    msg[0] = 0;
    set = bt_harmony_set_json(inv);
    if (!set) {
        snprintf(msg, msg_len, "not enough memory for the Bluetooth Harmony devices");
        return -1;
    }
#ifdef BT_HARMONY_TEST_HOOKS
    {
        const char *forced_reply = getenv("BT_HARMONY_TEST_REPLY");
        if (forced_reply) {
            copy_text(reply, reply_len, forced_reply);
            free(set);
            return 0;
        }
    }
#endif
    snprintf(request_id, sizeof(request_id), "%ld-%ld-%08x",
        (long)getpid(), (long)time(NULL), resource_hash(set, strlen(set)));
    request_len = strlen(set) + strlen(request_id) + 128;
    request = (char *)malloc(request_len);
    if (!request) {
        free(set);
        snprintf(msg, msg_len, "not enough memory for the Bluetooth Harmony devices");
        return -1;
    }
    written = snprintf(request, request_len,
        "{\"id\":\"%s\",\"op\":\"CommitBtDevices\",\"dryRun\":%s,\"set\":%s}",
        request_id, dry_run ? "true" : "false", set);
    if (!dry_run) backup_resources();
    rc = offline_writer_request(request, (size_t)written, request_id,
        reply, reply_len, msg, msg_len);
    free(request);
    free(set);
    return rc;
}

/* POST /api/bt-harmony-device  deviceId, publish=1|0, dryRun=1|0
   Shows a saved Bluetooth device on the Harmony side (or removes it). */
static void render_bt_harmony_device_json(int fd, const struct request *req) {
    char device_id[48], publish_text[8], dry_text[8], msg[768];
    char *reply = NULL;
    struct bt_inventory *inv = NULL;
    struct bt_saved_device *dev;
    int idx, publish, dry_run, previous, rc, cleaned = 0;
    FILE *f;
    const char *status = "200 OK";
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "publish", publish_text, sizeof(publish_text));
    form_value(req->body, "dryRun", dry_text, sizeof(dry_text));
    publish = strcmp(publish_text, "1") == 0 || strcmp(publish_text, "true") == 0;
    dry_run = strcmp(dry_text, "1") == 0 || strcmp(dry_text, "true") == 0;
    msg[0] = 0;
    inv = (struct bt_inventory *)malloc(sizeof(*inv));
    reply = (char *)malloc(BT_HARMONY_REPLY);
    if (!inv || !reply) {
        status = "503 Service Unavailable";
        snprintf(msg, sizeof(msg), "not enough memory");
        goto fail;
    }
    if (!safe_bt_store_id(device_id)) {
        status = "400 Bad Request";
        snprintf(msg, sizeof(msg), "Invalid Bluetooth device id.");
        goto fail;
    }
    load_bt_inventory(inv);
    idx = find_bt_device_index(inv, device_id);
    if (idx < 0) {
        status = "404 Not Found";
        snprintf(msg, sizeof(msg), "Bluetooth device %s was not found.", device_id);
        goto fail;
    }
    dev = &inv->devices[idx];
    if (publish && strcmp(dev->type, "btkeyboard") != 0) {
        status = "400 Bad Request";
        snprintf(msg, sizeof(msg),
            "Only the Standard keyboard (Android TV / SHIELD) profile can be a Harmony device.");
        goto fail;
    }
    previous = dev->harmony;
    dev->harmony = publish;
    rc = bt_harmony_commit(inv, dry_run, reply, BT_HARMONY_REPLY, msg, sizeof(msg));
    if (rc == 0 && !dry_run) {
        cleaned = bt_harmony_cleanup_retained(inv, reply);
        if (cleaned < 0) cleaned = 0;
    }
    if (reply[0] != '{') {
        status = "503 Service Unavailable";
        if (!msg[0]) snprintf(msg, sizeof(msg), "The Harmony device was not saved.");
        goto fail;
    }
    if (rc == 0 && !dry_run && (previous != publish || cleaned > 0)) {
        backup_settings();
        if (save_bt_inventory(inv) != 0) {
            status = "500 Internal Server Error";
            snprintf(msg, sizeof(msg),
                "The Harmony device changed, but the saved Bluetooth device could not be updated.");
            goto fail;
        }
    }
    f = send_json_start(fd, rc == 0 ? "200 OK" : "422 Unprocessable Entity");
    if (f) {
        fputs(reply, f);
        fputc('\n', f);
        fclose(f);
    }
    free(inv);
    free(reply);
    return;
fail:
    f = send_json_start(fd, status);
    if (f) {
        fputs("{\"ok\":false,\"error\":", f);
        json_write_string(f, msg);
        fputs("}\n", f);
        fclose(f);
    }
    free(inv);
    free(reply);
}

#ifdef BT_HARMONY_TEST_HOOKS
static pid_t bt_webhook_fork(int stage) {
    const char *fail = getenv("BT_WEBHOOK_FAIL_FORK");
    if (fail && ((stage == 1 && strcmp(fail, "outer") == 0) ||
                 (stage == 2 && strcmp(fail, "inner") == 0))) {
        errno = EAGAIN;
        return -1;
    }
    return fork();
}
#else
#define bt_webhook_fork(stage) fork()
#endif

static void bt_webhook_execute(const struct bt_saved_device *dev, const struct bt_saved_command *saved_cmd, const char *key) {
    char detail[512], reply[4096];
    int lock_fd, rc;
    detail[0] = 0;
    reply[0] = 0;
    lock_fd = bt_webhook_acquire_lock(detail, sizeof(detail));
    if (lock_fd < 0) {
        fprintf(stderr, "bt-webhook device=%s command=%s result=failed %s\n",
            dev->id, saved_cmd ? saved_cmd->name : key, detail);
        return;
    }
    rc = ensure_bt_address_connection(dev->name, dev->bdaddr, dev->type, detail, sizeof(detail));
    if (rc >= 0) {
        if (saved_cmd) {
            rc = run_bt_saved_script(dev->type, dev->bdaddr, saved_cmd->script, saved_cmd->delay_ms, reply, sizeof(reply));
        } else {
            rc = run_bt_saved_script(dev->type, dev->bdaddr, key, 35, reply, sizeof(reply));
        }
    }
    fprintf(stderr, "bt-webhook device=%s command=%s result=%s %s%s\n",
        dev->id, saved_cmd ? saved_cmd->name : key, rc >= 0 ? "sent" : "failed", detail,
        rc < 0 && reply[0] ? reply : "");
    close(lock_fd);
}

/* POST /api/bt-webhook  {"device":"bt_...","command":"tvhome" | "saved..."}
   Called by the Harmony engine for the Bluetooth Harmony devices (their
   protocol, see codexactivity). It launches a detached worker first and
   verifies the handoff over a pipe before answering 200 queued, so a failed
   fork is reported as 503 instead of a false success. The worker serializes
   execution with flock so concurrent scripts never interleave. */
static void render_bt_webhook_json(int fd, const struct request *req) {
    char device_id[48], key[128], press[96], release[32], err[256];
    struct bt_inventory *inv = NULL;
    const struct bt_saved_device *dev = NULL;
    const struct bt_saved_command *saved_cmd = NULL;
    const char *problem = NULL;
    const char *status = "200 OK";
    int idx;
    size_t i;
    pid_t pid;
    FILE *f;
    device_id[0] = 0;
    key[0] = 0;
    if (req->body) {
        json_string(req->body, "device", device_id, sizeof(device_id));
        json_string(req->body, "command", key, sizeof(key));
    }
    inv = (struct bt_inventory *)malloc(sizeof(*inv));
    /* Key names and saved-script tokens are strictly alphanumeric. */
    for (i = 0; key[i]; i++) {
        if (!isalnum((unsigned char)key[i])) {
            key[0] = 0;
            break;
        }
    }
    if (!inv) {
        status = "503 Service Unavailable";
        problem = "not enough memory";
    } else if (!safe_bt_store_id(device_id) || !key[0]) {
        status = "400 Bad Request";
        problem = "body must name a saved Bluetooth device and a key";
    } else {
        load_bt_inventory(inv);
        idx = find_bt_device_index(inv, device_id);
        if (idx < 0 || !inv->devices[idx].harmony) {
            status = "404 Not Found";
            problem = "no Harmony device for this saved Bluetooth device";
        } else if (strncmp(key, "saved", 5) == 0) {
            int syntax_ok = 0;
            saved_cmd = bt_harmony_find_saved_command(&inv->devices[idx], key, &syntax_ok);
            if (!syntax_ok) {
                status = "400 Bad Request";
                problem = "invalid saved Bluetooth command key";
            } else if (!saved_cmd) {
                status = "404 Not Found";
                problem = "saved Bluetooth command was not found";
            } else if (!safe_bt_script_text(saved_cmd->script)) {
                status = "400 Bad Request";
                problem = "saved Bluetooth script is empty or invalid";
            } else {
                dev = &inv->devices[idx];
            }
        } else if (bt_keyboard_report_hex(key, press, sizeof(press), release,
                       sizeof(release), err, sizeof(err)) != 0) {
            status = "400 Bad Request";
            problem = err;
        } else {
            dev = &inv->devices[idx];
        }
    }
    if (dev) {
        int handoff[2];
        if (pipe(handoff) < 0) {
            status = "503 Service Unavailable";
            problem = "failed to prepare Bluetooth worker";
        } else {
            pid = bt_webhook_fork(1);
            if (pid < 0) {
                close(handoff[0]);
                close(handoff[1]);
                status = "503 Service Unavailable";
                problem = "failed to start Bluetooth worker";
            } else if (pid == 0) {
                pid_t worker;
                close(handoff[0]);
                worker = bt_webhook_fork(2);
                if (worker < 0) {
                    char fail_mark = 'E';
                    ssize_t wr = write(handoff[1], &fail_mark, 1);
                    (void)wr;
                    close(handoff[1]);
                    _exit(1);
                }
                if (worker > 0) {
                    char ok_mark = 'K';
                    ssize_t wr = write(handoff[1], &ok_mark, 1);
                    (void)wr;
                    close(handoff[1]);
                    _exit(0);
                }
                close(handoff[1]);
                setsid();
                {
                    int close_fd;
                    for (close_fd = 3; close_fd < 256; close_fd++) close(close_fd);
                }
                bt_webhook_execute(dev, saved_cmd, key);
                free(inv);
                _exit(0);
            } else {
                char mark = 0;
                ssize_t got;
                close(handoff[1]);
                do {
                    got = read(handoff[0], &mark, 1);
                } while (got < 0 && errno == EINTR);
                close(handoff[0]);
                while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
                if (got != 1 || mark != 'K') {
                    status = "503 Service Unavailable";
                    problem = "failed to start Bluetooth worker";
                }
            }
        }
    }
    f = send_json_start(fd, status);
    if (f) {
        if (problem) {
            fputs("{\"ok\":false,\"error\":", f);
            json_write_string(f, problem);
            fputs("}\n", f);
        } else {
            fputs("{\"ok\":true,\"queued\":true}\n", f);
        }
        fclose(f);
    }
    free(inv);
}

static void handle_client(int client) {
    struct request req;
    int switch2_loopback, webos_loopback, bt_loopback;
    int read_rc = read_request(client, &req);
    if (read_rc == -2) {
        send_text(client, "414 URI Too Long", "uri too long\n");
        free_request(&req);
        return;
    }
    if (read_rc != 0) {
        free_request(&req);
        return;
    }
    /* Local Harmony engine (ipmanager.lua on 127.0.0.1) posts Switch 2 wake,
       LG webOS and hub Bluetooth keyboard commands without Web UI Basic Auth
       headers. */
    switch2_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/switch2/cmd") == 0 && peer_is_loopback(client));
    webos_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/webos/cmd") == 0 && peer_is_loopback(client));
    bt_loopback = (strcmp(req.method, "POST") == 0 &&
        strcmp(req.path, "/api/bt-webhook") == 0 && peer_is_loopback(client));
    if (!switch2_loopback && !webos_loopback && !bt_loopback && !webui_auth_ok(&req)) {
        send_auth_required(client);
        free_request(&req);
        return;
    }
    if (req.body_truncated) {
        send_payload_too_large(client, &req);
        free_request(&req);
        return;
    }
    /* B2: every state-changing POST (all POST routes below) refuses a
       cross-site Origin. Routes that already require
       request_same_origin_json keep that stricter check as well. */
    if (strcmp(req.method, "POST") == 0 && !request_origin_matches_host(&req)) {
        send_origin_refused(client, &req);
        free_request(&req);
        return;
    }
    if (strcmp(req.method, "GET") == 0 && (strcmp(req.path, "/") == 0 || strcmp(req.path, "/index.html") == 0)) {
        render_harmony_shell(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.css") == 0) {
        send_embedded_asset(client, harmony_shell_css, harmony_shell_css_len, "text/css; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/harmony-shell.js") == 0) {
        send_embedded_asset(client, harmony_shell_js, harmony_shell_js_len, "application/javascript; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.css") == 0) {
        send_embedded_asset(client, activity_ui_css, activity_ui_css_len, "text/css; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/assets/activity-ui.js") == 0) {
        send_embedded_asset(client, activity_ui_js, activity_ui_js_len, "application/javascript; charset=utf-8");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-config") == 0) {
        render_activity_config_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/pairing") == 0) {
        render_pairing_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/pairing/find", 17) == 0 &&
            (req.path[17] == '?' || req.path[17] == 0)) {
        render_pairing_find(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/start") == 0) {
        if (request_same_origin_json(&req)) render_pairing_start(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/finish") == 0) {
        if (request_same_origin_json(&req)) render_pairing_finish(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/pairing/cancel") == 0) {
        if (request_same_origin_json(&req)) render_pairing_cancel(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-state") == 0) {
        render_activity_state_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-run") == 0) {
        render_activity_run_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-save") == 0) {
        render_activity_save_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-settings") == 0) {
        render_device_settings_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-state") == 0) {
        render_device_state_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/device-state") == 0) {
        render_device_state_get_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-webhook") == 0) {
        if (bt_loopback || request_same_origin_json(&req)) render_bt_webhook_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-harmony-device") == 0) {
        render_bt_harmony_device_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ha-devices") == 0) {
        render_ha_devices_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ha-state") == 0) {
        render_ha_state_post_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/ha-state", 13) == 0 &&
        (req.path[13] == 0 || req.path[13] == '?')) {
        render_ha_state_get_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/devices") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/status") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/discover") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/discover");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/pair-status") == 0) {
        render_androidtv_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-finish") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/finish");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/forget") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/rename") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/rename");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/androidtv/inputs", 21) == 0 &&
        (req.path[21] == 0 || req.path[21] == '?')) {
        render_androidtv_inputs_get(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/inputs") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_inputs_set(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/androidtv/try") == 0) {
        if (request_same_origin_json(&req)) render_androidtv_proxy(client, &req, "POST", "/try");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/androidtv/input-presets") == 0) {
        render_androidtv_presets(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/devices") == 0) {
        if (request_same_origin_json(&req)) render_switch2_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/switch2/cmd") == 0) {
        if (switch2_loopback || request_same_origin_json(&req)) render_switch2_cmd_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/devices") == 0) {
        if (request_same_origin_json(&req)) render_webos_devices_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/home-control/devices") == 0) {
        render_home_control_devices_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/home-control/remove") == 0) {
        if (request_same_origin_json(&req)) render_home_control_remove_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/cmd") == 0) {
        if (webos_loopback || request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/cmd");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/webos/status") == 0) {
        render_webos_proxy(client, &req, "GET", "/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/save") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/save");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/pair-start") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/pair/start");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/webos/pair-status") == 0) {
        render_webos_proxy(client, &req, "GET", "/pair/status");
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/pair-cancel") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/pair/cancel");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/refresh") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/refresh");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/webos/forget") == 0) {
        if (request_same_origin_json(&req)) render_webos_proxy(client, &req, "POST", "/forget");
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/device-screen") == 0) {
        render_device_screen_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-sync") == 0) {
        render_activity_sync_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/inventory") == 0) {
        render_inventory_json(client);
    } else if (strcmp(req.method, "GET") == 0 &&
        strncmp(req.path, "/api/state", 10) == 0 &&
        (req.path[10] == 0 || req.path[10] == '?')) {
        render_state_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/config-ready") == 0) {
        render_config_ready_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/system-status") == 0) {
        render_system_status_json(client);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) &&
        strncmp(req.path, "/api/device-commands", 20) == 0 &&
        (req.path[20] == 0 || req.path[20] == '?')) {
        render_device_commands_json(client, &req);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) &&
        strncmp(req.path, "/api/remotecentral-fetch", 24) == 0 &&
        (req.path[24] == 0 || req.path[24] == '?')) {
        render_remotecentral_fetch_json(client, &req);
    } else if ((strcmp(req.method, "GET") == 0 || strcmp(req.method, "POST") == 0) && strcmp(req.path, "/api/capture") == 0) {
        render_capture_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-send") == 0) {
        render_ir_send_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/led") == 0) {
        render_led_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/remotes") == 0) {
        render_remotes_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-pair") == 0) {
        render_remote_pair_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-unpair") == 0) {
        if (request_same_origin_json(&req)) render_remote_unpair_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/remote-background") == 0) {
        render_remote_background_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strncmp(req.path, "/api/remote-background/image", 28) == 0 &&
        (req.path[28] == 0 || req.path[28] == '?')) {
        render_remote_background_image(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-background") == 0) {
        if (request_same_origin_json(&req)) render_remote_background_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/remote-images")) {
        render_remote_images_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/remote-images/image")) {
        render_remote_image(client, &req, 1);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/remote-images") == 0) {
        if (request_same_origin_json(&req)) render_remote_images_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-icon") == 0) {
        if (request_same_origin_json(&req)) render_activity_icon_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && path_is(req.path, "/api/favorites")) {
        render_favorites_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/favorites") == 0) {
        if (request_same_origin_json(&req)) render_favorites_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/activity-restrictions") == 0) {
        render_activity_restrictions_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/activity-restrictions") == 0) {
        if (request_same_origin_json(&req)) render_activity_restrictions_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/multi-remote") == 0) {
        render_multi_remote_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/multi-remote") == 0) {
        if (request_same_origin_json(&req)) render_multi_remote_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        render_usb_eth_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/network-overview") == 0) {
        render_network_overview_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/usb-eth") == 0) {
        if (request_same_origin_json(&req)) render_usb_eth_set_json(client, &req);
        else send_cross_site_refused(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-test-learned") == 0) {
        render_ir_test_learned_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-batch-send") == 0) {
        render_ir_batch_send_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-cancel") == 0) {
        render_ir_cancel_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-lab-target") == 0) {
        render_ir_lab_target_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/ir-lab-clear") == 0) {
        render_ir_lab_clear_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-call") == 0) {
        render_bluetooth_call_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/bt-text-status") == 0) {
        render_bluetooth_text_status_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-text") == 0) {
        render_bluetooth_text_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/bt-saved-command") == 0) {
        render_bt_saved_command_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/version") == 0) {
        render_version_json(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/api/update-status") == 0) {
        render_update_status_json(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/irdb-import") == 0) {
        render_irdb_import_json(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/api/catalog-import") == 0) {
        render_catalog_import_json(client, &req);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/bundle") == 0) {
        send_bundle_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/devices") == 0) {
        send_file_download(client, DEVICE_LIST, "DeviceList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/functions") == 0) {
        send_file_download(client, FUNCTION_LIST, "FunctionList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/protocols") == 0) {
        send_file_download(client, PROTOCOL_LIST, "ProtocolList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/activities") == 0) {
        send_file_download(client, ACTIVITY_LIST, "ActivityList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/maps") == 0) {
        send_file_download(client, MAP_LIST, "MapList.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/automation") == 0) {
        send_file_download(client, AUTOMATION_CONFIG, "AutomationConfig.json", "application/json");
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/mqtt") == 0) {
        send_secret_download(client, MQTT_CONFIG, "mqtt-config.json", "application/json", 1);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/wifi") == 0) {
        send_secret_download(client, WPA_CONFIG, "wpa_supplicant.conf", "text/plain", 0);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/cloud") == 0) {
        send_cloud_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/timezone") == 0) {
        send_timezone_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/ntp") == 0) {
        send_ntp_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/bluetooth") == 0) {
        send_bt_devices_download(client);
    } else if (strcmp(req.method, "GET") == 0 && strcmp(req.path, "/export/restrictions") == 0) {
        send_restrictions_download(client);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/mqtt") == 0) {
        handle_mqtt(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/wifi") == 0) {
        handle_wifi(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/system") == 0) {
        handle_system(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/import") == 0) {
        handle_import(client, &req);
    } else if (request_is_import_route(&req)) {
        handle_api_import(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/send") == 0) {
        handle_ir_send(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/device") == 0) {
        handle_ir_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/new-device") == 0) {
        handle_ir_new_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/command") == 0) {
        handle_ir_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/update-command") == 0) {
        handle_ir_update_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/irdb-import") == 0) {
        handle_irdb_import(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/capture") == 0) {
        handle_ir_capture(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/delete-device") == 0) {
        handle_ir_delete_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/ir/delete-command") == 0) {
        handle_ir_delete_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/device") == 0) {
        handle_bt_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/delete-device") == 0) {
        handle_bt_delete_device(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/command") == 0) {
        handle_bt_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/delete-command") == 0) {
        handle_bt_delete_command(client, &req);
    } else if (strcmp(req.method, "POST") == 0 && strcmp(req.path, "/bt/send-command") == 0) {
        handle_bt_send_command(client, &req);
    } else {
        send_text(client, "404 Not Found", "not found\n");
    }
    free_request(&req);
}

/* Live request children, capped at MAX_WEBUI_CHILDREN (B6). */
static volatile sig_atomic_t webui_children = 0;

static int webui_child_slot_available(void) {
    return webui_children < MAX_WEBUI_CHILDREN;
}

static void reap_children(void) {
    int saved_errno = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        if (webui_children > 0) webui_children--;
    }
    errno = saved_errno;
}

static void handle_sigchld(int signo) {
    (void)signo;
    reap_children();
}

static void start_bthid_keyboard_runtime(void) {
    pid_t pid;
    if (access("/data/codex/bin/codex_bthid_keyboard", X_OK) != 0) return;
    pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c",
              "mkdir -p /cache/bin; "
              "ln -sf /data/codex/bin/codex_bthid_keyboard /cache/bin/bthid_keyboard; "
              "if ! ps | grep '[c]odex_bthid_keyboard' >/dev/null 2>&1; then "
              "/data/codex/bin/codex_bthid_keyboard </dev/null >> /cache/codex-bthid-keyboard.log 2>&1 & "
              "fi",
              (char *)NULL);
        _exit(127);
    }
}

static int touch_probe_listen(unsigned short port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in addr;
    if (fd < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        fprintf(stderr, "codex_webui: Touch sync probe can't listen on 127.0.0.1:%u: %s\n",
            (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

/* Accepts and closes the Touch sync probe's connects (see
   sync_touch_probe_hosts) on 127.0.0.1:80 and :443, in its own process so
   the web server's loop is untouched. Loopback only: nothing on the LAN
   sees these ports. It ends with its parent. */
static void start_touch_probe_sink(void) {
    int fds[2], i;
    pid_t pid = fork();
    if (pid != 0) return;
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
    fds[0] = touch_probe_listen(80);
    fds[1] = touch_probe_listen(443);
    if (fds[0] < 0 && fds[1] < 0) _exit(1);
    while (1) {
        fd_set rfds;
        int maxfd = -1;
        FD_ZERO(&rfds);
        for (i = 0; i < 2; i++) {
            if (fds[i] < 0) continue;
            FD_SET(fds[i], &rfds);
            if (fds[i] > maxfd) maxfd = fds[i];
        }
        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) < 0) continue;
        for (i = 0; i < 2; i++) {
            if (fds[i] >= 0 && FD_ISSET(fds[i], &rfds)) {
                int client = accept(fds[i], NULL, NULL);
                if (client >= 0) close(client);
            }
        }
    }
}

#ifndef CODEX_WEBUI_NO_MAIN
#ifdef CODEX_WEBUI_SEMANTIC_TEST
static int touch_probe_hosts_case(const char *name, const char *current, int enabled, const char *expected) {
    char out[512];
    int len = touch_probe_hosts_text(current, enabled, out, sizeof(out));
    if (len < 0 || strcmp(out, expected) != 0) {
        fprintf(stderr, "FAIL Touch sync probe hosts: %s\n  got: %s\n", name, len < 0 ? "(overflow)" : out);
        return 1;
    }
    return 0;
}

static int semantic_test_case(
    const char *name,
    const char *left,
    const char *right,
    int expected
) {
    int actual = json_semantically_matches(
        left, strlen(left), right, strlen(right));
    if (actual != expected) {
        fprintf(stderr, "FAIL %s: expected %d, got %d\n",
            name, expected, actual);
        return 1;
    }
    return 0;
}

/* Remote images: the plain-string scanner the batch upload walks with, and
   PNG staging at an exact size or any size up to 512x512. */
static int remote_images_cases(void) {
    const char *obj = "{\"name\":\"ci_ab-01\",\"image\":\"data:image/png;base64,QUJD\",\"esc\":\"a\\\"b\"}";
    const char *end = obj + strlen(obj);
    const char *v = NULL, *v_end = NULL;
    char dir[] = "/tmp/codex-images-XXXXXX", path[96], msg[256];
    int failures = 0;
    if (!json_plain_string_in(obj, end, "name", &v, &v_end) || v_end - v != 8 || strncmp(v, "ci_ab-01", 8) != 0) {
        fputs("FAIL remote images: name is read from an array object\n", stderr);
        failures++;
    }
    if (!json_plain_string_in(obj, end, "image", &v, &v_end) || strncmp(v, "data:image/png;base64,QUJD", 26) != 0) {
        fputs("FAIL remote images: image is read as a data URL\n", stderr);
        failures++;
    }
    if (json_plain_string_in(obj, end, "esc", &v, &v_end) || json_plain_string_in(obj, end, "missing", &v, &v_end) ||
            json_plain_string_in(obj, obj + 10, "image", &v, &v_end)) {
        fputs("FAIL remote images: escaped, missing or out-of-range values are refused\n", stderr);
        failures++;
    }
    if (!mkdtemp(dir)) {
        fputs("FAIL remote images: no temporary directory\n", stderr);
        return failures + 1;
    }
    snprintf(path, sizeof(path), "%s/p.png", dir);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAEYAAABGCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) != 0 ||
            access(path, F_OK) != 0) {
        fprintf(stderr, "FAIL remote images: a 70x70 icon is staged (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAACMAAAAjCAYAAAA=", 70, 70, path, "icon", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "must be 70x70")) {
        fputs("FAIL remote images: a wrong icon size is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAADYAAAAyCAYAAAA=", 0, 0, path, "logo",
            msg, sizeof(msg)) != 0) {
        fprintf(stderr, "FAIL remote images: a 54x50 logo is staged at any size (%s)\n", msg);
        failures++;
    }
    unlink(path);
    if (stage_png_text("iVBORw0KGgoAAAANSUhEUgAAAlgAAABGCAYAAAA=", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "at most 512x512")) {
        fputs("FAIL remote images: an image over 512 a side is refused\n", stderr);
        failures++;
    }
    if (stage_png_text("R0lGODlheHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4eHh4", 0, 0, path, "logo", msg, sizeof(msg)) == 0 ||
            !strstr(msg, "isn't a PNG") || stage_png_text("", 0, 0, path, "logo", msg, sizeof(msg)) == 0) {
        fputs("FAIL remote images: not a PNG, or nothing, is refused\n", stderr);
        failures++;
    }
    unlink(path);
    rmdir(dir);
    return failures;
}

/* Favorite channels: the device id check and the request a POST becomes. */
static int favorites_cases(void) {
    char out[1024], small[64], msg[256];
    const char *body =
        "{\"logos\":[\"QUJD\"],\"etag\":\"\\\"e-1\\\"\",\"deviceId\":\"555\","
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    const char *want =
        "{\"id\":\"r1\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\",\"etag\":\"\\\"e-1\\\"\","
        "\"logoFiles\":[\"/var/volatile/codex-favorite-logo-7-0.png\",\"/var/volatile/codex-favorite-logo-7-1.png\"],"
        "\"positions\":[{\"number\":\"2\",\"name\":\"a \\\"b\\\" ] }\",\"logo\":0},{\"number\":\"3\",\"name\":\"c\"}]}";
    int failures = 0, n;
    if (!favorites_device_ok("555") || !favorites_device_ok("123456789012") || favorites_device_ok("") ||
            favorites_device_ok("1234567890123") || favorites_device_ok("5a") || favorites_device_ok("../5") ||
            favorites_device_ok(NULL)) {
        fputs("FAIL favorites: device ids are 1 to 12 digits\n", stderr);
        failures++;
    }
    n = favorites_commit_request(body, "r1", 7L, 2, out, sizeof(out), msg, sizeof(msg));
    if (n != (int)strlen(want) || strcmp(out, want) != 0) {
        fprintf(stderr, "FAIL favorites: the request keeps etag and positions as sent (%s)\n", out);
        failures++;
    }
    n = favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[]}", "r2", 7L, 0,
        out, sizeof(out), msg, sizeof(msg));
    if (n < 0 || strcmp(out, "{\"id\":\"r2\",\"op\":\"CommitFavorites\",\"deviceId\":\"555\","
            "\"logoFiles\":[],\"positions\":[]}") != 0) {
        fprintf(stderr, "FAIL favorites: no etag and no favorites is a request too (%s)\n", out);
        failures++;
    }
    if (favorites_commit_request("{\"deviceId\":555,\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"5x\",\"positions\":[]}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":{}}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"positions\":[{\"name\":\"x\"}", "r", 7L, 0,
                out, sizeof(out), msg, sizeof(msg)) != -1 ||
            favorites_commit_request("{\"deviceId\":\"555\",\"etag\":\"open,\\\"positions\\\":[]}", "r",
                7L, 0, out, sizeof(out), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a bad device id, missing, odd or unfinished positions are refused\n", stderr);
        failures++;
    }
    if (favorites_commit_request(body, "r1", 7L, 2, small, sizeof(small), msg, sizeof(msg)) != -1) {
        fputs("FAIL favorites: a request that doesn't fit is refused\n", stderr);
        failures++;
    }
    if (!path_is("/api/favorites?deviceId=5", "/api/favorites") || path_is("/api/favoritesX", "/api/favorites")) {
        fputs("FAIL favorites: route matching\n", stderr);
        failures++;
    }
    return failures;
}

int main(void) {
    const char *ordered =
        "{\"b\":[1,{\"path\":\"a\\/b\",\"face\":\"\\uD83D\\uDE00\"}],"
        "\"a\":1,\"enabled\":true,\"empty\":null}";
    const char *reordered =
        "{\"empty\":null,\"enabled\":true,\"a\":1.0,"
        "\"b\":[1.0,{\"face\":\"\xf0\x9f\x98\x80\",\"path\":\"a/b\"}]}";
    int failures = 0;
    failures += semantic_test_case(
        "object order, escapes, unicode, and number form",
        ordered, reordered, 1);
    failures += semantic_test_case(
        "array order remains significant",
        "{\"items\":[1,2,3]}", "{\"items\":[3,2,1]}", 0);
    failures += semantic_test_case(
        "different nested value",
        "{\"item\":{\"value\":1}}", "{\"item\":{\"value\":2}}", 0);
    failures += semantic_test_case(
        "invalid JSON is not equal",
        "{\"item\":1}", "{\"item\":1", 0);
    if (!is_resource_backup_name("20260726_224354") ||
        is_resource_backup_name("settings_20260726_224354") ||
        is_resource_backup_name("20260726-224354")) {
        fputs("FAIL resource backup retention name filter\n", stderr);
        failures++;
    }
    if (bt_native_code("{\"id\":1,\"code\":200,\"connected\":false}") != 200 ||
        !bt_native_reply_ok("{\"id\":1,\"code\":200}") ||
        bt_native_reply_ok("{\"id\":1,\"code\":505}") ||
        bt_native_code("{\"id\":1}") != -1) {
        fputs("FAIL Bluetooth native response validation\n", stderr);
        failures++;
    }
    {
        char addr[32];
        if (extract_bt_addr_from_text(
                "Connections:\n< ACL 00:00:00:00:00:00 handle 0", addr, sizeof(addr)) ||
            !extract_bt_addr_from_text(
                "Connections:\n< ACL 00:04:4B:72:67:03 handle 1", addr, sizeof(addr)) ||
            strcmp(addr, "00:04:4B:72:67:03") != 0) {
            fputs("FAIL Bluetooth placeholder address filtering\n", stderr);
            failures++;
        }
    }
    {
        const char *stock = "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n";
        const char *probe = TOUCH_PROBE_LINE "\n";
        char with[256], other[256], out[64];
        snprintf(with, sizeof(with), "%s%s", stock, probe);
        snprintf(other, sizeof(other), "%s%s10.0.0.5\tnas\n", stock, probe);
        failures += touch_probe_hosts_case("adds the line when enabled", stock, 1, with);
        failures += touch_probe_hosts_case("adding twice is a no-op", with, 1, with);
        failures += touch_probe_hosts_case("removes the line when disabled", with, 0, stock);
        failures += touch_probe_hosts_case("leaves a stock file alone when disabled", stock, 0, stock);
        failures += touch_probe_hosts_case("keeps other lines and moves ours last", other, 1,
            "127.0.0.1\tlocalhost.localdomain\t\tlocalhost\n10.0.0.5\tnas\n" TOUCH_PROBE_LINE "\n");
        failures += touch_probe_hosts_case("ends an unterminated last line",
            "127.0.0.1\tlocalhost", 0, "127.0.0.1\tlocalhost\n");
        if (touch_probe_hosts_text(stock, 1, out, sizeof(out)) != -1) {
            fputs("FAIL Touch sync probe hosts: overflow is refused\n", stderr);
            failures++;
        }
    }
    failures += remote_images_cases();
    failures += favorites_cases();
    if (!path_is("/api/remote-images", "/api/remote-images") ||
            !path_is("/api/remote-images?offset=3", "/api/remote-images") ||
            !path_is("/api/remote-images/image?name=x", "/api/remote-images/image") ||
            !path_is("/api/remote-images/image", "/api/remote-images/image") ||
            path_is("/api/remote-imagesX", "/api/remote-images") ||
            path_is("/api/remote-images/image", "/api/remote-images") ||
            path_is("/api/remote-images/images", "/api/remote-images/image") ||
            path_is("/api/remote-image", "/api/remote-images")) {
        fputs("FAIL remote images: route matching\n", stderr);
        failures++;
    }
    if (failures) return 1;
    puts("PASS semantic JSON, resource backup, Bluetooth native response, Touch sync probe hosts, remote images, favorites and route matching validation");
    return 0;
}
#else
int main(int argc, char **argv) {
    int port = argc > 1 ? atoi(argv[1]) : 8080;
    int fd, one = 1;
    struct sigaction sa;
    struct sockaddr_in addr;
    signal(SIGPIPE, SIG_IGN);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_sigchld;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa, NULL);
    ensure_bt_hid_control_runtime();
    start_bthid_keyboard_runtime();
    /* #308: a device whose pairing the engine never recorded is refused by
       every remote with a screen. Rebuild the records that are missing. */
    repair_engine_bt_pairing_records();
    sync_touch_probe_hosts(load_cloud_blocker());
    start_touch_probe_sink();
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        return 1;
    }
    if (listen(fd, 8) != 0) {
        perror("listen");
        return 1;
    }
    fprintf(stderr, "codex_webui listening on %d\n", port);
    while (1) {
        int client;
        pid_t pid;
        reap_children();
        client = accept(fd, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            continue;
        }
        if (!webui_child_slot_available()) {
            /* Over the cap: answer 503 in the parent instead of forking
               another ~2-3 MiB child (B6). */
            send_text(client, "503 Service Unavailable", "hub busy, try again\n");
            close(client);
            continue;
        }
        {
            /* SIGCHLD blocked across fork + count, so a child that exits
               instantly is not reaped before it is counted. */
            sigset_t chld_mask, prev_mask;
            sigemptyset(&chld_mask);
            sigaddset(&chld_mask, SIGCHLD);
            sigprocmask(SIG_BLOCK, &chld_mask, &prev_mask);
            pid = fork();
            if (pid == 0) {
                sigprocmask(SIG_SETMASK, &prev_mask, NULL);
                close(fd);
                handle_client(client);
                close(client);
                _exit(0);
            }
            if (pid > 0) webui_children++;
            sigprocmask(SIG_SETMASK, &prev_mask, NULL);
        }
        if (pid < 0) {
            handle_client(client);
        }
        close(client);
    }
}
#endif
#endif
