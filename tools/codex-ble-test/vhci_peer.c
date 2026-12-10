/* vhci_peer - userspace virtual-controller peer for the QEMU Malta
 * two-controller BLE proof (W7). NOT shipped on the hub.
 *
 * Opens /dev/vhci twice: the first controller becomes hci0 (brought UP with
 * the kernel Bluetooth stack in charge, answering its HCI commands, like
 * hal's CSR8811 staying untouched), the second becomes hci1, where this
 * process emulates the controller for codex_ble (NimBLE over
 * HCI_CHANNEL_USER) and, at HCI/ATT/SMP level, the BLE devices codex_ble
 * talks to:
 *   - a fake advertiser "VHCI-TV" for /scan,
 *   - a fake Battery GATT peripheral for /gatt/* round-trips and /pair
 *     (legacy Just-Works bonding, TK = 0),
 *   - a fake HOGP central that pairs (legacy), reads the HID report map,
 *     subscribes to the keyboard report and verifies the keystroke
 *     notification produced by /hogp/key.
 *
 * Progress is printed as RESULT lines for qemu_test.sh to grep.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include "../../payload/source/codex_ble/ble_be.h"

/* ---- bluetooth constants (kernel include/net/bluetooth/hci.h) ---- */
#define PKT_CMD 0x01
#define PKT_ACL 0x02
#define PKT_EVT 0x04
#define PKT_VENDOR 0xff

#define AF_BLUETOOTH 31
#define BTPROTO_HCI 1
#define HCI_CHANNEL_USER 1
#ifndef SOL_HCI
#define SOL_HCI 0
#endif
#define HCIDEVUP _IOW('H', 201, int)
#define HCIDEVDOWN _IOW('H', 202, int)
#define HCIGETDEVINFO _IOR('H', 211, int)

struct vhci_addr { uint16_t family; uint16_t dev; uint16_t channel; };
struct vhci_devinfo {
    uint16_t dev_id;
    char name[8];
    uint8_t bdaddr[6];
    uint32_t flags;
    uint8_t type;
    uint8_t features[8];
    uint32_t pkt_type;
    uint32_t link_policy;
    uint32_t link_mode;
    uint16_t acl_mtu;
    uint16_t acl_pkts;
    uint16_t sco_mtu;
    uint16_t sco_pkts;
    uint32_t stat[24];
};

/* ---------------- AES-128 (encrypt only, for SMP legacy c1) ---------- */
static uint8_t aes_sbox[256];
static int aes_ready = 0;
static uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1b : 0));
        b >>= 1;
    }
    return r;
}
static void aes_init(void) {
    int x, e;
    if (aes_ready) return;
    for (x = 0; x < 256; x++) {
        uint8_t inv = 0, s;
        if (x) {
            uint8_t r = 1, b = (uint8_t)x;
            for (e = 0; e < 254; e++) r = gf_mul(r, b);
            inv = r;
        }
        s = (uint8_t)(inv ^ ((inv << 1) | (inv >> 7)) ^ ((inv << 2) | (inv >> 6)) ^
                      ((inv << 3) | (inv >> 5)) ^ ((inv << 4) | (inv >> 4)) ^ 0x63);
        aes_sbox[x] = s;
    }
    aes_ready = 1;
}

static void aes128_encrypt(const uint8_t key[16], const uint8_t in[16],
                           uint8_t out[16]) {
    uint8_t rk[176], st[16];
    int i, round;
    aes_init();
    memcpy(rk, key, 16);
    for (i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, rk + i - 4, 4);
        if ((i % 16) == 0) {
            uint8_t tmp = t[0];
            t[0] = (uint8_t)(aes_sbox[t[1]] ^ (uint8_t)(1 << ((i / 16) - 1 > 7 ? 0 : 0)));
            /* rcon via table below instead */
            t[0] = aes_sbox[t[1]];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
            {
                static const uint8_t rcon[10] =
                    {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};
                t[0] ^= rcon[i / 16 - 1];
            }
        }
        rk[i] = (uint8_t)(rk[i - 16] ^ t[0]);
        rk[i + 1] = (uint8_t)(rk[i - 15] ^ t[1]);
        rk[i + 2] = (uint8_t)(rk[i - 14] ^ t[2]);
        rk[i + 3] = (uint8_t)(rk[i - 13] ^ t[3]);
    }
    memcpy(st, in, 16);
    for (i = 0; i < 16; i++) st[i] ^= rk[i];
    for (round = 1; round <= 9; round++) {
        uint8_t tmp[16];
        for (i = 0; i < 16; i++) st[i] = aes_sbox[st[i]];
        for (i = 0; i < 16; i++) {
            static const uint8_t shift[16] =
                {0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11};
            tmp[i] = st[shift[i]];
        }
        memcpy(st, tmp, 16);
        for (i = 0; i < 16; i += 4) {
            uint8_t a0 = st[i], a1 = st[i + 1], a2 = st[i + 2], a3 = st[i + 3];
            st[i]     = (uint8_t)(gf_mul(a0, 2) ^ gf_mul(a1, 3) ^ a2 ^ a3);
            st[i + 1] = (uint8_t)(a0 ^ gf_mul(a1, 2) ^ gf_mul(a2, 3) ^ a3);
            st[i + 2] = (uint8_t)(a0 ^ a1 ^ gf_mul(a2, 2) ^ gf_mul(a3, 3));
            st[i + 3] = (uint8_t)(gf_mul(a0, 3) ^ a1 ^ a2 ^ gf_mul(a3, 2));
        }
        for (i = 0; i < 16; i++) st[i] ^= rk[round * 16 + i];
    }
    {
        uint8_t tmp[16];
        for (i = 0; i < 16; i++) st[i] = aes_sbox[st[i]];
        for (i = 0; i < 16; i++) {
            static const uint8_t shift[16] =
                {0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11};
            tmp[i] = st[shift[i]];
        }
        memcpy(st, tmp, 16);
    }
    for (i = 0; i < 16; i++) out[i] = (uint8_t)(st[i] ^ rk[160 + i]);
}

/* SMP legacy confirm c1, computed exactly as NimBLE's ble_sm_alg_c1
 * (ble_sm_alg.c) does it, in wire-order terms: NimBLE stores the pairing
 * PDUs and addresses as transmitted, builds p1 = [iat, rat, preq, pres]
 * and p2 = [ra, ia, 0^32], and its AES wrapper byte-reverses key, input
 * and output. Mirroring that here makes our confirm values verify. */
static void aes128_encrypt_swapped(const uint8_t key[16],
                                   const uint8_t in[16], uint8_t out[16]) {
    uint8_t k[16], p[16];
    int i;
    for (i = 0; i < 16; i++) {
        k[i] = key[15 - i];
        p[i] = in[15 - i];
    }
    aes128_encrypt(k, p, out);
    for (i = 0; i < 8; i++) {
        uint8_t t = out[i];
        out[i] = out[15 - i];
        out[15 - i] = t;
    }
}

static void smp_c1(const uint8_t tk[16], const uint8_t r[16],
                   const uint8_t preq[7], const uint8_t pres[7],
                   uint8_t iat, uint8_t rat,
                   const uint8_t ia[6], const uint8_t ra[6],
                   uint8_t out[16]) {
    uint8_t p1[16], p2[16], x[16];
    int i;
    p1[0] = iat;
    p1[1] = rat;
    memcpy(p1 + 2, preq, 7);
    memcpy(p1 + 9, pres, 7);
    memcpy(p2, ra, 6);
    memcpy(p2 + 6, ia, 6);
    memset(p2 + 12, 0, 4);
    for (i = 0; i < 16; i++) x[i] = (uint8_t)(r[i] ^ p1[i]);
    aes128_encrypt_swapped(tk, x, x);
    for (i = 0; i < 16; i++) x[i] ^= p2[i];
    aes128_encrypt_swapped(tk, x, out);
}

/* ---------------- vhci plumbing ---------------- */
static int vhci_fd[2] = {-1, -1};
static uint8_t ctrl_addr[6] = {0x66, 0x55, 0x44, 0x33, 0x22, 0x11}; /* wire */
static uint8_t fake_tv[6] = {0x77, 0x66, 0x55, 0x44, 0x33, 0x22};   /* wire */
static uint8_t fake_central[6] = {0x55, 0x44, 0x33, 0x22, 0x11, 0xc1};

static int write_all(int fd, const uint8_t *buf, size_t len) {
    while (len) {
        ssize_t w = write(fd, buf, len);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

static void send_event(int fd, uint8_t code, const uint8_t *params, size_t plen) {
    uint8_t frame[300];
    frame[0] = PKT_EVT;
    frame[1] = code;
    frame[2] = (uint8_t)plen;
    memcpy(frame + 3, params, plen);
    (void)write_all(fd, frame, 3 + plen);
}

static void cmd_complete(int fd, uint16_t opcode, const uint8_t *ret,
                         size_t rlen) {
    uint8_t p[280];
    p[0] = 1;
    ble_wr16le(p + 1, opcode);
    p[3] = 0;
    if (rlen) memcpy(p + 4, ret, rlen);
    send_event(fd, 0x0e, p, 4 + rlen);
}

static void cmd_status(int fd, uint16_t opcode, uint8_t status) {
    uint8_t p[4];
    p[0] = status;
    p[1] = 1;
    ble_wr16le(p + 2, opcode);
    send_event(fd, 0x0f, p, 4);
}

static void le_meta(int fd, const uint8_t *sub, size_t len) {
    send_event(fd, 0x3e, sub, len);
}

static void send_acl(int fd, uint16_t handle, const uint8_t *l2cap, size_t len) {
    uint8_t frame[300];
    frame[0] = PKT_ACL;
    ble_wr16le(frame + 1, (uint16_t)(handle | 0x2000)); /* PB=10 first+flush */
    ble_wr16le(frame + 3, (uint16_t)len);
    memcpy(frame + 5, l2cap, len);
    (void)write_all(fd, frame, 5 + len);
}

static void send_att(int fd, uint16_t handle, const uint8_t *att, size_t len) {
    uint8_t l2[300];
    ble_wr16le(l2, (uint16_t)len);
    ble_wr16le(l2 + 2, 0x0004); /* ATT CID */
    memcpy(l2 + 4, att, len);
    send_acl(fd, handle, l2, 4 + len);
}

static void send_smp(int fd, uint16_t handle, const uint8_t *smp, size_t len) {
    uint8_t l2[300];
    ble_wr16le(l2, (uint16_t)len);
    ble_wr16le(l2 + 2, 0x0006); /* SMP CID */
    memcpy(l2 + 4, smp, len);
    send_acl(fd, handle, l2, 4 + len);
}

/* ---------------- virtual device state ---------------- */
static uint16_t central_conn = 0x0040;   /* codex_ble is central (master) */
static uint16_t periph_conn = 0x0041;    /* codex_ble is peripheral (slave) */
static int scan_armed_report = 0;
static int adv_seen = 0;
static int att_step = 0;
static uint16_t hid_svc_start, hid_svc_end, kb_val_handle, kb_cccd_handle;
static uint16_t map_val_handle;
static uint8_t battery_level = 100;

/* Key distribution, sent a little after the encryption change so the
 * host SMP state machine has settled into its distribute phase. */
static int dist_tick_central = -1, dist_tick_periph = -1;

static void send_key_distribution(int fd, uint16_t handle,
                                  const uint8_t peer_addr[6]) {
    uint8_t ltk_msg[17], mid_msg[11], irk_msg[17], ida_msg[8];
    int i;
    ltk_msg[0] = 0x06;
    for (i = 0; i < 16; i++) ltk_msg[1 + i] = (uint8_t)(0xa0 + i);
    send_smp(fd, handle, ltk_msg, 17);
    mid_msg[0] = 0x07;
    ble_wr16le(mid_msg + 1, 0x1234);
    for (i = 0; i < 8; i++) mid_msg[3 + i] = (uint8_t)(0x11 + i);
    send_smp(fd, handle, mid_msg, 11);
    irk_msg[0] = 0x08;
    for (i = 0; i < 16; i++) irk_msg[1 + i] = (uint8_t)(0xb0 + i);
    send_smp(fd, handle, irk_msg, 17);
    ida_msg[0] = 0x09;
    ida_msg[1] = 1;
    memcpy(ida_msg + 2, peer_addr, 6);
    send_smp(fd, handle, ida_msg, 8);
}

/* SMP (peripheral side, we are responder/central-initiator varies) */
static uint8_t smp_preq[7], smp_pres[7], smp_mrand[16], smp_srand[16];
static int hogp_pair_state = 0; /* 0 idle, 1 req sent, 2 conf sent */

static void inject_conn_complete(int fd, uint16_t handle, uint8_t role,
                                 const uint8_t peer[6], uint8_t peer_type) {
    uint8_t sub[20];
    sub[0] = 0x01; /* LE Connection Complete */
    sub[1] = 0;
    ble_wr16le(sub + 2, handle);
    sub[4] = role;
    sub[5] = peer_type;
    memcpy(sub + 6, peer, 6);
    ble_wr16le(sub + 12, 0x0018);
    ble_wr16le(sub + 14, 0);
    ble_wr16le(sub + 16, 0x0048);
    sub[18] = 0;
    le_meta(fd, sub, 19);
}

static void inject_adv_report(int fd) {
    /* LE Advertising Report: VHCI-TV with 0x1812 in UUID list */
    static const uint8_t ad[] = {
        0x02, 0x01, 0x06,
        0x08, 0x09, 'V', 'H', 'C', 'I', '-', 'T', 'V',
        0x03, 0x03, 0x12, 0x18
    };
    uint8_t sub[64];
    size_t o = 0;
    sub[o++] = 0x02; /* subevent: LE Advertising Report */
    sub[o++] = 1;    /* num reports */
    sub[o++] = 0x00; /* connectable undirected */
    sub[o++] = 0x01; /* random address */
    memcpy(sub + o, fake_tv, 6); o += 6;
    sub[o++] = (uint8_t)sizeof(ad);
    memcpy(sub + o, ad, sizeof(ad)); o += sizeof(ad);
    sub[o++] = (uint8_t)-42; /* RSSI */
    le_meta(fd, sub, o);
}

static void inject_enc_change(int fd, uint16_t handle) {
    uint8_t p[4];
    p[0] = 0;
    ble_wr16le(p + 1, handle);
    p[3] = 1;
    send_event(fd, 0x08, p, 4);
}

/* ---- ATT server for the fake Battery peripheral (central_conn) ---- */
static void att_server(int fd, const uint8_t *att, size_t len) {
    uint8_t rsp[64];
    size_t rlen = 0;
    switch (att[0]) {
    case 0x02: /* Exchange MTU */
        rsp[0] = 0x03;
        ble_wr16le(rsp + 1, 256);
        rlen = 3;
        break;
    case 0x10: { /* Read By Group Type */
        uint16_t start = ble_rd16le(att + 1);
        if (start > 1) {
            rsp[0] = 0x01; rsp[1] = 0x10; ble_wr16le(rsp + 2, start);
            rsp[4] = 0x0a; rlen = 5;
        } else {
            rsp[0] = 0x11; rsp[1] = 6;
            ble_wr16le(rsp + 2, 1); ble_wr16le(rsp + 4, 4);
            rsp[6] = 0x0f; rsp[7] = 0x18; /* 0x180f */
            rlen = 8;
        }
        break;
    }
    case 0x08: { /* Read By Type */
        uint16_t start = ble_rd16le(att + 1);
        uint16_t uuid = len >= 7 ? ble_rd16le(att + 5) : 0;
        if (uuid == 0x2803 && start <= 2) {
            rsp[0] = 0x09; rsp[1] = 7;
            ble_wr16le(rsp + 2, 2); rsp[4] = 0x12; /* read|notify */
            ble_wr16le(rsp + 5, 3); rsp[7] = 0x19; rsp[8] = 0x2a;
            rlen = 9;
        } else if (uuid == 0x2803) {
            rsp[0] = 0x01; rsp[1] = 0x08; ble_wr16le(rsp + 2, start);
            rsp[4] = 0x0a; rlen = 5; /* attribute not found: discovery ends */
        } else if (uuid == 0x2a19 && start <= 3) {
            rsp[0] = 0x09; rsp[1] = 2;
            ble_wr16le(rsp + 2, 3); rsp[4] = battery_level;
            rlen = 5;
        } else {
            rsp[0] = 0x01; rsp[1] = 0x08; ble_wr16le(rsp + 2, start);
            rsp[4] = 0x0a; rlen = 5;
        }
        break;
    }
    case 0x04: /* Find Information */
        rsp[0] = 0x05; rsp[1] = 1;
        ble_wr16le(rsp + 2, 4); rsp[4] = 0x02; rsp[5] = 0x29; /* CCCD */
        rlen = 6;
        break;
    case 0x0a: case 0x0c: { /* Read / Read Blob */
        uint16_t h = ble_rd16le(att + 1);
        rsp[0] = 0x0b;
        if (h == 3) { rsp[1] = battery_level; rlen = 2; }
        else if (h == 1) { rsp[1] = 0x0f; rsp[2] = 0x18; rlen = 3; }
        else { rsp[0] = 0x01; rsp[1] = (uint8_t)att[0]; ble_wr16le(rsp + 2, h); rsp[4] = 0x0a; rlen = 5; }
        break;
    }
    case 0x12: { /* Write Request */
        uint16_t h = ble_rd16le(att + 1);
        if (h == 3 && len >= 4) battery_level = att[3];
        rsp[0] = 0x13; rlen = 1;
        break;
    }
    case 0x52: /* Write Command: no response */
        if (ble_rd16le(att + 1) == 3 && len >= 4) battery_level = att[3];
        return;
    default:
        rsp[0] = 0x01; rsp[1] = att[0];
        ble_wr16le(rsp + 2, len >= 3 ? ble_rd16le(att + 1) : 1);
        rsp[4] = 0x06; rlen = 5;
        break;
    }
    send_att(fd, central_conn, rsp, rlen);
}

/* ---- ATT central script against codex_ble's HOGP server ---- */
static void att_central_send_next(int fd) {
    uint8_t att[32];
    size_t n = 0;
    switch (att_step) {
    case 0: /* Exchange MTU (the report map needs more than 23 bytes) */
        att[0] = 0x02; ble_wr16le(att + 1, 256); n = 3;
        break;
    case 1: /* discover primary service 0x1812 */
        att[0] = 0x10; ble_wr16le(att + 1, 1); ble_wr16le(att + 3, 0xffff);
        att[5] = 0x00; att[6] = 0x28; n = 7;
        break;
    case 2: /* enumerate characteristics in HID service */
        att[0] = 0x08; ble_wr16le(att + 1, hid_svc_start);
        ble_wr16le(att + 3, hid_svc_end); att[5] = 0x03; att[6] = 0x28; n = 7;
        break;
    case 3: /* read the report map by handle (Read By Type caps at 19) */
        att[0] = 0x0a; ble_wr16le(att + 1, map_val_handle); n = 3;
        break;
    case 4: /* find CCCD after keyboard report value */
        att[0] = 0x04; ble_wr16le(att + 1, (uint16_t)(kb_val_handle + 1));
        ble_wr16le(att + 3, (uint16_t)(kb_val_handle + 4)); n = 5;
        break;
    case 5: /* subscribe to keyboard report */
        att[0] = 0x12; ble_wr16le(att + 1, kb_cccd_handle);
        att[3] = 0x01; att[4] = 0x00; n = 5;
        break;
    default:
        return;
    }
    send_att(fd, periph_conn, att, n);
    att_step++;
}

static void att_central_on_response(int fd, const uint8_t *att, size_t len) {
    if (att_step == 2 && att[0] == 0x11 && len >= 8) {
        /* Read By Group Type response: find 0x1812 */
        size_t item = att[1];
        size_t off;
        for (off = 2; off + item <= len; off += item) {
            uint16_t uuid = ble_rd16le(att + off + 4);
            if (uuid == 0x1812) {
                hid_svc_start = ble_rd16le(att + off);
                hid_svc_end = ble_rd16le(att + off + 2);
            }
        }
    }
    if (att_step == 3 && att[0] == 0x09 && len >= 3) {
        /* Read By Type (0x2803): entries [handle][props][val][uuid] */
        size_t item = att[1];
        size_t off;
        for (off = 2; off + item <= len; off += item) {
            uint16_t uuid = ble_rd16le(att + off + 5);
            if (uuid == 0x2a4d && kb_val_handle == 0)
                kb_val_handle = ble_rd16le(att + off + 3);
            if (uuid == 0x2a4b)
                map_val_handle = ble_rd16le(att + off + 3);
        }
    }
    if (att_step == 4) {
        if (att[0] == 0x0b && len >= 3) {
            /* report map value from Read: verify the HID signature */
            if (len >= 4 && att[1] == 0x05 && att[2] == 0x01)
                printf("RESULT hogp_report_map=OK\n");
            else
                printf("RESULT hogp_report_map=BAD\n");
            fflush(stdout);
        }
        if (att[0] == 0x01) {
            printf("RESULT hogp_report_map=ERR%u\n", att[4]);
            fflush(stdout);
        }
    }
    if (att_step == 5 && att[0] == 0x05) {
        size_t item = 4;
        size_t off;
        for (off = 2; off + item <= len; off += item) {
            if (ble_rd16le(att + off + 2) == 0x2902)
                kb_cccd_handle = ble_rd16le(att + off);
        }
    }
    if (att_step == 6 && att[0] == 0x13) { /* write response: subscribed */
        printf("RESULT hogp_subscribed=OK\n");
        fflush(stdout);
        att_step = 7;
        return;
    }
    if (att_step >= 90) return; /* SMP flow drives itself */
    if (att[0] == 0x01 && att_step != 4) {
        printf("RESULT att_error step=%d code=%u\n", att_step - 1, att[4]);
        fflush(stdout);
    }
    att_central_send_next(fd);
}

/* SMP handling on the peripheral connection (we initiated pairing). */
static void smp_periph(int fd, const uint8_t *smp, size_t len) {
    if (smp[0] == 0x02 && att_step == 90) { /* Pairing Response */
        uint8_t tk[16] = {0};
        uint8_t conf[16];
        int i;
        memcpy(smp_pres, smp, 7);
        for (i = 0; i < 16; i++) smp_mrand[i] = (uint8_t)(0x40 + i);
        smp_c1(tk, smp_mrand, smp_preq, smp_pres, 1, 0,
               fake_central, ctrl_addr, conf);
        {
            uint8_t msg[17];
            msg[0] = 0x03;
            memcpy(msg + 1, conf, 16);
            send_smp(fd, periph_conn, msg, 17);
        }
        hogp_pair_state = 2;
        att_step = 91;
        return;
    }
    if (smp[0] == 0x03 && att_step == 91) { /* their Confirm: reply Random */
        uint8_t msg[17];
        msg[0] = 0x04;
        memcpy(msg + 1, smp_mrand, 16);
        send_smp(fd, periph_conn, msg, 17);
        att_step = 92;
        return;
    }
    if (smp[0] == 0x04 && att_step == 92) { /* their Random: ask the
        * controller-side LTK question (STK: ediv=0, rand=0), like a real
        * peripheral controller receiving LL_ENC_REQ. NimBLE answers with
        * HCI LE LTK Request Reply, handled in handle_command (0x201a),
        * which turns encryption on. */
        memcpy(smp_srand, smp + 1, 16);
        /* The virtual controller turns encryption on with the STK
         * (a real one answers the LTK question from its link layer;
         * at this level the observable is the Encryption Change). */
        inject_enc_change(fd, periph_conn);
        dist_tick_periph = 0; /* fd loop distributes shortly */
        printf("RESULT hogp_pairing=OK\n");
        fflush(stdout);
        att_step = 0; /* MTU first, then GATT discovery */
        att_central_send_next(fd);
        return;
    }
    if (smp[0] == 0x05) { /* Pairing Failed */
        printf("RESULT hogp_pairing=FAIL%u\n", len > 1 ? smp[1] : 0);
        fflush(stdout);
    }
    /* key distribution (0x06-0x0a) needs no reply */
}

/* SMP on the central connection: codex_ble initiates (for /pair). We are
 * the responder; answer with legacy Just Works and start encryption. */
static uint8_t pair_preq[7], pair_pres[7], pair_crand[16], pair_srand[16];
static int pair_state = 0;
static void smp_central(int fd, const uint8_t *smp, size_t len) {
    if (smp[0] == 0x01) { /* Pairing Request */
        uint8_t pres[7] = {0x02, 0x03, 0x00, 0x01, 16, 0x03, 0x03};
        memcpy(pair_preq, smp, 7);
        memcpy(pair_pres, pres, 7);
        send_smp(fd, central_conn, pres, 7);
        pair_state = 1;
        return;
    }
    if (smp[0] == 0x03 && pair_state == 1) { /* their Confirm */
        uint8_t tk[16] = {0};
        uint8_t conf[16];
        int i;
        memcpy(pair_crand, smp + 1, 0); /* placeholder */
        for (i = 0; i < 16; i++) pair_srand[i] = (uint8_t)(0x70 + i);
        /* responder confirm uses responder random (srand) */
        smp_c1(tk, pair_srand, pair_preq, pair_pres, 0, 1,
               ctrl_addr, fake_tv, conf);
        {
            uint8_t msg[17];
            msg[0] = 0x03;
            memcpy(msg + 1, conf, 16);
            send_smp(fd, central_conn, msg, 17);
        }
        pair_state = 2;
        return;
    }
    if (smp[0] == 0x04 && pair_state == 2) { /* their Random (crand) */
        uint8_t msg[17];
        memcpy(pair_crand, smp + 1, 16);
        msg[0] = 0x04;
        memcpy(msg + 1, pair_srand, 16);
        send_smp(fd, central_conn, msg, 17);
        pair_state = 3;
        return;
    }
    if (smp[0] == 0x05) {
        printf("RESULT pair_smp=FAIL%u\n", len > 1 ? smp[1] : 0);
        fflush(stdout);
    }
}

/* ---------------- HCI command handling ---------------- */
static void handle_command(int fd, int idx, const uint8_t *pkt, size_t len) {
    uint16_t opcode = ble_rd16le(pkt);
    const uint8_t *par = pkt + 3;
    uint8_t plen = pkt[2];
    (void)idx;
    switch (opcode) {
    case 0x0c03: /* Reset */
        cmd_complete(fd, opcode, NULL, 0);
        break;
    case 0x1001: { /* Read Local Version */
        static const uint8_t v[8] = {0x0b, 0, 0, 0x0b, 0xff, 0xff, 0, 0};
        cmd_complete(fd, opcode, v, 8);
        break;
    }
    case 0x1009: /* Read BD_ADDR */
        cmd_complete(fd, opcode, ctrl_addr, 6);
        break;
    case 0x1005: { /* Read Buffer Size */
        static const uint8_t v[7] = {0xff, 0x03, 64, 8, 0, 8, 0};
        cmd_complete(fd, opcode, v, 7);
        break;
    }
    case 0x2002: { /* LE Read Buffer Size */
        static const uint8_t v[3] = {251, 0, 8};
        cmd_complete(fd, opcode, v, 3);
        break;
    }
    case 0x2003: { /* LE Read Local Supported Features */
        static const uint8_t v[8] = {1, 0, 0, 0, 0, 0, 0, 0};
        cmd_complete(fd, opcode, v, 8);
        break;
    }
    case 0x1002: { /* Read Local Supported Commands: 64 octets */
        static const uint8_t v[64] = {0};
        cmd_complete(fd, opcode, v, 64);
        break;
    }
    case 0x1003: { /* Read Local Supported Features */
        static const uint8_t v[8] = {0xff, 0xbf, 0x8d, 0xfe, 0xd8, 0x3d, 0xfb, 0xff};
        cmd_complete(fd, opcode, v, 8);
        break;
    }
    case 0x200f: { uint8_t v = 16; cmd_complete(fd, opcode, &v, 1); break; }
    case 0x201c: { uint8_t v = 8; cmd_complete(fd, opcode, &v, 1); break; }
    case 0x202f: { /* LE Read Max Data Length */
        static const uint8_t v[8] = {251, 0, 251, 0, 0, 0, 0, 0};
        cmd_complete(fd, opcode, v, 8);
        break;
    }
    case 0x200d: { /* LE Create Connection */
        uint8_t peer_type = plen > 5 ? par[5] : 1;
        uint8_t peer[6];
        cmd_status(fd, opcode, 0);
        if (plen >= 12) memcpy(peer, par + 6, 6);
        else memcpy(peer, fake_tv, 6);
        inject_conn_complete(fd, central_conn, 0, peer, peer_type);
        break;
    }
    case 0x200e: /* LE Create Connection Cancel */
        cmd_complete(fd, opcode, NULL, 0);
        break;
    case 0x0406: { /* Disconnect */
        uint16_t h = plen >= 2 ? ble_rd16le(par) : central_conn;
        uint8_t p[4];
        cmd_complete(fd, opcode, NULL, 0);
        p[0] = 0;
        ble_wr16le(p + 1, h);
        p[3] = 0x16;
        send_event(fd, 0x05, p, 4);
        break;
    }
    case 0x200c: /* LE Set Scan Enable */
        cmd_complete(fd, opcode, NULL, 0);
        if (plen >= 1 && par[0] == 1) scan_armed_report = 1;
        break;
    case 0x200a: /* LE Set Advertising Enable */
        cmd_complete(fd, opcode, NULL, 0);
        if (plen >= 1 && par[0] == 1 && !adv_seen) {
            adv_seen = 1;
            /* a central connects to the HOGP peripheral */
            inject_conn_complete(fd, periph_conn, 1, fake_central, 1);
            att_step = 0;
            hogp_pair_state = 0;
            /* pair first (legacy Just Works), then the ATT script */
            {
                uint8_t smp[7] = {0x01, 0x03, 0x00, 0x01, 16, 0x03, 0x03};
                memcpy(smp_preq, smp, 7);
                send_smp(fd, periph_conn, smp, 7);
                att_step = 90;
            }
        }
        if (plen >= 1 && par[0] == 0) adv_seen = 0;
        break;
    case 0x2019: { /* LE Start Encryption (central role) */
        uint16_t h = plen >= 2 ? ble_rd16le(par) : central_conn;
        cmd_status(fd, opcode, 0);
        inject_enc_change(fd, h);
        if (h == central_conn) dist_tick_central = 0;
        printf("RESULT pair_encryption=OK\n");
        fflush(stdout);
        break;
    }
    case 0x201a: { /* LE Long Term Key Request Reply (peripheral role):
                    * the controller now turns encryption on. */
        uint16_t h = plen >= 2 ? ble_rd16le(par) : periph_conn;
        cmd_complete(fd, opcode, NULL, 0);
        inject_enc_change(fd, h);
        if (h == periph_conn) dist_tick_periph = 0;
        break;
    }
    case 0x201b: /* LE Long Term Key Request Negative Reply */
        cmd_complete(fd, opcode, NULL, 0);
        break;
    case 0x0c58: { /* Read Default Erroneous Data Reporting: 1 byte */
        uint8_t v = 0;
        cmd_complete(fd, opcode, &v, 1);
        break;
    }
    case 0x1004: { /* Read Local Extended Features: page, max, features */
        static const uint8_t v[10] = {0};
        cmd_complete(fd, opcode, v, 10);
        break;
    }
    case 0x0c23: { /* Read Default Link Policy Settings: status + 3 */
        static const uint8_t v[3] = {0};
        cmd_complete(fd, opcode, v, 3);
        break;
    }
    case 0x0c14: { /* Read Local Name: 248 bytes */
        uint8_t v[248];
        memset(v, 0, sizeof(v));
        memcpy(v, "vhci-peer", 9);
        cmd_complete(fd, opcode, v, sizeof(v));
        break;
    }
    default: {
        /* Plausible zero parameters for anything else; the strictly
         * length-checked kernel init commands are special-cased above,
         * and NimBLE only strictly parses its own special cases. */
        static const uint8_t zeros[8] = {0};
        cmd_complete(fd, opcode, zeros, sizeof(zeros));
        break;
    }
    }
}

static void handle_acl(int fd, const uint8_t *pkt, size_t len) {
    uint16_t hf = ble_rd16le(pkt);
    uint16_t handle = (uint16_t)(hf & 0x0fff);
    uint16_t dlen = ble_rd16le(pkt + 2);
    const uint8_t *l2 = pkt + 4;
    uint16_t cid;
    if (4 + dlen > len) return;
    if (dlen < 4) return;
    cid = ble_rd16le(l2 + 2);
    if (cid == 0x0004) {
        const uint8_t *att = l2 + 4;
        size_t alen = (size_t)(ble_rd16le(l2)) ;
        if (alen > dlen - 4) alen = dlen - 4;
        if (handle == periph_conn) {
            if (att[0] == 0x1b) { /* Handle Value Notification */
                uint16_t h = ble_rd16le(att + 1);
                int ok = 0;
                if (h == kb_val_handle && alen >= 6 && att[5] == 0x28) ok = 1;
                printf("RESULT hogp_notify=%s\n", ok ? "OK" : "SEEN");
                fflush(stdout);
            } else {
                att_central_on_response(fd, att, alen);
            }
        } else {
            att_server(fd, att, alen);
        }
    } else if (cid == 0x0006) {
        const uint8_t *smp = l2 + 4;
        size_t slen = ble_rd16le(l2);
        if (slen > dlen - 4) slen = dlen - 4;
        if (handle == periph_conn) smp_periph(fd, smp, slen);
        else smp_central(fd, smp, slen);
    }
    /* L2CAP signalling (0x0001) and anything else: ignore */
}

/* ---------------- controller creation ---------------- */
static int vhci_create(int which) {
    int fd = open("/dev/vhci", O_RDWR);
    uint8_t create[2] = {PKT_VENDOR, 0x00};
    if (fd < 0) return -1;
    if (write_all(fd, create, 2) != 0) { close(fd); return -1; }
    vhci_fd[which] = fd;
    return fd;
}

static void bring_up_hci0(void) {
    int s = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
    struct vhci_addr a;
    struct vhci_devinfo di;
    if (s < 0) { printf("RESULT hci0_up=FAIL socket\n"); fflush(stdout); return; }
    memset(&a, 0, sizeof(a));
    a.family = AF_BLUETOOTH;
    a.dev = 0;
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        printf("RESULT hci0_up=FAIL bind\n"); fflush(stdout); close(s); return;
    }
    /* The kernel auto-powers vhci controllers at registration; the ioctl
     * is only a nudge. What matters is the HCI_UP flag afterwards. */
    (void)ioctl(s, HCIDEVUP, 0);
    memset(&di, 0, sizeof(di));
    di.dev_id = 0;
    if (ioctl(s, HCIGETDEVINFO, &di) == 0 && (di.flags & 0x1)) {
        printf("RESULT hci0_up=OK\n");
    } else {
        printf("RESULT hci0_up=FAIL flags=%lx\n", (unsigned long)di.flags);
    }
    fflush(stdout);
    close(s);
}

static void bring_down_hci1(void) {
    int s = socket(AF_BLUETOOTH, SOCK_RAW, BTPROTO_HCI);
    struct vhci_addr a;
    if (s < 0) { printf("RESULT hci1_down=FAIL socket\n"); return; }
    memset(&a, 0, sizeof(a));
    a.family = AF_BLUETOOTH;
    a.dev = 1;
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        printf("RESULT hci1_down=FAIL bind errno=%d\n", errno);
    } else if (ioctl(s, HCIDEVDOWN, 1) != 0) {
        printf("RESULT hci1_down=FAIL ioctl errno=%d %s\n", errno, strerror(errno));
    } else {
        struct vhci_devinfo di;
        memset(&di, 0, sizeof(di));
        di.dev_id = 1;
        if (ioctl(s, HCIGETDEVINFO, &di) == 0)
            printf("RESULT hci1_down=OK flags=%lx\n", (unsigned long)di.flags);
        else
            printf("RESULT hci1_down=OK info_errno=%d\n", errno);
    }
    fflush(stdout);
    close(s);
}

static void *fd_loop(void *arg) {
    int idx = (int)(intptr_t)arg;
    int fd = vhci_fd[idx];
    uint8_t buf[4096];
    int scan_tick = 0;
    for (;;) {
        struct pollfd pf;
        ssize_t r;
        pf.fd = fd;
        pf.events = POLLIN;
        if (poll(&pf, 1, 200) < 0 && errno == EINTR) continue;
        if (idx == 1 && dist_tick_central >= 0 && ++dist_tick_central > 3) {
            dist_tick_central = -1;
            send_key_distribution(fd, central_conn, fake_tv);
        }
        if (idx == 1 && dist_tick_periph >= 0 && ++dist_tick_periph > 3) {
            dist_tick_periph = -1;
            send_key_distribution(fd, periph_conn, fake_central);
        }
        if (idx == 1 && scan_armed_report) {
            /* let the scan settle, then report our fake advertiser once */
            if (++scan_tick >= 2) {
                inject_adv_report(fd);
                scan_armed_report = 0;
                scan_tick = 0;
            }
        }
        if (!(pf.revents & POLLIN)) continue;
        r = read(fd, buf, sizeof(buf));
        if (r < 1) continue;
        switch (buf[0]) {
        case PKT_CMD: handle_command(fd, idx, buf + 1, (size_t)r - 1); break;
        case PKT_ACL: {
            /* a real controller frees the ACL buffer at once: hand the
             * credit back, or the host stalls after 8 packets */
            uint16_t h = ble_rd16le(buf + 1) & 0x0fff;
            uint8_t ncp[5];
            handle_acl(fd, buf + 1, (size_t)r - 1);
            ncp[0] = 1;
            ble_wr16le(ncp + 1, h);
            ble_wr16le(ncp + 3, 1);
            send_event(fd, 0x13, ncp, 5);
            break;
        }
        default: break; /* events we injected ourselves never come back */
        }
    }
    return NULL;
}

int main(void) {
    uint8_t buf[4096];
    pthread_t th0, th1;
    /* AES self-test (FIPS-197 vector) so a broken table fails loudly here,
     * not inside the SMP exchange. */
    {
        static const uint8_t k[16] =
            {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
             0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
        static const uint8_t pt[16] =
            {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
             0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
        static const uint8_t ct[16] =
            {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
             0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a};
        uint8_t out[16];
        aes128_encrypt(k, pt, out);
        printf("RESULT aes_selftest=%s\n",
               memcmp(out, ct, 16) == 0 ? "OK" : "FAIL");
        fflush(stdout);
        if (memcmp(out, ct, 16) != 0) return 1;
    }
    if (vhci_create(0) < 0) { printf("RESULT vhci0=FAIL\n"); return 1; }
    {
        ssize_t r = read(vhci_fd[0], buf, sizeof(buf));
        if (r < 4) { printf("RESULT vhci0=FAIL create\n"); return 1; }
        printf("RESULT vhci_hci0=OK\n");
        fflush(stdout);
    }
    /* A responder per controller from here on: the kernel's power-on and
     * power-off ioctls wait for HCI answers, so they must be served while
     * bring_up/bring_down block the main thread. */
    pthread_create(&th0, NULL, fd_loop, (void *)(intptr_t)0);
    bring_up_hci0();
    if (vhci_create(1) < 0) { printf("RESULT vhci1=FAIL\n"); return 1; }
    {
        ssize_t r = read(vhci_fd[1], buf, sizeof(buf));
        if (r < 4) { printf("RESULT vhci1=FAIL create\n"); return 1; }
        printf("RESULT vhci_hci1=OK\n");
        fflush(stdout);
    }
    pthread_create(&th1, NULL, fd_loop, (void *)(intptr_t)1);
    /* The kernel stack auto-powers vhci controllers; hand hci1 to
     * codex_ble the same way the hub does (hciconfig hci1 down), so its
     * HCI_CHANNEL_USER bind succeeds. */
    bring_down_hci1();
    printf("PEER_READY\n");
    fflush(stdout);
    pthread_join(th0, NULL);
    pthread_join(th1, NULL);
    return 0;
}
