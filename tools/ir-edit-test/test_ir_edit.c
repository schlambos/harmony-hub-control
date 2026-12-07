/*
 * #324: editing a command as an IR code must not turn a command the engine
 * sends over the network (a Roku's, TransportType 64) into an IR command.
 * update_ir_command refuses it and leaves DeviceList as it was; IR commands
 * (TransportType 1, or none) still edit as before. Includes the real source;
 * run.sh points DeviceList into a temporary directory. Nothing touches a hub.
 */
#define PAIRING_MARKER_DIR "/nonexistent-codex-ir-edit-test/markers"
#define main codex_webui_main
#include "../../payload/source/codex_webui.c"
#undef main

static int failures, checks;

static void expect(const char *name, int ok, const char *detail) {
    checks++;
    if (!ok) {
        printf("FAIL %s%s%s\n", name, detail ? ": " : "", detail ? detail : "");
        failures++;
    }
}

#define ROKU_HOME "{\"Name\":\"Home\",\"Id-\":7101,\"FunctionId-\":1,\"KeyCode\":\"\",\"Raw\":null," \
    "\"TransportType\":64,\"ProtocolId\":77,\"Parameters\":[{\"Key\":\"{c}\",\"Value\":\"Home\"}]}"

static const char *FIXTURE =
    "{\"DevicesWithFeatures\":["
    "{\"Device\":{\"Id-\":7100,\"Name\":\"Roku 4\",\"Manufacturer\":\"Roku\",\"Transport\":64},"
    "\"Commands\":[" ROKU_HOME "],\"DeviceFeatures\":[]},"
    "{\"Device\":{\"Id-\":7200,\"Name\":\"Shield\",\"Transport\":32},"
    "\"Commands\":[{\"Name\":\"Home\",\"Id-\":7201,\"KeyCode\":\"\",\"TransportType\":32}],\"DeviceFeatures\":[]},"
    "{\"Device\":{\"Id-\":7300,\"Name\":\"Amp\",\"Transport\":1},"
    "\"Commands\":[{\"Name\":\"Mute\",\"Id-\":7301,\"KeyCode\":\"\",\"Raw\":\"F61A8P384S1C2\",\"TransportType\":1},"
    "{\"Name\":\"Old\",\"Id-\":7302,\"KeyCode\":\"\",\"Raw\":\"F61A8P384S1C2\"},"
    "{\"Name\":\"Nulled\",\"Id-\":7303,\"KeyCode\":\"\",\"Raw\":\"F61A8P384S1C2\",\"TransportType\":null}],\"DeviceFeatures\":[]},"
    "{\"Device\":{\"Id-\":7400,\"Name\":\"Sony TV\",\"Transport\":65},"
    "\"Commands\":[{\"Name\":\"PowerOn\",\"Id-\":7401,\"KeyCode\":\"\",\"TransportType\":64,\"ProtocolId\":78}],\"DeviceFeatures\":[]}"
    "]}";

static void write_fixture(void) {
    FILE *f = fopen(DEVICE_LIST, "w");
    if (!f) { perror(DEVICE_LIST); exit(2); }
    fputs(FIXTURE, f);
    fclose(f);
}

static char *read_list(void) {
    size_t len = 0;
    return read_file_alloc(DEVICE_LIST, MAX_RESOURCE_FILE, &len);
}

/* Edit a command to a raw IR code (no protocol to install). */
static int edit(const char *device, const char *name, const char *new_name, char *msg, size_t msglen) {
    return update_ir_command(device, name, new_name, "raw", "2", "", "", "F61A8P384S1C2P384S1C2", msg, msglen);
}

static void test_network_command_is_not_rewritten(void) {
    char msg[512];
    write_fixture();
    int rc = edit("7100", "Home", "Home", msg, sizeof(msg));
    char *after = read_list();
    expect("editing a Roku's network command is refused", rc != 0, msg);
    expect("the refusal says why", strstr(msg, "sent over the network") != NULL, msg);
    expect("DeviceList is unchanged", after && strcmp(after, FIXTURE) == 0, after);
    expect("the command keeps TransportType 64 and its parameters", after && strstr(after, ROKU_HOME) != NULL, after);
    free(after);

    write_fixture();
    rc = edit("7100", "Home", "Home Screen", msg, sizeof(msg));
    after = read_list();
    expect("renaming one through the IR editor is refused too", rc != 0, msg);
    expect("and leaves DeviceList unchanged", after && strcmp(after, FIXTURE) == 0, after);
    free(after);

    write_fixture();
    rc = edit("7400", "PowerOn", "PowerOn", msg, sizeof(msg));
    expect("a Sony TV's network command (device 65) is refused", rc != 0, msg);
    write_fixture();
    rc = edit("7200", "Home", "Home", msg, sizeof(msg));
    expect("a Bluetooth command is refused", rc != 0, msg);
}

static void test_ir_commands_still_edit(void) {
    char msg[512];
    const char *names[] = { "Mute", "Old", "Nulled" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        write_fixture();
        int rc = edit("7300", names[i], names[i], msg, sizeof(msg));
        char *after = read_list();
        char label[96];
        snprintf(label, sizeof label, "IR command %s (TransportType 1, missing or null) still edits", names[i]);
        expect(label, rc == 0, msg);
        expect("the edit stored the new IR timing", after && strstr(after, "F61A8P384S1C2P384S1C2") != NULL, after);
        expect("the Roku next to it is untouched", after && strstr(after, ROKU_HOME) != NULL, after);
        free(after);
    }
}

int main(void) {
    test_network_command_is_not_rewritten();
    test_ir_commands_still_edit();
    if (failures) {
        printf("ir-edit: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    printf("ir-edit: all %d checks passed\n", checks);
    return 0;
}
