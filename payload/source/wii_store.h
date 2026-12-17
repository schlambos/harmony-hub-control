#ifndef MELODIOUS_WII_STORE_H
#define MELODIOUS_WII_STORE_H

#include <stddef.h>
#include <stdint.h>

/* One fixed-size, binary vault record per console. Multi-byte integers are
 * little-endian so the representation is identical on the big-endian hub and
 * little-endian test hosts. The link key never appears in a client reply. */
#define WII_STORE_RECORD_SIZE 100
#define WII_STORE_NAME_MAX 64
#define WII_DEVICE_ID_MAX 48

struct wii_store_record {
    unsigned char address[6];
    unsigned char key[16];
    unsigned char key_type;
    char name[WII_STORE_NAME_MAX + 1];
    uint32_t keys_sent;
    uint32_t connects;
};

int wii_device_id_valid(const char *id);
int wii_store_key(char *out, size_t cap, const char *device_id);
int wii_store_encode(unsigned char out[WII_STORE_RECORD_SIZE],
                     const struct wii_store_record *record);
int wii_store_decode(struct wii_store_record *record,
                     const unsigned char *data, size_t len);

#endif
