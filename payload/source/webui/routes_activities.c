#include "config_paths.h"
#include "routes_activities.h"
#include "engine.h"
#include "http.h"
#include "io.h"
#include "json.h"
#include "proc.h"
#include "routes_pairing.h"
#include "routes_tv_lan.h"
#include "semjson.h"

/* One device's power and timing settings. codexactivity checks them against
   the device's own commands, saves DeviceList, and reloads the engine. */
void render_device_settings_json(int fd, const struct request *req) {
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
void render_device_state_json(int fd, const struct request *req) {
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

/* The tracked-state answer: one entry per device the hub tracks, each a
   short id and an input name. Sized for the writer's file plus every live
   device reported as null, never a stack buffer. */
#define MAX_TRACKED_STATE_REPLY 131072

/* GET /api/device-state: {"ok":true,"localOnly":true,"trackedInputs":{...}}
   with one entry per device the hub tracks, its input or null. The writer
   answers a dedicated TrackedState op holding only that member, so this
   route never depends on a larger Status reply fitting a fixed buffer
   (#307). */
void render_device_state_get_json(int fd) {
    char request_id[96], msg[768];
    char request[160];
    char *reply = NULL;
    const char *member = NULL, *end = NULL;
    int written, rc;
    FILE *f;
    reply = (char *)malloc(MAX_TRACKED_STATE_REPLY + 1);
    if (!reply) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":\"not enough memory for the tracked device state\"}\n", f);
            fclose(f);
        }
        return;
    }
    snprintf(request_id, sizeof(request_id), "%ld-%ld-tracked-state",
        (long)getpid(), (long)time(NULL));
    written = snprintf(request, sizeof(request), "{\"id\":\"%s\",\"op\":\"TrackedState\"}", request_id);
    reply[0] = 0;
    msg[0] = 0;
    rc = offline_writer_request_sized(request, (size_t)written, request_id,
        reply, MAX_TRACKED_STATE_REPLY + 1, MAX_TRACKED_STATE_REPLY, msg, sizeof(msg));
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
        free(reply);
        return;
    }
    if (rc == 0 || reply[0] == '{') {
        /* The writer answered, but not with tracked inputs (an older hub
           that does not know the TrackedState op). Say so with an empty
           map: no device is corrected by this hub. */
        f = send_json_start(fd, "200 OK");
        if (f) {
            fputs("{\"ok\":true,\"localOnly\":true,\"trackedInputs\":{}}\n", f);
            fclose(f);
        }
        free(reply);
        return;
    }
    f = send_json_start(fd, "503 Service Unavailable");
    if (f) {
        fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
        json_write_string(f, msg[0] ? msg : "The hub did not answer.");
        fputs("}\n", f);
        fclose(f);
    }
    free(reply);
}

/* Row edits for a device's screen (POST /api/device-screen "rows", #310): a
   list of {commandName, text, functionId, hidden, index}. Only those fields
   are accepted, and each is checked here before the list reaches the offline
   writer, which is sent the list as it came in:
     commandName  a command on the device's screen, 1 to 64 printable bytes
     text         the row's name, 1 to 64 printable bytes
     functionId   the icon, an integer from 0 to 300
     hidden       true to keep the row off the screen, false to show it again
     index        the row's place, an integer from 0 to 255
   A string carries no escape, so its length is its own and it needs no
   unescaping here; the writer applies the same rules again. */
#define DEVICE_SCREEN_ROWS_MAX_BYTES 8192
#define DEVICE_SCREEN_ROWS_MAX_COUNT 256
#define DEVICE_SCREEN_ROW_TEXT_MAX 64

/* A plain (unescaped) JSON string node equal to s. */
static int rows_node_is(const struct semantic_json_doc *doc, int node, const char *s) {
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t len = strlen(s);
    return n->type == SEMANTIC_JSON_STRING && n->end - n->start == len &&
        memcmp(doc->text + n->start, s, len) == 0;
}

/* The value node of key in an object node, or -1. */
static int rows_member(const struct semantic_json_doc *doc, int object, const char *key) {
    int k;
    if (object < 0 || doc->nodes[object].type != SEMANTIC_JSON_OBJECT) return -1;
    for (k = doc->nodes[object].first_child; k >= 0; k = doc->nodes[doc->nodes[k].next_sibling].next_sibling) {
        if (rows_node_is(doc, k, key)) return doc->nodes[k].next_sibling;
    }
    return -1;
}

/* A string node of 1 to max printable bytes with no escape in it. */
static int rows_text_node(const struct semantic_json_doc *doc, int node, size_t max) {
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t i, len;
    if (node < 0 || n->type != SEMANTIC_JSON_STRING) return 0;
    len = n->end - n->start;
    if (len == 0 || len > max) return 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)doc->text[n->start + i];
        if (c < 0x20 || c == 0x7f || c == '\\' || c == '"') return 0;
    }
    return 1;
}

/* A number node that is a plain non-negative integer no greater than max. */
static int rows_int_node(const struct semantic_json_doc *doc, int node, long max) {
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t i, len;
    long value = 0;
    if (node < 0 || n->type != SEMANTIC_JSON_NUMBER) return 0;
    len = n->end - n->start;
    if (len == 0 || len > 9) return 0;
    for (i = 0; i < len; i++) {
        char c = doc->text[n->start + i];
        if (c < '0' || c > '9') return 0;
        value = value * 10 + (c - '0');
    }
    return value <= max;
}

/* One row edit: known fields only, a command, and at least one change. */
static int rows_row_ok(const struct semantic_json_doc *doc, int node) {
    int k, value, changes = 0;
    if (node < 0 || doc->nodes[node].type != SEMANTIC_JSON_OBJECT) return 0;
    for (k = doc->nodes[node].first_child; k >= 0; k = doc->nodes[doc->nodes[k].next_sibling].next_sibling) {
        value = doc->nodes[k].next_sibling;
        if (rows_node_is(doc, k, "commandName")) {
            if (!rows_text_node(doc, value, DEVICE_SCREEN_ROW_TEXT_MAX)) return 0;
        } else if (rows_node_is(doc, k, "text")) {
            if (!rows_text_node(doc, value, DEVICE_SCREEN_ROW_TEXT_MAX)) return 0;
            changes++;
        } else if (rows_node_is(doc, k, "functionId")) {
            if (!rows_int_node(doc, value, 300)) return 0;
            changes++;
        } else if (rows_node_is(doc, k, "index")) {
            if (!rows_int_node(doc, value, 255)) return 0;
            changes++;
        } else if (rows_node_is(doc, k, "hidden")) {
            if (doc->nodes[value].type != SEMANTIC_JSON_TRUE &&
                doc->nodes[value].type != SEMANTIC_JSON_FALSE) return 0;
            changes++;
        } else {
            return 0;
        }
    }
    return changes > 0 && rows_member(doc, node, "commandName") >= 0;
}

/* The whole list: an array of row edits, at least one and at most
   DEVICE_SCREEN_ROWS_MAX_COUNT. */
static int rows_list_ok(const struct semantic_json_doc *doc, int node) {
    int child, count = 0;
    if (node < 0 || doc->nodes[node].type != SEMANTIC_JSON_ARRAY) return 0;
    for (child = doc->nodes[node].first_child; child >= 0; child = doc->nodes[child].next_sibling) {
        if (++count > DEVICE_SCREEN_ROWS_MAX_COUNT || !rows_row_ok(doc, child)) return 0;
    }
    return count > 0;
}

/* The offline writer request for one device's screen: the fixed fields, then
   hardKeys and rows as they came in. Returns its length, or -1 when it does
   not fit. */
static int device_screen_request_text(char *out, size_t out_size, const char *request_id,
                                      const char *device_id, int remove, int dry_run, int reset_keys,
                                      const char *keys, size_t keys_len, const char *rows, size_t rows_len) {
    int written = snprintf(out, out_size,
        "{\"id\":\"%s\",\"op\":\"CommitDeviceScreen\",\"deviceId\":\"%s\",\"remove\":%s,"
        "\"dryRun\":%s,\"resetKeys\":%s%s%.*s%s%.*s}",
        request_id, device_id, remove ? "true" : "false", dry_run ? "true" : "false",
        reset_keys == 1 ? "true" : "false",
        keys ? ",\"hardKeys\":" : "", (int)keys_len, keys ? keys : "",
        rows ? ",\"rows\":" : "", (int)rows_len, rows ? rows : "");
    if (written < 0 || (size_t)written >= out_size) return -1;
    return written;
}

void render_device_screen_json(int fd, const struct request *req) {
    char device_id[32], request_id[96], msg[768], reply[4096];
    const char *body = req->body ? req->body : "";
    const char *keys = json_top_member(body, "hardKeys");
    const char *keys_end = keys && *keys == '{' ? find_matching_json(keys, '{', '}') : NULL;
    const char *rows = json_top_member(body, "rows");
    const char *rows_end = rows && *rows == '[' ? find_matching_json(rows, '[', ']') : NULL;
    size_t keys_len = keys_end ? (size_t)(keys_end - keys + 1) : 0;
    size_t rows_len = rows_end ? (size_t)(rows_end - rows + 1) : 0;
    size_t request_size = 256 + keys_len + rows_len;
    char *request;
    struct semantic_json_doc doc;
    int written, rc, dry_run, remove, reset_keys, root, rows_ok = 1;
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
    if (root >= 0 && rows) {
        rows_ok = rows_end && rows_len <= DEVICE_SCREEN_ROWS_MAX_BYTES &&
            rows_list_ok(&doc, rows_member(&doc, root, "rows"));
    }
    free(doc.nodes);
    if (root < 0 || (keys && !keys_end) || (reset_keys < 0 && json_top_member(body, "resetKeys")) || !rows_ok) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"expected valid JSON with hardKeys as an object, resetKeys as a boolean "
                "and rows as a list of row edits, if supplied\"}\n", f);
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
    written = device_screen_request_text(request, request_size, request_id, device_id,
        remove, dry_run, reset_keys, keys, keys_len, rows, rows_len);
    if (written < 0) {
        free(request);
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"that request was too long\"}\n", f);
            fclose(f);
        }
        return;
    }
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

static int act_stream_file_to_fp(FILE *out, const char *path) {
    char buf[4096];
    FILE *in;
    size_t n;
    int err = 0;
    if (!out || !path) return -1;
    in = fopen(path, "rb");
    if (!in) return -1;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            err = 1;
            break;
        }
    }
    if (ferror(in) || ferror(out)) err = 1;
    fclose(in);
    return err ? -1 : 0;
}

void render_activity_config_json(int fd) {
    char *ha_states = NULL;
    size_t activities_len = 0, maps_len = 0;
    size_t functions_len = 0, devices_len = 0, ha_states_len = 0;
    unsigned int act_hash = 0, map_hash = 0, fn_hash = 0, dev_hash = 0;
    long ha_version = 0;
    int ha_stale = 1;
    char revision[40];
    FILE *f;
    if (resource_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &act_hash, &activities_len) != 0 ||
        resource_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &map_hash, &maps_len) != 0 ||
        resource_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &fn_hash, &functions_len) != 0 ||
        resource_hash_file(DEVICE_LIST, MAX_RESOURCE_FILE, &dev_hash, &devices_len) != 0) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (!f) return;
        fputs("{\"ok\":false,\"error\":\"ActivityList, MapList, FunctionList, or DeviceList is unavailable\"}\n", f);
        fclose(f);
        return;
    }
    (void)activities_len; (void)maps_len; (void)functions_len; (void)devices_len; (void)dev_hash;
    snprintf(revision, sizeof(revision), "%08x-%08x-%08x", act_hash, map_hash, fn_hash);
    read_ha_state_snapshot(&ha_version, &ha_stale, &ha_states, &ha_states_len);
    f = send_json_start(fd, "200 OK");
    if (!f) {
        free(ha_states);
        return;
    }
    fputs("{\"ok\":true,\"revision\":", f);
    json_write_string(f, revision);
    fputs(",\"activityList\":", f);
    (void)act_stream_file_to_fp(f, ACTIVITY_LIST);
    fputs(",\"mapList\":", f);
    (void)act_stream_file_to_fp(f, MAP_LIST);
    fputs(",\"functionList\":", f);
    (void)act_stream_file_to_fp(f, FUNCTION_LIST);
    fputs(",\"deviceList\":", f);
    (void)act_stream_file_to_fp(f, DEVICE_LIST);
    fprintf(f, ",\"haStateVersion\":%ld,\"haState\":{\"version\":%ld,\"stale\":%s,\"states\":",
        ha_version, ha_version, ha_stale ? "true" : "false");
    if (ha_states && ha_states_len) fwrite(ha_states, 1, ha_states_len, f);
    else fputs("[]", f);
    fputs("}}\n", f);
    fclose(f);
    free(ha_states);
}

void render_activity_state_json(int fd) {
    char reply[8192];
    int rc = harmony_hbus_call("harmony.engine?getCurrentActivity", "{}", reply, sizeof(reply));
    FILE *f = send_json_start(fd, rc == 0 ? "200 OK" : "502 Bad Gateway");
    if (!f) return;
    fprintf(f, "{\"ok\":%s,\"reply\":", rc == 0 ? "true" : "false");
    json_write_string(f, reply);
    fputs("}\n", f);
    fclose(f);
}


/* netservicestarter.lua answers a start inside the activity's time
 * restrictions with code 568 from its startactivity handler, in place of the
 * stock 200, so it is the answer codex_hbus prints. */
#define ENGINE_CODE_RESTRICTED 568

void render_activity_run_json(int fd, const struct request *req) {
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

void render_activity_sync_json(int fd) {
    struct semantic_json_hash h;
    char reply[OFFLINE_WRITER_REPLY_MAX], msg[768], request_id[96];
    int rc = -1, lock_fd = -1, writer_down, retry_after = 0;
    FILE *f;
    msg[0] = 0;
    reply[0] = 0;
    request_id[0] = 0;
    writer_down = offline_writer_unavailable(msg, sizeof(msg), &retry_after);
    if (writer_down) {
        send_writer_unavailable(fd, writer_down, msg, retry_after);
        return;
    }
    lock_fd = offline_writer_lock();
    if (lock_fd < 0) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":\"another change is still being saved on the hub; try again\"}\n", f);
            fclose(f);
        }
        return;
    }
    if (semantic_json_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &h) != 0 ||
        semantic_json_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &h) != 0 ||
        semantic_json_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &h) != 0) {
        close(lock_fd);
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"localOnly\":true,\"error\":", f);
            json_write_string(f, "ActivityList, MapList, or FunctionList is unavailable.");
            fputs("}\n", f);
            fclose(f);
        }
        return;
    }
    if (offline_activity_stage_and_submit(
            NULL, 0, NULL, 0, NULL, 0,
            NULL, NULL, 0, 0, 0,
            request_id, sizeof(request_id), msg, sizeof(msg)) == 0) {
        rc = offline_writer_wait_locked(request_id, reply, sizeof(reply),
            OFFLINE_WRITER_REPLY_MAX, msg, sizeof(msg), OFFLINE_WRITER_ANSWER_WAIT_MS);
        offline_activity_stage_cleanup();
    }
    close(lock_fd);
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
}

void render_activity_save_json(int fd, struct request *req) {
    const char *activities = NULL, *maps = NULL, *functions = NULL;
    char *old_activities = NULL;
    size_t activities_len = 0, maps_len = 0, functions_len = 0;
    size_t old_activities_len = 0, old_maps_len = 0, old_functions_len = 0;
    size_t saved_activities_len = 0, saved_maps_len = 0, saved_functions_len = 0;
    unsigned int old_act_hash = 0, old_map_hash = 0, old_fn_hash = 0;
    unsigned int saved_act_hash = 0, saved_map_hash = 0, saved_fn_hash = 0;
    struct semantic_json_hash new_act_sem, new_map_sem, new_fn_sem;
    struct semantic_json_hash old_act_sem, old_map_sem, old_fn_sem;
    struct semantic_json_hash saved_act_sem, saved_map_sem, saved_fn_sem;
    struct semantic_json_hash cur_act_sem, cur_map_sem, cur_fn_sem;
    int old_act_ok = 0, old_act_sem_ok = 0, old_map_sem_ok = 0, old_fn_sem_ok = 0;
    char base_revision[64], current_revision[40], final_revision[40];
    char msg[768], reply[OFFLINE_WRITER_REPLY_MAX], rollback_msg[768];
    char request_id[96], rollback_req_id[96], backup_dir[512];
    int sync_remote, activity_changed, map_changed, function_changed;
    int commit_rc = 0, rollback_rc = 0, rollback_ok = 1, lock_fd = -1;
    FILE *f;
    backup_dir[0] = 0;
    if (!req->body || !req->body_len ||
        json_object_value_span(req->body, "activityList", &activities, &activities_len) != 0 ||
        json_object_value_span(req->body, "mapList", &maps, &maps_len) != 0 ||
        json_object_value_span(req->body, "functionList", &functions, &functions_len) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"body must contain activityList, mapList, and functionList JSON objects\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    base_revision[0] = 0;
    json_top_string(req->body, "baseRevision", base_revision, sizeof(base_revision));
    sync_remote = json_top_bool(req->body, "syncRemote", 0);
    msg[0] = 0;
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
    if (semantic_json_hash_mem(activities, activities_len, &new_act_sem) != 0 ||
        semantic_json_hash_mem(maps, maps_len, &new_map_sem) != 0 ||
        semantic_json_hash_mem(functions, functions_len, &new_fn_sem) != 0) {
        f = send_json_start(fd, "400 Bad Request");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"activityList, mapList, or functionList contains invalid JSON\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    /* A hub whose writer plugin is not up yet could only keep this save
       waiting for two minutes: say so now, before anything is staged. */
    {
        int retry_after = 0;
        int writer_down = offline_writer_unavailable(msg, sizeof(msg), &retry_after);
        if (writer_down) {
            send_writer_unavailable(fd, writer_down, msg, retry_after);
            goto out;
        }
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
    if (old_activities) {
        old_act_hash = resource_hash(old_activities, old_activities_len);
        old_act_sem_ok = semantic_json_hash_mem(old_activities, old_activities_len, &old_act_sem) == 0;
        free(old_activities);
        old_activities = NULL;
        old_act_ok = 1;
    }
    if (!old_act_ok ||
        resource_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &old_map_hash, &old_maps_len) != 0 ||
        resource_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &old_fn_hash, &old_functions_len) != 0) {
        f = send_json_start(fd, "503 Service Unavailable");
        if (f) {
            fputs("{\"ok\":false,\"error\":\"current ActivityList, MapList, or FunctionList is unavailable\"}\n", f);
            fclose(f);
        }
        goto out;
    }
    old_map_sem_ok = semantic_json_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &old_map_sem) == 0;
    old_fn_sem_ok = semantic_json_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &old_fn_sem) == 0;
    snprintf(current_revision, sizeof(current_revision), "%08x-%08x-%08x",
        old_act_hash, old_map_hash, old_fn_hash);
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
    activity_changed = !old_act_sem_ok || !semantic_json_hash_equal(&new_act_sem, &old_act_sem);
    map_changed = !old_map_sem_ok || !semantic_json_hash_equal(&new_map_sem, &old_map_sem);
    function_changed = !old_fn_sem_ok || !semantic_json_hash_equal(&new_fn_sem, &old_fn_sem);
    if (activity_changed || map_changed || function_changed || sync_remote) {
        long total_kb = 0, usable_kb = 0;
        if (sys_memory_kb(&total_kb, &usable_kb) == 0) {
            long body_reclaim_kb = req->body_len >= 131072 ? (long)(req->body_len / 1024) : 0;
            long staged_kb = (long)(((activity_changed ? activities_len : 0) +
                (map_changed ? maps_len : 0) +
                (function_changed ? functions_len : 0)) / 1024);
            long avail_after_free_kb = usable_kb + body_reclaim_kb;
            long need_reload_kb;
            if (map_changed || (!activity_changed && !map_changed && !function_changed && sync_remote)) {
                size_t target_maps_len = map_changed ? maps_len : old_maps_len;
                need_reload_kb = staged_kb + (long)((target_maps_len * 4) / 1024) + 1536;
            } else if (activity_changed || function_changed) {
                need_reload_kb = staged_kb + 1536;
            } else {
                need_reload_kb = 1024;
            }
            if (usable_kb < staged_kb + 1536 || avail_after_free_kb < need_reload_kb) {
                send_insufficient_memory(fd, req, NULL);
                goto out;
            }
        }
    }
    if (activity_changed || map_changed || function_changed) {
        backup_resources_to(backup_dir, sizeof(backup_dir));
    }
    int restart_needed = 0;
    reply[0] = 0;
    msg[0] = 0;
    if (activity_changed || map_changed || function_changed || sync_remote) {
        int stage_rc, stage_err;
        errno = 0;
        stage_rc = offline_activity_stage_and_submit(
            activity_changed ? activities : NULL, activity_changed ? activities_len : 0,
            map_changed ? maps : NULL, map_changed ? maps_len : 0,
            function_changed ? functions : NULL, function_changed ? functions_len : 0,
            base_revision, backup_dir,
            activity_changed, map_changed, function_changed,
            request_id, sizeof(request_id), msg, sizeof(msg));
        if (stage_rc != 0) {
            stage_err = errno;
            offline_activity_stage_cleanup();
            if (stage_err == ENOMEM || stage_err == ENOSPC) {
                send_insufficient_memory(fd, req, msg);
            } else {
                f = send_json_start(fd, "500 Internal Server Error");
                if (f) {
                    fputs("{\"ok\":false,\"saved\":false,\"localOnly\":true,\"rolledBack\":true,\"error\":", f);
                    json_write_string(f, msg[0] ? msg : "The offline activity transaction failed.");
                    fputs("}\n", f);
                    fclose(f);
                }
            }
            goto out;
        }
        /* Free the full ~1 MB POST body before waiting on luaworks so this web
           child does not pin request memory while the engine reloads. */
        free(req->body);
        req->body = NULL;
        req->body_len = 0;
        activities = NULL;
        maps = NULL;
        functions = NULL;
        commit_rc = offline_writer_wait_locked(request_id, reply, sizeof(reply),
            OFFLINE_WRITER_REPLY_MAX, msg, sizeof(msg), OFFLINE_WRITER_ANSWER_WAIT_MS);
        if (commit_rc == OFFLINE_WRITER_NO_ANSWER) {
            /* The plugin may still finish this save, so a rollback now would
               land after it and undo it. Leave staged files until it answers. */
            f = send_json_start(fd, "504 Gateway Timeout");
            if (f) {
                fputs("{\"ok\":false,\"saved\":false,\"pending\":true,\"localOnly\":true,"
                    "\"rolledBack\":false,\"error\":"
                    "\"the hub is still applying this save; reload in a minute to see whether it landed\"}\n", f);
                fclose(f);
            }
            goto out;
        }
        offline_activity_stage_cleanup();
        if (commit_rc != 0 && json_bool(reply, "conflict", 0)) {
            char conflict_rev[64];
            conflict_rev[0] = 0;
            json_string(reply, "revision", conflict_rev, sizeof(conflict_rev));
            f = send_json_start(fd, "409 Conflict");
            if (f) {
                fputs("{\"ok\":false,\"error\":\"activity resources changed since this editor loaded\",\"revision\":", f);
                json_write_string(f, conflict_rev[0] ? conflict_rev : current_revision);
                fputs("}\n", f);
                fclose(f);
            }
            goto out;
        }
        if (commit_rc != 0) {
            /* The plugin's one answer once the engine is not coming back from
               its reload: the editors show it as it is and stop counting
               down to another try (advanced-editor-model.js classifyError). */
            restart_needed = json_bool(reply, "restartNeeded", 0);
            goto rollback;
        }
    }
    if (resource_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &saved_act_hash, &saved_activities_len) != 0 ||
        resource_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &saved_map_hash, &saved_maps_len) != 0 ||
        resource_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &saved_fn_hash, &saved_functions_len) != 0) {
        snprintf(msg, sizeof(msg), "saved activity resources could not be read back");
        goto rollback;
    }
    if (semantic_json_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &saved_act_sem) != 0 ||
        semantic_json_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &saved_map_sem) != 0 ||
        semantic_json_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &saved_fn_sem) != 0 ||
        !semantic_json_hash_equal(&saved_act_sem, &new_act_sem) ||
        !semantic_json_hash_equal(&saved_map_sem, &new_map_sem) ||
        !semantic_json_hash_equal(&saved_fn_sem, &new_fn_sem)) {
        snprintf(msg, sizeof(msg),
            "the offline writer returned success, but its stored resources did not match");
        goto rollback;
    }
    snprintf(final_revision, sizeof(final_revision), "%08x-%08x-%08x",
        saved_act_hash, saved_map_hash, saved_fn_hash);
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
        json_write_string(f, reply);
        fputs("}\n", f);
        fclose(f);
    }
    goto out;

rollback:
    rollback_ok = old_act_sem_ok && old_map_sem_ok && old_fn_sem_ok &&
        semantic_json_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &cur_act_sem) == 0 &&
        semantic_json_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &cur_map_sem) == 0 &&
        semantic_json_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &cur_fn_sem) == 0 &&
        semantic_json_hash_equal(&cur_act_sem, &old_act_sem) &&
        semantic_json_hash_equal(&cur_map_sem, &old_map_sem) &&
        semantic_json_hash_equal(&cur_fn_sem, &old_fn_sem);
    rollback_msg[0] = 0;
    if (!rollback_ok && backup_dir[0]) {
        int rb_act = activity_changed ? 1 : 0;
        int rb_map = map_changed ? 1 : 0;
        int rb_fn = function_changed ? 1 : 0;
        if (!rb_act && !rb_map && !rb_fn) {
            rb_act = 1; rb_map = 1; rb_fn = 1;
        }
        reply[0] = 0;
        if (offline_activity_stage_and_submit(
                NULL, 0, NULL, 0, NULL, 0,
                NULL, backup_dir,
                rb_act, rb_map, rb_fn,
                rollback_req_id, sizeof(rollback_req_id),
                rollback_msg, sizeof(rollback_msg)) == 0) {
            rollback_rc = offline_writer_wait_locked(rollback_req_id, reply, sizeof(reply),
                OFFLINE_WRITER_REPLY_MAX, rollback_msg, sizeof(rollback_msg),
                OFFLINE_WRITER_ANSWER_WAIT_MS);
            offline_activity_stage_cleanup();
            rollback_ok = rollback_rc == 0 && old_act_sem_ok && old_map_sem_ok && old_fn_sem_ok &&
                semantic_json_hash_file(ACTIVITY_LIST, MAX_RESOURCE_FILE, &cur_act_sem) == 0 &&
                semantic_json_hash_file(MAP_LIST, MAX_RESOURCE_FILE, &cur_map_sem) == 0 &&
                semantic_json_hash_file(FUNCTION_LIST, MAX_RESOURCE_FILE, &cur_fn_sem) == 0 &&
                semantic_json_hash_equal(&cur_act_sem, &old_act_sem) &&
                semantic_json_hash_equal(&cur_map_sem, &old_map_sem) &&
                semantic_json_hash_equal(&cur_fn_sem, &old_fn_sem);
        }
    }
    f = send_json_start(fd, "500 Internal Server Error");
    if (f) {
        fprintf(f,
            "{\"ok\":false,\"saved\":false,\"localOnly\":true,"
            "\"rolledBack\":%s,\"error\":",
            rollback_ok ? "true" : "false");
        json_write_string(f, msg[0] ? msg :
            "The offline activity transaction failed.");
        if (restart_needed) fputs(",\"restartNeeded\":true", f);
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
    free(old_activities);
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
char *restrictions_backup_text(void) {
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

void send_restrictions_download(int fd) {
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
int import_restrictions(const char *payload, int save, char *msg, size_t msglen) {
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

void render_activity_restrictions_json(int fd) {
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
void render_activity_restrictions_set_json(int fd, const struct request *req) {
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

void render_state_json(int fd, const struct request *req) {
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


/* The stock sleep timer.  The engine keeps it (harmony.engine?setsleeptimer,
 * interval in seconds, -1 to cancel) and publishes it in the state digest as
 * sleepTimerId (-1 when none), sleepTimerValue (the end, on the hub's clock)
 * and time (the hub's clock when the digest was made).  The browser can't send
 * the Origin header the engine's :8088 socket wants, so this relays it, the
 * same way /api/activity-run relays startactivity.  The engine owns the rules:
 * it refuses while no activity is running, and ending an activity cancels it. */
#define SLEEP_TIMER_MAX_MINUTES 240

struct sleep_digest {
    int have_id, have_value, have_time, have_activity;
    long long timer_id, value, now, activity_id;
};

/* A digest number the engine may write as 5, "5" or 5.0. */
static int digest_number(const char *obj, const char *key, long long *out) {
    const char *v = json_top_member(obj, key);
    char *end;
    double d;
    if (!v) return 0;
    if (*v == '"') v++;
    if (*v != '-' && !isdigit((unsigned char)*v)) return 0;
    errno = 0;
    d = strtod(v, &end);
    if (end == v || errno != 0 || d > 4e18 || d < -4e18) return 0;
    *out = (long long)d;
    return 1;
}

/* The reply text's "data" object, or NULL. */
static const char *reply_data(const char *reply) {
    const char *data = NULL;
    size_t len = 0;
    if (json_object_value_span(reply, "data", &data, &len) != 0) return NULL;
    return data;
}

/* 1 when reply is the engine's 200 for a digest read, with d filled in from
 * whatever fields it carries. */
static int sleep_digest_parse(const char *reply, struct sleep_digest *d) {
    const char *data;
    memset(d, 0, sizeof(*d));
    if (engine_reply_code_or(reply, -1) != 200) return 0;
    data = reply_data(reply);
    if (!data) return 0;
    d->have_id = digest_number(data, "sleepTimerId", &d->timer_id);
    d->have_value = digest_number(data, "sleepTimerValue", &d->value);
    d->have_time = digest_number(data, "time", &d->now);
    d->have_activity = digest_number(data, "activityId", &d->activity_id);
    return 1;
}

/* What the timer is: "off", "on" (remaining set) or "unknown".  An end time is
 * only ever compared with the digest's own time, both on the hub's clock, never
 * with the caller's.  A timer id with no end time to read is "unknown", not off. */
static const char *sleep_timer_state(const struct sleep_digest *d, long long *remaining) {
    *remaining = 0;
    if (!d->have_id) return "unknown";
    if (d->have_activity && d->activity_id == -1) return "off";
    if (d->timer_id == -1) return "off";
    if (!d->have_value || !d->have_time) return "unknown";
    *remaining = d->value - d->now;
    if (*remaining <= 0) {
        *remaining = 0;
        return "off";
    }
    return "on";
}

static void send_sleep_timer_error(int fd, const char *status, const char *error) {
    FILE *f = send_json_start(fd, status);
    if (!f) return;
    fputs("{\"ok\":false,\"error\":", f);
    json_write_string(f, error);
    fputs("}\n", f);
    fclose(f);
}

static void send_sleep_timer_state(int fd, const struct sleep_digest *d) {
    long long remaining;
    const char *state = sleep_timer_state(d, &remaining);
    FILE *f = send_json_start(fd, "200 OK");
    if (!f) return;
    fprintf(f, "{\"ok\":true,\"state\":\"%s\"", state);
    if (strcmp(state, "on") == 0) {
        fprintf(f, ",\"remainingSeconds\":%lld,\"timerId\":%lld", remaining, d->timer_id);
    }
    fputs("}\n", f);
    fclose(f);
}

/* A failed engine call.  A request that went out and got no answer may have
 * been applied, and is never sent again. */
static void send_sleep_timer_engine_down(int fd, const char *reply, int changing) {
    if (strncmp(reply, "outcome unknown", 15) == 0) {
        send_sleep_timer_error(fd, "502 Bad Gateway", changing ?
            "The hub didn't answer, so the sleep timer may or may not have changed. Check it before trying again." :
            "The hub didn't answer.");
        return;
    }
    send_sleep_timer_error(fd, "502 Bad Gateway", "The hub's activity engine isn't answering.");
}

/* The engine's own refusal text, as a sentence. */
static void sleep_timer_refusal(const char *msg, char *out, size_t outlen) {
    size_t n;
    snprintf(out, outlen, "%s", msg[0] ? msg : "The hub refused the sleep timer");
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
    n = strlen(out);
    if (n && n + 1 < outlen && out[n - 1] != '.') {
        out[n] = '.';
        out[n + 1] = 0;
    }
}

/* One read of the digest.  0: parsed into d.  -1: the engine didn't answer.
 * 1: it answered with something that isn't a digest. */
static int sleep_digest_read(struct sleep_digest *d, char *reply, size_t reply_len) {
    int rc = harmony_hbus_call("connect.statedigest?get",
        "{\"current_version\":\"-1\",\"format\":\"json\"}", reply, reply_len);
    if (rc != 0) return -1;
    return sleep_digest_parse(reply, d) ? 0 : 1;
}

void render_sleep_timer_json(int fd) {
    char reply[16384];
    struct sleep_digest d;
    int rc = sleep_digest_read(&d, reply, sizeof(reply));
    if (rc < 0) {
        send_sleep_timer_engine_down(fd, reply, 0);
        return;
    }
    if (rc > 0) {
        send_sleep_timer_error(fd, "502 Bad Gateway", "The hub didn't give its state.");
        return;
    }
    send_sleep_timer_state(fd, &d);
}

/* POST {"minutes": 1..240} sets the timer, DELETE cancels it.  The engine's
 * answer is read, then the digest is read back, so what is reported is what
 * the hub now publishes. */
void render_sleep_timer_set_json(int fd, const struct request *req) {
    char params[48], reply[16384], text[256], msg[160];
    struct sleep_digest d;
    const char *data, *err;
    long long timer_id = -1;
    int minutes = 0, seconds = -1, code, rc, confirmed;
    if (strcmp(req->method, "POST") == 0) {
        minutes = req->body ? json_top_int(req->body, "minutes", -1) : -1;
        if (minutes < 1 || minutes > SLEEP_TIMER_MAX_MINUTES) {
            send_sleep_timer_error(fd, "400 Bad Request",
                "body must be {\"minutes\": a whole number from 1 to 240}");
            return;
        }
        seconds = minutes * 60;
    }
    snprintf(params, sizeof(params), "{\"interval\":%d}", seconds);
    rc = harmony_hbus_call("harmony.engine?setsleeptimer", params, reply, sizeof(reply));
    if (rc != 0) {
        send_sleep_timer_engine_down(fd, reply, 1);
        return;
    }
    code = engine_reply_code_or(reply, -1);
    if (code != 200) {
        if (json_top_string(reply, "msg", msg, sizeof(msg)) != 1 || !msg[0]) {
            snprintf(msg, sizeof(msg), "The hub's activity engine returned code %d", code);
        }
        sleep_timer_refusal(msg, text, sizeof(text));
        send_sleep_timer_error(fd, "502 Bad Gateway", text);
        return;
    }
    data = reply_data(reply);
    err = data ? json_top_member(data, "error") : NULL;
    if (err && *err == '{') {
        /* "Activity is not running", "Timer is not set": the engine answers
           200 and says so inside data. */
        if (json_top_string(err, "msg", msg, sizeof(msg)) != 1) msg[0] = 0;
        sleep_timer_refusal(msg, text, sizeof(text));
        send_sleep_timer_error(fd, "409 Conflict", text);
        return;
    }
    if (data && seconds >= 0) {
        if (!digest_number(data, "timerId", &timer_id)) timer_id = -1;
    }
    rc = sleep_digest_read(&d, reply, sizeof(reply));
    if (rc != 0) {
        /* The engine took it but its state can't be read right now. */
        FILE *f = send_json_start(fd, "200 OK");
        if (!f) return;
        fputs("{\"ok\":true,\"state\":\"unknown\"}\n", f);
        fclose(f);
        return;
    }
    if (seconds >= 0) confirmed = d.have_id && timer_id >= 0 && d.timer_id == timer_id;
    else confirmed = d.have_id && (d.timer_id == -1 || (d.have_activity && d.activity_id == -1));
    if (!confirmed) {
        send_sleep_timer_error(fd, "502 Bad Gateway",
            "The hub accepted the request, but its state doesn't match. Check the sleep timer again.");
        return;
    }
    send_sleep_timer_state(fd, &d);
}
