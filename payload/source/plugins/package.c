#define _GNU_SOURCE
#include "wire.h"
#include "proto.h"
#include "supervisor.h"
#include "package.h"
#include "store.h"
#include "vault.h"

#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define FLASH_FLOOR (1536 * 1024)
#define STAGE_MARGIN (32 * 1024)
#define PATH_CAP 256

static char legacy_dir_override[PATH_CAP];

void plugin_package_set_legacy_dir(const char *dir)
{
    if (dir && dir[0]) snprintf(legacy_dir_override, sizeof(legacy_dir_override), "%s", dir);
    else legacy_dir_override[0] = '\0';
}

int plugin_package_installed(const char *root, const char *plugin_id)
{
    if (!root || !plugin_id || !plugin_id[0]) return 0;
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        char id[PLUGIN_ID_SIZE];
        unsigned a, b;
        if (plugin_read_record(root, i, id, &a, &b) && strcmp(id, plugin_id) == 0) return 1;
    }
    return 0;
}

struct package {
    size_t size, manifest_len;
    char id[PLUGIN_ID_SIZE];
    unsigned char *bytes;
    int radio;
};

static int plain_string(const struct semantic_json_doc *doc, int node, size_t cap)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_STRING)) return 0;
    const struct semantic_json_node *n = &doc->nodes[node];
    size_t len = n->end - n->start;
    return len > 0 && len <= cap && !memchr(doc->text + n->start, '\\', len);
}

static int string_field(const struct semantic_json_doc *doc, int node,
                        const char *field, const char *value)
{
    return plugin_json_eq(doc, plugin_field(doc, node, field), SEMANTIC_JSON_STRING, value);
}

static int first(const struct semantic_json_doc *doc, int node, int type)
{
    return plugin_json_type(doc, node, type) ? doc->nodes[node].first_child : -1;
}

static int list_ids(const struct semantic_json_doc *doc, int array, unsigned max)
{
    if (!plugin_json_type(doc, array, SEMANTIC_JSON_ARRAY)) return 0;
    char id[PLUGIN_ID_SIZE];
    unsigned count = 0;
    for (int item = doc->nodes[array].first_child; item >= 0; item = doc->nodes[item].next_sibling) {
        int field = plugin_field(doc, item, "id");
        if (++count > max || !plugin_json_id(doc, field, id, 0)) return 0;
        for (int prev = doc->nodes[array].first_child; prev != item; prev = doc->nodes[prev].next_sibling) {
            if (string_field(doc, prev, "id", id)) return 0;
        }
    }
    return 1;
}

enum manifest_feature {
    FEATURE_ROW_COMMANDS = 1,
    FEATURE_LARGER_ROWS = 2,
    FEATURE_LARGER_TEXT = 4
};

static int field_schema(const struct semantic_json_doc *doc, int list, int nested,
                        unsigned max_minor, unsigned *features)
{
    if (!list_ids(doc, list, nested ? 12 : 32)) return 0;
    for (int f = doc->nodes[list].first_child; f >= 0; f = doc->nodes[f].next_sibling) {
        static const char *const kinds[] = {
            "text", "ip", "mac", "number", "boolean", "enum", "secret",
            "code", "rows", "readOnly", "action"
        };
        size_t i;
        int kind = plugin_field(doc, f, "kind");
        for (i = 0; i < sizeof(kinds) / sizeof(*kinds); i++) {
            if (plugin_json_eq(doc, kind, SEMANTIC_JSON_STRING, kinds[i])) break;
        }
        if (i == sizeof(kinds) / sizeof(*kinds) ||
            !plain_string(doc, plugin_field(doc, f, "label"), 64)) return 0;
        /* Secret reuse needs a stable instance identity; rows have positions. */
        if (nested && string_field(doc, f, "kind", "secret")) return 0;
        if (string_field(doc, f, "kind", "rows")) {
            unsigned max = plugin_json_uint(doc, plugin_field(doc, f, "maxRows"), 0);
            if (max > 16) *features |= FEATURE_LARGER_ROWS;
            if (nested || !max || max > 32 ||
                !field_schema(doc, plugin_field(doc, f, "fields"), 1, max_minor, features))
                return 0;
        }
        if (string_field(doc, f, "kind", "text") || string_field(doc, f, "kind", "secret")) {
            unsigned max = plugin_json_uint(doc, plugin_field(doc, f, "maxLength"), 0);
            if (max_minor >= 2 && max > 2048) return 0;
            /* A range that includes 1.2 must require it; maxMinor <= 1 is legacy. */
            if (max_minor >= 2 && max > 512) *features |= FEATURE_LARGER_TEXT;
        }
        if (string_field(doc, f, "kind", "enum")) {
            int choices = plugin_field(doc, f, "choices");
            if (!list_ids(doc, choices, 32)) return 0;
            for (int choice = doc->nodes[choices].first_child; choice >= 0;
                 choice = doc->nodes[choice].next_sibling) {
                if (!plain_string(doc, plugin_field(doc, choice, "label"), 64)) return 0;
            }
        }
    }
    return 1;
}

static int has_fire(const struct semantic_json_doc *doc, int commands, int target)
{
    char id[PLUGIN_ID_SIZE];
    if (!plugin_json_id(doc, target, id, 0)) return 0;
    for (int c = doc->nodes[commands].first_child; c >= 0; c = doc->nodes[c].next_sibling) {
        if (string_field(doc, c, "id", id))
            return !string_field(doc, c, "mode", "phased") ||
                plugin_json_type(doc, plugin_field(doc, c, "fireFallback"), SEMANTIC_JSON_TRUE);
    }
    return 0;
}

static int optional_meta_valid(const struct semantic_json_doc *doc, int type,
                               unsigned max_minor, unsigned *features)
{
    int actions = plugin_field(doc, type, "actions");
    if (actions >= 0) {
        if (!list_ids(doc, actions, 16)) return 0;
        for (int a = doc->nodes[actions].first_child; a >= 0; a = doc->nodes[a].next_sibling) {
            int params = plugin_field(doc, a, "params");
            if (!plain_string(doc, plugin_field(doc, a, "label"), 64)) return 0;
            if (params >= 0 && !field_schema(doc, params, 1, max_minor, features)) return 0;
        }
    }
    int disc = plugin_field(doc, type, "discovery");
    if (disc >= 0) {
        if (!plugin_json_type(doc, disc, SEMANTIC_JSON_OBJECT)) return 0;
        int mode = plugin_field(doc, disc, "mode");
        if (mode >= 0 && !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "lan") &&
            !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "mdns") &&
            !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "ssdp")) return 0;
    }
    int pairing = plugin_field(doc, type, "pairing");
    if (pairing >= 0) {
        if (!plugin_json_type(doc, pairing, SEMANTIC_JSON_OBJECT)) return 0;
        int mode = plugin_field(doc, pairing, "mode");
        int fields = plugin_field(doc, pairing, "fields");
        if (!plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "none") &&
            !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "prompt") &&
            !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "pin") &&
            !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "confirm")) return 0;
        if (fields >= 0 && !field_schema(doc, fields, 1, max_minor, features)) return 0;
        /* Generic pairing copy for radios and other devices whose search is
         * not a network discovery. Both values are rendered as text only. */
        if (!plain_string(doc, plugin_field(doc, pairing, "instruction"), 256) &&
            plugin_field(doc, pairing, "instruction") >= 0) return 0;
        if (!plain_string(doc, plugin_field(doc, pairing, "actionLabel"), 48) &&
            plugin_field(doc, pairing, "actionLabel") >= 0) return 0;
    }
    return 1;
}

static int named_field(const struct semantic_json_doc *doc, int list, const char *id)
{
    if (!plugin_json_type(doc, list, SEMANTIC_JSON_ARRAY)) return -1;
    for (int field = doc->nodes[list].first_child; field >= 0; field = doc->nodes[field].next_sibling) {
        if (string_field(doc, field, "id", id)) return field;
    }
    return -1;
}

static int row_commands_valid(const struct semantic_json_doc *doc, int type,
                              int commands, unsigned *features)
{
    int row = plugin_field(doc, type, "rowCommands");
    if (row < 0) return 1;
    *features |= FEATURE_ROW_COMMANDS;
    char rows_id[PLUGIN_ID_SIZE], label_id[PLUGIN_ID_SIZE], slot_id[PLUGIN_ID_SIZE];
    if (!plugin_json_type(doc, row, SEMANTIC_JSON_OBJECT) ||
        !plugin_json_id(doc, plugin_field(doc, row, "rowsField"), rows_id, 0) ||
        !plugin_json_id(doc, plugin_field(doc, row, "labelField"), label_id, 0) ||
        !plugin_json_id(doc, plugin_field(doc, row, "slotField"), slot_id, 0)) return 0;
    int rows = named_field(doc, plugin_field(doc, type, "settings"), rows_id);
    if (rows < 0 || !string_field(doc, rows, "kind", "rows")) return 0;
    int fields = plugin_field(doc, rows, "fields");
    int label = named_field(doc, fields, label_id), slot = named_field(doc, fields, slot_id);
    if (label < 0 || slot < 0 || !string_field(doc, label, "kind", "text") ||
        !string_field(doc, slot, "kind", "enum") ||
        plugin_json_type(doc, plugin_field(doc, label, "required"), SEMANTIC_JSON_TRUE) ||
        plugin_json_type(doc, plugin_field(doc, slot, "required"), SEMANTIC_JSON_TRUE)) return 0;
    int choices = plugin_field(doc, slot, "choices");
    if (!list_ids(doc, choices, 32) || doc->nodes[choices].first_child < 0) return 0;
    int mode = plugin_field(doc, row, "mode");
    if (mode >= 0 && !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "once") &&
        !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "repeatStep") &&
        !plugin_json_eq(doc, mode, SEMANTIC_JSON_STRING, "phased")) return 0;
    if (string_field(doc, row, "mode", "phased") &&
        !plugin_json_type(doc, plugin_field(doc, row, "fireFallback"), SEMANTIC_JSON_TRUE)) return 0;
    unsigned count = 0;
    for (int c = doc->nodes[commands].first_child; c >= 0; c = doc->nodes[c].next_sibling) count++;
    for (int choice = doc->nodes[choices].first_child; choice >= 0;
         choice = doc->nodes[choice].next_sibling) {
        char id[PLUGIN_ID_SIZE];
        if (!plugin_json_id(doc, plugin_field(doc, choice, "id"), id, 0)) return 0;
        count++;
        for (int c = doc->nodes[commands].first_child; c >= 0; c = doc->nodes[c].next_sibling) {
            if (string_field(doc, c, "id", id)) return 0;
        }
    }
    return count <= 64;
}

static int type_valid(const struct semantic_json_doc *doc, int type,
                      unsigned max_minor, unsigned *features)
{
    int commands = plugin_field(doc, type, "commands");
    int inputs = plugin_field(doc, type, "inputs");
    if (!plain_string(doc, plugin_field(doc, type, "label"), 64) ||
        !list_ids(doc, commands, 64) ||
        (doc->nodes[commands].first_child < 0 && plugin_field(doc, type, "rowCommands") < 0) ||
        !list_ids(doc, inputs, 32) ||
        !field_schema(doc, plugin_field(doc, type, "state"), 0, max_minor, features) ||
        !field_schema(doc, plugin_field(doc, type, "settings"), 0, max_minor, features) ||
        !optional_meta_valid(doc, type, max_minor, features) ||
        !row_commands_valid(doc, type, commands, features)) return 0;
    for (int c = doc->nodes[commands].first_child; c >= 0; c = doc->nodes[c].next_sibling) {
        int label = plugin_field(doc, c, "label");
        if (!plain_string(doc, label, 48) ||
            (!string_field(doc, c, "mode", "once") && !string_field(doc, c, "mode", "repeatStep") &&
             !string_field(doc, c, "mode", "phased"))) return 0;
        const struct semantic_json_node *literal = &doc->nodes[label];
        const char *value = doc->text + literal->start;
        size_t len = literal->end - literal->start;
        if (!isalnum((unsigned char)value[0])) return 0;
        for (size_t i = 1; i < len; i++) {
            if (!isalnum((unsigned char)value[i]) && !strchr(" _.+-", value[i])) return 0;
        }
        for (int prev = doc->nodes[commands].first_child; prev != c; prev = doc->nodes[prev].next_sibling) {
            const struct semantic_json_node *other = &doc->nodes[plugin_field(doc, prev, "label")];
            if (other->end - other->start == len &&
                !strncasecmp(value, doc->text + other->start, len)) return 0;
        }
    }
    for (int i = doc->nodes[inputs].first_child; i >= 0; i = doc->nodes[i].next_sibling) {
        if (!plain_string(doc, plugin_field(doc, i, "label"), 64) ||
            !has_fire(doc, commands, plugin_field(doc, i, "commandId"))) return 0;
    }
    int power = plugin_field(doc, type, "power");
    if (string_field(doc, power, "mode", "none")) return 1;
    if (string_field(doc, power, "mode", "toggle"))
        return has_fire(doc, commands, plugin_field(doc, power, "toggle"));
    int on = plugin_field(doc, power, "on");
    if (!has_fire(doc, commands, on)) return 0;
    if (string_field(doc, power, "mode", "wakeOnly")) return 1;
    int off = plugin_field(doc, power, "off");
    char id[PLUGIN_ID_SIZE];
    return string_field(doc, power, "mode", "discrete") && has_fire(doc, commands, off) &&
        plugin_json_id(doc, on, id, 0) && !plugin_json_eq(doc, off, SEMANTIC_JSON_STRING, id);
}

static int manifest_valid(struct package *p)
{
    struct semantic_json_doc doc;
    p->radio = 0;
    if (!plugin_json(&doc, (const char *)p->bytes + 8, p->manifest_len)) return 0;
    int protocol = plugin_field(&doc, 0, "protocol");
    int caps = plugin_field(&doc, 0, "capabilities");
    int types = plugin_field(&doc, 0, "types");
    unsigned min_minor = plugin_json_uint(&doc, plugin_field(&doc, protocol, "minMinor"), 256);
    unsigned max_minor = plugin_json_uint(&doc, plugin_field(&doc, protocol, "maxMinor"), 256);
    unsigned features = 0;
    int ok = plugin_json_id(&doc, plugin_field(&doc, 0, "id"), p->id, 1) &&
        plain_string(&doc, plugin_field(&doc, 0, "name"), 64) &&
        plain_string(&doc, plugin_field(&doc, 0, "publisher"), 64) &&
        plain_string(&doc, plugin_field(&doc, 0, "version"), 32) &&
        string_field(&doc, 0, "target", "mips-linux-musleabi") &&
        plugin_json_uint(&doc, plugin_field(&doc, protocol, "major"), 0) == 1 &&
        min_minor <= PLUGIN_PROTOCOL_MAX_MINOR && max_minor >= min_minor && max_minor <= 255 &&
        plugin_json_type(&doc, caps, SEMANTIC_JSON_ARRAY) &&
        list_ids(&doc, types, 4) && doc.nodes[types].first_child >= 0;
    unsigned cap_count = 0;
    for (int c = first(&doc, caps, SEMANTIC_JSON_ARRAY); ok && c >= 0; c = doc.nodes[c].next_sibling) {
        int radio = plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "radio");
        ok = ++cap_count <= 9 && (radio ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "lan") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "discovery") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "pairing") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "wol") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "mdns") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "vault") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "state") ||
             plugin_json_eq(&doc, c, SEMANTIC_JSON_STRING, "compat"));
        if (ok && radio) p->radio = 1;
    }
    for (int t = first(&doc, types, SEMANTIC_JSON_ARRAY); ok && t >= 0; t = doc.nodes[t].next_sibling)
        ok = type_valid(&doc, t, max_minor, &features);
    if (features && min_minor < 2) ok = 0;
    free(doc.nodes);
    return ok;
}

static unsigned u16(const unsigned char *data)
{
    return (unsigned)data[0] << 8 | data[1];
}

static int valid_executable(const unsigned char *elf, size_t len)
{
    if (len < 52 || memcmp(elf, "\177ELF\1\2\1", 7) ||
        u16(elf + 16) != ET_EXEC || u16(elf + 18) != EM_MIPS ||
        plugin_get_u32(elf + 20) != EV_CURRENT || u16(elf + 40) != 52 ||
        u16(elf + 42) != 32) return 0;
    uint32_t flags = plugin_get_u32(elf + 36);
    unsigned arch = flags >> 28;
    if ((arch != 5 && arch != 7) || (flags & 0x0000f020) != 0x1000) return 0;
    size_t start = plugin_get_u32(elf + 28);
    unsigned headers = u16(elf + 44);
    if (start > len || headers < 1 || headers > 32 || len - start < headers * 32) return 0;
    int soft = 0, entry_ok = 0;
    uint32_t entry = plugin_get_u32(elf + 24);
    for (unsigned i = 0; i < headers; i++) {
        const unsigned char *ph = elf + start + i * 32;
        uint32_t kind = plugin_get_u32(ph);
        size_t offset = plugin_get_u32(ph + 4);
        size_t size = plugin_get_u32(ph + 16);
        if (offset > len || size > len - offset || kind == PT_INTERP || kind == PT_DYNAMIC)
            return 0;
        if (kind == PT_LOAD && (plugin_get_u32(ph + 24) & PF_X)) {
            uint32_t address = plugin_get_u32(ph + 8);
            if (entry >= address && entry - address < size) entry_ok = 1;
        }
        /* PT_MIPS_ABIFLAGS, .MIPS.abiflags fp_abi = Val_GNU_MIPS_ABI_FP_SOFT. */
        if (kind == 0x70000003U) {
            if (soft || size < 24 || elf[offset + 7] != 3) return 0;
            soft = 1;
        }
    }
    return soft && entry_ok;
}

static const char *read_package(const char *path, struct package *p)
{
    int fd = strcmp(path, "-") == 0 ? dup(STDIN_FILENO) : open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return "package_unreadable";
    p->bytes = malloc(PLUGIN_PACKAGE_MAX + 1);
    if (!p->bytes) {
        close(fd);
        return "out_of_memory";
    }
    ssize_t n = 0;
    while (p->size < PLUGIN_PACKAGE_MAX + 1) {
        n = read(fd, p->bytes + p->size, PLUGIN_PACKAGE_MAX + 1 - p->size);
        if (n <= 0) {
            if (n < 0 && errno == EINTR && !plugin_stopping) continue;
            break;
        }
        p->size += (size_t)n;
    }
    close(fd);
    if (p->size > PLUGIN_PACKAGE_MAX) return "package_too_large";
    if (n < 0) return "package_unreadable";
    if (p->size < 8 || memcmp(p->bytes, "MPK1", 4)) return "bad_package";
    p->manifest_len = plugin_get_u32(p->bytes + 4);
    if (!p->manifest_len || p->manifest_len > PLUGIN_MANIFEST_MAX || p->manifest_len > p->size - 8 ||
        !manifest_valid(p)) return "bad_manifest";
    size_t offset = p->manifest_len + 8;
    if (!valid_executable(p->bytes + offset, p->size - offset)) return "wrong_architecture";
    return NULL;
}

static int make_directory(const char *path)
{
    return mkdir(path, 0700) == 0 || (errno == EEXIST && plugin_runtime_dir(path));
}

static int sync_dir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (fd < 0) return 0;
    int rc = fsync(fd);
    int error = errno;
    close(fd);
    /* Old JFFS2 may not implement directory fsync. File fsync is required. */
    return rc == 0 || error == EINVAL || error == EOPNOTSUPP;
}

static int write_once(const char *path, const void *data, size_t size, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
    if (fd < 0) return 0;
    size_t n = 0;
    while (n < size && !plugin_stopping) {
        ssize_t sent = write(fd, (const char *)data + n, size - n);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) break;
        n += (size_t)sent;
    }
    int ok = n == size && fchmod(fd, mode) == 0 && fsync(fd) == 0;
    if (close(fd) < 0) ok = 0;
    if (!ok) unlink(path);
    return ok;
}

struct paths {
    char registry[PATH_CAP], record[PATH_CAP], slots[PATH_CAP], owner[PATH_CAP];
};

static int package_paths(struct paths *p, const char *root, const char *id, unsigned index)
{
    return snprintf(p->registry, sizeof(p->registry), "%s/registry", root) < (int)sizeof(p->registry) &&
        snprintf(p->record, sizeof(p->record), "%s/%u", p->registry, index) < (int)sizeof(p->record) &&
        snprintf(p->slots, sizeof(p->slots), "%s/slots", root) < (int)sizeof(p->slots) &&
        snprintf(p->owner, sizeof(p->owner), "%s/%s", p->slots, id) < (int)sizeof(p->owner);
}

static int generation_path(char *out, size_t cap, const struct paths *p, unsigned version)
{
    return snprintf(out, cap, "%s/%u", p->owner, version) < (int)cap;
}

static int stage_radio_socket(const char *jail)
{
    char path[PATH_CAP], run[PATH_CAP], var[PATH_CAP];
    if (snprintf(var, sizeof(var), "%s/var", jail) >= (int)sizeof(var) ||
        snprintf(run, sizeof(run), "%s/run", var) >= (int)sizeof(run) ||
        snprintf(path, sizeof(path), "%s/sdp", run) >= (int)sizeof(path) ||
        !make_directory(var) || !make_directory(run) ||
        !write_once(path, "", 0, 0444)) return 0;
    /* The supervisor bind-mounts only bluetoothd's socket over this placeholder
     * in the worker's private mount namespace. */
    return chmod(run, 0555) == 0 && chmod(var, 0555) == 0 &&
        sync_dir(run) && sync_dir(var);
}

static int remove_slot(const char *jail)
{
    struct stat st;
    if (lstat(jail, &st) < 0 && errno == ENOENT) return 1;
    if (!plugin_runtime_dir(jail)) return 0;
    char path[PATH_CAP], run[PATH_CAP], var[PATH_CAP];
    if (snprintf(path, sizeof(path), "%s/worker", jail) >= (int)sizeof(path) ||
        (unlink(path) < 0 && errno != ENOENT)) return 0;
    if (snprintf(path, sizeof(path), "%s/manifest.json", jail) >= (int)sizeof(path) ||
        (unlink(path) < 0 && errno != ENOENT)) return 0;
    if (snprintf(var, sizeof(var), "%s/var", jail) >= (int)sizeof(var) ||
        snprintf(run, sizeof(run), "%s/run", var) >= (int)sizeof(run) ||
        snprintf(path, sizeof(path), "%s/sdp", run) >= (int)sizeof(path)) return 0;
    if ((unlink(path) < 0 && errno != ENOENT) ||
        (rmdir(run) < 0 && errno != ENOENT) ||
        (rmdir(var) < 0 && errno != ENOENT)) return 0;
    return rmdir(jail) == 0;
}

static int publish(const struct paths *p, const char *id, unsigned active, unsigned previous)
{
    char temp[PATH_CAP], line[80];
    if (snprintf(temp, sizeof(temp), "%s.new", p->record) >= (int)sizeof(temp)) return 0;
    if (unlink(temp) < 0 && errno != ENOENT) return 0;
    int n = snprintf(line, sizeof(line), "%s %u %u\n", id, active, previous);
    if (!write_once(temp, line, (size_t)n, 0600)) return 0;
    if (plugin_stopping || rename(temp, p->record) < 0) {
        unlink(temp);
        return 0;
    }
    /* After rename, readers may already select this slot. Do not undo it by
       deleting the candidate if the directory's post-commit sync fails. */
    return sync_dir(p->registry) ? 1 : 2;
}

static unsigned free_slot(const char *root, const char *id, unsigned *active, unsigned *previous)
{
    unsigned vacant = PLUGIN_WORKERS;
    *active = *previous = 0;
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        char found[PLUGIN_ID_SIZE];
        unsigned a, b;
        if (!plugin_read_record(root, i, found, &a, &b)) {
            if (vacant == PLUGIN_WORKERS) vacant = i;
        } else if (!strcmp(id, found)) {
            *active = a;
            *previous = b;
            return i;
        }
    }
    return vacant;
}

static int stage(const char *jail, const struct package *p)
{
    char path[PATH_CAP];
    size_t offset = p->manifest_len + 8;
    int ok = make_directory(jail) &&
        snprintf(path, sizeof(path), "%s/worker", jail) < (int)sizeof(path) &&
        write_once(path, p->bytes + offset, p->size - offset, 0555) &&
        snprintf(path, sizeof(path), "%s/manifest.json", jail) < (int)sizeof(path) &&
        write_once(path, p->bytes + 8, p->manifest_len, 0400);
    if (ok && p->radio) ok = stage_radio_socket(jail);
    return ok && chmod(jail, 0555) == 0 && sync_dir(jail);
}

static void remove_tree_recursive(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *d = opendir(path);
    if (d) {
        struct dirent *de;
        char child[512];
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) < (int)sizeof(child)) {
                remove_tree_recursive(child);
            }
        }
        closedir(d);
    }
    rmdir(path);
}

static void notify_daemon_reload(void)
{
    char reply[256];
    const char req[] = "{\"op\":\"reload\"}";
    (void)plugin_ctl_call(PLUGIN_CONTROL_SOCKET, req, sizeof(req) - 1, reply, sizeof(reply), NULL, 500);
}

/* What a refused install needed and found, so the refusal says how much room to make. */
static uint64_t low_flash_required, low_flash_available;

static const char *install(const char *root, const struct paths *paths, struct package *p,
                           unsigned active, unsigned previous, int swap)
{
    struct statvfs space;
    if (statvfs(root, &space) != 0) return "capacity_unknown";
    uint64_t free_bytes = (uint64_t)space.f_bavail * space.f_frsize;
    /* A converting first-party package that replaces a legacy daemon (--ensure)
       needs only the transient room while both exist: its own size plus a margin.
       The daemon it replaces is deleted afterwards, so the swap shrinks flash.
       Anything else, including every user install, keeps the 1,536 KiB floor. */
    uint64_t need = swap ? (uint64_t)p->size + PLUGIN_SWAP_MARGIN
                         : (uint64_t)FLASH_FLOOR + STAGE_MARGIN + p->size;
    if (free_bytes < need) {
        low_flash_required = need;
        low_flash_available = free_bytes;
        return "low_flash";
    }
    if (!make_directory(paths->registry) || !make_directory(paths->slots) ||
        !make_directory(paths->owner) || !sync_dir(root) || !sync_dir(paths->slots))
        return "staging_failed";
    unsigned next = 1;
    while (next == active || next == previous) next++;
    char candidate[PATH_CAP];
    if (!generation_path(candidate, sizeof(candidate), paths, next) || !remove_slot(candidate))
        return "staging_failed";
    const char *error = NULL;
    int published = 0;
    int mig_rc = plugin_migrate_legacy(root, p->id,
        legacy_dir_override[0] ? legacy_dir_override : getenv("MELODIOUS_LEGACY_DIR"), swap);
    if (mig_rc == -ENOSPC) error = "low_flash";
    else if (mig_rc != 0) error = "migration_failed";
    else if (!stage(candidate, p) || !sync_dir(paths->owner)) error = "staging_failed";
    else if (!plugin_probe(candidate)) error = "health_failed";
    else if (!(published = publish(paths, p->id, next, active))) error = "activation_failed";
    if (error) {
        if (!active) plugin_migration_abort(root, p->id);
        remove_slot(candidate);
    } else {
        (void)plugin_migration_commit(root, p->id);
        if (published == 1 && previous && generation_path(candidate, sizeof(candidate), paths, previous))
            remove_slot(candidate);
    }
    return error;
}

/* --ensure: install a first-party package only when the hub does not already
 * run exactly these bytes (or a newer version of it). Legacy TV conversion uses
 * it after the needed check, so an installed plugin costs nothing and writes
 * nothing when there is nothing to do. */
static int file_equals(const char *path, const unsigned char *bytes, size_t size)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return 0;
    struct stat st;
    int same = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (size_t)st.st_size == size;
    unsigned char buf[4096];
    size_t done = 0;
    while (same && done < size) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || done + (size_t)n > size || memcmp(buf, bytes + done, (size_t)n) != 0) same = 0;
        else done += (size_t)n;
    }
    close(fd);
    return same && done == size;
}

/* Dotted decimal version compare: <0, 0, >0. Anything else compares as 0. */
static int version_compare(const char *a, const char *b)
{
    for (;;) {
        char *ea, *eb;
        unsigned long x = strtoul(a, &ea, 10), y = strtoul(b, &eb, 10);
        if (ea == a || eb == b) return 0;
        if (x != y) return x < y ? -1 : 1;
        if (*ea != '.' || *eb != '.') return *ea == '.' ? 1 : (*eb == '.' ? -1 : 0);
        a = ea + 1;
        b = eb + 1;
    }
}

static int manifest_version(const unsigned char *manifest, size_t len, char *out, size_t cap)
{
    return plugin_json_text((const char *)manifest, len, "version", out, cap) == 0;
}

/* 1 when the hub already has this package (same bytes, or a newer version). */
static int already_installed(const char *root, const struct paths *paths, const struct package *p,
                             unsigned active)
{
    char jail[PATH_CAP], path[PATH_CAP], have[40], want[40];
    if (!active || !generation_path(jail, sizeof(jail), paths, active)) return 0;
    if (snprintf(path, sizeof(path), "%s/worker", jail) >= (int)sizeof(path)) return 0;
    size_t offset = p->manifest_len + 8;
    int same_worker = file_equals(path, p->bytes + offset, p->size - offset);
    if (snprintf(path, sizeof(path), "%s/manifest.json", jail) >= (int)sizeof(path)) return 0;
    if (same_worker && file_equals(path, p->bytes + 8, p->manifest_len)) return 1;
    /* Not the same bytes: only a strictly newer installed version is left alone. */
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    unsigned char *manifest = malloc(PLUGIN_MANIFEST_MAX + 1);
    size_t n = manifest ? fread(manifest, 1, PLUGIN_MANIFEST_MAX + 1, f) : 0;
    fclose(f);
    int newer = 0;
    if (manifest && n > 0 && n <= PLUGIN_MANIFEST_MAX && manifest_version(manifest, n, have, sizeof(have)) &&
        manifest_version(p->bytes + 8, p->manifest_len, want, sizeof(want)))
        newer = version_compare(have, want) > 0;
    free(manifest);
    (void)root;
    return newer;
}

static int list_packages(const char *root)
{
    const char *separator = "";
    fputs("{\"ok\":true,\"plugins\":[", stdout);
    for (unsigned i = 0; i < PLUGIN_WORKERS; i++) {
        char id[PLUGIN_ID_SIZE], jail[PATH_CAP], path[PATH_CAP];
        unsigned active, previous;
        struct paths paths;
        if (!plugin_read_record(root, i, id, &active, &previous) ||
            !package_paths(&paths, root, id, i) || !generation_path(jail, sizeof(jail), &paths, active) ||
            snprintf(path, sizeof(path), "%s/manifest.json", jail) >= (int)sizeof(path)) continue;
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        char *manifest = malloc(PLUGIN_MANIFEST_MAX + 1);
        if (!manifest) {
            fclose(f);
            break;
        }
        size_t n = fread(manifest, 1, PLUGIN_MANIFEST_MAX + 1, f);
        fclose(f);
        struct semantic_json_doc doc;
        if (n <= PLUGIN_MANIFEST_MAX && plugin_json(&doc, manifest, n)) {
            printf("%s{\"manifest\":%.*s,\"rollback\":%s}", separator, (int)n, manifest,
                   previous ? "true" : "false");
            separator = ",";
            free(doc.nodes);
        }
        free(manifest);
    }
    puts("]}");
    return 0;
}

static int ensure_unchanged;

static int response(const char *error)
{
    if (error) {
        if (low_flash_required && !strcmp(error, "low_flash"))
            printf("{\"ok\":false,\"error\":\"low_flash\",\"required\":%llu,\"available\":%llu}\n",
                   (unsigned long long)low_flash_required, (unsigned long long)low_flash_available);
        else
            printf("{\"ok\":false,\"error\":\"%s\"}\n", error);
        return 1;
    }
    if (ensure_unchanged) puts("{\"ok\":true,\"changed\":false}");
    else puts("{\"ok\":true}");
    return 0;
}

int plugin_package_main(int argc, char **argv, const char *root, int memory_ok)
{
    if (argc == 2 && !strcmp(argv[1], "--list")) return list_packages(root);
    if (argc != 3 || geteuid() != 0) return response("invalid_operation");
    int inspect = !strcmp(argv[1], "--inspect");
    int installing = !strcmp(argv[1], "--install");
    int ensuring = !strcmp(argv[1], "--ensure");
    int rollback = !strcmp(argv[1], "--rollback");
    int removing = !strcmp(argv[1], "--remove");
    if (!inspect && !installing && !ensuring && !rollback && !removing) return response("invalid_operation");

    struct package p = {0};
    const char *error = NULL;
    if (installing || ensuring || inspect) {
        error = read_package(argv[2], &p);
        if (error || inspect) {
            if (!error) printf("{\"ok\":true,\"size\":%zu,\"manifest\":%.*s}\n", p.size,
                               (int)p.manifest_len, p.bytes + 8);
            free(p.bytes);
            return error ? response(error) : 0;
        }
    } else if (plugin_id_valid(argv[2], 1)) {
        strcpy(p.id, argv[2]);
    } else {
        return response("invalid_plugin_id");
    }
    int lock = -1, reloaded = 0;
    char path[PATH_CAP];
    if (!memory_ok) error = "insufficient_memory";
    else if ((lock = open(PLUGIN_INSTALL_LOCK,
                          O_WRONLY | O_CREAT | O_NOFOLLOW, 0600)) < 0) error = "storage_unavailable";
    else if (flock(lock, LOCK_EX | LOCK_NB) < 0) error = "package_busy";
    else if (!make_directory(root)) error = "storage_unavailable";
    if (!error) {
        unsigned active, previous;
        unsigned index = free_slot(root, p.id, &active, &previous);
        struct paths paths;
        if (index >= PLUGIN_WORKERS) error = "plugin_limit";
        else if (!package_paths(&paths, root, p.id, index)) error = "storage_unavailable";
        else if (ensuring && already_installed(root, &paths, &p, active)) ensure_unchanged = 1;
        else if (installing || ensuring)
            error = install(root, &paths, &p, active, previous, ensuring && plugin_replaces_legacy_daemon(p.id));
        else if (!active) error = "not_installed";
        else if (rollback) {
            if (!previous || !generation_path(path, sizeof(path), &paths, previous))
                error = "no_previous_version";
            else if (!plugin_probe(path)) error = "health_failed";
            else if (!publish(&paths, p.id, previous, active)) error = "activation_failed";
        } else if (unlink(paths.record) < 0) {
            error = "removal_failed";
        } else {
            /* Stop the worker first. The supervisor only notices a missing record on
               its next refresh, and until then a running worker can still save to its
               vault: removing the state tree under it would just see it recreated. */
            notify_daemon_reload();
            reloaded = 1;
            if (sync_dir(paths.registry)) {
                for (unsigned slot = 1; slot <= 3; slot++) {
                    if (generation_path(path, sizeof(path), &paths, slot)) remove_slot(path);
                }
                rmdir(paths.owner);
                sync_dir(paths.slots);
            }
            if (snprintf(path, sizeof(path), "%s/state/%s", root, p.id) < (int)sizeof(path)) {
                remove_tree_recursive(path);
            }
        }
    }
    if (lock >= 0) close(lock);
    free(p.bytes);
    if (!error && !ensure_unchanged && !reloaded) notify_daemon_reload();
    return response(error);
}
