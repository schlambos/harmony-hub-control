#ifndef PLUGINS_WIRE_H
#define PLUGINS_WIRE_H

#include <stddef.h>
#include <stdint.h>
#include "../webui/semjson.h"

#define PLUGIN_ID_SIZE 49
#define PLUGIN_COMMAND_SIZE 256
#define PLUGIN_PHASE_SIZE 16
#define PLUGIN_FRAME_MAX 32768
#define PLUGIN_COMMAND_MS 350
#ifndef PLUGIN_PROTOCOL_MAX_MINOR
#define PLUGIN_PROTOCOL_MAX_MINOR 2
#endif
#define PLUGIN_ANDROIDTV_PORT 8095
#define PLUGIN_WEBOS_PORT 8096
#define PLUGIN_PORT 8097
#define PLUGIN_ROOT "/data/codex/plugins"
#define PLUGIN_STATUS_SOCKET "/var/volatile/melodious-plugins.sock"
#define PLUGIN_CONTROL_SOCKET "/var/volatile/melodious-plugins-ctl.sock"
#define PLUGIN_STATUS_MAX 24000

struct plugin_command {
    uint64_t deadline;
    uint32_t lease_ms;
    char plugin[PLUGIN_ID_SIZE];
    char device[PLUGIN_ID_SIZE];
    char command[PLUGIN_COMMAND_SIZE];
    char revision[PLUGIN_ID_SIZE];
    char phase[PLUGIN_PHASE_SIZE];
};

struct plugin_frame {
    unsigned char header[4];
    char *text;
    size_t used;
    size_t len;
};

uint64_t plugin_now(void);
int plugin_id_valid(const char *id, int namespaced);
int plugin_json(struct semantic_json_doc *doc, const char *text, size_t len);
int plugin_field(const struct semantic_json_doc *doc, int parent, const char *name);
int plugin_json_type(const struct semantic_json_doc *doc, int node, int type);
int plugin_json_eq(const struct semantic_json_doc *doc, int node, int type, const char *text);
int plugin_json_id(const struct semantic_json_doc *doc, int node, char *out, int namespaced);
unsigned plugin_json_uint(const struct semantic_json_doc *doc, int node, unsigned fallback);
void plugin_put_u32(unsigned char *out, uint32_t value);
uint32_t plugin_get_u32(const unsigned char *in);
void plugin_frame_reset(struct plugin_frame *frame);
/* 1 complete, 0 would block, -1 framing or connection failure. */
int plugin_frame_read(int fd, struct plugin_frame *frame);
int plugin_nonblock(int fd);

#endif
