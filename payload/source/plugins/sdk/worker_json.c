/*
 * worker_json.c — Bounded JSON writer (wbuf) and light JSON scanner (wjson).
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#include "worker_json.h"
#include "worker_util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void wbuf_init(struct wbuf *s, size_t cap) {
	s->b = malloc(cap);
	s->n = 0;
	s->over = 0;
	s->heap = 1;
	s->cap = s->b ? cap : 0;
	if (s->b) s->b[0] = 0;
}

void wbuf_init_fixed(struct wbuf *s, char *buf, size_t cap) {
	s->b = buf;
	s->n = 0;
	s->over = 0;
	s->heap = 0;
	s->cap = buf ? cap : 0;
	if (s->b && s->cap) s->b[0] = 0;
}

void wbuf_free(struct wbuf *s) {
	if (s->heap) free(s->b);
	s->b = NULL;
	s->n = s->cap = 0;
	s->heap = 0;
}

void wbuf_reset(struct wbuf *s) {
	s->n = 0;
	s->over = 0;
	if (s->b && s->cap) s->b[0] = 0;
}

void wbuf_printf(struct wbuf *s, const char *fmt, ...) {
	if (!s->b || s->over) return;
	va_list ap;
	va_start(ap, fmt);
	int w = vsnprintf(s->b + s->n, s->cap - s->n, fmt, ap);
	va_end(ap);
	if (w < 0 || (size_t)w >= s->cap - s->n) {
		s->over = 1;
		return;
	}
	s->n += (size_t)w;
}

static void wbuf_putc(struct wbuf *s, char c) {
	if (!s->b || s->over) return;
	if (s->n + 1 >= s->cap) { s->over = 1; return; }
	s->b[s->n++] = c;
	s->b[s->n] = 0;
}

void wbuf_str(struct wbuf *s, const char *v) {
	wbuf_putc(s, '"');
	for (const char *p = v ? v : ""; *p && !s->over; p++) {
		if (*p == '"' || *p == '\\') { wbuf_putc(s, '\\'); wbuf_putc(s, *p); }
		else if ((unsigned char)*p < 0x20) wbuf_putc(s, ' ');
		else wbuf_putc(s, *p);
	}
	wbuf_putc(s, '"');
}

static void wbuf_key_prefix(struct wbuf *s, int *first, const char *k) {
	wbuf_printf(s, "%s", (*first) ? "" : ",");
	*first = 0;
	wbuf_str(s, k);
	wbuf_printf(s, ":");
}

void wbuf_obj_begin(struct wbuf *s) { wbuf_printf(s, "{"); }
void wbuf_obj_end(struct wbuf *s) { wbuf_printf(s, "}"); }
void wbuf_arr_begin(struct wbuf *s) { wbuf_printf(s, "["); }
void wbuf_arr_end(struct wbuf *s) { wbuf_printf(s, "]"); }

void wbuf_kv_str(struct wbuf *s, int *first, const char *k, const char *v) {
	wbuf_key_prefix(s, first, k);
	wbuf_str(s, v);
}

void wbuf_kv_bool(struct wbuf *s, int *first, const char *k, int v) {
	wbuf_key_prefix(s, first, k);
	wbuf_printf(s, "%s", v ? "true" : "false");
}

void wbuf_kv_int(struct wbuf *s, int *first, const char *k, long long v) {
	wbuf_key_prefix(s, first, k);
	wbuf_printf(s, "%lld", v);
}

void wbuf_kv_ulong(struct wbuf *s, int *first, const char *k, unsigned long v) {
	wbuf_key_prefix(s, first, k);
	wbuf_printf(s, "%lu", v);
}

void wbuf_kv_raw(struct wbuf *s, int *first, const char *k, const char *raw_json) {
	wbuf_key_prefix(s, first, k);
	wbuf_printf(s, "%s", raw_json ? raw_json : "null");
}

const char *wjson_skip_ws(const char *p, const char *end) {
	while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
	return p;
}

static const char *skip_str(const char *p, const char *end) {
	if (p >= end || *p != '"') return p;
	p++;
	while (p < end) {
		if (*p == '\\' && p + 1 < end) { p += 2; continue; }
		if (*p == '"') return p + 1;
		p++;
	}
	return end;
}

const char *wjson_skip_val(const char *p, const char *end) {
	p = wjson_skip_ws(p, end);
	if (p >= end) return end;
	if (*p == '"') return skip_str(p, end);
	if (*p == '{' || *p == '[') {
		int depth = 0;
		while (p < end) {
			if (*p == '"') { p = skip_str(p, end); continue; }
			if (*p == '{' || *p == '[') depth++;
			else if (*p == '}' || *p == ']') { if (--depth <= 0) return p + 1; }
			p++;
		}
		return end;
	}
	while (p < end && *p != ',' && *p != '}' && *p != ']' &&
	       *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		p++;
	return p;
}

int wjson_decode_str(const char *p, const char *end, char *out, size_t cap) {
	p = wjson_skip_ws(p, end);
	if (p >= end || *p != '"') return -1;
	p++;
	size_t o = 0;
	while (p < end && *p != '"') {
		char ch = *p++;
		if (ch == '\\' && p < end) {
			char esc = *p++;
			switch (esc) {
			case '"': ch = '"'; break;
			case '\\': ch = '\\'; break;
			case '/': ch = '/'; break;
			case 'n': ch = '\n'; break;
			case 'r': ch = '\r'; break;
			case 't': ch = '\t'; break;
			case 'u':
				if (p + 4 <= end) {
					unsigned v = 0;
					int ok = 1;
					for (int i = 0; i < 4; i++) {
						int h = w_hex_nibble((unsigned char)p[i]);
						if (h < 0) ok = 0;
						else v = (v << 4) | (unsigned)h;
					}
					p += 4;
					ch = (ok && v >= 0x20 && v < 0x7f) ? (char)v : ' ';
				} else ch = ' ';
				break;
			default: ch = esc; break;
			}
		}
		if (o + 1 < cap) out[o++] = ch;
	}
	if (cap) out[o] = 0;
	return (p < end && *p == '"') ? 0 : -1;
}

const char *wjson_find(const char *obj, const char *end, const char *key, const char **val_end_out) {
	const char *p = wjson_skip_ws(obj, end);
	if (p >= end || *p != '{') return NULL;
	p++;
	while (p < end) {
		p = wjson_skip_ws(p, end);
		if (p >= end || *p == '}') return NULL;
		if (*p == ',') { p++; continue; }
		if (*p != '"') return NULL;
		char kbuf[64];
		if (wjson_decode_str(p, end, kbuf, sizeof kbuf) < 0) return NULL;
		p = skip_str(p, end);
		p = wjson_skip_ws(p, end);
		if (p >= end || *p != ':') return NULL;
		p = wjson_skip_ws(p + 1, end);
		const char *ve = wjson_skip_val(p, end);
		if (!strcmp(kbuf, key)) {
			if (val_end_out) *val_end_out = ve;
			return p;
		}
		p = ve;
	}
	return NULL;
}

int wjson_str(const char *obj, const char *end, const char *key, char *out, size_t cap) {
	const char *ve = NULL;
	const char *v = wjson_find(obj, end, key, &ve);
	if (!v) return -1;
	return wjson_decode_str(v, ve, out, cap);
}

int wjson_bool(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = wjson_find(obj, end, key, &ve);
	if (!v) return -1;
	if (ve - v == 4 && !memcmp(v, "true", 4)) { *out = 1; return 0; }
	if (ve - v == 5 && !memcmp(v, "false", 5)) { *out = 0; return 0; }
	return -1;
}

int wjson_int(const char *obj, const char *end, const char *key, int *out) {
	const char *ve = NULL;
	const char *v = wjson_find(obj, end, key, &ve);
	if (!v || v >= ve) return -1;
	char buf[32];
	size_t n = (size_t)(ve - v);
	if (n >= sizeof buf) return -1;
	memcpy(buf, v, n);
	buf[n] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e != 0) return -1;
	*out = (int)val;
	return 0;
}

const char *wjson_raw(const char *obj, const char *end, const char *key, size_t *len_out) {
	const char *ve = NULL;
	const char *v = wjson_find(obj, end, key, &ve);
	if (!v) return NULL;
	if (len_out) *len_out = (size_t)(ve - v);
	return v;
}

int wjson_each_array(const char *arr, const char *end,
                     int (*cb)(const char *el, const char *el_end, void *user), void *user) {
	const char *p = wjson_skip_ws(arr, end);
	if (p >= end || *p != '[') return -1;
	p++;
	while (p < end) {
		p = wjson_skip_ws(p, end);
		if (p >= end || *p == ']') break;
		if (*p == ',') { p++; continue; }
		const char *el_end = wjson_skip_val(p, end);
		if (cb(p, el_end, user) != 0) break;
		p = el_end;
	}
	return 0;
}

const char *wjson_param_find(const char *params, const char *pend, const char *key, const char **val_end_out) {
	const char *vals = NULL, *vend = NULL;
	const char *v = wjson_find(params, pend, key, val_end_out);
	if (v) return v;
	vals = wjson_find(params, pend, "values", &vend);
	return vals ? wjson_find(vals, vend, key, val_end_out) : NULL;
}

int wjson_param_str(const char *params, const char *pend, const char *key, char *out, size_t cap) {
	const char *ve = NULL, *v = wjson_param_find(params, pend, key, &ve);
	return v ? wjson_decode_str(v, ve, out, cap) : -1;
}

int wjson_param_int(const char *params, const char *pend, const char *key, int *out) {
	const char *ve = NULL, *v = wjson_param_find(params, pend, key, &ve);
	char buf[32];
	if (!v || v >= ve || (size_t)(ve - v) >= sizeof buf) return -1;
	memcpy(buf, v, (size_t)(ve - v));
	buf[ve - v] = 0;
	char *e = NULL;
	long val = strtol(buf, &e, 10);
	if (e == buf || *e) return -1;
	*out = (int)val;
	return 0;
}
