/*
 * Built-in IR protocols: every BUILTIN_PROTOCOLS record must pass the hub's
 * own catalog validator, Cambridge 32 Bit Dual (55) must be one of them, and
 * the mixed-protocol Apple TV 4K command set (16 Toshiba 32 Bit plus
 * Pause/Play/Select on Cambridge) must import complete onto a blank hub
 * with an empty ProtocolList and nothing bundled. Includes the real source;
 * run.sh points DeviceList/ProtocolList into a temporary directory. Nothing
 * touches a hub.
 */
#define PAIRING_MARKER_DIR "/nonexistent-codex-catalog-builtin-test/markers"
#define main codex_webui_main
#include "../webui_test_unity.c"
#undef main

static int failures, checks;

static void expect(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

static void write_file_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void test_builtin_records_validate(void) {
    expect("the hub has seven built-in protocols", BUILTIN_PROTOCOL_COUNT == 7, NULL);
    for (int i = 0; i < BUILTIN_PROTOCOL_COUNT; i++) {
        const char *json = BUILTIN_PROTOCOLS[i].json;
        int id = 0;
        char name[128], label[160];
        name[0] = 0;
        /* validate_protocol_object's end points at the closing brace. */
        int ok = validate_protocol_object(json, json + strlen(json) - 1, &id, name, sizeof(name));
        snprintf(label, sizeof(label), "validator accepts built-in %s", BUILTIN_PROTOCOLS[i].name);
        expect(label, ok, NULL);
        snprintf(label, sizeof(label), "built-in %s record carries its table id and name", BUILTIN_PROTOCOLS[i].name);
        expect(label, id == BUILTIN_PROTOCOLS[i].id && strcmp(name, BUILTIN_PROTOCOLS[i].name) == 0, name);
    }
    int idx = builtin_protocol_index_by_name("Cambridge 32 Bit Dual");
    expect("Cambridge 32 Bit Dual is a built-in protocol", idx >= 0, NULL);
    expect("Cambridge 32 Bit Dual is protocol 55",
           idx >= 0 && BUILTIN_PROTOCOLS[idx].id == 55 && builtin_protocol_index_by_id(55) == idx, NULL);
}

/* Logitech's Apple TV 4K (global id 274100) command set as catalog rows. */
static const char *APPLE_TV_BODY =
    "{\"deviceId\":\"7500\",\"commands\":["
    "{\"name\":\"Back\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E1C080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"DirectionDown\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E13080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"DirectionLeft\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E19080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"DirectionRight\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E16080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"DirectionUp\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E15080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"FastForward\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E16080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Home\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E1C080_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat_Repeat)()():3\",\"raw\":\"\"},"
    "{\"name\":\"Menu\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E1C080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Pair\",\"keycode\":\"G:Toshiba 32 Bit:(0x07E14080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Pause\",\"keycode\":\"G:Cambridge 32 Bit Dual:(0x881E057F_0x881E5F7F)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Play\",\"keycode\":\"G:Cambridge 32 Bit Dual:(0x881E057F_0x881E5F7F)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Reboot\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E11880)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Rewind\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E19080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Select\",\"keycode\":\"G:Cambridge 32 Bit Dual:(0x881EC57F_0x881E5F7F)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"SkipBack\",\"keycode\":\"G:Toshiba 32 Bit:(0xA7E1A480)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"SkipForward\",\"keycode\":\"G:Toshiba 32 Bit:(0xA7E1C480)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"Stop\",\"keycode\":\"G:Toshiba 32 Bit:(0xA7E18C80)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"UnPair\",\"keycode\":\"G:Toshiba 32 Bit:(0x07E12080)(Repeat)():3\",\"raw\":\"\"},"
    "{\"name\":\"VideoMode\",\"keycode\":\"G:Toshiba 32 Bit:(0x77E1E880)(Repeat)():3\",\"raw\":\"\"}"
    "]}";

static void test_blank_hub_imports_all_19(void) {
    char device_id[64], msg[512];
    struct catalog_command *commands = NULL;
    struct catalog_protocol *protocols = NULL;
    int count = 0, proto_count = 0;
    write_file_text(DEVICE_LIST,
        "{\"DevicesWithFeatures\":[{\"Device\":{\"Id-\":7500,\"Name\":\"Apple TV\",\"Transport\":1},"
        "\"Commands\":[],\"DeviceFeatures\":[]}]}");
    write_file_text(PROTOCOL_LIST, "{\"Protocols\":[]}");
    int rc = parse_catalog_import(APPLE_TV_BODY, device_id, sizeof(device_id),
                                  &commands, &count, &protocols, &proto_count, msg, sizeof(msg));
    expect("the Apple TV import body parses as 19 commands with nothing bundled",
           rc == 0 && count == 19 && proto_count == 0, msg);
    if (rc == 0) rc = bulk_import_catalog_commands(device_id, commands, count, protocols, proto_count, msg, sizeof(msg));
    expect("a blank hub imports all 19 Apple TV commands", rc == 0 && strstr(msg, "Imported: 19") != NULL, msg);
    free_catalog_commands(commands, count);
    free_catalog_protocols(protocols, proto_count);

    char *devices = read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, NULL);
    expect("Select is stored on protocol 55",
           devices && strstr(devices, "\"Name\":\"Select\"") != NULL && strstr(devices, "\"ProtocolId\":55") != NULL, devices);
    free(devices);
    char *protos = read_file_alloc(PROTOCOL_LIST, MAX_RESOURCE_FILE, NULL);
    expect("the import appended the Cambridge and Toshiba records to ProtocolList",
           protos && protocol_list_has_id(protos, 55) && protocol_list_has_id(protos, 2), protos);
    free(protos);
}

int main(void) {
    test_builtin_records_validate();
    test_blank_hub_imports_all_19();
    if (failures) {
        printf("catalog-builtin: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    printf("catalog-builtin: all %d checks passed\n", checks);
    return 0;
}
