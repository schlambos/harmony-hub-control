/* Nintendo Wii plugin vault representation.
 *
 * Credit: mohnen, harmony-hub-control PR #608; the SDP/HID protocol tables
 * ported from nickbits1024/esp32-wii-controller and rnconrad/WiimoteEmulator.
 * This file only defines the jail-safe vault envelope; it does not use the
 * reference helper's /var/lib/bluetooth or /data/codex/wii.json files.
 */
#include "wii_store.h"

#include <stdio.h>
#include <string.h>

static void put_le32(unsigned char *p, uint32_t value)
{
    p[0] = (unsigned char)value;
    p[1] = (unsigned char)(value >> 8);
    p[2] = (unsigned char)(value >> 16);
    p[3] = (unsigned char)(value >> 24);
}

static uint32_t get_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int wii_device_id_valid(const char *id)
{
    if (!id || !id[0]) return 0;
    size_t len = strlen(id);
    if (len > WII_DEVICE_ID_MAX ||
        !((id[0] >= 'a' && id[0] <= 'z') || (id[0] >= '0' && id[0] <= '9'))) return 0;
    for (size_t i = 1; i < len; i++) {
        char c = id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
    }
    return 1;
}

int wii_store_key(char *out, size_t cap, const char *device_id)
{
    if (!wii_device_id_valid(device_id)) return -1;
    int n = snprintf(out, cap, "device-%s", device_id);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

int wii_store_encode(unsigned char out[WII_STORE_RECORD_SIZE],
                     const struct wii_store_record *record)
{
    if (!out || !record) return -1;
    unsigned zeros = 0, ones = 0;
    for (size_t i = 0; i < 6; i++) {
        zeros += record->address[i] == 0;
        ones += record->address[i] == 0xff;
    }
    if (zeros == 6 || ones == 6) return -1;
    size_t name_len = 0;
    while (name_len <= WII_STORE_NAME_MAX && record->name[name_len]) name_len++;
    if (name_len > WII_STORE_NAME_MAX) return -1;
    memset(out, 0, WII_STORE_RECORD_SIZE);
    memcpy(out, "WII1", 4);
    memcpy(out + 4, record->address, 6);
    memcpy(out + 10, record->key, 16);
    out[26] = record->key_type;
    out[27] = (unsigned char)name_len;
    memcpy(out + 28, record->name, name_len);
    put_le32(out + 92, record->keys_sent);
    put_le32(out + 96, record->connects);
    return 0;
}

int wii_store_decode(struct wii_store_record *record,
                     const unsigned char *data, size_t len)
{
    if (!record || !data || len != WII_STORE_RECORD_SIZE || memcmp(data, "WII1", 4)) return -1;
    if (data[27] > WII_STORE_NAME_MAX) return -1;
    memset(record, 0, sizeof(*record));
    memcpy(record->address, data + 4, 6);
    memcpy(record->key, data + 10, 16);
    record->key_type = data[26];
    memcpy(record->name, data + 28, data[27]);
    record->name[data[27]] = '\0';
    record->keys_sent = get_le32(data + 92);
    record->connects = get_le32(data + 96);
    unsigned char canonical[WII_STORE_RECORD_SIZE];
    if (wii_store_encode(canonical, record) < 0 ||
        memcmp(canonical, data, WII_STORE_RECORD_SIZE)) {
        memset(record, 0, sizeof(*record));
        return -1;
    }
    return 0;
}
