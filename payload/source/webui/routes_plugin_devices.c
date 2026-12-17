#include "routes_plugin_devices.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "../plugins/package.h"
#include "../plugins/store.h"

#include <math.h>
#include <sys/file.h>

struct plugin_document {
    char *text;
    struct semantic_json_doc json;
};

static void plugin_document_done(struct plugin_document *doc)
{
    free(doc->text);
    free(doc->json.nodes);
}

static int plugin_document_read(struct plugin_document *doc, const char *path, size_t cap, int manifest)
{
    size_t size = 0;
    doc->text = read_file_alloc(path, cap + 1, &size);
    if (!doc->text || size > cap) return 0;
    if (manifest) return plugin_json(&doc->json, doc->text, size);
    return semantic_json_parse(&doc->json, doc->text, size) == 0;
}

static int plugin_manifest_read(struct plugin_document *manifest, const char *id)
{
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        char plugin[PLUGIN_ID_SIZE], path[256];
        unsigned active, previous;
        if (!plugin_read_record(PLUGIN_ROOT, i, plugin, &active, &previous) || strcmp(id, plugin)) continue;
        snprintf(path, sizeof(path), PLUGIN_ROOT "/slots/%s/%u/manifest.json", id, active);
        return plugin_document_read(manifest, path, PLUGIN_MANIFEST_MAX, 1);
    }
    return 0;
}

static int plugin_array_first(const struct semantic_json_doc *doc, int n)
{
    return plugin_json_type(doc, n, SEMANTIC_JSON_ARRAY) ? doc->nodes[n].first_child : -1;
}

static int plugin_find_id(const struct semantic_json_doc *doc, int list, const char *id)
{
    for (int node = plugin_array_first(doc, list); node >= 0; node = doc->nodes[node].next_sibling) {
        if (plugin_json_eq(doc, plugin_field(doc, node, "id"), SEMANTIC_JSON_STRING, id)) return node;
    }
    return -1;
}

static int plugin_text_copy(const struct semantic_json_doc *doc, int node, char *text, size_t cap)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_STRING)) return 0;
    size_t len = doc->nodes[node].end - doc->nodes[node].start;
    if (len >= cap || memchr(doc->text + doc->nodes[node].start, '\\', len)) return 0;
    memcpy(text, doc->text + doc->nodes[node].start, len);
    text[len] = 0;
    return 1;
}

static void plugin_write_literal(FILE *out, const struct semantic_json_doc *doc, int node)
{
    if (node < 0) {
        fputs("null", out);
        return;
    }
    size_t start = doc->nodes[node].start, end = doc->nodes[node].end;
    if (doc->nodes[node].type == SEMANTIC_JSON_STRING) {
        start--;
        end++;
    }
    fwrite(doc->text + start, 1, end - start, out);
}

static int plugin_number(const struct semantic_json_doc *doc, int node, double *value)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_NUMBER)) return 0;
    char *end;
    *value = strtod(doc->text + doc->nodes[node].start, &end);
    return end == doc->text + doc->nodes[node].end && isfinite(*value);
}

static int plugin_setting_matches(const struct semantic_json_doc *a, int one,
                                  const struct semantic_json_doc *b, int two)
{
    if (one < 0 || two < 0 || a->nodes[one].type != b->nodes[two].type) return 0;
    size_t len = a->nodes[one].end - a->nodes[one].start;
    return len == b->nodes[two].end - b->nodes[two].start &&
        !memcmp(a->text + a->nodes[one].start, b->text + b->nodes[two].start, len);
}

static int plugin_values(FILE *out, const struct semantic_json_doc *schema, int fields,
                         const struct semantic_json_doc *given, int values,
                         const struct semantic_json_doc *old, int prior, int type);

static int plugin_legacy_limits(const struct semantic_json_doc *schema)
{
    int protocol = plugin_field(schema, 0, "protocol");
    return plugin_json_uint(schema, plugin_field(schema, protocol, "minMinor"), 0) < 2;
}

static unsigned plugin_settings_cap(const struct semantic_json_doc *schema)
{
    return plugin_legacy_limits(schema) ? 2048 : PLUGIN_SETTINGS_MAX;
}

static int plugin_row_label_field(const struct semantic_json_doc *schema, int type, int field,
                                  char *label, size_t cap)
{
    if (type < 0) return 0;
    int row = plugin_field(schema, type, "rowCommands");
    if (row < 0) return 0;
    char rows[PLUGIN_ID_SIZE], current[PLUGIN_ID_SIZE];
    if (!plugin_text_copy(schema, plugin_field(schema, row, "rowsField"), rows, sizeof(rows)) ||
        !plugin_text_copy(schema, plugin_field(schema, field, "id"), current, sizeof(current))) return -1;
    if (strcmp(rows, current)) return 0;
    return plugin_text_copy(schema, plugin_field(schema, row, "labelField"), label, cap) ? 1 : -1;
}

static int plugin_setting_value(FILE *out, const struct semantic_json_doc *schema, int field,
                                const char *kind, const struct semantic_json_doc *given, int node,
                                const struct semantic_json_doc *old, int prior, int type)
{
    if (!strcmp(kind, "boolean")) {
        if (!plugin_json_type(given, node, SEMANTIC_JSON_TRUE) &&
            !plugin_json_type(given, node, SEMANTIC_JSON_FALSE)) return 0;
    } else if (!strcmp(kind, "number")) {
        double value, min = -1e9, max = 1e9, limit;
        if (!plugin_number(given, node, &value)) return 0;
        if (plugin_number(schema, plugin_field(schema, field, "min"), &limit)) min = limit;
        if (plugin_number(schema, plugin_field(schema, field, "max"), &limit)) max = limit;
        if (value < min || value > max) return 0;
        if (plugin_number(schema, plugin_field(schema, field, "step"), &limit) && limit > 0) {
            double steps = (value - min) / limit;
            if (steps > 1e12) return 0;
            double correction = steps - (long long)(steps + 0.5);
            if (correction < -1e-6 || correction > 1e-6) return 0;
        }
    } else if (!strcmp(kind, "rows")) {
        if (!plugin_json_type(given, node, SEMANTIC_JSON_ARRAY)) return 0;
        int rows = plugin_field(schema, field, "fields");
        unsigned limit = plugin_json_uint(schema, plugin_field(schema, field, "maxRows"), 0);
        char command_label[PLUGIN_ID_SIZE];
        int command_rows = plugin_row_label_field(schema, type, field,
                                                  command_label, sizeof(command_label));
        if (command_rows < 0) return 0;
        unsigned count = 0, seen = 0;
        int previous_row = old ? plugin_array_first(old, prior) : -1;
        fputc('[', out);
        for (int row = plugin_array_first(given, node); row >= 0; row = given->nodes[row].next_sibling) {
            if (++seen > limit) return 0;
            int old_row = previous_row;
            if (previous_row >= 0) previous_row = old->nodes[previous_row].next_sibling;
            if (command_rows && plugin_json_type(given, row, SEMANTIC_JSON_OBJECT)) {
                int label = plugin_field(given, row, command_label);
                if (label < 0 || (plugin_json_type(given, label, SEMANTIC_JSON_STRING) &&
                    given->nodes[label].end == given->nodes[label].start)) continue;
            }
            if (count++) fputc(',', out);
            if (!plugin_values(out, schema, rows, given, row, old, old_row, -1)) return 0;
        }
        fputc(']', out);
        return 1;
    } else if (!strcmp(kind, "enum")) {
        char id[PLUGIN_ID_SIZE];
        if (!plugin_json_id(given, node, id, 0) ||
            plugin_find_id(schema, plugin_field(schema, field, "choices"), id) < 0) return 0;
    } else if (!strcmp(kind, "ip") || !strcmp(kind, "mac")) {
        char text[48];
        struct in_addr ip;
        if (!plugin_text_copy(given, node, text, sizeof(text))) return 0;
        if (!strcmp(kind, "ip") && inet_pton(AF_INET, text, &ip) != 1) return 0;
        if (!strcmp(kind, "mac")) {
            if (strlen(text) != 17) return 0;
            for (size_t i = 0; i < 17; i++)
                if (i % 3 == 2 ? text[i] != ':' : !isxdigit((unsigned char)text[i])) return 0;
        }
    } else if (!strcmp(kind, "text") || !strcmp(kind, "secret")) {
        if (!plugin_json_type(given, node, SEMANTIC_JSON_STRING)) return 0;
        size_t len = given->nodes[node].end - given->nodes[node].start;
        unsigned limit = plugin_json_uint(schema, plugin_field(schema, field, "maxLength"), 256);
        if (len > limit || len > (plugin_legacy_limits(schema) ? 512 : 2048) ||
            (!len && plugin_json_type(schema, plugin_field(schema, field, "required"), SEMANTIC_JSON_TRUE)))
            return 0;
    } else {
        return 0;
    }
    plugin_write_literal(out, given, node);
    return 1;
}

static int plugin_values(FILE *out, const struct semantic_json_doc *schema, int fields,
                         const struct semantic_json_doc *given, int values,
                         const struct semantic_json_doc *old, int prior, int type)
{
    if (!plugin_json_type(given, values, SEMANTIC_JSON_OBJECT)) return 0;
    const char *comma = "";
    fputc('{', out);
    for (int field = plugin_array_first(schema, fields); field >= 0; field = schema->nodes[field].next_sibling) {
        char id[PLUGIN_ID_SIZE], kind[PLUGIN_ID_SIZE], depends[PLUGIN_ID_SIZE];
        if (!plugin_json_id(schema, plugin_field(schema, field, "id"), id, 0) ||
            !plugin_text_copy(schema, plugin_field(schema, field, "kind"), kind, sizeof(kind))) return 0;
        int node = plugin_field(given, values, id), before = old ? plugin_field(old, prior, id) : -1;
        if (!strcmp(kind, "readOnly") || !strcmp(kind, "action") || !strcmp(kind, "code")) {
            if (node >= 0) return 0;
            continue;
        }
        int conditional = plugin_field(schema, field, "visibleWhen");
        if (conditional >= 0) {
            if (!plugin_json_id(schema, plugin_field(schema, conditional, "fieldId"), depends, 0)) return 0;
            if (!plugin_setting_matches(given, plugin_field(given, values, depends),
                                        schema, plugin_field(schema, conditional, "equals"))) continue;
        }
        int secret = !strcmp(kind, "secret");
        int keep_secret = secret && node < 0 && old && plugin_field(old, before, "secret") >= 0;
        if (node < 0 && !keep_secret) {
            if (plugin_json_type(schema, plugin_field(schema, field, "required"), SEMANTIC_JSON_TRUE)) return 0;
            continue;
        }
        fprintf(out, "%s\"%s\":", comma, id);
        if (keep_secret) {
            plugin_write_literal(out, old, before);
        } else {
            if (secret) fputs("{\"secret\":", out);
            if (!plugin_setting_value(out, schema, field, kind, given, node, old, before, type)) return 0;
            if (secret) fputc('}', out);
        }
        comma = ",";
    }
    fputc('}', out);
    return 1;
}

static void plugin_public_values(FILE *out, const struct semantic_json_doc *schema, int fields,
                                 const struct semantic_json_doc *stored, int values)
{
    const char *comma = "";
    fputc('{', out);
    for (int field = plugin_array_first(schema, fields); field >= 0; field = schema->nodes[field].next_sibling) {
        char id[PLUGIN_ID_SIZE];
        if (!plugin_json_id(schema, plugin_field(schema, field, "id"), id, 0)) continue;
        int kind = plugin_field(schema, field, "kind");
        int value = plugin_field(stored, values, id);
        if (value < 0) continue;
        fprintf(out, "%s\"%s\":", comma, id);
        if (plugin_field(stored, value, "secret") >= 0 ||
            plugin_json_eq(schema, kind, SEMANTIC_JSON_STRING, "secret")) {
            fputs("{\"configured\":true}", out);
        } else if (plugin_json_eq(schema, kind, SEMANTIC_JSON_STRING, "rows")) {
            const char *row_comma = "";
            fputc('[', out);
            for (int row = plugin_array_first(stored, value); row >= 0; row = stored->nodes[row].next_sibling) {
                fputs(row_comma, out);
                plugin_public_values(out, schema, plugin_field(schema, field, "fields"), stored, row);
                row_comma = ",";
            }
            fputc(']', out);
        } else if (!plugin_json_eq(schema, kind, SEMANTIC_JSON_STRING, "code") &&
                   !plugin_json_type(stored, value, SEMANTIC_JSON_ARRAY) &&
                   !plugin_json_type(stored, value, SEMANTIC_JSON_OBJECT)) {
            plugin_write_literal(out, stored, value);
        } else {
            fputs("null", out);
        }
        comma = ",";
    }
    fputc('}', out);
}

static int plugin_command_label(const struct semantic_json_doc *manifest, int commands, int id)
{
    char text[PLUGIN_ID_SIZE];
    if (!plugin_json_id(manifest, id, text, 0)) return -1;
    return plugin_field(manifest, plugin_find_id(manifest, commands, text), "label");
}

static int plugin_label_valid(const struct semantic_json_doc *doc, int node)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_STRING)) return 0;
    size_t len = doc->nodes[node].end - doc->nodes[node].start;
    const char *text = doc->text + doc->nodes[node].start;
    if (!len || len > 48 || memchr(text, '\\', len)) return 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)text[i];
        int alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9');
        if (!alnum && (i == 0 || !strchr(" _.+-", c))) return 0;
    }
    return 1;
}

static int plugin_same_label(const struct semantic_json_doc *a, int one,
                             const struct semantic_json_doc *b, int two)
{
    if (!plugin_json_type(a, one, SEMANTIC_JSON_STRING) ||
        !plugin_json_type(b, two, SEMANTIC_JSON_STRING)) return 0;
    size_t len = a->nodes[one].end - a->nodes[one].start;
    return len == b->nodes[two].end - b->nodes[two].start &&
        !strncasecmp(a->text + a->nodes[one].start, b->text + b->nodes[two].start, len);
}

static const char *plugin_projection(FILE *out, const struct semantic_json_doc *manifest, int type,
                                     const struct semantic_json_doc *settings, int values)
{
    int commands = plugin_field(manifest, type, "commands");
    const char *comma = "";
    unsigned count = 0;
    fputs(",\"commands\":[", out);
    for (int c = plugin_array_first(manifest, commands); c >= 0; c = manifest->nodes[c].next_sibling) {
        count++;
        int mode = plugin_field(manifest, c, "mode");
        if (plugin_json_eq(manifest, mode, SEMANTIC_JSON_STRING, "phased") &&
            !plugin_json_type(manifest, plugin_field(manifest, c, "fireFallback"), SEMANTIC_JSON_TRUE)) continue;
        fprintf(out, "%s{\"name\":", comma);
        plugin_write_literal(out, manifest, plugin_field(manifest, c, "label"));
        fputs(",\"value\":", out);
        plugin_write_literal(out, manifest, plugin_field(manifest, c, "id"));
        fputs(",\"mode\":", out);
        plugin_write_literal(out, manifest, mode);
        fputs(",\"fireFallback\":true}", out);
        comma = ",";
    }
    int row_commands = plugin_field(manifest, type, "rowCommands");
    if (row_commands >= 0) {
        char rows_id[PLUGIN_ID_SIZE], label_id[PLUGIN_ID_SIZE], slot_id[PLUGIN_ID_SIZE];
        if (!plugin_text_copy(manifest, plugin_field(manifest, row_commands, "rowsField"),
                              rows_id, sizeof(rows_id)) ||
            !plugin_text_copy(manifest, plugin_field(manifest, row_commands, "labelField"),
                              label_id, sizeof(label_id)) ||
            !plugin_text_copy(manifest, plugin_field(manifest, row_commands, "slotField"),
                              slot_id, sizeof(slot_id))) return "invalid_row_commands";
        int rows_field = plugin_find_id(manifest, plugin_field(manifest, type, "settings"), rows_id);
        int row_fields = plugin_field(manifest, rows_field, "fields");
        int slot_field = plugin_find_id(manifest, row_fields, slot_id);
        int choices = plugin_field(manifest, slot_field, "choices");
        int rows = plugin_field(settings, values, rows_id);
        int mode = plugin_field(manifest, row_commands, "mode");
        for (int row = plugin_array_first(settings, rows); row >= 0; row = settings->nodes[row].next_sibling) {
            int label = plugin_field(settings, row, label_id);
            if (label < 0 || (plugin_json_type(settings, label, SEMANTIC_JSON_STRING) &&
                settings->nodes[label].end == settings->nodes[label].start)) continue;
            if (!plugin_label_valid(settings, label)) return "invalid_command_label";
            char slot[PLUGIN_ID_SIZE], previous_slot[PLUGIN_ID_SIZE];
            if (!plugin_json_id(settings, plugin_field(settings, row, slot_id), slot, 0) ||
                plugin_find_id(manifest, choices, slot) < 0) return "invalid_command_slot";
            for (int c = plugin_array_first(manifest, commands); c >= 0; c = manifest->nodes[c].next_sibling) {
                if (plugin_json_eq(manifest, plugin_field(manifest, c, "id"), SEMANTIC_JSON_STRING, slot))
                    return "duplicate_command_slot";
                if (plugin_same_label(manifest, plugin_field(manifest, c, "label"), settings, label))
                    return "duplicate_command_label";
            }
            for (int previous = plugin_array_first(settings, rows); previous != row;
                 previous = settings->nodes[previous].next_sibling) {
                if (plugin_same_label(settings, plugin_field(settings, previous, label_id), settings, label))
                    return "duplicate_command_label";
                if (plugin_json_id(settings, plugin_field(settings, previous, slot_id),
                                   previous_slot, 0) && !strcmp(previous_slot, slot))
                    return "duplicate_command_slot";
            }
            if (++count > 64) return "too_many_commands";
            fprintf(out, "%s{\"name\":", comma);
            plugin_write_literal(out, settings, label);
            fputs(",\"value\":", out);
            plugin_write_literal(out, settings, plugin_field(settings, row, slot_id));
            fputs(",\"mode\":", out);
            if (mode >= 0) plugin_write_literal(out, manifest, mode);
            else fputs("\"once\"", out);
            fputs(",\"fireFallback\":true,\"rowCommand\":true}", out);
            comma = ",";
        }
    }
    fputs("],\"inputs\":[", out);
    comma = "";
    for (int i = plugin_array_first(manifest, plugin_field(manifest, type, "inputs")); i >= 0;
         i = manifest->nodes[i].next_sibling) {
        fprintf(out, "%s{\"name\":", comma);
        plugin_write_literal(out, manifest, plugin_field(manifest, i, "label"));
        fputs(",\"command\":", out);
        plugin_write_literal(out, manifest, plugin_command_label(manifest, commands,
                             plugin_field(manifest, i, "commandId")));
        fputc('}', out);
        comma = ",";
    }
    fputs("],\"power\":{\"mode\":", out);
    int power = plugin_field(manifest, type, "power");
    plugin_write_literal(out, manifest, plugin_field(manifest, power, "mode"));
    const char *const mappings[] = {"on", "off", "toggle"};
    for (unsigned i = 0; i < sizeof(mappings) / sizeof(*mappings); i++) {
        int label = plugin_command_label(manifest, commands, plugin_field(manifest, power, mappings[i]));
        if (label < 0) continue;
        fprintf(out, ",\"%s\":", mappings[i]);
        plugin_write_literal(out, manifest, label);
    }
    fputc('}', out);
    return NULL;
}

static void plugin_device_failure(int fd, const char *status, const char *error)
{
    FILE *out = send_json_start(fd, status);
    if (!out) return;
    fputs("{\"ok\":false,\"error\":", out);
    json_write_string(out, error);
    fputs("}\n", out);
    fclose(out);
}

static int plugin_device_token(const struct semantic_json_doc *doc, int device, const char *key,
                               char *dest)
{
    int tokens = plugin_field(doc, plugin_field(doc, device, "Tokens"), "Parameters");
    for (int n = plugin_array_first(doc, tokens); n >= 0; n = doc->nodes[n].next_sibling) {
        if (plugin_json_eq(doc, plugin_field(doc, n, "Key"), SEMANTIC_JSON_STRING, key))
            return plugin_json_id(doc, plugin_field(doc, n, "Value"), dest, 0);
    }
    return 0;
}

static void list_plugin_devices(int fd, const char *id, const struct semantic_json_doc *manifest)
{
    struct plugin_document devices = {0};
    if (!plugin_document_read(&devices, DEVICE_LIST, 1024 * 1024, 0)) {
        plugin_device_failure(fd, "503 Service Unavailable", "device_list_unavailable");
        plugin_document_done(&devices);
        return;
    }
    FILE *out = send_json_start(fd, "200 OK");
    if (out) {
        const struct semantic_json_doc *doc = &devices.json;
        char prefix[80], tag[96], state[PLUGIN_SETTINGS_MAX + 1];
        snprintf(prefix, sizeof(prefix), "melodious-plugin-%s:", id);
        const char *comma = "";
        fputs("{\"ok\":true,\"devices\":[", out);
        for (int n = plugin_array_first(doc, plugin_field(doc, 0, "DevicesWithFeatures")); n >= 0;
             n = doc->nodes[n].next_sibling) {
            int device = plugin_field(doc, n, "Device");
            int detected = plugin_field(doc, plugin_field(doc, device, "AutoDetectedDevice"), "Id");
            int name = plugin_field(doc, device, "Name");
            if (!plugin_text_copy(doc, detected, tag, sizeof(tag)) ||
                strncmp(tag, prefix, strlen(prefix)) || !plugin_json_type(doc, name, SEMANTIC_JSON_STRING)) continue;
            char instance[PLUGIN_ID_SIZE], revision[PLUGIN_ID_SIZE], type_id[PLUGIN_ID_SIZE];
            if (!plugin_device_token(doc, device, "{d}", instance) ||
                !plugin_device_token(doc, device, "{pluginRevision}", revision) ||
                !plugin_device_token(doc, device, "{pluginType}", type_id)) continue;
            fprintf(out, "%s{\"deviceId\":\"%s\",\"typeId\":\"%s\",\"revision\":\"%s\",\"name\":",
                    comma, instance, type_id, revision);
            plugin_write_literal(out, doc, name);
            fputs(",\"values\":", out);
            struct semantic_json_doc stored;
            int size = plugin_read_settings(PLUGIN_ROOT, id, instance, revision, state);
            int type = plugin_find_id(manifest, plugin_field(manifest, 0, "types"), type_id);
            if (size && plugin_json(&stored, state, (size_t)size)) {
                plugin_public_values(out, manifest, plugin_field(manifest, type, "settings"),
                                     &stored, plugin_field(&stored, 0, "values"));
                free(stored.nodes);
            } else {
                fputs("{}", out);
            }
            fputc('}', out);
            comma = ",";
        }
        fputs("]}\n", out);
        fclose(out);
    }
    plugin_document_done(&devices);
}

static int plugin_revision(char *revision)
{
    unsigned char sample[12];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t got = read(fd, sample, sizeof(sample));
    close(fd);
    if (got != sizeof(sample)) return 0;
    for (size_t i = 0; i < sizeof(sample); i++) snprintf(revision + 2 * i, 3, "%02x", sample[i]);
    return 1;
}

static void save_plugin_device(int fd, const struct semantic_json_doc *body, const char *id)
{
    struct plugin_document manifest = {0};
    struct semantic_json_doc old = {0}, current = {0};
    int flash_lock = -1, writer_lock = -1;
    char *state = NULL, *request = NULL;
    size_t state_len = 0, request_len = 0;
    const char *status = "422 Unprocessable Entity", *error = "invalid_device_settings";
    char device[PLUGIN_ID_SIZE], type[PLUGIN_ID_SIZE], revision[PLUGIN_ID_SIZE], expected[PLUGIN_ID_SIZE] = "";
    char name[65], old_values[PLUGIN_SETTINGS_MAX + 1], message[512] = "";
    int expected_node = plugin_field(body, 0, "revision");
    if (!plugin_json_id(body, plugin_field(body, 0, "deviceId"), device, 0) ||
        !plugin_json_id(body, plugin_field(body, 0, "typeId"), type, 0) ||
        !plugin_text_copy(body, plugin_field(body, 0, "name"), name, sizeof(name)) || !safe_label(name) ||
        (expected_node >= 0 && !plugin_json_id(body, expected_node, expected, 0))) goto done;
    writer_lock = offline_writer_lock();
    flash_lock = open(PLUGIN_INSTALL_LOCK, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (writer_lock < 0 || flash_lock < 0 || flock(flash_lock, LOCK_EX | LOCK_NB) < 0) {
        error = "plugin_busy";
        goto done;
    }
    if (!plugin_manifest_read(&manifest, id)) {
        error = "plugin_not_installed";
        goto done;
    }
    const struct semantic_json_doc *schema = &manifest.json;
    int type_node = plugin_find_id(schema, plugin_field(schema, 0, "types"), type);
    if (type_node < 0 || !plugin_revision(revision)) goto done;
    if (*expected) {
        int size = plugin_read_settings(PLUGIN_ROOT, id, device, expected, old_values);
        if (!size || !plugin_json(&old, old_values, (size_t)size)) {
            status = "409 Conflict";
            error = "settings_revision_changed";
            goto done;
        }
    }
    FILE *tmp = open_memstream(&state, &state_len);
    if (!tmp) goto done;
    fprintf(tmp, "{\"typeId\":\"%s\",\"values\":", type);
    int ok = plugin_values(tmp, schema, plugin_field(schema, type_node, "settings"),
                           body, plugin_field(body, 0, "values"),
                           old.nodes ? &old : NULL, old.nodes ? plugin_field(&old, 0, "values") : -1,
                           type_node);
    fputc('}', tmp);
    if (fclose(tmp) != 0 || !ok || state_len > plugin_settings_cap(schema) ||
        !plugin_json(&current, state, state_len)) goto done;
    tmp = open_memstream(&request, &request_len);
    if (!tmp) goto done;
    fprintf(tmp, "{\"id\":\"%s\",\"op\":\"CommitPluginDevices\",\"set\":{\"pluginId\":\"%s\","
                 "\"devices\":[{\"entity\":\"%s\",\"typeId\":\"%s\",\"revision\":\"%s\",\"name\":",
            revision, id, device, type, revision);
    json_write_string(tmp, name);
    if (*expected) fprintf(tmp, ",\"expectedRevision\":\"%s\"", expected);
    const char *projection_error = plugin_projection(tmp, schema, type_node, &current,
                                                      plugin_field(&current, 0, "values"));
    fputs("}]}}", tmp);
    if (fclose(tmp) != 0 || projection_error) {
        if (projection_error) error = projection_error;
        goto done;
    }
    if (!plugin_stage_settings(PLUGIN_ROOT, id, device, revision, state, state_len)) {
        error = "unable_to_stage_settings";
        goto done;
    }
    /* The engine command includes the selected revision. A killed HTTP child
       cannot leave a new device pointing to the old settings or vice versa. */
    int rc = offline_writer_request_locked(request, request_len, revision, NULL, 0,
                                           message, sizeof(message));
    if (rc == 0) {
        plugin_clean_settings(PLUGIN_ROOT, id, device, revision, expected);
        FILE *out = send_json_start(fd, "200 OK");
        if (out) {
            fprintf(out, "{\"ok\":true,\"deviceId\":\"%s\",\"revision\":\"%s\"}\n", device, revision);
            fclose(out);
        }
        error = NULL;
    } else {
        status = rc == OFFLINE_WRITER_NO_ANSWER ? "503 Service Unavailable" : "422 Unprocessable Entity";
        error = message[0] ? message : "could_not_publish_device";
        if (rc != OFFLINE_WRITER_NO_ANSWER)
            plugin_discard_settings(PLUGIN_ROOT, id, device, revision);
    }
done:
    if (error) plugin_device_failure(fd, status, error);
    if (flash_lock >= 0) close(flash_lock);
    if (writer_lock >= 0) close(writer_lock);
    free(old.nodes);
    free(current.nodes);
    free(state);
    free(request);
    plugin_document_done(&manifest);
}

void render_plugin_devices(int fd, const struct request *req)
{
    char id[PLUGIN_ID_SIZE + 1];
    if (!strcmp(req->method, "GET")) {
        query_value(req->path, "pluginId", id, sizeof(id));
        struct plugin_document manifest = {0};
        if (!plugin_id_valid(id, 1)) plugin_device_failure(fd, "400 Bad Request", "invalid_plugin_id");
        else if (!plugin_manifest_read(&manifest, id)) plugin_device_failure(fd, "404 Not Found", "plugin_not_installed");
        else list_plugin_devices(fd, id, &manifest.json);
        plugin_document_done(&manifest);
        return;
    }
    struct semantic_json_doc body;
    if (strcmp(req->method, "POST") || !request_same_origin_json(req)) {
        send_cross_site_refused(fd);
        return;
    }
    if (req->body_len > 3 * PLUGIN_SETTINGS_MAX || !plugin_json(&body, req->body, req->body_len)) {
        plugin_device_failure(fd, "422 Unprocessable Entity", "invalid_device_settings");
        return;
    }
    if (plugin_json_id(&body, plugin_field(&body, 0, "pluginId"), id, 1)) save_plugin_device(fd, &body, id);
    else plugin_device_failure(fd, "400 Bad Request", "invalid_plugin_id");
    free(body.nodes);
}
