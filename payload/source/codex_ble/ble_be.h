/* Endianness-safe BLE wire helpers (W7 codex_ble).
 *
 * Every multi-byte BLE/HCI field on the wire is little-endian. The hub is
 * big-endian MIPS, so nothing here may cast a wire buffer to a wider C type:
 * all access is byte-wise shifts, correct on either host order. This header
 * is pure C with no NimBLE dependency so the unit test can exercise it on
 * any host (and under qemu-mips user mode when available). */
#ifndef CODEX_BLE_BE_H
#define CODEX_BLE_BE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint16_t ble_rd16le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t ble_rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t ble_rd64le(const uint8_t *p) {
    return (uint64_t)ble_rd32le(p) | ((uint64_t)ble_rd32le(p + 4) << 32);
}
static inline void ble_wr16le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}
static inline void ble_wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}
static inline void ble_wr64le(uint8_t *p, uint64_t v) {
    ble_wr32le(p, (uint32_t)(v & 0xffffffffu));
    ble_wr32le(p + 4, (uint32_t)(v >> 32));
}

/* HCI command packet: [opcode LE16][param_len][params]. Returns total len. */
static inline size_t ble_hci_pack_cmd(uint8_t *out, size_t cap,
                                      uint16_t opcode,
                                      const uint8_t *params, size_t plen) {
    if (cap < 3 + plen || plen > 255) return 0;
    ble_wr16le(out, opcode);
    out[2] = (uint8_t)plen;
    if (plen) memcpy(out + 3, params, plen);
    return 3 + plen;
}

/* One parsed advertising-data element. */
struct ble_ad_field {
    uint8_t type;
    const uint8_t *data;
    uint8_t len;
};

/* Iterate AD structures [len][type][data...]. Returns 0 ok, -1 malformed
 * (truncated element or zero length that is not the terminator). */
static inline int ble_ad_next(const uint8_t *buf, size_t len, size_t *off,
                              struct ble_ad_field *out) {
    uint8_t elen;
    if (*off >= len) return 1; /* done */
    elen = buf[*off];
    if (elen == 0) return 1; /* terminator */
    if (*off + 1 + elen > len) return -1;
    out->type = buf[*off + 1];
    out->data = buf + *off + 2;
    out->len = (uint8_t)(elen - 1);
    *off += 1 + elen;
    return 0;
}

/* Copy the local name (type 0x09, else shortened 0x08) out of AD data. */
static inline int ble_ad_name(const uint8_t *buf, size_t len,
                              char *out, size_t cap) {
    size_t off = 0;
    struct ble_ad_field f;
    int rc, found = 0;
    if (cap == 0) return -1;
    out[0] = 0;
    while ((rc = ble_ad_next(buf, len, &off, &f)) == 0) {
        if (f.type == 0x09 || (f.type == 0x08 && !found)) {
            size_t n = f.len < cap - 1 ? f.len : cap - 1;
            memcpy(out, f.data, n);
            out[n] = 0;
            found = 1;
            if (f.type == 0x09) break;
        }
    }
    return found ? 0 : -1;
}

/* Collect 16-bit service UUIDs (types 0x02/0x03) as LE16 values. */
static inline size_t ble_ad_uuids16(const uint8_t *buf, size_t len,
                                    uint16_t *out, size_t max) {
    size_t off = 0, n = 0;
    struct ble_ad_field f;
    while (ble_ad_next(buf, len, &off, &f) == 0) {
        size_t i;
        if (f.type != 0x02 && f.type != 0x03) continue;
        for (i = 0; i + 1 < f.len && n < max; i += 2)
            out[n++] = ble_rd16le(f.data + i);
    }
    return n;
}

/* Format a 6-byte BLE address (wire order, LS byte first) as
 * "AA:BB:CC:DD:EE:FF" (display order). out needs 18 bytes. */
static inline void ble_addr_str(const uint8_t addr_le[6], char out[18]) {
    static const char hexd[] = "0123456789ABCDEF";
    int i, o = 0;
    for (i = 5; i >= 0; i--) {
        out[o++] = hexd[(addr_le[i] >> 4) & 0xf];
        out[o++] = hexd[addr_le[i] & 0xf];
        if (i) out[o++] = ':';
    }
    out[o] = 0;
}

/* Parse "AA:BB:CC:DD:EE:FF" into wire order. Returns 0 ok. */
static inline int ble_addr_parse(const char *s, uint8_t addr_le[6]) {
    uint8_t disp[6];
    int i;
    if (!s || strlen(s) != 17) return -1;
    for (i = 0; i < 6; i++) {
        unsigned v = 0;
        int k;
        for (k = 0; k < 2; k++) {
            char c = s[i * 3 + k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
            else return -1;
        }
        disp[i] = (uint8_t)v;
        if (i < 5 && s[i * 3 + 2] != ':') return -1;
    }
    for (i = 0; i < 6; i++) addr_le[i] = disp[5 - i];
    return 0;
}

static inline void ble_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char hexd[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < len; i++) {
        out[i * 2] = hexd[(in[i] >> 4) & 0xf];
        out[i * 2 + 1] = hexd[in[i] & 0xf];
    }
    out[len * 2] = 0;
}

static inline int ble_hex_decode(const char *s, uint8_t *out, size_t len) {
    size_t i;
    if (!s || strlen(s) != len * 2) return -1;
    for (i = 0; i < len; i++) {
        unsigned v = 0;
        int k;
        for (k = 0; k < 2; k++) {
            char c = s[i * 2 + k];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
            else return -1;
        }
        out[i] = (uint8_t)v;
    }
    return 0;
}

#endif /* CODEX_BLE_BE_H */
