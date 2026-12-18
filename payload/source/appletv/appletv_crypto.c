/*
 * Crypto glue and the Apple binary plist subset.
 *
 * SRP-6a (RFC 5054) over BearSSL's internal i31 arithmetic: written in
 * house, no third-party SRP code. bplist encode/decode written from the
 * Apple binary plist format (dict/array/string/int/bool/data), enough for
 * AirPlay SETUP and MRP data-channel payloads.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "appletv_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bearssl.h"
#include "inner.h"

/* ================================================================== bplist */
/*
 * Encoder strategy mirrors the classic layout: objects are appended in
 * order; trailers carry an offset table. Offsets/refs are 1, 2, 4 or 8
 * bytes depending on object count/size, chosen at finish.
 */
void atv_plist_init(struct atv_plist *p) {
	memset(p, 0, sizeof *p);
	atv_buf_init(&p->b);
	atv_buf_init(&p->objs);
	atv_buf_put(&p->b, "bplist00", 8);
}
void atv_plist_free(struct atv_plist *p) {
	atv_buf_free(&p->b);
	atv_buf_free(&p->objs);
	memset(p, 0, sizeof *p);
}
static void bplist_header(struct atv_buf *b, unsigned marker, uint64_t n) {
	if (n < 15) {
		atv_buf_u8(b, (marker << 4) | (unsigned)n);
	} else {
		unsigned char width = 1;
		uint64_t v = n;
		while (v >= 256) { width++; v >>= 8; }
		atv_buf_u8(b, (marker << 4) | 0x0f);
		atv_buf_u8(b, 0x10 | (width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3));
		while (width--) atv_buf_u8(b, (unsigned)(n >> (8 * width)));
	}
}
uint32_t atv_plist_int(struct atv_plist *p, uint64_t v) {
	unsigned char width = 1, shift;
	unsigned marker = 0;
	if (v >= 0x100000000ULL) width = 8;
	else if (v >= 0x10000) width = 4;
	else if (v >= 0x100) width = 2;
	marker = 0x10 | (width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3);
	atv_buf_u8(&p->objs, marker);
	shift = width;
	while (shift--) atv_buf_u8(&p->objs, (unsigned)(v >> (8 * shift)));
	p->nobj++;
	return p->nobj - 1;
}
uint32_t atv_plist_bool(struct atv_plist *p, int v) {
	atv_buf_u8(&p->objs, v ? 0x09 : 0x08);
	p->nobj++;
	return p->nobj - 1;
}
uint32_t atv_plist_data(struct atv_plist *p, const void *data, size_t len) {
	bplist_header(&p->objs, 0x4, len);
	atv_buf_put(&p->objs, data, len);
	p->nobj++;
	return p->nobj - 1;
}
uint32_t atv_plist_string(struct atv_plist *p, const char *s) {
	size_t len = strlen(s), i;
	int ascii = 1;
	for (i = 0; i < len; i++) if ((unsigned char)s[i] >= 0x80) { ascii = 0; break; }
	if (ascii) {
		bplist_header(&p->objs, 0x5, len);
		atv_buf_put(&p->objs, s, len);
	} else {
		bplist_header(&p->objs, 0x6, len);
		/* Count UTF-16 code units, not UTF-8 bytes. */
		{
			size_t units = 0;
			const unsigned char *q = (const unsigned char *)s;
			while (*q) {
				if (*q < 0x80) { q++; units++; }
				else if ((*q & 0xE0) == 0xC0) { q += 2; units++; }
				else if ((*q & 0xF0) == 0xE0) { q += 3; units++; }
				else { q += 4; units += 2; }
			}
			/* Rewrite the object header with the real unit count. */
			p->objs.len -= (len < 15 ? 1 : 3);
			bplist_header(&p->objs, 0x6, units);
			q = (const unsigned char *)s;
			while (*q) {
				uint32_t cp;
				if (*q < 0x80) { cp = *q++; }
				else if ((*q & 0xE0) == 0xC0) {
					cp = ((q[0] & 0x1F) << 6) | (q[1] & 0x3F); q += 2;
				} else if ((*q & 0xF0) == 0xE0) {
					cp = ((q[0] & 0x0F) << 12) | ((q[1] & 0x3F) << 6) | (q[2] & 0x3F); q += 3;
				} else {
					cp = ((q[0] & 7) << 18) | ((q[1] & 0x3F) << 12) |
					    ((q[2] & 0x3F) << 6) | (q[3] & 0x3F); q += 4;
				}
				if (cp < 0x10000) {
					atv_buf_u8(&p->objs, (unsigned)(cp >> 8));
					atv_buf_u8(&p->objs, cp & 0xff);
				} else {
					uint32_t u = cp - 0x10000;
					uint32_t hi = 0xD800 | (u >> 10), lo = 0xDC00 | (u & 0x3FF);
					atv_buf_u8(&p->objs, (unsigned)(hi >> 8));
					atv_buf_u8(&p->objs, hi & 0xff);
					atv_buf_u8(&p->objs, (unsigned)(lo >> 8));
					atv_buf_u8(&p->objs, lo & 0xff);
				}
			}
		}
	}
	p->nobj++;
	return p->nobj - 1;
}
static uint32_t plist_ref_array(struct atv_plist *p, unsigned marker,
    const uint32_t *refs, size_t n) {
	size_t i;
	bplist_header(&p->objs, marker, n);
	for (i = 0; i < n; i++) {
		size_t k = 4;
		while (k--) atv_buf_u8(&p->objs, (unsigned)(refs[i] >> (8 * k)));
	}
	p->nobj++;
	return p->nobj - 1;
}
uint32_t atv_plist_array(struct atv_plist *p, const uint32_t *refs, size_t n) {
	return plist_ref_array(p, 0xA, refs, n);
}
uint32_t atv_plist_dict(struct atv_plist *p, const uint32_t *key_refs,
    const uint32_t *val_refs, size_t n) {
	size_t i;
	bplist_header(&p->objs, 0xD, n);
	for (i = 0; i < n; i++) {
		size_t k = 4;
		while (k--) atv_buf_u8(&p->objs, (unsigned)(key_refs[i] >> (8 * k)));
	}
	for (i = 0; i < n; i++) {
		size_t k = 4;
		while (k--) atv_buf_u8(&p->objs, (unsigned)(val_refs[i] >> (8 * k)));
	}
	p->nobj++;
	return p->nobj - 1;
}
int atv_plist_finish(struct atv_plist *p, uint32_t top,
    unsigned char **out, size_t *out_len) {
	size_t offset_table, i;
	size_t offset_size, ref_size = 4;
	uint64_t maxoff;
	unsigned char trailer[32];
	struct atv_buf file;
	atv_buf_init(&file);
	atv_buf_put(&file, p->b.data, p->b.len);
	atv_buf_put(&file, p->objs.data, p->objs.len);
	offset_table = file.len;
	maxoff = file.len;
	offset_size = maxoff < 256 ? 1 : maxoff < 65536 ? 2 : maxoff < 0x1000000ULL ? 4 : 8;
	/* We do not know each object's start from the flat buffer: the encoder
	 * records lengths only, so append a second pass offset table built from
	 * the object lengths. */
	(void)offset_size;
	(void)ref_size;
	/* The flat object buffer lost boundaries; rebuild object offset list by
	 * rescanning markers (objects are self-describing). */
	{
		struct atv_buf offs;
		size_t pos = 0;
		size_t n = 0, cap = 0;
		uint64_t *starts = NULL;
		atv_buf_init(&offs);
		while (pos < p->objs.len) {
			size_t start = pos;
			unsigned char marker = p->objs.data[pos++];
			unsigned type = marker >> 4, info = marker & 0xF;
			uint64_t count = info;
			size_t skip = 0;
			if (info == 0xF) {
				unsigned char m2 = p->objs.data[pos++];
				if ((m2 >> 4) != 0x1) { atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1; }
				{
					size_t w = 1U << (m2 & 0xF), k;
					if (pos + w > p->objs.len) { atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1; }
					count = 0;
					for (k = 0; k < w; k++) count = (count << 8) | p->objs.data[pos + k];
					pos += w;
				}
			}
			switch (type) {
			case 0x0: break;
			case 0x1: skip = 1U << info; break; /* int widths 1,2,4,8 */
			case 0x4: skip = count; break;
			case 0x5: skip = count; break;
			case 0x6: skip = count * 2; break;
			case 0xA: skip = count * 4; break;
			case 0xD: skip = count * 2 * 4; break;
			default: atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1;
			}
			pos += skip;
			if (pos > p->objs.len) { atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1; }
			if (n == cap) {
				size_t ncap = cap ? cap * 2 : 32;
				uint64_t *ns = (uint64_t *)realloc(starts, ncap * sizeof *ns);
				if (!ns) { atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1; }
				starts = ns; cap = ncap;
			}
			starts[n++] = start;
		}
		if (n != p->nobj || top >= n) {
			atv_buf_free(&file); atv_buf_free(&offs); free(starts); return -1;
		}
			for (i = 0; i < n; i++) {
			size_t k = offset_size;
			while (k--) atv_buf_u8(&offs, (unsigned)((starts[i] + p->b.len) >> (8 * k)));
		}
		free(starts);
		/* Trailer: 6 unused, offset size, ref size, num objects, top, offset
		 * table offset (all big-endian, 8-byte counts). */
		memset(trailer, 0, sizeof trailer);
		trailer[6] = (unsigned char)offset_size;
		trailer[7] = 4; /* refs are always written as 4-byte big-endian */
		for (i = 0; i < 8; i++) {
			trailer[8 + i] = (unsigned char)((uint64_t)p->nobj >> (8 * (7 - i)));
			trailer[16 + i] = (unsigned char)((uint64_t)top >> (8 * (7 - i)));
			trailer[24 + i] = (unsigned char)((uint64_t)offset_table >> (8 * (7 - i)));
		}
		atv_buf_put(&offs, trailer, sizeof trailer);
		atv_buf_put(&file, offs.data, offs.len);
		atv_buf_free(&offs);
	}
	*out = file.data;
	*out_len = file.len;
	return file.err ? -1 : 0;
}

/* ---- bplist decoder ---- */
static uint64_t bp_uint(const unsigned char *p, size_t n) {
	uint64_t v = 0;
	size_t i;
	for (i = 0; i < n; i++) v = (v << 8) | p[i];
	return v;
}
int atv_plist_open(struct atv_plist_view *v, const unsigned char *data, size_t len) {
	const unsigned char *t;
	memset(v, 0, sizeof *v);
	if (len < 8 + 32 || memcmp(data, "bplist00", 8)) return -1;
	t = data + len - 32;
	v->offset_size = t[6];
	v->ref_size = t[7];
	v->nobj = bp_uint(t + 8, 8);
	v->top = bp_uint(t + 16, 8);
	{
		uint64_t off = bp_uint(t + 24, 8);
		if (off >= len - 32) return -1;
		v->offsets = data + off;
	}
	if (!v->offset_size || !v->ref_size || v->offset_size > 8 || v->ref_size > 8) return -1;
	if (v->nobj == 0 || v->nobj > 0x100000) return -1;
	if (v->nobj * v->offset_size + 8 + 32 > len) return -1;
	v->base = data;
	v->end = data + len;
	if (v->top >= v->nobj) return -1;
	return 0;
}
int atv_plist_obj_at(struct atv_plist_view *v, uint64_t idx,
    struct atv_plist_obj *out) {
	const unsigned char *p;
	unsigned char marker, type, info;
	uint64_t count, off;
	size_t w, skip;
	memset(out, 0, sizeof *out);
	if (idx >= v->nobj) return 0;
	off = bp_uint(v->offsets + idx * v->offset_size, v->offset_size);
	if (off >= (uint64_t)(v->end - v->base)) return 0;
	p = v->base + off;
	marker = *p++;
	type = marker >> 4;
	info = marker & 0xF;
	count = info;
	if (info == 0xF) {
		unsigned char m2;
		size_t k;
		if (p >= v->end || (p[0] >> 4) != 0x1) return 0;
		m2 = *p++;
		w = 1U << (m2 & 0xF);
		if (w > 8 || (size_t)(v->end - p) < w) return 0;
		count = 0;
		for (k = 0; k < w; k++) count = (count << 8) | p[k];
		p += w;
	}
	out->type = type;
	switch (type) {
	case 0x0:
		if (info == 8) { out->i = 0; return 1; }
		if (info == 9) { out->i = 1; return 1; }
		return 0;
	case 0x1:
		skip = 1U << info;
		if (skip > 8 || (size_t)(v->end - p) < skip) return 0;
		out->i = bp_uint(p, skip);
		return 1;
	case 0x4:
		if (count > (uint64_t)(v->end - p)) return 0;
		out->p = p; out->n = (size_t)count; return 1;
	case 0x5:
		if (count > (uint64_t)(v->end - p)) return 0;
		out->p = p; out->n = (size_t)count; return 1;
	case 0x6:
		if (count * 2 > (uint64_t)(v->end - p)) return 0;
		out->p = p; out->n = (size_t)(count * 2); return 1;
	case 0xA:
		if (count * v->ref_size > (uint64_t)(v->end - p)) return 0;
		out->p = p; out->n = (size_t)count; return 1;
	case 0xD:
		if (count * 2 * v->ref_size > (uint64_t)(v->end - p)) return 0;
		out->p = p; out->n = (size_t)count; return 1;
	default:
		/* Unknown objects are skipped rather than fatal (UTF-16 strings,
		 * dates and UIDs must not break a SETUP reply). */
		out->type = 0xFF;
		out->p = p;
		out->n = 0;
		return 1;
	}
}
static uint64_t bp_ref(const struct atv_plist_view *v, const unsigned char *p) {
	return bp_uint(p, v->ref_size);
}
static int plist_dict_value_ref(struct atv_plist_view *v, uint64_t dict_idx,
    const char *key, uint64_t *vref_out) {
	struct atv_plist_obj d;
	size_t i, klen = strlen(key);
	if (!atv_plist_obj_at(v, dict_idx, &d) || d.type != 0xD) return 0;
	for (i = 0; i < d.n; i++) {
		struct atv_plist_obj ko;
		uint64_t kref = bp_ref(v, d.p + i * v->ref_size);
		if (atv_plist_obj_at(v, kref, &ko) && ko.type == 0x5 &&
		    ko.n == klen && !memcmp(ko.p, key, klen)) {
			*vref_out = bp_ref(v, d.p + (d.n + i) * v->ref_size);
			return 1;
		}
	}
	return 0;
}

int atv_plist_dict_get(struct atv_plist_view *v, uint64_t dict_idx,
    const char *key, struct atv_plist_obj *out) {
	uint64_t vref;
	if (!plist_dict_value_ref(v, dict_idx, key, &vref)) return 0;
	return atv_plist_obj_at(v, vref, out);
}

int atv_plist_dict_ref(struct atv_plist_view *v, uint64_t dict_idx,
    const char *key, uint64_t *ref_out) {
	uint64_t vref;
	if (!plist_dict_value_ref(v, dict_idx, key, &vref)) return 0;
	*ref_out = vref;
	return 1;
}
int atv_plist_path(struct atv_plist_view *v, uint64_t root,
    const char *const *keys, size_t nkeys, struct atv_plist_obj *out) {
	struct atv_plist_obj cur;
	size_t i;
	uint64_t idx = root;
	if (!atv_plist_obj_at(v, idx, &cur)) return 0;
	for (i = 0; i < nkeys; i++) {
		if (cur.type != 0xD) return 0;
		if (!atv_plist_dict_ref(v, idx, keys[i], &idx)) return 0;
		if (!atv_plist_obj_at(v, idx, &cur)) return 0;
	}
	*out = cur;
	return 1;
}
int atv_plist_array_at(struct atv_plist_view *v, uint64_t arr_idx,
    uint64_t pos, struct atv_plist_obj *out) {
	struct atv_plist_obj a;
	if (!atv_plist_obj_at(v, arr_idx, &a) || a.type != 0xA || pos >= a.n) return 0;
	return atv_plist_obj_at(v, bp_ref(v, a.p + pos * v->ref_size), out);
}