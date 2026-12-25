#include "config_paths.h"
#include "routes_ir.h"
#include "engine.h"
#include "html_legacy.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_bt.h"
#include "routes_pairing.h"
#include "semjson.h"

static void analyze_capture_storage(const char *raw_code, const char *keycode_in, const char *nec_in, const char *protocol_text, char *mode_out, size_t mode_len, char *keycode_out, size_t keycode_len, char *nec_out, size_t nec_len, int *protocol_id_out, char *summary, size_t summary_len);
static int is_harmony_raw(const char *s);
static int capture_reply_is_empty(const char *s);
static int hal_timings_to_raw(const unsigned char *bytes, size_t len, char *out, size_t outlen);
static int split_bin_hex_reply(const char *reply, char *json, size_t jsonlen, char *hex, size_t hexlen);
static int capture_ir_via_hal(char *raw, size_t rawlen);
static int repair_known_protocols_for_current_commands(void);

static const char BUILTIN_PROTOCOL_TOSHIBA_32[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4490,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":32,\"Encodings\":[{\"Atoms\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":552,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1662,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":107870,\"Name\":\"Toshiba 32 Bit\"}],\"Attributes\":[],\"IsPadded\":true,\"IsFullSequence\":true,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":1,\"SendingType\":0,\"Name\":\"Toshiba 32 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":2,\"CodeSegments\":[{\"Header\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":2230,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":null,\"TotalLength\":0,\"Trailer\":[{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":96077,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Atoms\":[{\"Value\":8990,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":2230,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":568,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":96077,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Name\":\"Toshiba 32 Bit KeyCodeRepeat\"}],\"KeyCode\":{\"Start\":[{\"SegmentType\":1,\"SegmentName\":\"Toshiba 32 Bit\"}],\"Repeat\":[{\"SegmentType\":0,\"SegmentName\":\"Toshiba 32 Bit KeyCodeRepeat\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SONY_15[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":2400,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":15,\"Encodings\":[{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":600,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1200,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[],\"TotalLength\":45000,\"Name\":\"Sony 15 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Sony 15 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":40000,\"Id-\":17,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Sony 15 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SONY_20[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":2400,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":20,\"Encodings\":[{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":600,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":600,\"Type\":0,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1200,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[],\"TotalLength\":45000,\"Name\":\"Sony 20 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Sony 20 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":40000,\"Id-\":18,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Sony 20 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_CAMBRIDGE_32_DUAL[] =
    "{\"Attributes\":[],\"CarrierFrequency\":38000,\"CodeSegments\":[{\"Atoms\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":9025},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":2283},{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":525},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":95419}],\"Header\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":9025},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":2283}],\"Name\":\"Cambridge 32 Bit Dual KeyCodeRepeat\",\"Payload\":null,\"TotalLength\":0,\"Trailer\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":525},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":95419}]}],\"ControlSection\":null,\"Flags\":[],\"HoldDelay\":null,\"HoldMinimumRepeats\":null,\"IRSegments\":[{\"Header\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":9025},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":4750}],\"Name\":\"Cambridge 32 Bit Dual\",\"Payload\":{\"EncodingType\":0,\"Encodings\":[{\"Atoms\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":525},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":1740}],\"BitType\":0},{\"Atoms\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":525},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":610}],\"BitType\":1}],\"NumberOfBits\":32,\"ToggleBit\":null},\"TotalLength\":0,\"Trailer\":[{\"MaxValue\":null,\"MinValue\":null,\"Type\":1,\"Value\":525},{\"MaxValue\":null,\"MinValue\":null,\"Type\":0,\"Value\":41360}]}],\"Id-\":55,\"IsFullSequence\":null,\"IsPadded\":null,\"IsPublic\":true,\"KeyCode\":{\"Finish\":null,\"Repeat\":[{\"SegmentName\":\"Cambridge 32 Bit Dual KeyCodeRepeat\",\"SegmentType\":0}],\"Start\":[{\"SegmentName\":\"Cambridge 32 Bit Dual\",\"SegmentType\":1},{\"SegmentName\":\"Cambridge 32 Bit Dual\",\"SegmentType\":1}]},\"Name\":\"Cambridge 32 Bit Dual\",\"NumberOfLinkedLanguage\":0,\"PressMinimumRepeats\":null,\"Rating\":null,\"RelatedProtocols\":[],\"SendingType\":0,\"Status\":null,\"__type\":\"IrProtocol\"}";

static const char BUILTIN_PROTOCOL_SAITEK_11[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":1874,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":520,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":11,\"Encodings\":[{\"Atoms\":[{\"Value\":525,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":460,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":809,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Saitek 11 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":false,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"Saitek 11 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38150,\"Id-\":202,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Saitek 11 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_MEMOREX_O1[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":9000,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":32,\"Encodings\":[{\"Atoms\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":560,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1690,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":560,\"Type\":1,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":107600,\"Name\":\"MemorexO1 32 Bit\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":null,\"SendingType\":0,\"Name\":\"MemorexO1 32 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":679,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"MemorexO1 32 Bit\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";

static const char BUILTIN_PROTOCOL_SAMSUNG_16_20[] =
    "{\"IRSegments\":[{\"Header\":[{\"Value\":4500,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4480,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"Payload\":{\"NumberOfBits\":16,\"Encodings\":[{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":4495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Samsung 16 and 20 Bit\"},{\"Header\":[],\"Payload\":{\"NumberOfBits\":20,\"Encodings\":[{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":0},{\"Atoms\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":1495,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"BitType\":1}],\"ToggleBit\":null,\"EncodingType\":0},\"Trailer\":[{\"Value\":495,\"Type\":1,\"MinValue\":null,\"MaxValue\":null},{\"Value\":57500,\"Type\":0,\"MinValue\":null,\"MaxValue\":null}],\"TotalLength\":0,\"Name\":\"Samsung 16 and 20 Bit 1\"}],\"Attributes\":[],\"IsPadded\":null,\"IsFullSequence\":null,\"Rating\":null,\"NumberOfLinkedLanguage\":0,\"Status\":null,\"IsPublic\":true,\"HoldDelay\":null,\"PressMinimumRepeats\":1,\"SendingType\":0,\"Name\":\"Samsung 16 and 20 Bit\",\"ControlSection\":null,\"Flags\":[],\"__type\":\"IrProtocol\",\"CarrierFrequency\":38000,\"Id-\":686,\"CodeSegments\":[],\"KeyCode\":{\"Start\":null,\"Repeat\":[{\"SegmentType\":1,\"SegmentName\":\"Samsung 16 and 20 Bit\"},{\"SegmentType\":1,\"SegmentName\":\"Samsung 16 and 20 Bit 1\"}],\"Finish\":null},\"HoldMinimumRepeats\":null,\"RelatedProtocols\":[]}";


const struct builtin_protocol BUILTIN_PROTOCOLS[BUILTIN_PROTOCOL_COUNT] = {
    { 2,   "Toshiba 32 Bit",        BUILTIN_PROTOCOL_TOSHIBA_32 },
    { 17,  "Sony 15 Bit",           BUILTIN_PROTOCOL_SONY_15 },
    { 18,  "Sony 20 Bit",           BUILTIN_PROTOCOL_SONY_20 },
    { 55,  "Cambridge 32 Bit Dual", BUILTIN_PROTOCOL_CAMBRIDGE_32_DUAL },
    { 202, "Saitek 11 Bit",         BUILTIN_PROTOCOL_SAITEK_11 },
    { 679, "MemorexO1 32 Bit",      BUILTIN_PROTOCOL_MEMOREX_O1 },
    { 686, "Samsung 16 and 20 Bit", BUILTIN_PROTOCOL_SAMSUNG_16_20 },
};

void scan_command_array(const char *arr, const char *arr_end, int *count, long *max_id) {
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

int command_array_has_name(const char *arr, const char *arr_end, const char *name) {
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

int command_fragment_has_name(const char *fragment, const char *name) {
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

void scan_ir_resource_stats_from_raw(const char *raw, int *device_count, int *total_commands, long *max_device_id, long *max_command_id) {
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

int scan_ir_resource_stats(int *device_count, int *total_commands, long *max_device_id, long *max_command_id) {
    char *raw;
    size_t len = 0;
    raw = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
    (void)len;
    if (!raw) return -1;
    scan_ir_resource_stats_from_raw(raw, device_count, total_commands, max_device_id, max_command_id);
    free(raw);
    return 0;
}

int load_ir_inventory(struct ir_inventory *inv) {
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
void destroy_ir_inventory(struct ir_inventory *inv) {
    if (!inv) return;
    free_ir_inventory(inv);
    free(inv);
}

int find_ir_device_by_name(const char *name, char *device_id, size_t device_id_len) {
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

void render_inventory_json(int fd) {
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

void render_device_commands_json(int fd, const struct request *req) {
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

void render_capture_json(int fd) {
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

void render_remotecentral_fetch_json(int fd, const struct request *req) {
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

int builtin_protocol_index_by_id(int protocol_id) {
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        if (BUILTIN_PROTOCOLS[i].id == protocol_id) return i;
    }
    return -1;
}

int builtin_protocol_index_by_name(const char *name) {
    if (!name || !name[0]) return -1;
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        if (strcmp(BUILTIN_PROTOCOLS[i].name, name) == 0) return i;
    }
    return -1;
}

int protocol_list_has_id(const char *raw, int protocol_id) {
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

int ensure_protocol_object(int protocol_id, const char *protocol_json) {
    char *raw = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    int present;
    if (!raw) return -1;
    present = protocol_list_has_id(raw, protocol_id);
    free(raw);
    if (present) return 0;
    return append_top_array_item(PROTOCOL_LIST, "\"Protocols\"", protocol_json);
}

int ensure_builtin_protocol_for_id(int protocol_id) {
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

int find_device_command_array(const char *raw, const char *device_id, const char **arr, const char **arr_end) {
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

int replace_span(char **pdata, size_t *plen, size_t start, size_t end, const char *replacement) {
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
    char list[256];
    if (!safe_label(name) || !safe_label(manufacturer) || !safe_label(model) || !safe_label(type)) {
        snprintf(msg, msglen, "Device fields cannot be empty or contain control characters.");
        return -1;
    }
    scan_ir_resource_stats(NULL, NULL, &max_device_id, NULL);
    id = max_device_id + 1;
    if (id < 90000000) id = 90000000 + (long)(time(NULL) % 9000000);
    /* A deleted device leaves its channel list behind. Pass over its number;
       only "no such file" means a number has no list. */
    for (;; id++) {
        snprintf(list, sizeof(list), RESOURCES_DIR "/CD_%ld.json", id);
        if (access(list, F_OK) != 0) break;
    }
    if (errno != ENOENT) goto fail;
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
int protocol_id_in_list(const char *raw, const char *name) {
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
char *protocol_list_cache = NULL;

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
int extract_keycode_protocol_name(const char *keycode, char *out, size_t outlen) {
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

char *build_ir_command_json(long id, const char *name, const char *mode, int protocol_id, const char *code, const char *raw_code) {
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

int safe_raw_import_value(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = strlen(s);
    if (n == 0 || n > 4096) return 0;
    while (*p) {
        if (*p < 32 || *p == 127) return 0;
        p++;
    }
    return 1;
}

int append_text(char **buf, size_t *len, size_t *cap, const char *text, int comma) {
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

void format_irdb_import_result(char *msg, size_t msglen, int submitted, int imported, int skipped_existing, int rejected) {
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
void add_missing_protocol_name(char *list, size_t listlen, const char *name) {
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
void format_catalog_missing_protocol_result(char *msg, size_t msglen, const char *names,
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
void log_bt_route(const char *event, const char *action, const char *type,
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
int ensure_bt_address_connection(const char *label, const char *address, const char *profile_in, char *detail, size_t detail_len) {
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
    ensure_bt_keyboard_runtime();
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

/* The type the Bluetooth page saved this address with, as one of its own
   keyboards (BT_DEVICE_STORE). Only the page's "save device" writes that
   record, with the type the person chose; no connect ever does. 0 when the
   page has no saved device at this address. */
static int saved_keyboard_type(const char *address, char *type, size_t type_len) {
    char saved[32];
    char *raw = read_file_alloc(BT_DEVICE_STORE, MAX_RESOURCE_FILE, NULL);
    const char *p = raw ? strstr(raw, "\"devices\"") : NULL, *list_end, *end;
    int found = 0;
    p = p ? strchr(p, '[') : NULL;
    list_end = p ? find_matching_json(p, '[', ']') : NULL;
    while (!found && list_end && (p = strchr(p + 1, '{')) != NULL && p < list_end &&
           (end = find_matching_json(p, '{', '}')) != NULL && end < list_end) {
        if (json_string_range(p, end, "bdaddr", saved, sizeof(saved)) && strcasecmp(saved, address) == 0) {
            /* As load_bt_inventory reads it: no type means btkeyboard. */
            if (!json_string_range(p, end, "type", type, type_len)) copy_text(type, type_len, "btkeyboard");
            found = bt_type_allowed(type);
        }
        p = end;
    }
    free(raw);
    return found;
}

/* The profile of the Melodious keyboard pairing at this address, 0 when
   there is none. Two records must name the address: the saved target
   (BT_TARGET_FILE: "type=..\nbdaddr=..", the keyboard the hub is pointed at)
   and a device saved on the Bluetooth page (saved_keyboard_type), whose type
   is the profile. The saved target alone proves nothing: every build before
   this one wrote it after any connect that worked, so on such a hub it can
   name a stock device (a Fire TV from the Logitech setup) as btkeyboard.
   That stale target is ignored, never deleted or rewritten here. */
static int melodious_keyboard_profile(const char *address, char *profile, size_t profile_len) {
    char text[160], type[40] = "", saved[32] = "", *line, *save;
    if (read_text(BT_TARGET_FILE, text, sizeof(text)) <= 0) return 0;
    for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        chomp(line);
        if (strncmp(line, "type=", 5) == 0) copy_text(type, sizeof(type), line + 5);
        else if (strncmp(line, "bdaddr=", 7) == 0) copy_text(saved, sizeof(saved), line + 7);
    }
    if (!bt_type_allowed(type) || !safe_bt_addr(saved) || strcasecmp(saved, address) != 0) return 0;
    return saved_keyboard_type(address, profile, profile_len);
}

/* The Bluetooth step before a key press (#550, #288). A Bluetooth device in
   DeviceList (Transport 32) is the stock engine's: it connects it with the
   device's own type (fire, btkeyboard, ...) when an activity starts and sends
   keys over hal's hid.report, never dropping or re-connecting a link for a
   press. The physical remote leaves it at that, and so does this: the
   engine's link is not ours to drop, and a connect as the hub's saved
   profile (btkeyboard unless something else was saved) is the wrong type for
   a Fire TV. Only a Melodious keyboard pairing (melodious_keyboard_profile)
   is connected here, as the type it was saved with. A device with no usable
   address still gets ensure_bt_address_connection's error. 0 nothing to do,
   1 connected now, -1 failed (detail says why). */
static int bt_press_preconnect(const char *device_id, char *detail, size_t detail_len) {
    char address[32], profile[40];
    int mine;
    if (detail && detail_len) detail[0] = 0;
    if (!find_ir_bluetooth_target(device_id, address, sizeof(address))) return 0;
    mine = melodious_keyboard_profile(address, profile, sizeof(profile));
    if (!mine && safe_bt_addr(address) && strcmp(address, "00:00:00:00:00:00") != 0) return 0;
    return ensure_bt_address_connection(device_id, address, mine ? profile : NULL, detail, detail_len);
}

/* The reconnect after a cancelled pairing (routes_pairing.c), by the same
   rule as a press. That flow pairs a device through the engine, and this
   used to connect it as the hub's saved profile and then save it as the
   target: the wrong type for a Fire TV, and a second source of stale
   targets. */
int ensure_ir_bluetooth_connection(const char *device_id, char *detail, size_t detail_len) {
    return bt_press_preconnect(device_id, detail, detail_len);
}

/* The holdaction "action" value: an IRCommand, as a JSON string inside the
 * params JSON (so its quotes are escaped). */
static void format_ir_action(char *buf, size_t len, const char *device_id, const char *command) {
    snprintf(buf, len, "{\\\"type\\\":\\\"IRCommand\\\",\\\"deviceId\\\":\\\"%s\\\",\\\"command\\\":\\\"%s\\\"}", device_id, command);
}


static int send_ir_command_action_ex(const char *device_id, const char *command, const char *source, const char *run_id, char *out, size_t outlen) {
    char hub_id[64];
    char action[512], params[768];
    char bt_detail[256];
    int bt_connection;
    if (!load_hub_id(hub_id, sizeof(hub_id))) {
        snprintf(out, outlen, "Hub ID is missing. Re-run the root tool or reinstall with the numeric Hub ID printed as hub_id=...");
        log_ir_event(source, run_id, device_id, command, out);
        return SEND_NOT_SENT;
    }
    bt_connection = bt_press_preconnect(device_id, bt_detail, sizeof(bt_detail));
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
    /* In-process over HBus: no shell, no helper exec.  An answer that never
       came back is "outcome unknown", never a success and never re-sent. */
    hub_engine_call(hub_id, "harmony.engine?holdaction", params, out, outlen);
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

long long hold_now_ms(void) {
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

int hold_send_all(int fd, const unsigned char *data, size_t len) {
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
    bt = bt_press_preconnect(device_id, bt_detail, sizeof(bt_detail));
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
    int split;
    if (!raw || rawlen < 8) return -1;
    raw[0] = 0;
    /* The broker's lane 3 takes ir.cap, so a capture window never parks a
       button press; the in-process client and the helper exec stay as the
       fallback. */
    run_hal_long_call("ir.cap", "{\"timeout\":15000}", 20, 1, reply, sizeof(reply));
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

void handle_ir_send(int fd, const struct request *req) {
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

void render_ir_send_json(int fd, const struct request *req) {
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

void render_ir_batch_send_json(int fd, const struct request *req) {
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

void render_ir_cancel_json(int fd, const struct request *req) {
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

void render_ir_lab_target_json(int fd) {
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

void render_ir_lab_clear_json(int fd, const struct request *req) {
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

void render_ir_test_learned_json(int fd, const struct request *req) {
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

void handle_ir_device(int fd, const struct request *req) {
    char device_id[64], name[128], manufacturer[128], model[128], type[80], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "manufacturer", manufacturer, sizeof(manufacturer));
    form_value(req->body, "model", model, sizeof(model));
    form_value(req->body, "type", type, sizeof(type));
    update_ir_device(device_id, name, manufacturer, model, type, msg, sizeof(msg));
    render_page(fd, msg);
}

void handle_ir_new_device(int fd, const struct request *req) {
    char name[128], manufacturer[128], model[128], type[80], msg[512];
    form_value(req->body, "name", name, sizeof(name));
    form_value(req->body, "manufacturer", manufacturer, sizeof(manufacturer));
    form_value(req->body, "model", model, sizeof(model));
    form_value(req->body, "type", type, sizeof(type));
    create_ir_device(name, manufacturer, model, type, msg, sizeof(msg));
    render_page(fd, msg);
}

void handle_ir_command(int fd, const struct request *req) {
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

void handle_ir_update_command(int fd, const struct request *req) {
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

void handle_irdb_import(int fd, const struct request *req) {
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

void render_irdb_import_json(int fd, const struct request *req) {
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

void handle_ir_capture(int fd, const struct request *req) {
    char reply[4096], msg[4608];
    (void)req;
    capture_ir_command_action(reply, sizeof(reply));
    snprintf(msg, sizeof(msg), "Capture result: %s", reply);
    render_page(fd, msg);
}

void handle_ir_delete_device(int fd, const struct request *req) {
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

void handle_ir_delete_command(int fd, const struct request *req) {
    char device_id[64], command[128], msg[512];
    form_value(req->body, "deviceId", device_id, sizeof(device_id));
    form_value(req->body, "command", command, sizeof(command));
    delete_ir_command(device_id, command, msg, sizeof(msg));
    render_page(fd, msg);
}

