/*
 * worker_json.h — Bounded JSON writer (wbuf) and light JSON scanner (wjson)
 * for Melodious plugin workers.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef WORKER_SDK_JSON_H
#define WORKER_SDK_JSON_H

#include <stddef.h>

struct wbuf {
	char *b;
	size_t n;
	size_t cap;
	int over;
	int heap;
};

void wbuf_init(struct wbuf *s, size_t cap);
void wbuf_init_fixed(struct wbuf *s, char *buf, size_t cap);
void wbuf_free(struct wbuf *s);
void wbuf_reset(struct wbuf *s);
void wbuf_printf(struct wbuf *s, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
void wbuf_str(struct wbuf *s, const char *v);

void wbuf_obj_begin(struct wbuf *s);
void wbuf_obj_end(struct wbuf *s);
void wbuf_arr_begin(struct wbuf *s);
void wbuf_arr_end(struct wbuf *s);
void wbuf_kv_str(struct wbuf *s, int *first, const char *k, const char *v);
void wbuf_kv_bool(struct wbuf *s, int *first, const char *k, int v);
void wbuf_kv_int(struct wbuf *s, int *first, const char *k, long long v);
void wbuf_kv_ulong(struct wbuf *s, int *first, const char *k, unsigned long v);
void wbuf_kv_raw(struct wbuf *s, int *first, const char *k, const char *raw_json);

const char *wjson_skip_ws(const char *p, const char *end);
const char *wjson_skip_val(const char *p, const char *end);
int wjson_decode_str(const char *p, const char *end, char *out, size_t cap);
const char *wjson_find(const char *obj, const char *end, const char *key, const char **val_end_out);
int wjson_str(const char *obj, const char *end, const char *key, char *out, size_t cap);
int wjson_bool(const char *obj, const char *end, const char *key, int *out);
int wjson_int(const char *obj, const char *end, const char *key, int *out);
const char *wjson_raw(const char *obj, const char *end, const char *key, size_t *len_out);
int wjson_each_array(const char *arr, const char *end,
                     int (*cb)(const char *el, const char *el_end, void *user), void *user);

const char *wjson_param_find(const char *params, const char *pend, const char *key, const char **val_end_out);
int wjson_param_str(const char *params, const char *pend, const char *key, char *out, size_t cap);
int wjson_param_int(const char *params, const char *pend, const char *key, int *out);

#endif
