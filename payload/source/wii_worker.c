/* Nintendo Wii power plugin worker (com.melodious.wii).
 *
 * Credit: mohnen, harmony-hub-control PR #608 (head bab2211d), and the
 * SDP/HID reference projects nickbits1024/esp32-wii-controller and
 * rnconrad/WiimoteEmulator. The radio behaviour comes from PR #608's
 * codex_wii.c; this worker adapts it to the 3.0 plugin IPC, jail and vault.
 * No files are written: pairing records go through the brokered plugin vault.
 *
 * Power commands are one-shot. The Wii protocol has no button press/release
 * stream to hold, so press/hold performs one discrete state-checked operation
 * and release is a no-op; holding a Harmony button never streams toggles.
 */
#define _POSIX_C_SOURCE 200809L
#include "wii_radio.h"
#include "wii_store.h"
#include "plugins/wire.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define IPC_FD 3
#define OUT_CAP 65536
#define MAX_DEVICES 8
#define MAX_WORK 8
#define EVENT_MIN_MS 250
#define EVENT_BEAT_MS 10000
#define STATE_TTL_MS 30000
#define VAULT_TIMEOUT_MS 4000
#define VERSION "1.0.0"

static int minor_version = -1;
static int ipc_alive = 1;
static int stopping;
static int ready_sent;
static unsigned long next_vault_id = 1000000;
static uint64_t entropy_state = 0x9e3779b97f4a7c15ULL;

static char out_buf[OUT_CAP];
static size_t out_n, out_off;

static uint64_t now_ms(void)
{
    return plugin_now();
}

static uint32_t random_u32(void)
{
    entropy_state ^= entropy_state >> 12;
    entropy_state ^= entropy_state << 25;
    entropy_state ^= entropy_state >> 27;
    return (uint32_t)((entropy_state * 0x2545f4914f6cdd1dULL) >> 32);
}

static void make_id(char *out, size_t cap, const char *prefix)
{
    snprintf(out, cap, "%s%08x%08x", prefix, random_u32(), random_u32());
}

/* ---- small JSON output builder ---- */
struct sbuf {
    char *data;
    size_t cap, len;
    int over;
};

static void sb_init(struct sbuf *s, char *data, size_t cap)
{
    s->data = data;
    s->cap = cap;
    s->len = 0;
    s->over = 0;
    if (cap) data[0] = '\0';
}

static void sb_printf(struct sbuf *s, const char *fmt, ...)
{
    if (s->over || s->len >= s->cap) { s->over = 1; return; }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s->data + s->len, s->cap - s->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= s->cap - s->len) { s->over = 1; return; }
    s->len += (size_t)n;
}

static void sb_string(struct sbuf *s, const char *text)
{
    sb_printf(s, "\"");
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) {
        switch (*p) {
        case '"': case '\\': sb_printf(s, "\\%c", *p); break;
        case '\n': sb_printf(s, "\\n"); break;
        case '\r': sb_printf(s, "\\r"); break;
        case '\t': sb_printf(s, "\\t"); break;
        default:
            if (*p < 0x20) sb_printf(s, " ");
            else sb_printf(s, "%c", *p);
            break;
        }
    }
    sb_printf(s, "\"");
}

static void sb_field_string(struct sbuf *s, const char *name, const char *value, int *first)
{
    if (!*first) sb_printf(s, ",");
    *first = 0;
    sb_string(s, name);
    sb_printf(s, ":");
    sb_string(s, value);
}

/* ---- framed, nonblocking fd-3 IPC ---- */
static int ipc_queue(const char *json, size_t len)
{
    if (!ipc_alive || !len || len >= PLUGIN_FRAME_MAX) return -1;
    size_t pending = out_n - out_off;
    if (pending + 4 + len > OUT_CAP) return -1;
    if (out_n + 4 + len > OUT_CAP) {
        memmove(out_buf, out_buf + out_off, pending);
        out_n = pending;
        out_off = 0;
    }
    plugin_put_u32((unsigned char *)out_buf + out_n, (uint32_t)len);
    memcpy(out_buf + out_n + 4, json, len);
    out_n += 4 + len;
    return 0;
}

static void ipc_flush(void)
{
    while (ipc_alive && out_off < out_n) {
        ssize_t n = send(IPC_FD, out_buf + out_off, out_n - out_off, MSG_NOSIGNAL);
        if (n > 0) { out_off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        ipc_alive = 0;
        break;
    }
    if (out_off == out_n) out_off = out_n = 0;
}

static void reply_result(unsigned id, const char *result)
{
    char buf[4096];
    struct sbuf s;
    sb_init(&s, buf, sizeof(buf));
    sb_printf(&s, "{\"id\":%u,\"result\":%s}", id, result);
    if (!s.over) (void)ipc_queue(buf, s.len);
}

static void reply_error(unsigned id, const char *code, const char *message)
{
    char buf[1024];
    struct sbuf s;
    sb_init(&s, buf, sizeof(buf));
    sb_printf(&s, "{\"id\":%u,\"error\":{\"code\":", id);
    sb_string(&s, code);
    sb_printf(&s, ",\"message\":");
    sb_string(&s, message);
    sb_printf(&s, "}}");
    if (!s.over) (void)ipc_queue(buf, s.len);
}

/* ---- semantic JSON input helpers (duplicate keys are rejected by wire.c) ---- */
static int node_text(const struct semantic_json_doc *doc, int node, char *out, size_t cap)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_STRING)) return -1;
    size_t len = doc->nodes[node].end - doc->nodes[node].start;
    if (!len || len >= cap || memchr(doc->text + doc->nodes[node].start, '\\', len)) return -1;
    memcpy(out, doc->text + doc->nodes[node].start, len);
    out[len] = '\0';
    return 0;
}

static int field_text(const struct semantic_json_doc *doc, int parent,
                      const char *name, char *out, size_t cap)
{
    return node_text(doc, plugin_field(doc, parent, name), out, cap);
}

static int param_text(const struct semantic_json_doc *doc, int params,
                      const char *name, char *out, size_t cap)
{
    if (field_text(doc, params, name, out, cap) == 0) return 0;
    int values = plugin_field(doc, params, "values");
    if (field_text(doc, values, name, out, cap) == 0) return 0;
    int configuration = plugin_field(doc, params, "configuration");
    values = plugin_field(doc, configuration, "values");
    return field_text(doc, values, name, out, cap);
}

static int field_bool(const struct semantic_json_doc *doc, int parent,
                      const char *name, int *value)
{
    int node = plugin_field(doc, parent, name);
    if (plugin_json_type(doc, node, SEMANTIC_JSON_TRUE)) { *value = 1; return 0; }
    if (plugin_json_type(doc, node, SEMANTIC_JSON_FALSE)) { *value = 0; return 0; }
    return -1;
}

/* ---- base64 for binary vault records ---- */
static size_t b64_encode(char *out, const unsigned char *data, size_t len)
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned value = (unsigned)data[i] << 16;
        if (i + 1 < len) value |= (unsigned)data[i + 1] << 8;
        if (i + 2 < len) value |= data[i + 2];
        out[o++] = alphabet[value >> 18];
        out[o++] = alphabet[(value >> 12) & 63];
        out[o++] = i + 1 < len ? alphabet[(value >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? alphabet[value & 63] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_value(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64_decode(const char *text, size_t len, unsigned char *out,
                      size_t cap, size_t *out_len)
{
    size_t o = 0;
    unsigned accumulator = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '=') break;
        int value = b64_value((unsigned char)text[i]);
        if (value < 0) return -1;
        accumulator = (accumulator << 6) | (unsigned)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (unsigned char)(accumulator >> bits);
        }
    }
    *out_len = o;
    return 0;
}

/* ---- device cache and bounded work queue ---- */
struct device {
    int used, paired, connected, reachable, fresh, dirty;
    char id[WII_DEVICE_ID_MAX + 1];
    char name[WII_STORE_NAME_MAX + 1];
    char mac[WII_ADDRESS_TEXT_SIZE];
    char power[WII_POWER_SIZE];
    char error[WII_ERROR_SIZE];
    unsigned char address[6];
    unsigned char key[16];
    unsigned char key_type;
    uint32_t keys_sent, connects;
    unsigned revision;
    uint64_t last_event, fresh_at;
    int event_pending;
};

enum work_kind { WORK_NONE = 0, WORK_SEND, WORK_STATE, WORK_UNPAIR };
enum work_state { WORK_QUEUED = 0, WORK_LOADING, WORK_WAIT_RADIO, WORK_RADIO, WORK_SAVING };

struct work_item {
    int used;
    enum work_kind kind;
    enum work_state state;
    char device_id[WII_DEVICE_ID_MAX + 1];
    char command[24];
    char name[WII_STORE_NAME_MAX + 1];
    char mac[WII_ADDRESS_TEXT_SIZE];
    char reply_id[24];
    int reply_pending;
    int device_index;
    uint32_t base_connects, base_presses;
    uint64_t deadline;
};

static struct device devices[MAX_DEVICES];
static struct work_item work[MAX_WORK];
static int active_work = -1;
static int radio_work = -1;
static int radio_device = -1;
static struct wii_radio radio;

static struct device *device_find(const char *id)
{
    for (int i = 0; i < MAX_DEVICES; i++)
        if (devices[i].used && !strcmp(devices[i].id, id)) return &devices[i];
    return NULL;
}

static int device_index(const struct device *device)
{
    return device ? (int)(device - devices) : -1;
}

static struct device *device_alloc(const char *id)
{
    struct device *existing = device_find(id);
    if (existing) return existing;
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (devices[i].used) continue;
        memset(&devices[i], 0, sizeof(devices[i]));
        devices[i].used = 1;
        snprintf(devices[i].id, sizeof(devices[i].id), "%s", id);
        snprintf(devices[i].power, sizeof(devices[i].power), "unknown");
        snprintf(devices[i].name, sizeof(devices[i].name), "Nintendo Wii");
        devices[i].revision = 1;
        return &devices[i];
    }
    return NULL;
}

static void store_from_device(const struct device *device, struct wii_store_record *record)
{
    memset(record, 0, sizeof(*record));
    memcpy(record->address, device->address, 6);
    memcpy(record->key, device->key, 16);
    record->key_type = device->key_type;
    snprintf(record->name, sizeof(record->name), "%s", device->name);
    record->keys_sent = device->keys_sent;
    record->connects = device->connects;
}

static void device_from_store(struct device *device, const struct wii_store_record *record)
{
    memcpy(device->address, record->address, 6);
    memcpy(device->key, record->key, 16);
    device->key_type = record->key_type;
    wii_address_format(record->address, device->mac);
    if (record->name[0]) snprintf(device->name, sizeof(device->name), "%s", record->name);
    device->keys_sent = record->keys_sent;
    device->connects = record->connects;
    device->paired = 1;
    device->connected = 0;
    device->reachable = 0;
    device->fresh = 0;
    device->fresh_at = 0;
    device->dirty = 0;
    device->revision++;
}

static void device_json(struct sbuf *s, const struct device *device)
{
    int first = 1;
    sb_printf(s, "{");
    sb_field_string(s, "deviceId", device->id, &first);
    sb_printf(s, ",\"reachable\":%s,\"fresh\":%s", device->reachable ? "true" : "false",
              device->fresh ? "true" : "false");
    sb_field_string(s, "power", device->power, &first);
    sb_printf(s, ",\"paired\":%s,\"connected\":%s,\"keys_sent\":%u,\"connects\":%u",
              device->paired ? "true" : "false", device->connected ? "true" : "false",
              device->keys_sent, device->connects);
    if (!strcmp(device->power, "on") || !strcmp(device->power, "off"))
        sb_printf(s, ",\"on\":%s", !strcmp(device->power, "on") ? "true" : "false");
    sb_field_string(s, "mac", device->mac, &first);
    sb_field_string(s, "name", device->name, &first);
    sb_field_string(s, "error", device->error, &first);
    sb_printf(s, "}");
}

static void emit_device(struct device *device, int force)
{
    if (!ready_sent || !device || !device->used) return;
    uint64_t now = now_ms();
    if (force) device->event_pending = 1;
    if (!device->event_pending && now - device->last_event < EVENT_BEAT_MS) return;
    if (now - device->last_event < EVENT_MIN_MS) return;
    char buf[2048];
    struct sbuf state;
    sb_init(&state, buf, sizeof(buf));
    device_json(&state, device);
    if (state.over) return;
    char event[2304];
    struct sbuf s;
    sb_init(&s, event, sizeof(event));
    sb_printf(&s, "{\"event\":\"state.changed\",\"params\":%s}", buf);
    if (!s.over && ipc_queue(event, s.len) == 0) {
        device->last_event = now;
        device->event_pending = 0;
    }
}

static void emit_outcome(const struct work_item *item, const char *outcome, const char *error)
{
    if (!ready_sent || !item) return;
    char buf[1024];
    struct sbuf s;
    sb_init(&s, buf, sizeof(buf));
    sb_printf(&s, "{\"event\":\"command.outcome\",\"params\":{\"deviceId\":");
    sb_string(&s, item->device_id);
    sb_printf(&s, ",\"commandId\":");
    sb_string(&s, item->command);
    sb_printf(&s, ",\"outcome\":");
    sb_string(&s, outcome);
    if (error && error[0]) {
        sb_printf(&s, ",\"error\":");
        sb_string(&s, error);
    }
    sb_printf(&s, "}}");
    if (!s.over) (void)ipc_queue(buf, s.len);
}

static void work_clear(int index)
{
    if (index < 0 || index >= MAX_WORK) return;
    memset(&work[index], 0, sizeof(work[index]));
    if (active_work == index) active_work = -1;
    if (radio_work == index) radio_work = -1;
}

static void work_state_reply(struct work_item *item)
{
    if (!item->reply_pending) return;
    struct device *device = device_find(item->device_id);
    if (!device) {
        reply_error((unsigned)strtoul(item->reply_id, NULL, 10), "invalid", "No such Wii.");
    } else {
        char buf[2048];
        struct sbuf s;
        sb_init(&s, buf, sizeof(buf));
        device_json(&s, device);
        if (!s.over) reply_result((unsigned)strtoul(item->reply_id, NULL, 10), buf);
    }
    item->reply_pending = 0;
    item->reply_id[0] = '\0';
}

static void work_fail(struct work_item *item, const char *code, const char *message)
{
    struct device *device = device_find(item->device_id);
    if (device) {
        snprintf(device->error, sizeof(device->error), "%s", message);
        device->fresh = 0;
        device->reachable = 0;
        emit_device(device, 1);
    }
    if (item->reply_pending) {
        reply_error((unsigned)strtoul(item->reply_id, NULL, 10), code, message);
        item->reply_pending = 0;
        item->reply_id[0] = '\0';
    } else {
        emit_outcome(item, "failed", message);
    }
}

static int radio_busy(void)
{
    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    return info.active || info.done;
}

/* ---- one outstanding brokered vault call ---- */
enum vault_purpose { VAULT_NONE = 0, VAULT_LOAD, VAULT_PAIR_SAVE, VAULT_UNPAIR_DELETE, VAULT_DEVICE_SAVE };
static struct {
    enum vault_purpose purpose;
    unsigned long id;
    int work_index;
    int device_index;
    unsigned revision;
    uint64_t deadline;
} vault_call;
static uint64_t vault_retry_at;

static int vault_start(enum vault_purpose purpose, const char *key,
                       const unsigned char *record, int work_index, int device_index,
                       unsigned revision)
{
    if (vault_call.purpose != VAULT_NONE || minor_version < 1 || now_ms() < vault_retry_at) return -1;
    char params[512];
    char method[24];
    if (purpose == VAULT_LOAD) {
        snprintf(method, sizeof(method), "vault.get");
        snprintf(params, sizeof(params), "{\"key\":\"%s\",\"encoding\":\"base64\"}", key);
    } else if (purpose == VAULT_UNPAIR_DELETE) {
        snprintf(method, sizeof(method), "vault.delete");
        snprintf(params, sizeof(params), "{\"key\":\"%s\"}", key);
    } else {
        if (!record) return -1;
        char encoded[((WII_STORE_RECORD_SIZE + 2) / 3) * 4 + 1];
        b64_encode(encoded, record, WII_STORE_RECORD_SIZE);
        snprintf(method, sizeof(method), "vault.set");
        snprintf(params, sizeof(params), "{\"key\":\"%s\",\"encoding\":\"base64\",\"data\":\"%s\"}", key, encoded);
    }
    char frame[640];
    struct sbuf s;
    sb_init(&s, frame, sizeof(frame));
    unsigned long id = next_vault_id++;
    sb_printf(&s, "{\"id\":%lu,\"method\":\"%s\",\"params\":%s}", id, method, params);
    if (s.over || ipc_queue(frame, s.len) < 0) return -1;
    vault_call.purpose = purpose;
    vault_call.id = id;
    vault_call.work_index = work_index;
    vault_call.device_index = device_index;
    vault_call.revision = revision;
    vault_call.deadline = now_ms() + VAULT_TIMEOUT_MS;
    return 0;
}

static void vault_finished(void)
{
    vault_call.purpose = VAULT_NONE;
    vault_call.id = 0;
    vault_call.work_index = -1;
    vault_call.device_index = -1;
    vault_call.revision = 0;
    vault_call.deadline = 0;
}

/* ---- pairing session ---- */
enum pair_state { PAIR_IDLE = 0, PAIR_SEARCHING, PAIR_CONNECTING, PAIR_SAVING, PAIR_SUCCESS, PAIR_ERROR };
static struct {
    enum pair_state state;
    char session_id[32];
    char device_id[WII_DEVICE_ID_MAX + 1];
    char name[WII_STORE_NAME_MAX + 1];
    char error[WII_ERROR_SIZE];
    int new_device;
    int save_started;
    struct wii_store_record record;
} pair_session;

static const char *pair_state_name(enum pair_state state)
{
    switch (state) {
    case PAIR_SEARCHING: return "searching";
    case PAIR_CONNECTING: return "connecting";
    case PAIR_SAVING: return "saving";
    case PAIR_SUCCESS: return "success";
    case PAIR_ERROR: return "error";
    default: return "idle";
    }
}

static void pair_json(struct sbuf *s)
{
    sb_printf(s, "{\"state\":\"%s\",\"sessionId\":", pair_state_name(pair_session.state));
    sb_string(s, pair_session.session_id);
    sb_printf(s, ",\"deviceId\":");
    sb_string(s, pair_session.device_id);
    if (pair_session.state == PAIR_SUCCESS) {
        char mac[WII_ADDRESS_TEXT_SIZE];
        wii_address_format(pair_session.record.address, mac);
        sb_printf(s, ",\"paired\":true,\"settings\":{\"typeId\":\"wii\",\"values\":{\"mac\":\"%s\"}}}", mac);
    } else {
        sb_printf(s, ",\"paired\":false");
        if (pair_session.error[0]) {
            sb_printf(s, ",\"error\":");
            sb_string(s, pair_session.error);
        }
        sb_printf(s, "}");
    }
}

static void pair_reply(unsigned id)
{
    char buf[2048];
    struct sbuf s;
    sb_init(&s, buf, sizeof(buf));
    pair_json(&s);
    if (!s.over) reply_result(id, buf);
}

static void pair_reset(void)
{
    memset(&pair_session, 0, sizeof(pair_session));
    pair_session.state = PAIR_IDLE;
}

static void discard_new_pair_device(void)
{
    if (!pair_session.new_device) return;
    struct device *device = device_find(pair_session.device_id);
    if (device && !device->paired) device->used = 0;
}

static void pair_save_error(const char *message)
{
    pair_session.state = PAIR_ERROR;
    snprintf(pair_session.error, sizeof(pair_session.error), "%s", message);
    discard_new_pair_device();
}

/* ---- radio/work completion ---- */
static void update_device_from_radio(struct device *device, const struct wii_radio_info *info,
                                     const struct work_item *item)
{
    if (!device) return;
    uint32_t connects = info->connects - item->base_connects;
    uint32_t presses = info->power_presses - item->base_presses;
    if (connects || presses) {
        device->connects += connects;
        device->keys_sent += presses;
        device->dirty = 1;
        device->revision++;
    }
    device->connected = info->connected;
    if (info->success) {
        if (!strcmp(info->power, "unreachable")) {
            snprintf(device->power, sizeof(device->power), "unknown");
            snprintf(device->error, sizeof(device->error),
                     "The Wii is unreachable. Check standby power and Bluetooth range.");
            device->reachable = 0;
        } else {
            snprintf(device->power, sizeof(device->power), "%s", info->power);
            device->error[0] = '\0';
            device->reachable = 1;
        }
        device->fresh = 1;
        device->fresh_at = now_ms();
    } else {
        snprintf(device->error, sizeof(device->error), "%s", info->error);
        device->reachable = 0;
        device->fresh = 0;
        device->fresh_at = 0;
    }
}

static void complete_pair_radio(const struct wii_radio_info *info)
{
    if (pair_session.state == PAIR_IDLE) return; /* Cancelled: do not stage the key. */
    if (!info->success) {
        pair_save_error(info->error);
        return;
    }
    if (!info->have_key) {
        pair_save_error("The Wii did not provide a pairing key. Try again.");
        return;
    }
    struct device *device = device_find(pair_session.device_id);
    if (!device) {
        pair_session.state = PAIR_ERROR;
        snprintf(pair_session.error, sizeof(pair_session.error), "Too many Wii consoles are already configured.");
        return;
    }
    memset(&pair_session.record, 0, sizeof(pair_session.record));
    memcpy(pair_session.record.address, info->address, 6);
    memcpy(pair_session.record.key, info->key, 16);
    pair_session.record.key_type = info->key_type;
    snprintf(pair_session.record.name, sizeof(pair_session.record.name), "%s", pair_session.name);
    pair_session.record.keys_sent = device->keys_sent;
    pair_session.record.connects = device->connects + 1;
    pair_session.state = PAIR_SAVING;
    pair_session.save_started = 0;
    pair_session.error[0] = '\0';
}

static void complete_work_radio(const struct wii_radio_info *info)
{
    int index = radio_work;
    if (index < 0 || index >= MAX_WORK || !work[index].used) return;
    struct work_item *item = &work[index];
    struct device *device = device_find(item->device_id);
    update_device_from_radio(device, info, item);
    if (item->kind == WORK_UNPAIR && info->success) {
        item->state = WORK_SAVING;
        radio_work = -1;
        radio_device = -1;
        return; /* pump_vault deletes the record and finishes the reply. */
    }
    if (info->success) {
        if (item->reply_pending) work_state_reply(item);
        else if (item->kind != WORK_STATE) emit_outcome(item, "sent", NULL);
        if (device) emit_device(device, 1);
    } else {
        work_fail(item, "unavailable", info->error[0] ? info->error : "The Wii did not answer.");
    }
    work_clear(index);
}

static void handle_radio_done(void)
{
    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    if (!info.done) return;
    if (info.operation == WII_OP_PAIR) complete_pair_radio(&info);
    else complete_work_radio(&info);
    radio_device = -1;
    wii_radio_acknowledge(&radio);
}

/* ---- start queued work ---- */
static void start_work_radio(int index)
{
    struct work_item *item = &work[index];
    struct device *device = device_find(item->device_id);
    if (!device) {
        work_fail(item, "invalid", "No such Wii.");
        work_clear(index);
        return;
    }
    item->device_index = device_index(device);
    if (item->mac[0] && strcasecmp(item->mac, device->mac)) {
        work_fail(item, "conflict", "The Wii address changed. Pair the console again before sending commands.");
        work_clear(index);
        return;
    }
    if (radio_busy()) {
        if (item->kind == WORK_STATE) {
            work_state_reply(item);
            work_clear(index);
        } else {
            item->state = WORK_WAIT_RADIO;
            active_work = -1;
        }
        return;
    }
    enum wii_operation operation = WII_OP_STATE;
    if (item->kind == WORK_UNPAIR) operation = WII_OP_UNPAIR;
    else if (item->kind == WORK_SEND) {
        if (!strcasecmp(item->command, "poweron")) operation = WII_OP_ON;
        else if (!strcasecmp(item->command, "poweroff")) operation = WII_OP_OFF;
        else if (!strcasecmp(item->command, "powertoggle")) operation = WII_OP_TOGGLE;
        else {
            work_fail(item, "invalid", "Unknown Wii command.");
            work_clear(index);
            return;
        }
    }
    struct wii_radio_info before;
    wii_radio_info(&radio, &before);
    item->base_connects = before.connects;
    item->base_presses = before.power_presses;
    char error[WII_ERROR_SIZE];
    int have_key = item->kind == WORK_UNPAIR ? 0 : device->paired;
    if (wii_radio_start(&radio, operation, device->address, device->key, device->key_type,
                        have_key, now_ms(), error, sizeof(error)) < 0) {
        work_fail(item, strstr(error, "busy") ? "busy" : "unavailable", error);
        work_clear(index);
        if (!radio_busy()) wii_radio_acknowledge(&radio);
        else {
            struct wii_radio_info info;
            wii_radio_info(&radio, &info);
            if (info.done) wii_radio_acknowledge(&radio);
        }
        return;
    }
    item->state = WORK_RADIO;
    radio_work = index;
    radio_device = item->device_index;
    if (item->kind == WORK_STATE) work_state_reply(item);
}

static void start_work(int index)
{
    struct work_item *item = &work[index];
    struct device *device = device_find(item->device_id);
    if (device) {
        start_work_radio(index);
        return;
    }
    char key[80];
    if (wii_store_key(key, sizeof(key), item->device_id) < 0) {
        work_fail(item, "invalid", "Invalid Wii device ID.");
        work_clear(index);
        return;
    }
    if (vault_start(VAULT_LOAD, key, NULL, index, -1, 0) == 0) {
        item->state = WORK_LOADING;
    } else {
        active_work = -1; /* Retry after the vault backoff, without blocking the queue. */
    }
}

static void pump_work(void)
{
    uint64_t now = now_ms();
    if (active_work >= 0) {
        struct work_item *item = &work[active_work];
        if (!item->used || !item->deadline || now < item->deadline ||
            item->state == WORK_RADIO || item->state == WORK_SAVING) return;
        /* A vault load may finish later, but its reply will find no work item
         * and will be ignored. A command that already reached the radio is
         * allowed to finish; one still waiting never starts after its deadline. */
        emit_outcome(item, "expired", NULL);
        work_clear(active_work);
    }
    if (now < vault_retry_at || pair_session.state == PAIR_SAVING) return;
    for (int i = 0; i < MAX_WORK; i++) {
        if (!work[i].used) continue;
        if (work[i].deadline && now >= work[i].deadline) {
            emit_outcome(&work[i], "expired", NULL);
            work_clear(i);
            continue;
        }
        if (work[i].state == WORK_WAIT_RADIO && radio_busy()) continue;
        if (work[i].state != WORK_QUEUED && work[i].state != WORK_WAIT_RADIO) continue;
        active_work = i;
        start_work(i);
        return;
    }
}

/* ---- vault replies ---- */
static void vault_load_result(const struct semantic_json_doc *doc, int result, int ok)
{
    int index = vault_call.work_index;
    if (index < 0 || index >= MAX_WORK || !work[index].used) return;
    struct work_item *item = &work[index];
    if (!ok) {
        work_fail(item, "unavailable", "Could not read the Wii pairing record from the hub vault.");
        work_clear(index);
        return;
    }
    int found = 0;
    (void)field_bool(doc, result, "found", &found);
    if (!found) {
        if (item->kind == WORK_UNPAIR) {
            if (item->reply_pending) {
                reply_result((unsigned)strtoul(item->reply_id, NULL, 10), "{\"ok\":true}");
                item->reply_pending = 0;
            }
            work_clear(index);
        } else {
            work_fail(item, "unavailable", "The Wii is not paired. Put it in SYNC mode and pair it again.");
            work_clear(index);
        }
        return;
    }
    char encoded[256];
    if (field_text(doc, result, "data", encoded, sizeof(encoded)) < 0) {
        work_fail(item, "unavailable", "The Wii pairing record is damaged. Pair the console again.");
        work_clear(index);
        return;
    }
    unsigned char raw[WII_STORE_RECORD_SIZE];
    size_t raw_len = 0;
    struct wii_store_record record;
    if (b64_decode(encoded, strlen(encoded), raw, sizeof(raw), &raw_len) < 0 ||
        wii_store_decode(&record, raw, raw_len) < 0) {
        work_fail(item, "unavailable", "The Wii pairing record is damaged. Pair the console again.");
        work_clear(index);
        return;
    }
    struct device *device = device_alloc(item->device_id);
    if (!device) {
        work_fail(item, "conflict", "This hub already has 8 Wii consoles.");
        work_clear(index);
        return;
    }
    device_from_store(device, &record);
    if (item->name[0]) snprintf(device->name, sizeof(device->name), "%s", item->name);
    item->state = WORK_QUEUED;
    start_work_radio(index);
}

static void handle_vault_reply(const struct semantic_json_doc *doc)
{
    enum vault_purpose purpose = vault_call.purpose;
    int work_index = vault_call.work_index;
    int device_index_copy = vault_call.device_index;
    unsigned revision = vault_call.revision;
    int result = plugin_field(doc, 0, "result");
    int ok = result >= 0 && plugin_field(doc, 0, "error") < 0;
    vault_finished();
    vault_retry_at = now_ms() + (ok ? 0 : 500);

    if (purpose == VAULT_LOAD) {
        /* vault_load_result expects the call metadata to still be present. */
        vault_call.work_index = work_index;
        vault_load_result(doc, result, ok);
        vault_call.work_index = -1;
        return;
    }
    if (purpose == VAULT_PAIR_SAVE) {
        if (pair_session.state != PAIR_SAVING) return;
        if (!ok) {
            pair_save_error("Could not save the Wii pairing in the hub vault. Try again.");
            return;
        }
        struct device *device = device_find(pair_session.device_id);
        if (!device) {
            pair_session.state = PAIR_ERROR;
            snprintf(pair_session.error, sizeof(pair_session.error), "The Wii device disappeared during pairing.");
            return;
        }
        device_from_store(device, &pair_session.record);
        pair_session.state = PAIR_SUCCESS;
        pair_session.error[0] = '\0';
        emit_device(device, 1);
        return;
    }
    if (purpose == VAULT_UNPAIR_DELETE) {
        if (work_index < 0 || work_index >= MAX_WORK || !work[work_index].used) return;
        struct work_item *item = &work[work_index];
        struct device *device = device_find(item->device_id);
        if (!ok) {
            work_fail(item, "unavailable", "The Wii pairing was removed from the radio, but the hub vault could not be updated.");
        } else {
            if (device) {
                memset(device->key, 0, sizeof(device->key));
                device->paired = 0;
                device->connected = 0;
                device->reachable = 0;
                device->fresh = 0;
                snprintf(device->power, sizeof(device->power), "unknown");
                device->error[0] = '\0';
                device->dirty = 0;
                device->revision++;
                emit_device(device, 1);
            }
            if (item->reply_pending) {
                reply_result((unsigned)strtoul(item->reply_id, NULL, 10), "{\"ok\":true}");
                item->reply_pending = 0;
            } else {
                emit_outcome(item, "sent", NULL);
            }
        }
        work_clear(work_index);
        return;
    }
    if (purpose == VAULT_DEVICE_SAVE && ok && device_index_copy >= 0 && device_index_copy < MAX_DEVICES) {
        struct device *device = &devices[device_index_copy];
        if (device->used && device->revision == revision) device->dirty = 0;
    }
}

static void pump_vault(void)
{
    uint64_t now = now_ms();
    if (vault_call.purpose != VAULT_NONE) {
        if (now >= vault_call.deadline) {
            enum vault_purpose purpose = vault_call.purpose;
            int work_index = vault_call.work_index;
            vault_finished();
            vault_retry_at = now + 500;
            if (purpose == VAULT_LOAD && work_index >= 0 && work[work_index].used) {
                work_fail(&work[work_index], "unavailable", "The hub vault did not answer. Try again.");
                work_clear(work_index);
            } else if (purpose == VAULT_PAIR_SAVE && pair_session.state == PAIR_SAVING) {
                pair_save_error("The hub vault did not answer. Try pairing again.");
            } else if (purpose == VAULT_UNPAIR_DELETE && work_index >= 0 && work[work_index].used) {
                work_fail(&work[work_index], "unavailable", "The hub vault did not answer. Try again.");
                work_clear(work_index);
            }
        }
        return;
    }
    if (stopping) return;
    if (now < vault_retry_at) return;

    for (int i = 0; i < MAX_WORK; i++) {
        struct work_item *item = &work[i];
        if (!item->used || item->kind != WORK_UNPAIR || item->state != WORK_SAVING) continue;
        struct device *device = device_find(item->device_id);
        char key[80];
        if (!device || wii_store_key(key, sizeof(key), item->device_id) < 0) {
            work_fail(item, "invalid", "No such Wii.");
            work_clear(i);
            return;
        }
        (void)vault_start(VAULT_UNPAIR_DELETE, key, NULL, i, device_index(device), device->revision);
        return;
    }

    if (pair_session.state == PAIR_SAVING && !pair_session.save_started) {
        char key[80];
        unsigned char encoded[WII_STORE_RECORD_SIZE];
        if (wii_store_key(key, sizeof(key), pair_session.device_id) == 0 &&
            wii_store_encode(encoded, &pair_session.record) == 0 &&
            vault_start(VAULT_PAIR_SAVE, key, encoded, -1, -1, 0) == 0)
            pair_session.save_started = 1;
        return;
    }
    if (pair_session.state == PAIR_SAVING) return;

    for (int i = 0; i < MAX_DEVICES; i++) {
        struct device *device = &devices[i];
        if (!device->used || !device->paired || !device->dirty) continue;
        char key[80];
        unsigned char encoded[WII_STORE_RECORD_SIZE];
        struct wii_store_record record;
        store_from_device(device, &record);
        if (wii_store_key(key, sizeof(key), device->id) == 0 &&
            wii_store_encode(encoded, &record) == 0 &&
            vault_start(VAULT_DEVICE_SAVE, key, encoded, -1, i, device->revision) == 0) return;
    }
}

/* ---- hub methods ---- */
static int alloc_work(enum work_kind kind, const char *device_id, const char *command,
                      const char *name, const char *mac, unsigned reply_id, int reply_pending,
                      uint64_t deadline)
{
    for (int i = 0; i < MAX_WORK; i++) {
        if (work[i].used) continue;
        memset(&work[i], 0, sizeof(work[i]));
        work[i].used = 1;
        work[i].kind = kind;
        work[i].state = WORK_QUEUED;
        work[i].device_index = -1;
        work[i].deadline = deadline;
        snprintf(work[i].device_id, sizeof(work[i].device_id), "%s", device_id);
        snprintf(work[i].command, sizeof(work[i].command), "%s", command ? command : "");
        snprintf(work[i].name, sizeof(work[i].name), "%s", name ? name : "");
        snprintf(work[i].mac, sizeof(work[i].mac), "%s", mac ? mac : "");
        if (reply_pending) {
            snprintf(work[i].reply_id, sizeof(work[i].reply_id), "%u", reply_id);
            work[i].reply_pending = 1;
        }
        return i;
    }
    return -1;
}

static void normalize_command(const char *input, char *out, size_t cap)
{
    size_t n = 0;
    for (const char *p = input; *p && n + 1 < cap; p++) {
        if (*p == ' ' || *p == '-' || *p == '_') continue;
        if (*p >= 'A' && *p <= 'Z') out[n++] = (char)(*p - 'A' + 'a');
        else out[n++] = *p;
    }
    out[n] = '\0';
}

static void on_pair_start(unsigned id, const struct semantic_json_doc *doc, int params)
{
    char device_id[WII_DEVICE_ID_MAX + 1] = "", name[WII_STORE_NAME_MAX + 1] = "Nintendo Wii";
    char mac[WII_ADDRESS_TEXT_SIZE] = "", type[24] = "wii";
    if (param_text(doc, params, "deviceId", device_id, sizeof(device_id)) < 0)
        (void)param_text(doc, params, "id", device_id, sizeof(device_id));
    (void)param_text(doc, params, "name", name, sizeof(name));
    (void)param_text(doc, params, "mac", mac, sizeof(mac));
    (void)param_text(doc, params, "typeId", type, sizeof(type));
    if (!device_id[0]) make_id(device_id, sizeof(device_id), "wii");
    if (!wii_device_id_valid(device_id) || strcmp(type, "wii")) {
        reply_error(id, "invalid", "Invalid Wii device ID or type.");
        return;
    }
    unsigned char address[6], *address_ptr = NULL;
    if (mac[0]) {
        if (wii_address_parse(mac, address) < 0) {
            reply_error(id, "invalid", "Enter the Wii Bluetooth MAC as AA:BB:CC:DD:EE:FF.");
            return;
        }
        address_ptr = address;
    }
    if (active_work >= 0 || vault_call.purpose != VAULT_NONE || radio_busy() || pair_session.state == PAIR_SAVING) {
        reply_error(id, "busy", "The Bluetooth radio is busy. Wait for the current operation and try again.");
        return;
    }
    struct device *device = device_alloc(device_id);
    if (!device) {
        reply_error(id, "conflict", "This hub already has 8 Wii consoles.");
        return;
    }
    int new_device = !device->paired && !device->mac[0];
    if (new_device && name[0]) snprintf(device->name, sizeof(device->name), "%s", name);
    pair_reset();
    pair_session.new_device = new_device;
    snprintf(pair_session.device_id, sizeof(pair_session.device_id), "%s", device_id);
    snprintf(pair_session.name, sizeof(pair_session.name), "%s", name[0] ? name : device->name);
    make_id(pair_session.session_id, sizeof(pair_session.session_id), "pair");
    char error[WII_ERROR_SIZE];
    if (wii_radio_start(&radio, WII_OP_PAIR, address_ptr, NULL, 0, 0, now_ms(), error, sizeof(error)) < 0) {
        if (new_device) device->used = 0;
        struct wii_radio_info info;
        wii_radio_info(&radio, &info);
        if (info.done) wii_radio_acknowledge(&radio);
        reply_error(id, strstr(error, "busy") ? "busy" : "unavailable", error);
        return;
    }
    pair_session.state = PAIR_SEARCHING;
    radio_device = device_index(device);
    pair_reply(id);
}

static void on_send(unsigned id, const struct semantic_json_doc *doc, int params)
{
    char device_id[WII_DEVICE_ID_MAX + 1] = "", command[64] = "", normalized[24] = "";
    char name[WII_STORE_NAME_MAX + 1] = "", mac[WII_ADDRESS_TEXT_SIZE] = "", phase[16] = "fire";
    (void)param_text(doc, params, "deviceId", device_id, sizeof(device_id));
    if (param_text(doc, params, "commandId", command, sizeof(command)) < 0)
        (void)param_text(doc, params, "command", command, sizeof(command));
    (void)param_text(doc, params, "phase", phase, sizeof(phase));
    (void)param_text(doc, params, "name", name, sizeof(name));
    (void)param_text(doc, params, "mac", mac, sizeof(mac));
    normalize_command(command, normalized, sizeof(normalized));
    if (!wii_device_id_valid(device_id) ||
        (strcmp(normalized, "poweron") && strcmp(normalized, "poweroff") && strcmp(normalized, "powertoggle"))) {
        reply_error(id, "invalid", "Unknown Wii device or command. Expected poweron, poweroff or powertoggle.");
        return;
    }
    if (mac[0]) {
        unsigned char parsed[6];
        if (wii_address_parse(mac, parsed) < 0) {
            reply_error(id, "invalid", "Enter the Wii Bluetooth MAC as AA:BB:CC:DD:EE:FF.");
            return;
        }
    }
    if (!strcmp(phase, "release")) {
        reply_result(id, "{\"outcome\":\"queued\"}");
        return;
    }
    if (strcmp(phase, "fire") && strcmp(phase, "press") && strcmp(phase, "hold")) {
        reply_error(id, "invalid", "Unknown command phase.");
        return;
    }
    unsigned deadline_ms = plugin_json_uint(doc, plugin_field(doc, params, "deadlineMs"), 10000);
    if (deadline_ms < 1) deadline_ms = 1;
    if (deadline_ms > 120000) deadline_ms = 120000;
    if (alloc_work(WORK_SEND, device_id, normalized, name, mac, id, 0,
                   now_ms() + deadline_ms) < 0) {
        reply_error(id, "busy", "Too many Wii commands are waiting. Try again in a moment.");
        return;
    }
    reply_result(id, "{\"outcome\":\"queued\"}");
}

static void on_state_get(unsigned id, const struct semantic_json_doc *doc, int params)
{
    char device_id[WII_DEVICE_ID_MAX + 1] = "";
    (void)param_text(doc, params, "deviceId", device_id, sizeof(device_id));
    if (!device_id[0]) {
        char buf[4096];
        struct sbuf s;
        sb_init(&s, buf, sizeof(buf));
        sb_printf(&s, "{\"devices\":[");
        int first = 1;
        for (int i = 0; i < MAX_DEVICES; i++) {
            if (!devices[i].used) continue;
            if (!first) sb_printf(&s, ",");
            first = 0;
            device_json(&s, &devices[i]);
        }
        sb_printf(&s, "]}");
        if (!s.over) reply_result(id, buf);
        else reply_error(id, "failed", "The Wii list is too large.");
        return;
    }
    if (!wii_device_id_valid(device_id)) {
        reply_error(id, "invalid", "Invalid Wii device ID.");
        return;
    }
    struct device *device = device_find(device_id);
    if (device) {
        char buf[2048];
        struct sbuf s;
        sb_init(&s, buf, sizeof(buf));
        device_json(&s, device);
        if (!s.over) reply_result(id, buf);
        if (device->paired && !radio_busy() && active_work < 0)
            (void)alloc_work(WORK_STATE, device_id, "state", device->name, device->mac, id, 0, 0);
        return;
    }
    if (alloc_work(WORK_STATE, device_id, "state", "", "", id, 1, 0) < 0)
        reply_error(id, "busy", "Too many Wii requests are waiting. Try again in a moment.");
}

static void on_unpair(unsigned id, const struct semantic_json_doc *doc, int params)
{
    char device_id[WII_DEVICE_ID_MAX + 1] = "";
    (void)param_text(doc, params, "deviceId", device_id, sizeof(device_id));
    if (!wii_device_id_valid(device_id)) {
        reply_error(id, "invalid", "Invalid Wii device ID.");
        return;
    }
    if (radio_busy() || active_work >= 0 || vault_call.purpose != VAULT_NONE) {
        reply_error(id, "busy", "The Bluetooth radio is busy. Try again in a moment.");
        return;
    }
    if (alloc_work(WORK_UNPAIR, device_id, "unpair", "", "", id, 1, 0) < 0)
        reply_error(id, "busy", "Too many Wii requests are waiting.");
}

static void on_hello(unsigned id, const struct semantic_json_doc *doc, int params)
{
    unsigned major = plugin_json_uint(doc, plugin_field(doc, params, "major"), 0);
    unsigned max_minor = plugin_json_uint(doc, plugin_field(doc, params, "maxMinor"), 0);
    if (major != 1) {
        reply_error(id, "unsupported", "Protocol major 1 only.");
        return;
    }
    minor_version = max_minor >= 1 ? 1 : 0;
    char entropy[80];
    if (field_text(doc, params, "entropy", entropy, sizeof(entropy)) == 0) {
        entropy_state = 0xcbf29ce484222325ULL;
        for (const unsigned char *p = (const unsigned char *)entropy; *p; p++) {
            entropy_state ^= *p;
            entropy_state *= 0x100000001b3ULL;
        }
        if (!entropy_state) entropy_state = 0x9e3779b97f4a7c15ULL;
    }
    char result[64];
    snprintf(result, sizeof(result), "{\"major\":1,\"minor\":%d}", minor_version);
    reply_result(id, result);
}

static void handle_request(unsigned id, const char *method,
                           const struct semantic_json_doc *doc, int params)
{
    if (!strcmp(method, "hello")) { on_hello(id, doc, params); return; }
    if (minor_version < 0) {
        reply_error(id, "unsupported", "hello must come first.");
        return;
    }
    if (stopping && strcmp(method, "health") && strcmp(method, "stop")) {
        reply_error(id, "unavailable", "The Wii worker is stopping.");
        return;
    }
    if (!strcmp(method, "health")) {
        reply_result(id, "{\"ready\":true}");
        ready_sent = 1;
    } else if (!strcmp(method, "stop")) {
        reply_result(id, "{}");
        stopping = 1;
        wii_radio_cancel(&radio);
        if (pair_session.state != PAIR_SAVING) {
            discard_new_pair_device();
            pair_reset();
        }
    } else if (!strcmp(method, "pair.start")) {
        on_pair_start(id, doc, params);
    } else if (!strcmp(method, "pair.status") || !strcmp(method, "pair.submit") ||
               !strcmp(method, "pair.cancel")) {
        char session[32] = "";
        if (param_text(doc, params, "sessionId", session, sizeof(session)) == 0 &&
            strcmp(session, pair_session.session_id)) {
            reply_error(id, "invalid", "That pairing session is no longer active. Start again.");
            return;
        }
        if (!strcmp(method, "pair.cancel")) {
            if (pair_session.state == PAIR_SAVING) {
                reply_error(id, "conflict", "Pairing is already being saved. Let it finish.");
                return;
            }
            if (pair_session.state == PAIR_SEARCHING || pair_session.state == PAIR_CONNECTING)
                wii_radio_cancel(&radio);
            discard_new_pair_device();
            pair_reset();
            reply_result(id, "{\"state\":\"idle\"}");
        } else {
            pair_reply(id);
        }
    } else if (!strcmp(method, "send")) {
        on_send(id, doc, params);
    } else if (!strcmp(method, "state.get")) {
        on_state_get(id, doc, params);
    } else if (!strcmp(method, "unpair")) {
        on_unpair(id, doc, params);
    } else if (!strcmp(method, "settings.validate")) {
        char mac[WII_ADDRESS_TEXT_SIZE];
        if (param_text(doc, params, "mac", mac, sizeof(mac)) == 0 && mac[0]) {
            unsigned char address[6];
            if (wii_address_parse(mac, address) < 0) {
                reply_error(id, "invalid", "Enter the Wii Bluetooth MAC as AA:BB:CC:DD:EE:FF.");
                return;
            }
        }
        reply_result(id, "{\"valid\":true}");
    } else if (!strcmp(method, "settings.get") || !strcmp(method, "settings.apply")) {
        char device_id[WII_DEVICE_ID_MAX + 1] = "";
        (void)param_text(doc, params, "deviceId", device_id, sizeof(device_id));
        struct device *device = device_find(device_id);
        if (!device) {
            reply_error(id, "invalid", "No such Wii.");
            return;
        }
        if (!strcmp(method, "settings.apply")) {
            char name[WII_STORE_NAME_MAX + 1];
            if (param_text(doc, params, "name", name, sizeof(name)) == 0 && name[0]) {
                snprintf(device->name, sizeof(device->name), "%s", name);
                device->dirty = device->paired;
                device->revision++;
            }
        }
        char buf[1024];
        struct sbuf s;
        sb_init(&s, buf, sizeof(buf));
        sb_printf(&s, "{\"deviceId\":\"%s\",\"revision\":%u,\"values\":{\"mac\":\"%s\",\"name\":",
                  device->id, device->revision, device->mac);
        sb_string(&s, device->name);
        sb_printf(&s, "}}");
        if (!s.over) reply_result(id, buf);
    } else if (!strcmp(method, "discover.start") || !strcmp(method, "discover.status") ||
               !strcmp(method, "discover.cancel")) {
        reply_error(id, "unsupported", "Wii discovery uses pairing. Put the console in SYNC mode and choose Find console.");
    } else {
        reply_error(id, "unsupported", "Unknown method.");
    }
}

static void handle_frame(const char *text, size_t len)
{
    struct semantic_json_doc doc;
    if (!plugin_json(&doc, text, len)) return;
    int method_node = plugin_field(&doc, 0, "method");
    unsigned id = plugin_json_uint(&doc, plugin_field(&doc, 0, "id"), 0);
    if (method_node >= 0 && id) {
        char method[48];
        if (node_text(&doc, method_node, method, sizeof(method)) == 0) {
            int params = plugin_field(&doc, 0, "params");
            if (params < 0) params = 0;
            handle_request(id, method, &doc, params);
        }
    } else if (id && id == vault_call.id) {
        handle_vault_reply(&doc);
    }
    free(doc.nodes);
}

static void update_active_radio(void)
{
    struct wii_radio_info info;
    wii_radio_info(&radio, &info);
    if (info.done) {
        handle_radio_done();
        return;
    }
    if (!info.active) return;
    if (info.operation == WII_OP_PAIR && pair_session.state != PAIR_IDLE && pair_session.state != PAIR_SAVING) {
        if (info.progress == WII_PROGRESS_SEARCHING) pair_session.state = PAIR_SEARCHING;
        else if (info.progress == WII_PROGRESS_CONNECTING || info.progress == WII_PROGRESS_PAIRING)
            pair_session.state = PAIR_CONNECTING;
    }
    if (radio_device >= 0 && radio_device < MAX_DEVICES && devices[radio_device].used) {
        struct device *device = &devices[radio_device];
        int connected = info.connected;
        if (device->connected != connected) {
            device->connected = connected;
            emit_device(device, 1);
        }
    }
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    (void)plugin_nonblock(IPC_FD);
    wii_radio_init(&radio, wii_linux_ops());
    vault_finished();
    pair_reset();
    struct plugin_frame frame = {0};
    uint64_t stop_at = 0;

    while (ipc_alive) {
        uint64_t now = now_ms();
        wii_radio_step(&radio, now);
        update_active_radio();
        if (!stopping) pump_work();
        pump_vault();
        ipc_flush();

        for (int i = 0; i < MAX_DEVICES; i++) {
            struct device *device = &devices[i];
            if (device->used && device->fresh && now - device->fresh_at > STATE_TTL_MS) {
                device->fresh = 0;
                device->reachable = 0;
                device->fresh_at = 0;
                emit_device(device, 1);
            }
            if (device->used) emit_device(device, 0);
        }
        if (stopping) {
            if (!stop_at) stop_at = now + 140;
            if ((!radio_busy() && out_off == out_n) || now >= stop_at) break;
        }

        struct pollfd pfd = {IPC_FD, POLLIN | (out_off < out_n ? POLLOUT : 0), 0};
        if (poll(&pfd, 1, 10) < 0 && errno != EINTR) continue;
        if (pfd.revents & POLLOUT) ipc_flush();
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            for (unsigned guard = 0; guard < 16; guard++) {
                int rc = plugin_frame_read(IPC_FD, &frame);
                if (rc < 0) { ipc_alive = 0; break; }
                if (rc == 0) break;
                handle_frame(frame.text, frame.len);
                plugin_frame_reset(&frame);
            }
        }
    }
    plugin_frame_reset(&frame);
    ipc_flush();
    return 0;
}
