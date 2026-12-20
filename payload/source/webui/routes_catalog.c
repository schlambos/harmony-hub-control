#include "config_paths.h"
#include "routes_catalog.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "routes_ir.h"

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

void render_catalog_import_json(int fd, const struct request *req) {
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

