/* Host tests for row-backed plugin commands. Includes the production manifest
 * validator, settings normalizer and commit projection; no hub is contacted. */
#ifndef TEST_DIR
#define TEST_DIR "/tmp/melodious-row-commands-commit"
#endif
#include "../../payload/source/plugins/wire.h"
#undef PLUGIN_ROOT
#define PLUGIN_ROOT TEST_DIR "/plugins"
#include "../../payload/source/plugins/store.h"
#undef PLUGIN_INSTALL_LOCK
#define PLUGIN_INSTALL_LOCK TEST_DIR "/install.lock"
#include "../../payload/source/plugins/package.c"
#include "../../payload/source/webui/routes_plugin_devices.c"

volatile sig_atomic_t plugin_stopping;

static char *commit_request, *commit_state;
static size_t commit_request_len, commit_state_len;
static int stage_calls, writer_calls;

char *read_file_alloc(const char *path, size_t maxlen, size_t *outlen)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *text = malloc(maxlen + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }
    size_t got = fread(text, 1, maxlen, file);
    fclose(file);
    text[got] = 0;
    *outlen = got;
    return text;
}

int safe_label(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!s[0]) return 0;
    while (*p) {
        if (*p < 32 || *p == 127 || *p == '"' || *p == '\\') return 0;
        p++;
    }
    return 1;
}

FILE *send_json_start(int fd, const char *status)
{
    FILE *out = fdopen(dup(fd), "w");
    if (out) fprintf(out, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n", status);
    return out;
}

void json_write_string(FILE *out, const char *text)
{
    fputc('"', out);
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '"' || *p == '\\') fputc('\\', out);
        if (*p < 32 || *p == 127) fprintf(out, "\\u%04x", *p);
        else fputc(*p, out);
    }
    fputc('"', out);
}

int offline_writer_lock(void)
{
    return open(TEST_DIR "/writer.lock", O_RDWR | O_CREAT, 0600);
}

int offline_writer_request_locked(const char *request, size_t request_len, const char *request_id,
                                  char *reply, size_t reply_len, char *msg, size_t msg_len)
{
    (void)request_id;
    writer_calls++;
    free(commit_request);
    commit_request = malloc(request_len + 1);
    if (commit_request) {
        memcpy(commit_request, request, request_len);
        commit_request[request_len] = 0;
        commit_request_len = request_len;
    }
    if (reply && reply_len) reply[0] = 0;
    if (msg && msg_len) msg[0] = 0;
    return commit_request ? 0 : -1;
}

int plugin_read_record(const char *root, unsigned index, char *id,
                       unsigned *generation, unsigned *previous)
{
    (void)root;
    if (index != 0) return 0;
    snprintf(id, PLUGIN_ID_SIZE, "example.rowcommands");
    *generation = 1;
    *previous = 0;
    return 1;
}

int plugin_read_settings(const char *root, const char *plugin, const char *device,
                         const char *revision, char *settings)
{
    (void)root; (void)plugin; (void)device; (void)revision; (void)settings;
    return 0;
}

int plugin_stage_settings(const char *root, const char *plugin, const char *device,
                          const char *revision, const char *settings, size_t len)
{
    (void)root; (void)plugin; (void)device; (void)revision;
    stage_calls++;
    if (len > PLUGIN_SETTINGS_MAX) return 0;
    free(commit_state);
    commit_state = malloc(len + 1);
    if (!commit_state) return 0;
    memcpy(commit_state, settings, len);
    commit_state[len] = 0;
    commit_state_len = len;
    return 1;
}

void plugin_clean_settings(const char *root, const char *plugin, const char *device,
                           const char *keep, const char *previous)
{
    (void)root; (void)plugin; (void)device; (void)keep; (void)previous;
}

void plugin_discard_settings(const char *root, const char *plugin, const char *device,
                             const char *revision)
{
    (void)root; (void)plugin; (void)device; (void)revision;
}

static int checks, failures;

static void check(const char *name, int ok)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL %s\n", name);
    }
}

static char *read_fixture(const char *path, size_t *len)
{
    FILE *file = fopen(path, "rb");
    if (!file) return NULL;
    char *text = NULL;
    size_t used = 0, cap = 4096;
    text = malloc(cap + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }
    for (;;) {
        if (used == cap) {
            cap *= 2;
            char *larger = realloc(text, cap + 1);
            if (!larger) {
                free(text);
                fclose(file);
                return NULL;
            }
            text = larger;
        }
        size_t got = fread(text + used, 1, cap - used, file);
        used += got;
        if (!got) break;
    }
    fclose(file);
    text[used] = 0;
    *len = used;
    return text;
}

static int valid_manifest(const char *text, size_t len)
{
    struct package package = {0};
    package.bytes = calloc(len + 8, 1);
    if (!package.bytes) return 0;
    memcpy(package.bytes, "MPK1", 4);
    plugin_put_u32(package.bytes + 4, (uint32_t)len);
    memcpy(package.bytes + 8, text, len);
    package.size = len + 8;
    package.manifest_len = len;
    int ok = manifest_valid(&package);
    free(package.bytes);
    return ok;
}

static char *replace_once(const char *source, const char *needle, const char *replacement)
{
    const char *found = strstr(source, needle);
    if (!found) return NULL;
    size_t prefix = (size_t)(found - source);
    char *out = malloc(strlen(source) + strlen(replacement) + 1);
    if (!out) return NULL;
    memcpy(out, source, prefix);
    strcpy(out + prefix, replacement);
    strcpy(out + prefix + strlen(replacement), found + strlen(needle));
    return out;
}

static char *replace_all(const char *source, const char *needle, const char *replacement)
{
    char *out = NULL;
    size_t len = 0;
    FILE *stream = open_memstream(&out, &len);
    if (!stream) return NULL;
    const char *rest = source;
    for (;;) {
        const char *found = strstr(rest, needle);
        if (!found) {
            fputs(rest, stream);
            break;
        }
        fwrite(rest, 1, (size_t)(found - rest), stream);
        fputs(replacement, stream);
        rest = found + strlen(needle);
    }
    if (fclose(stream) != 0) {
        free(out);
        return NULL;
    }
    return out;
}

static char *protocol_one(const char *source)
{
    char *min = replace_once(source, "\"minMinor\": 2", "\"minMinor\": 1");
    if (!min) return NULL;
    char *both = replace_once(min, "\"maxMinor\": 2", "\"maxMinor\": 1");
    free(min);
    return both;
}

static char *with_fixed_commands(const char *source, int extra)
{
    static const char needle[] =
        "      {\"id\": \"poweroff\", \"label\": \"Power Off\", \"mode\": \"once\"}\n    ],";
    char *replacement = NULL;
    size_t len = 0;
    FILE *stream = open_memstream(&replacement, &len);
    if (!stream) return NULL;
    fputs("      {\"id\": \"poweroff\", \"label\": \"Power Off\", \"mode\": \"once\"}", stream);
    for (int i = 0; i < extra; i++) {
        fprintf(stream, ",\n      {\"id\": \"extra%d\", \"label\": \"Extra %d\", \"mode\": \"once\"}", i, i);
    }
    fputs("\n    ],", stream);
    if (fclose(stream) != 0) {
        free(replacement);
        return NULL;
    }
    char *out = replace_once(source, needle, replacement);
    free(replacement);
    return out;
}

static int parse_manifest(struct semantic_json_doc *doc, const char *text, size_t len)
{
    memset(doc, 0, sizeof(*doc));
    return plugin_json(doc, text, len);
}

struct projection {
    char *state, *json;
    size_t state_len;
    const char *error;
};

static void projection_done(struct projection *result)
{
    free(result->state);
    free(result->json);
    memset(result, 0, sizeof(*result));
}

static struct projection project(const struct semantic_json_doc *manifest, const char *type_id,
                                 const char *body_text)
{
    struct projection result = {0};
    struct semantic_json_doc body = {0}, current = {0};
    if (!plugin_json(&body, body_text, strlen(body_text))) {
        result.error = "invalid_test_body";
        return result;
    }
    int type = plugin_find_id(manifest, plugin_field(manifest, 0, "types"), type_id);
    FILE *state = open_memstream(&result.state, &result.state_len);
    if (type < 0 || !state) {
        result.error = "invalid_test_type";
        goto done;
    }
    fprintf(state, "{\"typeId\":\"%s\",\"values\":", type_id);
    int ok = plugin_values(state, manifest, plugin_field(manifest, type, "settings"),
                           &body, plugin_field(&body, 0, "values"), NULL, -1, type);
    fputc('}', state);
    if (fclose(state) != 0 || !ok) {
        result.error = "invalid_device_settings";
        goto done;
    }
    if (result.state_len > plugin_settings_cap(manifest)) {
        result.error = "settings_too_large";
        goto done;
    }
    if (!plugin_json(&current, result.state, result.state_len)) {
        result.error = "invalid_normalized_settings";
        goto done;
    }
    FILE *json = open_memstream(&result.json, &(size_t){0});
    if (!json) {
        result.error = "out_of_memory";
        goto done;
    }
    fputs("{\"ok\":true", json);
    result.error = plugin_projection(json, manifest, type, &current,
                                     plugin_field(&current, 0, "values"));
    fputc('}', json);
    fclose(json);

done:
    free(body.nodes);
    free(current.nodes);
    return result;
}

static int command_count(const char *json)
{
    struct semantic_json_doc doc;
    if (!json || !plugin_json(&doc, json, strlen(json))) return -1;
    int commands = plugin_field(&doc, 0, "commands"), count = 0;
    for (int node = plugin_array_first(&doc, commands); node >= 0; node = doc.nodes[node].next_sibling)
        count++;
    free(doc.nodes);
    return count;
}

static int command_is(const char *json, int wanted, const char *name, const char *value, int row)
{
    struct semantic_json_doc doc;
    if (!json || !plugin_json(&doc, json, strlen(json))) return 0;
    int commands = plugin_field(&doc, 0, "commands"), index = 0, ok = 0;
    for (int node = plugin_array_first(&doc, commands); node >= 0; node = doc.nodes[node].next_sibling) {
        if (index++ != wanted) continue;
        ok = plugin_json_eq(&doc, plugin_field(&doc, node, "name"), SEMANTIC_JSON_STRING, name) &&
            plugin_json_eq(&doc, plugin_field(&doc, node, "value"), SEMANTIC_JSON_STRING, value) &&
            (row < 0 || plugin_json_type(&doc, plugin_field(&doc, node, "rowCommand"),
                                        row ? SEMANTIC_JSON_TRUE : SEMANTIC_JSON_FALSE) ||
             (!row && plugin_field(&doc, node, "rowCommand") < 0));
    }
    free(doc.nodes);
    return ok;
}

static char *value_body(const size_t lengths[4], size_t note_len)
{
    char *body = NULL;
    size_t len = 0;
    FILE *stream = open_memstream(&body, &len);
    if (!stream) return NULL;
    fputs("{\"values\":{\"commands\":[", stream);
    for (int i = 0; i < 4; i++) {
        fprintf(stream, "%s{\"label\":\"Row %d\",\"slot\":\"cmd%d\",\"value\":\"",
                i ? "," : "", i + 1, i + 1);
        for (size_t j = 0; j < lengths[i]; j++) fputc('x', stream);
        fputs("\"}", stream);
    }
    fputs("],\"note\":\"", stream);
    for (size_t j = 0; j < note_len; j++) fputc('n', stream);
    fputs("\"}}", stream);
    if (fclose(stream) != 0) {
        free(body);
        return NULL;
    }
    return body;
}

static char *rows_body(int count)
{
    char *body = NULL;
    size_t len = 0;
    FILE *stream = open_memstream(&body, &len);
    if (!stream) return NULL;
    fputs("{\"values\":{\"commands\":[", stream);
    for (int i = 0; i < count; i++) {
        fprintf(stream, "%s{\"label\":\"Row %d\",\"slot\":\"cmd%d\",\"value\":\"\"}",
                i ? "," : "", i + 1, i + 1);
    }
    fputs("]}}", stream);
    if (fclose(stream) != 0) {
        free(body);
        return NULL;
    }
    return body;
}

static char *android_text_body(size_t len)
{
    char *body = NULL;
    size_t used = 0;
    FILE *stream = open_memstream(&body, &used);
    if (!stream) return NULL;
    fputs("{\"values\":{\"host\":\"192.168.1.20\",\"inputs\":\"", stream);
    for (size_t i = 0; i < len; i++) fputc('x', stream);
    fputs("\"}}", stream);
    if (fclose(stream) != 0) {
        free(body);
        return NULL;
    }
    return body;
}

static char *one_row(const char *label, const char *slot)
{
    char *body = NULL;
    size_t len = 0;
    FILE *stream = open_memstream(&body, &len);
    if (!stream) return NULL;
    fprintf(stream, "{\"values\":{\"commands\":[{\"label\":\"%s\"", label);
    if (slot) fprintf(stream, ",\"slot\":\"%s\"", slot);
    fputs("}]}}", stream);
    if (fclose(stream) != 0) {
        free(body);
        return NULL;
    }
    return body;
}

static void make_test_directory(const char *path)
{
    if (mkdir(path, 0700) != 0 && errno != EEXIST) {
        perror(path);
        exit(2);
    }
}

static void prepare_commit_manifest(const char *fixture, size_t fixture_len)
{
    make_test_directory(TEST_DIR);
    make_test_directory(PLUGIN_ROOT);
    make_test_directory(PLUGIN_ROOT "/slots");
    make_test_directory(PLUGIN_ROOT "/slots/example.rowcommands");
    make_test_directory(PLUGIN_ROOT "/slots/example.rowcommands/1");
    FILE *file = fopen(PLUGIN_ROOT "/slots/example.rowcommands/1/manifest.json", "wb");
    if (!file || fwrite(fixture, 1, fixture_len, file) != fixture_len || fclose(file) != 0) {
        perror("commit manifest");
        exit(2);
    }
}

static int commit_device(const char *body_text, char *response, size_t cap)
{
    struct semantic_json_doc body;
    if (!plugin_json(&body, body_text, strlen(body_text))) return 0;
    free(commit_request);
    free(commit_state);
    commit_request = commit_state = NULL;
    commit_request_len = commit_state_len = 0;
    stage_calls = writer_calls = 0;
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return 0;
    save_plugin_device(sockets[0], &body, "example.rowcommands");
    close(sockets[0]);
    ssize_t used = read(sockets[1], response, cap - 1);
    close(sockets[1]);
    if (used < 0) used = 0;
    response[used] = 0;
    free(body.nodes);
    int status = 0;
    sscanf(response, "HTTP/1.%*d %d", &status);
    return status;
}

int main(void)
{
    size_t fixture_len, old_len, android_len;
    char *fixture = read_fixture("tools/plugins/fixtures/row-commands.json", &fixture_len);
    char *old = read_fixture("tools/plugins/fixtures/lan-dimmer.json", &old_len);
    char *android = read_fixture("payload/plugins/com.melodious.androidtv/manifest.json", &android_len);
    check("fixture files read", fixture && old && android);
    if (!fixture || !old || !android) return 2;
    prepare_commit_manifest(fixture, fixture_len);
    check("row fixture validates", valid_manifest(fixture, fixture_len));
    check("old 1.0 manifest still validates", valid_manifest(old, old_len));
    check("legacy Android TV manifest still validates", valid_manifest(android, android_len));
    char *changed = replace_once(android, "\"maxLength\": 12288", "\"maxLength\": 1024");
    check("a legacy 1024-byte declaration remains valid", changed && valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = replace_once(fixture,
        "    \"commands\": [\n"
        "      {\"id\": \"poweron\", \"label\": \"Power On\", \"mode\": \"once\"},\n"
        "      {\"id\": \"poweroff\", \"label\": \"Power Off\", \"mode\": \"once\"}\n"
        "    ],",
        "    \"commands\": [],");
    char *row_only_power = changed ? replace_once(changed,
        "\"power\": {\"mode\": \"discrete\", \"on\": \"poweron\", \"off\": \"poweroff\"}",
        "\"power\": {\"mode\": \"none\"}") : NULL;
    check("a type can use only row-backed commands",
          row_only_power && valid_manifest(row_only_power, strlen(row_only_power)));
    free(row_only_power);
    free(changed);

    changed = protocol_one(fixture);
    check("row commands require minor 2", changed && !valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = replace_once(fixture, "\"slotField\": \"slot\"", "\"slotField\": \"missing\"");
    check("rowCommands must name a real slot field", changed && !valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = replace_once(fixture, "\"maxRows\": 32", "\"maxRows\": 33");
    check("33 manifest rows are rejected", changed && !valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = replace_all(fixture, "\"maxLength\": 2048", "\"maxLength\": 2049");
    check("2049-byte manifest text is rejected at minor 2", changed && !valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = replace_all(fixture, "\"maxLength\": 2048", "\"maxLength\": 2049");
    char *range = changed ? replace_once(changed, "\"minMinor\": 2", "\"minMinor\": 0") : NULL;
    check("a wide protocol range cannot bypass the text cap", range && !valid_manifest(range, strlen(range)));
    free(range);
    free(changed);
    changed = with_fixed_commands(fixture, 30);
    check("32 fixed plus 32 slots fits the 64-command limit", changed && valid_manifest(changed, strlen(changed)));
    free(changed);
    changed = with_fixed_commands(fixture, 31);
    check("33 fixed plus 32 slots exceeds the 64-command limit", changed && !valid_manifest(changed, strlen(changed)));
    free(changed);

    struct semantic_json_doc manifest;
    check("fixture parses", parse_manifest(&manifest, fixture, fixture_len));
    struct projection result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":["
        "{\"label\":\"First\",\"slot\":\"cmd2\",\"value\":\"A\"},"
        "{\"label\":\"\",\"slot\":\"cmd3\",\"value\":\"unused\"},"
        "{\"label\":\"Second\",\"slot\":\"cmd1\",\"value\":\"B\"}]}}");
    check("used rows project and an empty label is omitted", !result.error && command_count(result.json) == 4);
    check("fixed commands keep their identity", command_is(result.json, 0, "Power On", "poweron", 0) &&
          command_is(result.json, 1, "Power Off", "poweroff", 0));
    check("row order does not change slot identity", command_is(result.json, 2, "First", "cmd2", 1) &&
          command_is(result.json, 3, "Second", "cmd1", 1));
    check("unused value is not stored", result.state && !strstr(result.state, "unused"));
    projection_done(&result);

    result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":["
        "{\"label\":\"Second\",\"slot\":\"cmd1\",\"value\":\"B\"},"
        "{\"label\":\"First\",\"slot\":\"cmd2\",\"value\":\"A\"},"
        "{\"label\":\"Third\",\"slot\":\"cmd3\",\"value\":\"C\"}]}}");
    check("reordering and adding rows preserves ids and adds one command",
          !result.error && command_count(result.json) == 5 &&
          command_is(result.json, 2, "Second", "cmd1", 1) &&
          command_is(result.json, 3, "First", "cmd2", 1) &&
          command_is(result.json, 4, "Third", "cmd3", 1));
    projection_done(&result);

    result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":[{\"label\":\"Bad!\",\"slot\":\"cmd1\"}]}}");
    check("bad label character has a plain error", result.error && !strcmp(result.error, "invalid_command_label"));
    projection_done(&result);
    result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":["
        "{\"label\":\"Same\",\"slot\":\"cmd1\"},{\"label\":\"same\",\"slot\":\"cmd2\"}]}}");
    check("duplicate labels are case-insensitive", result.error && !strcmp(result.error, "duplicate_command_label"));
    projection_done(&result);
    result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":[{\"label\":\"power on\",\"slot\":\"cmd1\"}]}}");
    check("row labels are unique against fixed commands", result.error &&
          !strcmp(result.error, "duplicate_command_label"));
    projection_done(&result);
    result = project(&manifest, "rowfixture",
        "{\"values\":{\"commands\":["
        "{\"label\":\"One\",\"slot\":\"cmd1\"},{\"label\":\"Two\",\"slot\":\"cmd1\"}]}}");
    check("duplicate slots are rejected", result.error && !strcmp(result.error, "duplicate_command_slot"));
    projection_done(&result);
    result = project(&manifest, "rowfixture", "{\"values\":{\"commands\":[{\"label\":\"One\"}]}}");
    check("a used row needs a slot", result.error && !strcmp(result.error, "invalid_command_slot"));
    projection_done(&result);

    char *long_label_manifest = replace_once(fixture, "\"maxLength\": 48", "\"maxLength\": 2048");
    struct semantic_json_doc long_manifest;
    check("long-label manifest parses", long_label_manifest &&
          parse_manifest(&long_manifest, long_label_manifest, strlen(long_label_manifest)));
    char label[50];
    memset(label, 'a', 49);
    label[49] = 0;
    char *body = one_row(label, "cmd1");
    result = project(&long_manifest, "rowfixture", body);
    check("49-byte row label is rejected by command validation",
          result.error && !strcmp(result.error, "invalid_command_label"));
    projection_done(&result);
    free(body);
    free(long_manifest.nodes);
    free(long_label_manifest);

    body = rows_body(32);
    result = project(&manifest, "rowfixture", body);
    check("32 rows are accepted", !result.error && command_count(result.json) == 34);
    projection_done(&result);
    free(body);
    body = rows_body(33);
    result = project(&manifest, "rowfixture", body);
    check("33 rows are rejected", result.error && !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);
    free(body);
    result = project(&manifest, "rowfixture", "{\"values\":{\"commands\":[null]}}");
    check("a non-object command row is rejected", result.error &&
          !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);

    size_t lengths[4] = {2048, 0, 0, 0};
    body = value_body(lengths, 2048);
    result = project(&manifest, "rowfixture", body);
    check("2048-byte row and note values are accepted", !result.error);
    projection_done(&result);
    free(body);
    lengths[0] = 2049;
    body = value_body(lengths, 0);
    result = project(&manifest, "rowfixture", body);
    check("2049-byte row value is rejected", result.error && !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);
    free(body);
    lengths[0] = 0;
    body = value_body(lengths, 2049);
    result = project(&manifest, "rowfixture", body);
    check("2049-byte note is rejected", result.error && !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);
    free(body);

    memset(lengths, 0, sizeof(lengths));
    body = value_body(lengths, 0);
    result = project(&manifest, "rowfixture", body);
    check("empty values normalize", !result.error);
    size_t needed = result.state_len <= PLUGIN_SETTINGS_MAX ? PLUGIN_SETTINGS_MAX - result.state_len : 0;
    projection_done(&result);
    free(body);
    size_t remaining = needed;
    for (int i = 0; i < 4; i++) {
        lengths[i] = remaining > 2048 ? 2048 : remaining;
        remaining -= lengths[i];
    }
    size_t note_len = remaining;
    remaining = 0;
    check("boundary values fit their individual caps", note_len <= 2048);
    body = value_body(lengths, note_len);
    result = project(&manifest, "rowfixture", body);
    check("exactly 8192 bytes of settings are accepted", !result.error && result.state_len == 8192);
    check("worker frame has room for maximum settings", result.state_len + 512 + 256 < PLUGIN_FRAME_MAX);
    projection_done(&result);
    free(body);
    for (int i = 0; i < 4; i++) {
        if (lengths[i] < 2048) {
            lengths[i]++;
            break;
        }
        if (i == 3) note_len++;
    }
    body = value_body(lengths, note_len);
    result = project(&manifest, "rowfixture", body);
    check("8193 bytes of settings are rejected", result.error && !strcmp(result.error, "settings_too_large") &&
          result.state_len == 8193);
    projection_done(&result);
    free(body);

    struct semantic_json_doc android_manifest;
    check("legacy Android TV manifest parses", parse_manifest(&android_manifest, android, android_len));
    body = android_text_body(512);
    result = project(&android_manifest, "tv", body);
    check("legacy manifest keeps its 512-byte value limit", !result.error);
    projection_done(&result);
    free(body);
    body = android_text_body(513);
    result = project(&android_manifest, "tv", body);
    check("legacy 513-byte value is still rejected", result.error &&
          !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);
    free(body);
    free(android_manifest.nodes);

    changed = replace_once(android, "\"minMinor\": 1", "\"minMinor\": 0");
    range = changed ? replace_once(changed, "\"maxMinor\": 1", "\"maxMinor\": 2") : NULL;
    free(changed);
    changed = range ? replace_once(range, "\"maxLength\": 12288", "\"maxLength\": 512") : NULL;
    free(range);
    check("a wide range with ordinary fields remains valid", changed && valid_manifest(changed, strlen(changed)));
    struct semantic_json_doc wide_manifest;
    check("wide-range manifest parses", changed && parse_manifest(&wide_manifest, changed, strlen(changed)));
    body = android_text_body(513);
    result = project(&wide_manifest, "tv", body);
    check("wide range keeps legacy limits unless minor 2 is required", result.error &&
          !strcmp(result.error, "invalid_device_settings"));
    projection_done(&result);
    free(body);
    free(wide_manifest.nodes);
    free(changed);

    struct semantic_json_doc old_manifest;
    check("old manifest parses", parse_manifest(&old_manifest, old, old_len));
    result = project(&old_manifest, "dimmer", "{\"values\":{\"address\":\"192.168.1.20\"}}");
    check("old fixed-only projection is unchanged", !result.error && command_count(result.json) == 3 &&
          command_is(result.json, 0, "Toggle light", "toggle", 0) &&
          result.state && !strcmp(result.state,
            "{\"typeId\":\"dimmer\",\"values\":{\"address\":\"192.168.1.20\"}}"));
    projection_done(&result);
    free(old_manifest.nodes);

    char response[2048];
    int status = commit_device(
        "{\"deviceId\":\"dev1\",\"typeId\":\"rowfixture\",\"name\":\"Row Device\","
        "\"values\":{\"commands\":["
        "{\"label\":\"First\",\"slot\":\"cmd2\",\"value\":\"A\"},"
        "{\"label\":\"\",\"slot\":\"cmd3\",\"value\":\"unused\"},"
        "{\"label\":\"Second\",\"slot\":\"cmd1\",\"value\":\"B\"}]}}",
        response, sizeof(response));
    check("the real commit handler accepts used rows", status == 200 && stage_calls == 1 && writer_calls == 1);
    check("the commit request carries row labels and stable slots", commit_request &&
          strstr(commit_request, "\"name\":\"First\",\"value\":\"cmd2\"") &&
          strstr(commit_request, "\"name\":\"Second\",\"value\":\"cmd1\"") &&
          strstr(commit_request, "\"rowCommand\":true") && !strstr(commit_request, "cmd3"));
    check("the staged settings omit the unused row", commit_state &&
          strstr(commit_state, "\"label\":\"First\"") &&
          strstr(commit_state, "\"label\":\"Second\"") && !strstr(commit_state, "unused"));
    check("the commit response is successful", strstr(response, "\"ok\":true") != NULL);

    status = commit_device(
        "{\"deviceId\":\"dev1\",\"typeId\":\"rowfixture\",\"name\":\"Row Device\","
        "\"values\":{\"commands\":[{\"label\":\"Bad!\",\"slot\":\"cmd1\"}]}}",
        response, sizeof(response));
    check("an invalid commit is rejected before staging or writing", status == 422 &&
          stage_calls == 0 && writer_calls == 0 && strstr(response, "invalid_command_label"));

    free(commit_request);
    free(commit_state);
    free(manifest.nodes);
    free(android);
    free(old);
    free(fixture);

    if (failures) {
        printf("FAIL plugin row commands: %d of %d checks\n", failures, checks);
        return 1;
    }
    printf("PASS plugin row commands (%d checks)\n", checks);
    return 0;
}
