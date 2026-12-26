/*
 * MRP message builders and parsers. See appletv_mrp.h.
 * MIT License, Copyright (c) 2026 Melodious contributors.
 */
#define _GNU_SOURCE
#include "appletv_mrp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* SendHIDEvent payload: the fixed IOHIDKeyboardEvent template Apple expects,
 * with big-endian usagePage/usage/down fields. From Apple IOHIDEvent layout
 * documented in pyatv's .proto facts. */
static const unsigned char hid_prefix[] = {
	0x43, 0x89, 0x22, 0xcf, 0x08, 0x02, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
	0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00
};
static const unsigned char hid_suffix[] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00
};
void atv_mrp_send_hid(struct atv_buf *out, unsigned usage_page,
    unsigned usage, int down) {
	struct atv_mrp m;
	unsigned char payload[64];
	size_t n = sizeof hid_prefix;
	memcpy(payload, hid_prefix, n);
	payload[n++] = (unsigned char)(usage_page >> 8);
	payload[n++] = (unsigned char)usage_page;
	payload[n++] = (unsigned char)(usage >> 8);
	payload[n++] = (unsigned char)usage;
	payload[n++] = 0;
	payload[n++] = (unsigned char)(down ? 1 : 0);
	memcpy(payload + n, hid_suffix, sizeof hid_suffix);
	n += sizeof hid_suffix;
	atv_mrp_init(&m, ATV_MRP_SEND_HID_EVENT, "");
	atv_mrp_extension(&m, ATV_EXT_SEND_HID_EVENT);
	atv_mrp_bytes(&m, 1, payload, n);
	atv_mrp_append_framed(&m, out);
}

void atv_mrp_device_info(struct atv_buf *out, const char *name,
    const char *unique_id) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_DEVICE_INFO, "");
	atv_mrp_extension(&m, ATV_EXT_DEVICE_INFO);
	atv_mrp_bytes(&m, 1, unique_id, strlen(unique_id));
	atv_mrp_bytes(&m, 2, name, strlen(name));
	atv_mrp_bytes(&m, 3, "iPhone", 6);
	atv_mrp_bytes(&m, 4, "23J349", 6);
	atv_mrp_bytes(&m, 5, "com.apple.TVRemote", 17);
	atv_mrp_bytes(&m, 6, "344.28", 6);
	atv_mrp_uint(&m, 7, 1);
	atv_mrp_uint(&m, 8, 108);
	atv_mrp_uint(&m, 9, 1);
	atv_mrp_uint(&m, 10, 1);
	atv_mrp_uint(&m, 11, 1);
	atv_mrp_bytes(&m, 12, "com.apple.TVMusic", 16);
	atv_mrp_uint(&m, 13, 1);
	atv_mrp_uint(&m, 14, 1);
	atv_mrp_uint(&m, 15, 1);
	atv_mrp_uint(&m, 17, 2);
	atv_mrp_uint(&m, 21, 1);
	atv_mrp_uint(&m, 22, 1);
	atv_mrp_append_framed(&m, out);
}
void atv_mrp_set_connection_state(struct atv_buf *out) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_SET_CONNECTION_STATE, "");
	atv_mrp_extension(&m, ATV_EXT_SET_CONNECTION_STATE);
	atv_mrp_uint(&m, 1, 2);
	atv_mrp_append_framed(&m, out);
}
void atv_mrp_client_updates_config(struct atv_buf *out) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_CLIENT_UPDATES_CONFIG, "");
	atv_mrp_extension(&m, ATV_EXT_CLIENT_UPDATES_CONFIG);
	atv_mrp_uint(&m, 1, 0); /* artworkUpdates off */
	atv_mrp_uint(&m, 2, 1); /* nowPlayingUpdates on */
	atv_mrp_uint(&m, 3, 1); /* volumeUpdates on */
	atv_mrp_uint(&m, 4, 1); /* keyboardUpdates */
	atv_mrp_uint(&m, 5, 1); /* outputDeviceUpdates */
	atv_mrp_append_framed(&m, out);
}
void atv_mrp_get_keyboard_session(struct atv_buf *out) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_GET_KEYBOARD_SESSION, "");
	atv_mrp_extension(&m, 29);
	m.force_empty_ext = 1;
	atv_mrp_append_framed(&m, out);
}
void atv_mrp_generic_ping(struct atv_buf *out) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_GENERIC, "");
	atv_mrp_extension(&m, ATV_EXT_GENERIC);
	m.force_empty_ext = 1;
	atv_mrp_append_framed(&m, out);
}
void atv_mrp_wake_device(struct atv_buf *out) {
	struct atv_mrp m;
	atv_mrp_init(&m, ATV_MRP_WAKE_DEVICE, "");
	atv_mrp_append_framed(&m, out);
}

int atv_mrp_parse(const unsigned char *data, size_t len, unsigned *type_out,
    char *identifier, size_t identifier_cap) {
	struct atv_pb_scan s;
	struct atv_pb_field f;
	int r;
	*type_out = 0;
	if (identifier_cap) identifier[0] = 0;
	atv_pb_scan_init(&s, data, len);
	while ((r = atv_pb_next(&s, &f)) > 0) {
		if (f.num == 1 && f.wire == 0) *type_out = (unsigned)f.v;
		else if (f.num == 2 && f.wire == 2 && identifier_cap) {
			size_t n = f.n < identifier_cap - 1 ? f.n : identifier_cap - 1;
			memcpy(identifier, f.p, n);
			identifier[n] = 0;
		}
	}
	return r < 0 ? 0 : 1;
}

int atv_mrp_parse_devinfo(const unsigned char *data, size_t len,
    struct atv_mrp_devinfo *out) {
	struct atv_pb_field f;
	struct atv_pb_scan s;
	int r;
	int found = 0;
	memset(out, 0, sizeof *out);
	atv_pb_scan_init(&s, data, len);
	while ((r = atv_pb_next(&s, &f)) > 0) {
		if (f.num == ATV_EXT_DEVICE_INFO && f.wire == 2) {
			struct atv_pb_scan in;
			struct atv_pb_field g;
			int rr;
			found = 1;
			atv_pb_scan_init(&in, f.p, f.n);
			while ((rr = atv_pb_next(&in, &g)) > 0) {
				if (g.num == 1 && g.wire == 2) {
					size_t n = g.n < sizeof out->unique_id - 1 ? g.n : sizeof out->unique_id - 1;
					memcpy(out->unique_id, g.p, n); out->unique_id[n] = 0;
				} else if (g.num == 2 && g.wire == 2) {
					size_t n = g.n < sizeof out->name - 1 ? g.n : sizeof out->name - 1;
					memcpy(out->name, g.p, n); out->name[n] = 0;
				} else if (g.num == 4 && g.wire == 2) {
					size_t n = g.n < sizeof out->build - 1 ? g.n : sizeof out->build - 1;
					memcpy(out->build, g.p, n); out->build[n] = 0;
				} else if (g.num == 22 && g.wire == 0) {
					out->logical_device_count = (int)g.v;
					out->has_logical_device_count = 1;
				}
			}
		}
	}
	return found;
}

static void copy_string(char *dst, size_t cap, const unsigned char *p, size_t n) {
	if (n >= cap) n = cap - 1;
	memcpy(dst, p, n);
	dst[n] = 0;
}

int atv_mrp_parse_state(const unsigned char *data, size_t len,
    struct atv_mrp_state *out) {
	struct atv_pb_scan s;
	struct atv_pb_field f;
	int r;
	int carried_from_client = out->app_from_client;
	memset(out, 0, sizeof *out);
	atv_pb_scan_init(&s, data, len);
	while ((r = atv_pb_next(&s, &f)) > 0) {
		if (f.num == ATV_EXT_SET_NOW_PLAYING_CLIENT && f.wire == 2) {
			/* SetNowPlayingClient { client { bundleIdentifier=2,
			 * displayName=7 } } */
			struct atv_pb_field client;
			if (atv_pb_path(f.p, f.n, (const unsigned[]){1}, 1, &client)) {
				struct atv_pb_scan in;
				struct atv_pb_field g;
				int rr;
				atv_pb_scan_init(&in, client.p, client.n);
				while ((rr = atv_pb_next(&in, &g)) > 0) {
					if (g.num == 2 && g.wire == 2)
						copy_string(out->app_bundle, sizeof out->app_bundle, g.p, g.n);
					else if (g.num == 7 && g.wire == 2)
						copy_string(out->app_name, sizeof out->app_name, g.p, g.n);
				}
				if (out->app_bundle[0]) out->app_from_client = 1;
			}
		} else if (f.num == ATV_EXT_SET_NOW_PLAYING_PLAYER && f.wire == 2) {
			/* SetNowPlayingPlayer { playerPath { client { bundleIdentifier=2,
			 * displayName=7 } } } — tvOS 27.2 fallback when no client message
			 * arrived. Never overrides a client-message app. */
			if (!out->app_from_client && !carried_from_client) {
				struct atv_pb_field client;
				static const unsigned path[] = { 1, 2 };
				if (atv_pb_path(f.p, f.n, path, 2, &client)) {
					struct atv_pb_scan in;
					struct atv_pb_field g;
					int rr;
					atv_pb_scan_init(&in, client.p, client.n);
					while ((rr = atv_pb_next(&in, &g)) > 0) {
						if (g.num == 2 && g.wire == 2)
							copy_string(out->app_bundle, sizeof out->app_bundle, g.p, g.n);
						else if (g.num == 7 && g.wire == 2)
							copy_string(out->app_name, sizeof out->app_name, g.p, g.n);
					}
				}
			}
		} else if (f.num == ATV_EXT_SET_STATE && f.wire == 2) {
			struct atv_pb_field state;
			if (atv_pb_find(f.p, f.n, 6, 0, &state)) {
				out->playback_state = (int)state.v;
				out->has_playback_state = 1;
			}
		}
	}
	return out->has_playback_state || out->app_bundle[0] || out->app_from_client;
}

int atv_mrp_bundle(struct atv_buf *out, const unsigned char *data,
    size_t data_len) {
	struct atv_plist p;
	uint32_t data_ref, params_dict, root;
	unsigned char *plist = NULL;
	size_t plist_len = 0;
	atv_plist_init(&p);
	data_ref = atv_plist_data(&p, data, data_len);
	{
		uint32_t keys[1], vals[1];
		keys[0] = atv_plist_string(&p, "data");
		vals[0] = data_ref;
		params_dict = atv_plist_dict(&p, keys, vals, 1);
	}
	{
		uint32_t keys[1], vals[1];
		keys[0] = atv_plist_string(&p, "params");
		vals[0] = params_dict;
		root = atv_plist_dict(&p, keys, vals, 1);
	}
	if (atv_plist_finish(&p, root, &plist, &plist_len) < 0) {
		atv_plist_free(&p);
		return -1;
	}
	atv_buf_put(out, plist, plist_len);
	free(plist);
	atv_plist_free(&p);
	return 0;
}

int atv_mrp_unbundle(const unsigned char *bplist, size_t len,
    const unsigned char **data, size_t *data_len) {
	struct atv_plist_view v;
	struct atv_plist_obj obj;
	uint64_t params_ref;
	if (atv_plist_open(&v, bplist, len) < 0) return 0;
	if (!atv_plist_dict_ref(&v, v.top, "params", &params_ref)) return 0;
	if (!atv_plist_dict_get(&v, params_ref, "data", &obj)) return 0;
	if (obj.type != 0x4) return 0;
	*data = obj.p;
	*data_len = obj.n;
	return 1;
}
