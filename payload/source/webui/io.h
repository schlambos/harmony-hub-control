#ifndef WEBUI_IO_H
#define WEBUI_IO_H

#include "config_paths.h"

struct sbuf {
    char *buf;
    size_t len;
    size_t cap;
};

void chomp(char *s);
int read_text(const char *path, char *out, size_t outlen);
int file_has_text(const char *path, const char *needle);
char *read_file_alloc(const char *path, size_t maxlen, size_t *outlen);
int write_file_atomic_ex(const char *path, const char *data, size_t len,
                                int append_newline, int file_mode);
int write_file_atomic(const char *path, const char *data, size_t len);
int write_file_atomic_binary(const char *path, const char *data, size_t len);
int write_file_atomic_secret(const char *path, const char *data, size_t len);
int config_line_value(const char *raw, const char *key, char *out, size_t outlen);
void clean_config_value(char *s);
void remove_tree_simple(const char *path);
int safe_label(const char *s);
int safe_run_id(const char *s);
int sbuf_append(struct sbuf *sb, const char *s, size_t n);
unsigned int resource_hash(const char *data, size_t len);
int resource_hash_file(const char *path, size_t maxlen, unsigned int *hash_out, size_t *len_out);
int sys_memory_kb_from(const char *path, long *total_kb, long *usable_kb);
int sys_memory_kb(long *total_kb, long *usable_kb);
int safe_device_id(const char *value);
int safe_activity_id(const char *value);
long long now_unix_ms(void);
void copy_text(char *out, size_t outlen, const char *value);
int contains_ci(const char *haystack, const char *needle);
char *trim_in_place(char *s);
const char *ci_find(const char *hay, const char *needle);
int write_credentials_atomic(const char *path, const char *data, size_t len);

#endif /* WEBUI_IO_H */
