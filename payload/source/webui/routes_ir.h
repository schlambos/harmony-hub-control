#ifndef WEBUI_ROUTES_IR_H
#define WEBUI_ROUTES_IR_H

#include "config_paths.h"

struct builtin_protocol {
    int id;
    const char *name;
    const char *json;
};

#define BUILTIN_PROTOCOL_COUNT 6
extern const struct builtin_protocol BUILTIN_PROTOCOLS[BUILTIN_PROTOCOL_COUNT];
extern char *protocol_list_cache;

void scan_command_array(const char *arr, const char *arr_end, int *count, long *max_id);
int command_array_has_name(const char *arr, const char *arr_end, const char *name);
int command_fragment_has_name(const char *fragment, const char *name);
void scan_ir_resource_stats_from_raw(const char *raw, int *device_count, int *total_commands, long *max_device_id, long *max_command_id);
int scan_ir_resource_stats(int *device_count, int *total_commands, long *max_device_id, long *max_command_id);
int load_ir_inventory(struct ir_inventory *inv);
void destroy_ir_inventory(struct ir_inventory *inv);
int find_ir_device_by_name(const char *name, char *device_id, size_t device_id_len);
void render_inventory_json(int fd);
void render_device_commands_json(int fd, const struct request *req);
void render_capture_json(int fd);
void render_remotecentral_fetch_json(int fd, const struct request *req);
int builtin_protocol_index_by_id(int protocol_id);
int builtin_protocol_index_by_name(const char *name);
int protocol_list_has_id(const char *raw, int protocol_id);
int ensure_protocol_object(int protocol_id, const char *protocol_json);
int ensure_builtin_protocol_for_id(int protocol_id);
int find_device_command_array(const char *raw, const char *device_id, const char **arr, const char **arr_end);
int replace_span(char **pdata, size_t *plen, size_t start, size_t end, const char *replacement);
int protocol_id_in_list(const char *raw, const char *name);
int extract_keycode_protocol_name(const char *keycode, char *out, size_t outlen);
char *build_ir_command_json(long id, const char *name, const char *mode, int protocol_id, const char *code, const char *raw_code);
int safe_raw_import_value(const char *s);
int append_text(char **buf, size_t *len, size_t *cap, const char *text, int comma);
void format_irdb_import_result(char *msg, size_t msglen, int submitted, int imported, int skipped_existing, int rejected);
void add_missing_protocol_name(char *list, size_t listlen, const char *name);
void format_catalog_missing_protocol_result(char *msg, size_t msglen, const char *names,
                                                   int submitted, int imported, int skipped_existing, int rejected);
void log_bt_route(const char *event, const char *action, const char *type,
                         const char *bdaddr, const char *detail);
int ensure_bt_address_connection(const char *label, const char *address, const char *profile_in, char *detail, size_t detail_len);
int ensure_ir_bluetooth_connection(const char *device_id, char *detail, size_t detail_len);
long long hold_now_ms(void);
int hold_send_all(int fd, const unsigned char *data, size_t len);
void handle_ir_send(int fd, const struct request *req);
void render_ir_send_json(int fd, const struct request *req);
void render_ir_batch_send_json(int fd, const struct request *req);
void render_ir_cancel_json(int fd, const struct request *req);
void render_ir_lab_target_json(int fd);
void render_ir_lab_clear_json(int fd, const struct request *req);
void render_ir_test_learned_json(int fd, const struct request *req);
void handle_ir_device(int fd, const struct request *req);
void handle_ir_new_device(int fd, const struct request *req);
void handle_ir_command(int fd, const struct request *req);
void handle_ir_update_command(int fd, const struct request *req);
void handle_irdb_import(int fd, const struct request *req);
void render_irdb_import_json(int fd, const struct request *req);
void handle_ir_capture(int fd, const struct request *req);
void handle_ir_delete_device(int fd, const struct request *req);
void handle_ir_delete_command(int fd, const struct request *req);

#endif /* WEBUI_ROUTES_IR_H */
