/*
 * MRP message builders and parsers for the Apple TV plugin.
 * Protocol facts only (pyatv .proto field numbers, observed behaviour);
 * no pyatv code. MIT License, Copyright (c) 2026 Melodious contributors.
 */
#ifndef APPLETV_MRP_H
#define APPLETV_MRP_H

#include <stddef.h>
#include <stdint.h>
#include "appletv_proto.h"

/* ProtocolMessage.Type values used in v1. */
enum atv_mrp_type {
	ATV_MRP_DEVICE_INFO = 15,
	ATV_MRP_CLIENT_UPDATES_CONFIG = 16,
	ATV_MRP_GET_KEYBOARD_SESSION = 24,
	ATV_MRP_SET_STATE = 4,
	ATV_MRP_DEVICE_INFO_UPDATE = 37,
	ATV_MRP_SET_CONNECTION_STATE = 38,
	ATV_MRP_WAKE_DEVICE = 41,
	ATV_MRP_GENERIC = 42,
	ATV_MRP_SET_NOW_PLAYING_CLIENT = 46,
	ATV_MRP_SET_NOW_PLAYING_PLAYER = 47,
	ATV_MRP_SEND_HID_EVENT = 8,
	ATV_MRP_SEND_COMMAND_RESULT = 2,
	ATV_MRP_SET_NOW_PLAYING = 4,
	ATV_MRP_UPDATE_CONTENT_ITEM = 56,
	ATV_MRP_VOLUME_DID_CHANGE = 52
};

/* Extension field numbers on ProtocolMessage. */
enum atv_mrp_ext {
	ATV_EXT_SET_STATE = 9,
	ATV_EXT_SEND_HID_EVENT = 13,
	ATV_EXT_DEVICE_INFO = 20,
	ATV_EXT_CLIENT_UPDATES_CONFIG = 21,
	ATV_EXT_SET_CONNECTION_STATE = 42,
	ATV_EXT_GENERIC = 46,
	ATV_EXT_SET_NOW_PLAYING_CLIENT = 50,
	ATV_EXT_SET_NOW_PLAYING_PLAYER = 51,
	ATV_EXT_VOLUME_DID_CHANGE = 56,
	ATV_EXT_UPDATE_CONTENT_ITEM = 60
};

struct atv_mrp_devinfo {
	char unique_id[64];
	char name[80];
	char model[80];
	char build[40];
	int logical_device_count;
	int has_logical_device_count;
};

struct atv_mrp_state {
	int playback_state;
	int has_playback_state;
	char app_bundle[128];
	char app_name[128];
	int app_from_client;
};

void atv_mrp_device_info(struct atv_buf *out, const char *name,
    const char *unique_id);
void atv_mrp_set_connection_state(struct atv_buf *out);
void atv_mrp_client_updates_config(struct atv_buf *out);
void atv_mrp_get_keyboard_session(struct atv_buf *out);
void atv_mrp_generic_ping(struct atv_buf *out);
void atv_mrp_wake_device(struct atv_buf *out);
void atv_mrp_send_hid(struct atv_buf *out, unsigned usage_page,
    unsigned usage, int down);

/* Parse the outer ProtocolMessage. type_out is ProtocolMessage.type; inner
 * points at the first extension payload found (the caller's schema decides
 * which extension). Returns 1 on success. Unknown fields are skipped. */
int atv_mrp_parse(const unsigned char *data, size_t len, unsigned *type_out,
    char *identifier, size_t identifier_cap);
int atv_mrp_parse_devinfo(const unsigned char *data, size_t len,
    struct atv_mrp_devinfo *out);
int atv_mrp_parse_state(const unsigned char *data, size_t len,
    struct atv_mrp_state *out);

/* Bundle: {params:{data: varint-prefixed ProtocolMessages...}} bplist. */
int atv_mrp_bundle(struct atv_buf *out, const unsigned char *data,
    size_t data_len);
int atv_mrp_unbundle(const unsigned char *bplist, size_t len,
    const unsigned char **data, size_t *data_len);

#endif
