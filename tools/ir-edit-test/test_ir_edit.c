/*
 * #324: editing a command as an IR code must not turn a command the engine
 * sends over the network (a Roku's, TransportType 64) into an IR command.
 * update_ir_command refuses it and leaves DeviceList as it was; IR commands
 * (TransportType 1, or none) still edit as before. Includes the real source;
 * run.sh points DeviceList into a temporary directory. Nothing touches a hub.
 */
#define PAIRING_MARKER_DIR "/nonexistent-codex-ir-edit-test/markers"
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

/*
 * #784: deleting a device leaves its channel list (CD_<number>.json) on the
 * hub, so a new device must not get that number. The project's own create and
 * delete code, on files in the temporary directory.
 */
static const char *OLD_LIST =
    "{\"id\":\"old\",\"services\":{\"{svc}\":{\"dialPositions\":["
    "{\"name\":\"News\",\"number\":\"702\",\"station\":\"s1\"}]}}}";

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static const char *list_path(long id) {
    static char path[512];
    snprintf(path, sizeof(path), "%s/CD_%ld.json", RESOURCES_DIR, id);
    return path;
}

static int list_unchanged(long id) {
    char *now = read_file_alloc(list_path(id), MAX_RESOURCE_FILE, NULL);
    int same = now && strcmp(now, OLD_LIST) == 0;
    free(now);
    return same;
}

/* The new device's number, or -1 when the hub didn't add it. */
static long add(const char *name) {
    char msg[512], id[32] = "";
    if (create_ir_device_ex(name, "Acme", "X1", "Media Player", msg, sizeof(msg), id, sizeof(id)) != 0) return -1;
    return atol(id);
}

static int delete_device(long id) {
    char msg[512], text[32];
    snprintf(text, sizeof(text), "%ld", id);
    return delete_ir_device(text, msg, sizeof(msg));
}

static int device_listed(long id) {
    char *raw = read_list();
    char own[96];
    int found;
    /* A device made here reads the list its ContentProfileKey names. */
    snprintf(own, sizeof(own), "\"ContentProfileKey\":%ld,", id);
    found = raw && strstr(raw, own) != NULL;
    free(raw);
    return found;
}

static void empty_hub(void) {
    put(DEVICE_LIST, "{\"DevicesWithFeatures\":[]}");
    put(ACTIVITY_LIST, "{\"Activities\":[]}");
    put(MAP_LIST, "{\"ButtonMaps\":[]}");
    put(FUNCTION_LIST, "{\"FunctionMaps\":[]}");
    mkdir(RESOURCES_DIR, 0755);
}

static void test_new_device_passes_over_a_kept_list(void) {
    long receiver, box, next;
    empty_hub();
    receiver = add("Receiver");
    box = add("Cable box");
    expect("a new device gets the number after the highest", receiver > 0 && box == receiver + 1, NULL);
    expect("the box can be deleted", delete_device(box) == 0 && !device_listed(box), NULL);
    expect("its number is free again when it left no list", add("Cable box") == box, NULL);

    put(list_path(box), OLD_LIST);
    expect("deleting a box leaves its list", delete_device(box) == 0 && list_unchanged(box), NULL);
    next = add("Another box");
    expect("a new device passes over the number of a list left behind", next == box + 1, NULL);
    expect("it has its own number as its key, not the deleted box's", device_listed(next) && !device_listed(box), NULL);
    expect("the list left behind is unchanged", list_unchanged(box), NULL);

    put(list_path(next + 1), OLD_LIST);
    put(list_path(next + 2), OLD_LIST);
    chmod(list_path(next + 2), 0);
    expect("several lists in a row, one of them unreadable, are all passed over", add("Third box") == next + 3, NULL);
    chmod(list_path(next + 2), 0644);
    expect("and all stay as they were", list_unchanged(next + 1) && list_unchanged(next + 2), NULL);
}

static void test_first_number_passes_over_a_kept_list(void) {
    /* With only Logitech's lower numbers the first one comes from the clock. */
    long first = 90000000 + (long)(time(NULL) % 9000000);
    int i;
    write_fixture();
    for (i = 0; i < 20; i++) put(list_path(first + i), OLD_LIST);
    expect("the first number made here passes over a list too", add("Box") == first + 20, NULL);
}

static void test_unknown_number_is_not_given_out(void) {
    char *before, *after;
    empty_hub();
    expect("a device to delete later is added", add("Receiver") > 0, NULL);
    before = read_list();
    unlink(RESOURCE_RELOAD_FLAG);
    /* A file where the folder should be: the lookup fails, but not with "no
       such file", so nothing says whether the number has a list. */
    rename(RESOURCES_DIR, TEST_DIR "/resources.away");
    put(RESOURCES_DIR, "");
    expect("a number the hub can't check is not given out", add("Cable box") == -1, NULL);
    after = read_list();
    expect("DeviceList is unchanged", before && after && strcmp(before, after) == 0, after);
    expect("and no reload is asked for", access(RESOURCE_RELOAD_FLAG, F_OK) != 0, NULL);
    unlink(RESOURCES_DIR);
    rename(TEST_DIR "/resources.away", RESOURCES_DIR);
    expect("the device is added once the hub can check", add("Cable box") > 0, NULL);
    free(before);
    free(after);
}

int main(void) {
    test_network_command_is_not_rewritten();
    test_ir_commands_still_edit();
    test_new_device_passes_over_a_kept_list();
    test_first_number_passes_over_a_kept_list();
    test_unknown_number_is_not_given_out();
    if (failures) {
        printf("ir-edit: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    printf("ir-edit: all %d checks passed\n", checks);
    return 0;
}
