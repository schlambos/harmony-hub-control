#define _POSIX_C_SOURCE 200809L
#include "wire.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

uint64_t plugin_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int id_character(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

int plugin_id_valid(const char *id, int namespaced)
{
    size_t i, len = strlen(id);
    int dot = 0;
    if (!len || len >= PLUGIN_ID_SIZE || !id_character(id[0])) return 0;
    for (i = 1; i < len; i++) {
        if (id_character(id[i]) || id[i] == '-' || id[i] == '_') continue;
        if (namespaced && id[i] == '.' && id_character(id[i + 1])) {
            dot = 1;
            continue;
        }
        return 0;
    }
    return !namespaced || dot;
}

static int valid_utf8(const unsigned char *text, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = text[i++];
        unsigned low = 0x80, high = 0xbf, tail;
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r') return 0;
            continue;
        }
        if (c >= 0xc2 && c <= 0xdf) {
            tail = 1;
        } else if (c >= 0xe0 && c <= 0xef) {
            tail = 2;
            if (c == 0xe0) low = 0xa0;
            if (c == 0xed) high = 0x9f;
        } else if (c >= 0xf0 && c <= 0xf4) {
            tail = 3;
            if (c == 0xf0) low = 0x90;
            if (c == 0xf4) high = 0x8f;
        } else {
            return 0;
        }
        if (len - i < tail || text[i] < low || text[i] > high) return 0;
        i++;
        while (--tail) {
            if (text[i] < 0x80 || text[i] > 0xbf) return 0;
            i++;
        }
    }
    return 1;
}

static int valid_object_keys(const struct semantic_json_doc *doc, int parent)
{
    const struct semantic_json_node *nodes = doc->nodes;
    int count = 0;
    int key, prev;
    for (key = nodes[parent].first_child; key >= 0; key = nodes[nodes[key].next_sibling].next_sibling) {
        size_t i, len = nodes[key].end - nodes[key].start;
        if (++count > 64 || len == 0 || len >= PLUGIN_ID_SIZE) return 0;
        for (i = nodes[key].start; i < nodes[key].end; i++) {
            unsigned char c = doc->text[i];
            if (!id_character(c) && !(c >= 'A' && c <= 'Z') && c != '_' && c != '-') return 0;
        }
        for (prev = nodes[parent].first_child; prev != key; prev = nodes[nodes[prev].next_sibling].next_sibling) {
            if (nodes[prev].end - nodes[prev].start == len &&
                !memcmp(doc->text + nodes[prev].start, doc->text + nodes[key].start, len)) return 0;
        }
    }
    return 1;
}

int plugin_json(struct semantic_json_doc *doc, const char *text, size_t len)
{
    int i;
    memset(doc, 0, sizeof(*doc));
    if (!len || len > PLUGIN_FRAME_MAX || !valid_utf8((const unsigned char *)text, len) ||
        semantic_json_parse(doc, text, len) != 0) return 0;
    if (doc->nodes[0].type == SEMANTIC_JSON_OBJECT) {
        for (i = 0; i < doc->node_count; i++) {
            if (doc->nodes[i].type == SEMANTIC_JSON_OBJECT && !valid_object_keys(doc, i)) break;
        }
        if (i == doc->node_count) return 1;
    }
    free(doc->nodes);
    doc->nodes = NULL;
    return 0;
}

int plugin_json_type(const struct semantic_json_doc *doc, int node, int type)
{
    return node >= 0 && doc->nodes[node].type == type;
}

int plugin_json_eq(const struct semantic_json_doc *doc, int node, int type, const char *text)
{
    if (!plugin_json_type(doc, node, type)) return 0;
    size_t len = doc->nodes[node].end - doc->nodes[node].start;
    return len == strlen(text) && !memcmp(doc->text + doc->nodes[node].start, text, len);
}

int plugin_field(const struct semantic_json_doc *doc, int parent, const char *name)
{
    if (!plugin_json_type(doc, parent, SEMANTIC_JSON_OBJECT)) return -1;
    int key;
    for (key = doc->nodes[parent].first_child; key >= 0; ) {
        int value = doc->nodes[key].next_sibling;
        if (plugin_json_eq(doc, key, SEMANTIC_JSON_STRING, name)) return value;
        key = doc->nodes[value].next_sibling;
    }
    return -1;
}

int plugin_json_id(const struct semantic_json_doc *doc, int node, char *out, int namespaced)
{
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_STRING)) return 0;
    size_t len = doc->nodes[node].end - doc->nodes[node].start;
    if (len >= PLUGIN_ID_SIZE) return 0;
    memcpy(out, doc->text + doc->nodes[node].start, len);
    out[len] = '\0';
    return plugin_id_valid(out, namespaced);
}

unsigned plugin_json_uint(const struct semantic_json_doc *doc, int node, unsigned fallback)
{
    size_t i;
    unsigned value = 0;
    if (!plugin_json_type(doc, node, SEMANTIC_JSON_NUMBER)) return fallback;
    for (i = doc->nodes[node].start; i < doc->nodes[node].end; i++) {
        unsigned digit = (unsigned char)doc->text[i] - '0';
        if (digit > 9 || value > (UINT_MAX - digit) / 10) return fallback;
        value = value * 10 + digit;
    }
    return value;
}

void plugin_put_u32(unsigned char *out, uint32_t value)
{
    out[0] = value >> 24;
    out[1] = value >> 16;
    out[2] = value >> 8;
    out[3] = value;
}

uint32_t plugin_get_u32(const unsigned char *in)
{
    return (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];
}

void plugin_frame_reset(struct plugin_frame *frame)
{
    free(frame->text);
    memset(frame, 0, sizeof(*frame));
}

static int read_part(int fd, void *buf, size_t *used, size_t len)
{
    if (*used == len) return 1;
    ssize_t got = recv(fd, (char *)buf + *used, len - *used, 0);
    if (got <= 0)
        return got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
    *used += (size_t)got;
    return *used == len;
}

int plugin_frame_read(int fd, struct plugin_frame *frame)
{
    if (!frame->text) {
        int rc = read_part(fd, frame->header, &frame->used, sizeof(frame->header));
        if (rc != 1) return rc;
        frame->len = plugin_get_u32(frame->header);
        if (!frame->len || frame->len > PLUGIN_FRAME_MAX) return -1;
        frame->text = malloc(frame->len);
        if (!frame->text) return -1;
        frame->used = 0;
    }
    return read_part(fd, frame->text, &frame->used, frame->len);
}

int plugin_nonblock(int fd)
{
    return fcntl(fd, F_SETFL, O_NONBLOCK) == 0 && fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}
