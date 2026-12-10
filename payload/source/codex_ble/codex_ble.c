/* codex_ble - BLE daemon for the USB dongle on hci1 (W7, Path B).
 *
 * Apache Mynewt NimBLE (host-only, Apache-2.0) over the Linux socket
 * transport, which binds hci1 with HCI_CHANNEL_USER: the kernel then hides
 * hci1 from bluetoothd 4.101 and hal (mgmt_index_removed), so hci0 (the
 * built-in CSR8811, hal's classic Bluetooth) is never touched. This file
 * never opens any controller other than the configured HCI index
 * (default 1) and never touches hci0.
 *
 * Loopback HTTP on 127.0.0.1:8098 (plugin-service owns 8097):
 *   GET  /status                 hci1 bound state, bonds, HOGP, last error
 *   GET  /scan?secs=N&active=0|1 bounded discovery (N capped at 10)
 *   POST /pair   {"address":"AA:..","addrType":0|1}  connect + LE SC bond
 *   POST /unpair {"address":"AA:..","addrType":0|1}  drop bond + disconnect
 *   GET  /bonds                  bonded peers (key material never leaves)
 *   POST /hogp/start|stop        advertise as BLE HID keyboard/remote
 *   POST /hogp/key {"key":"Select","modifiers":0}    one HOGP key press
 *   POST /gatt/connect|disconnect
 *   GET  /gatt/services?conn=N   discovered services/characteristics
 *   POST /gatt/read|write|subscribe {"conn":N,"handle":H,"value":"hex"}
 *   POST /cmd {"device":"..","command":".."}  engine transport-64 ingress;
 *        replies at once (<500 ms) and runs the action on the BLE task.
 *
 * Bonds persist only in /data/codex/ble/bonds.tsv (0600) via ble_bonds.c.
 * All NimBLE host calls run on the NimBLE host task: HTTP handlers post
 * jobs to the default event queue and wait on a condition variable.
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ioctl.h>

#include "nimble/nimble_port.h"
#include "nimble/nimble_npl.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "ble_be.h"
#include "ble_bonds.h"

#define BLE_DAEMON_PORT 8098
#define MAX_SCAN_RESULTS 32
#define MAX_CONNS 3
#define MAX_SVCS 16
#define MAX_CHRS 32

void ble_hci_sock_set_device(int dev);

static int opt_hci_dev = 1;
static int opt_port = BLE_DAEMON_PORT;
static char opt_bonds_path[256] = "/data/codex/ble/bonds.tsv";
static uint8_t own_addr_type;
static volatile int host_synced = 0;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char last_error[160] = "";
static struct ble_bond_store bond_store;

/* ---------------- scan results ---------------- */
struct scan_entry {
    ble_addr_t addr;
    int8_t rssi;
    char name[32];
    uint16_t uuids[8];
    size_t uuid_count;
    uint8_t event_type;
};
static struct scan_entry scan_results[MAX_SCAN_RESULTS];
static size_t scan_count;
static int scanning = 0;

/* ---------------- connections / GATT client cache ---------------- */
struct conn_state {
    uint16_t handle;
    ble_addr_t peer;
    int encrypted;
    int bonded;
};
static struct conn_state conns[MAX_CONNS];

struct svc_entry { uint16_t start, end; ble_uuid_any_t uuid; };
struct chr_entry { uint16_t svc_start, def_handle, val_handle; ble_uuid_any_t uuid; uint8_t props; };
static struct svc_entry gatt_svcs[MAX_SVCS];
static size_t gatt_svc_count;
static struct chr_entry gatt_chrs[MAX_CHRS];
static size_t gatt_chr_count;
static uint16_t gatt_conn = BLE_HS_CONN_HANDLE_NONE;
static char last_read_hex[512] = "";
static char last_notify_hex[512] = "";
/* GATT client completion (host task callbacks -> HTTP waiters). */
static pthread_cond_t gatt_cond = PTHREAD_COND_INITIALIZER;
static int svc_done = 0, chr_done = 0, read_done = 0, read_rc = 0;

static void gatt_wait(int *flag, int wait_ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += wait_ms / 1000;
    ts.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
    pthread_mutex_lock(&lock);
    while (!*flag) {
        if (pthread_cond_timedwait(&gatt_cond, &lock, &ts) != 0) break;
    }
    pthread_mutex_unlock(&lock);
}

static void gatt_mark(int *flag) {
    pthread_mutex_lock(&lock);
    *flag = 1;
    pthread_cond_signal(&gatt_cond);
    pthread_mutex_unlock(&lock);
}

/* ---------------- HOGP (HID over GATT) ---------------- */
static uint16_t hid_kb_val_handle, hid_cons_val_handle;
static int hogp_advertising = 0;
static uint16_t hogp_conn = BLE_HS_CONN_HANDLE_NONE;
static uint8_t kb_report[8];
static uint8_t cons_report[2];

static const uint8_t hid_report_map[] = {
    0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01, 0x95, 0x05,
    0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05,
    0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65,
    0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
    0xc0, 0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85,
    0x02, 0x15, 0x00, 0x26, 0xff, 0x03, 0x19, 0x00,
    0x2a, 0xff, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81,
    0x00, 0xc0
};
static const uint8_t hid_info[4] = {0x11, 0x01, 0x00, 0x02};
static const uint8_t hid_kb_ref[2] = {0x01, 0x01};   /* id 1, input */
static const uint8_t hid_cons_ref[2] = {0x02, 0x01}; /* id 2, input */
static uint8_t hid_ctrl_point = 0;

static int hid_access(uint16_t conn, uint16_t attr,
                      struct ble_gatt_access_ctxt *ctxt, void *arg) {
    const char *which = arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        const void *data = hid_info;
        uint16_t len = sizeof(hid_info);
        if (which && !strcmp(which, "map")) { data = hid_report_map; len = sizeof(hid_report_map); }
        if (which && !strcmp(which, "kb")) { data = kb_report; len = sizeof(kb_report); }
        if (which && !strcmp(which, "cons")) { data = cons_report; len = sizeof(cons_report); }
        return os_mbuf_append(ctxt->om, data, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t buf[8];
        uint16_t n = OS_MBUF_PKTLEN(ctxt->om);
        if (n > sizeof(buf)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        ble_hs_mbuf_to_flat(ctxt->om, buf, n, &n);
        if (which && !strcmp(which, "ctrl") && n >= 1) hid_ctrl_point = buf[0];
        if (which && !strcmp(which, "kb") && n == sizeof(kb_report)) memcpy(kb_report, buf, n);
        if (which && !strcmp(which, "cons") && n == sizeof(cons_report)) memcpy(cons_report, buf, n);
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_DSC) {
        const uint8_t *ref = (which && !strcmp(which, "cons")) ? hid_cons_ref : hid_kb_ref;
        return os_mbuf_append(ctxt->om, ref, 2) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def hogp_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x1812),
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4a),
                .access_cb = hid_access, .arg = (void *)"info",
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4b),
                .access_cb = hid_access, .arg = (void *)"map",
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4c),
                .access_cb = hid_access, .arg = (void *)"ctrl",
                .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC,
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4d),
                .access_cb = hid_access, .arg = (void *)"kb",
                .val_handle = &hid_kb_val_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_NOTIFY,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(0x2908),
                      .att_flags = BLE_GATT_CHR_F_READ,
                      .access_cb = hid_access, .arg = (void *)"kb" },
                    { 0 }
                },
            },
            {
                .uuid = BLE_UUID16_DECLARE(0x2a4d),
                .access_cb = hid_access, .arg = (void *)"cons",
                .val_handle = &hid_cons_val_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_NOTIFY,
                .descriptors = (struct ble_gatt_dsc_def[]) {
                    { .uuid = BLE_UUID16_DECLARE(0x2908),
                      .att_flags = BLE_GATT_CHR_F_READ,
                      .access_cb = hid_access, .arg = (void *)"cons" },
                    { 0 }
                },
            },
            { 0 }
        },
    },
    { 0 }
};

/* ---------------- NimBLE store glue (bonds.tsv) ---------------- */
static void bond_from_value(const struct ble_store_value_sec *v,
                            struct ble_bond *b) {
    memset(b, 0, sizeof(*b));
    memcpy(b->peer_addr, v->peer_addr.val, 6);
    b->addr_type = v->peer_addr.type;
    b->key_size = v->key_size;
    b->ediv = v->ediv;
    b->rand_num = v->rand_num;
    memcpy(b->ltk, v->ltk, 16); b->ltk_present = v->ltk_present;
    memcpy(b->irk, v->irk, 16); b->irk_present = v->irk_present;
    memcpy(b->csrk, v->csrk, 16); b->csrk_present = v->csrk_present;
    b->authenticated = v->authenticated;
    b->sc = v->sc;
}

static void value_from_bond(const struct ble_bond *b,
                            struct ble_store_value_sec *v) {
    memset(v, 0, sizeof(*v));
    memcpy(v->peer_addr.val, b->peer_addr, 6);
    v->peer_addr.type = b->addr_type;
    v->key_size = b->key_size;
    v->ediv = b->ediv;
    v->rand_num = b->rand_num;
    memcpy(v->ltk, b->ltk, 16); v->ltk_present = b->ltk_present;
    memcpy(v->irk, b->irk, 16); v->irk_present = b->irk_present;
    memcpy(v->csrk, b->csrk, 16); v->csrk_present = b->csrk_present;
    v->authenticated = b->authenticated;
    v->sc = b->sc;
}

/* CCCDs live in RAM only (re-subscribe after reconnect), max 16. */
static struct ble_store_value_cccd cccd_ram[16];
static size_t cccd_ram_count;

static int store_read_cb(int obj_type, const union ble_store_key *key,
                         union ble_store_value *value) {
    if (obj_type == BLE_STORE_OBJ_TYPE_CCCD) {
        size_t i;
        int skipped = 0;
        for (i = 0; i < cccd_ram_count; i++) {
            struct ble_store_value_cccd *c = &cccd_ram[i];
            if (ble_addr_cmp(&key->cccd.peer_addr, BLE_ADDR_ANY) != 0 &&
                ble_addr_cmp(&c->peer_addr, &key->cccd.peer_addr) != 0)
                continue;
            if (key->cccd.chr_val_handle != 0 &&
                c->chr_val_handle != key->cccd.chr_val_handle)
                continue;
            if (skipped++ < key->cccd.idx) continue;
            value->cccd = *c;
            return 0;
        }
        return BLE_HS_ENOENT;
    }
    if (obj_type == BLE_STORE_OBJ_TYPE_OUR_SEC ||
        obj_type == BLE_STORE_OBJ_TYPE_PEER_SEC) {
        struct ble_bond *b;
        pthread_mutex_lock(&lock);
        b = ble_bonds_find(&bond_store, key->sec.peer_addr.val,
                           key->sec.peer_addr.type);
        if (!b && ble_addr_cmp(&key->sec.peer_addr, BLE_ADDR_ANY) == 0) {
            /* NimBLE asks for "any peer" with idx: serve by position. */
            if (key->sec.idx < bond_store.count)
                b = &bond_store.bonds[key->sec.idx];
        }
        if (b) value_from_bond(b, &value->sec);
        pthread_mutex_unlock(&lock);
        return b ? 0 : BLE_HS_ENOENT;
    }
    return BLE_HS_ENOENT; /* CCCDs stay in RAM via NimBLE defaults */
}

static int store_write_cb(int obj_type, const union ble_store_value *value) {
    if (obj_type == BLE_STORE_OBJ_TYPE_CCCD) {
        size_t i;
        for (i = 0; i < cccd_ram_count; i++) {
            if (ble_addr_cmp(&cccd_ram[i].peer_addr, &value->cccd.peer_addr) == 0 &&
                cccd_ram[i].chr_val_handle == value->cccd.chr_val_handle) {
                cccd_ram[i] = value->cccd;
                return 0;
            }
        }
        if (cccd_ram_count >= 16) return BLE_HS_ESTORE_CAP;
        cccd_ram[cccd_ram_count++] = value->cccd;
        return 0;
    }
    if (obj_type == BLE_STORE_OBJ_TYPE_OUR_SEC ||
        obj_type == BLE_STORE_OBJ_TYPE_PEER_SEC) {
        struct ble_bond b;
        int rc;
        bond_from_value(&value->sec, &b);
        pthread_mutex_lock(&lock);
        rc = ble_bonds_upsert(&bond_store, &b);
        pthread_mutex_unlock(&lock);
        return rc == 0 ? 0 : BLE_HS_ESTORE_CAP;
    }
    return 0;
}

static int store_delete_cb(int obj_type, const union ble_store_key *key) {
    if (obj_type == BLE_STORE_OBJ_TYPE_CCCD) {
        size_t i, w = 0;
        for (i = 0; i < cccd_ram_count; i++) {
            if (ble_addr_cmp(&cccd_ram[i].peer_addr, &key->cccd.peer_addr) == 0 &&
                (key->cccd.chr_val_handle == 0 ||
                 cccd_ram[i].chr_val_handle == key->cccd.chr_val_handle))
                continue;
            cccd_ram[w++] = cccd_ram[i];
        }
        cccd_ram_count = w;
        return 0;
    }
    if (obj_type == BLE_STORE_OBJ_TYPE_OUR_SEC ||
        obj_type == BLE_STORE_OBJ_TYPE_PEER_SEC) {
        int rc;
        pthread_mutex_lock(&lock);
        rc = ble_bonds_delete(&bond_store, key->sec.peer_addr.val,
                              key->sec.peer_addr.type);
        pthread_mutex_unlock(&lock);
        return rc == 1 ? BLE_HS_ENOENT : 0;
    }
    return 0;
}

/* ---------------- host-task job queue ---------------- */
enum job_kind {
    JOB_SCAN, JOB_CONNECT, JOB_SECURITY, JOB_TERMINATE,
    JOB_DISC_SVCS, JOB_DISC_CHRS, JOB_READ, JOB_WRITE, JOB_SUBSCRIBE,
    JOB_HOGP_START, JOB_HOGP_STOP, JOB_HOGP_KEY, JOB_SWITCH2_BURST
};

struct ble_job {
    struct ble_npl_event ev;
    enum job_kind kind;
    ble_addr_t addr;
    int secs;
    int active;
    uint16_t conn;
    uint16_t handle;
    uint8_t data[64];
    size_t data_len;
    int write_rsp;
    char key[32];
    uint8_t rnd_addr[6];
    int burst_ms;
    int rc;
    int done;
    pthread_cond_t cond;
};

static int gap_event_cb(struct ble_gap_event *event, void *arg);

static struct conn_state *conn_by_handle(uint16_t handle) {
    int i;
    for (i = 0; i < MAX_CONNS; i++)
        if (conns[i].handle == handle) return &conns[i];
    return NULL;
}

static void set_error(const char *msg) {
    pthread_mutex_lock(&lock);
    snprintf(last_error, sizeof(last_error), "%s", msg);
    pthread_mutex_unlock(&lock);
}

static void hogp_advertise(void) {
    struct ble_gap_adv_params advp;
    struct ble_hs_adv_fields fields;
    int rc;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)"Melodious BLE";
    fields.name_len = 13;
    fields.name_is_complete = 1;
    fields.appearance = 961; /* generic HID / keyboard */
    fields.appearance_is_present = 1;
    fields.uuids16 = (ble_uuid16_t[]) { BLE_UUID16_INIT(0x1812) };
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) { set_error("hogp: adv set fields failed"); return; }
    memset(&advp, 0, sizeof(advp));
    advp.conn_mode = BLE_GAP_CONN_MODE_UND;
    advp.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(own_addr_type, NULL, BLE_HS_FOREVER, &advp,
                           gap_event_cb, NULL);
    pthread_mutex_lock(&lock);
    hogp_advertising = (rc == 0);
    if (rc != 0) snprintf(last_error, sizeof(last_error), "hogp: adv start rc=%d", rc);
    pthread_mutex_unlock(&lock);
}

static int gap_event_cb(struct ble_gap_event *event, void *arg) {
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        const struct ble_gap_disc_desc *d = &event->disc;
        char name[32] = "";
        size_t i;
        ble_ad_name(d->data, d->length_data, name, sizeof(name));
        pthread_mutex_lock(&lock);
        for (i = 0; i < scan_count; i++) {
            if (ble_addr_cmp(&scan_results[i].addr, &d->addr) == 0) break;
        }
        if (i == scan_count && scan_count < MAX_SCAN_RESULTS) scan_count++;
        if (i < MAX_SCAN_RESULTS) {
            struct scan_entry *e = &scan_results[i];
            e->addr = d->addr;
            e->rssi = d->rssi;
            e->event_type = d->event_type;
            snprintf(e->name, sizeof(e->name), "%s", name);
            e->uuid_count = ble_ad_uuids16(d->data, d->length_data,
                                           e->uuids, 8);
        }
        pthread_mutex_unlock(&lock);
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        pthread_mutex_lock(&lock);
        scanning = 0;
        pthread_mutex_unlock(&lock);
        return 0;
    case BLE_GAP_EVENT_CONNECT: {
        struct conn_state *c;
        pthread_mutex_lock(&lock);
        hogp_advertising = 0;
        pthread_mutex_unlock(&lock);
        if (event->connect.status != 0) return 0;
        pthread_mutex_lock(&lock);
        c = conn_by_handle(event->connect.conn_handle);
        if (!c) {
            int i;
            for (i = 0; i < MAX_CONNS; i++) {
                if (conns[i].handle == BLE_HS_CONN_HANDLE_NONE) { c = &conns[i]; break; }
            }
        }
        if (c) {
            struct ble_gap_conn_desc desc;
            c->handle = event->connect.conn_handle;
            c->encrypted = 0;
            c->bonded = 0;
            if (ble_gap_conn_find(c->handle, &desc) == 0) {
                c->peer = desc.peer_id_addr;
                /* HOGP keys go only to a peripheral-role connection (a
                 * TV that connected to us), never to a GATT central
                 * connection we opened to a peripheral. */
                if (desc.role == BLE_GAP_ROLE_SLAVE &&
                    hogp_conn == BLE_HS_CONN_HANDLE_NONE)
                    hogp_conn = c->handle;
            }
        }
        pthread_mutex_unlock(&lock);
        return 0;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
        struct conn_state *c;
        pthread_mutex_lock(&lock);
        c = conn_by_handle(event->disconnect.conn.conn_handle);
        if (c) c->handle = BLE_HS_CONN_HANDLE_NONE;
        if (hogp_conn == event->disconnect.conn.conn_handle)
            hogp_conn = BLE_HS_CONN_HANDLE_NONE;
        if (gatt_conn == event->disconnect.conn.conn_handle)
            gatt_conn = BLE_HS_CONN_HANDLE_NONE;
        pthread_mutex_unlock(&lock);
        return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        struct conn_state *c;
        pthread_mutex_lock(&lock);
        c = conn_by_handle(event->enc_change.conn_handle);
        if (c && event->enc_change.status == 0) {
            c->encrypted = 1;
            c->bonded = 1;
        }
        pthread_mutex_unlock(&lock);
        return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
        char hex[256];
        uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
        uint8_t buf[120];
        if (len > sizeof(buf)) len = sizeof(buf);
        ble_hs_mbuf_to_flat(event->notify_rx.om, buf, len, &len);
        ble_hex_encode(buf, len, hex);
        pthread_mutex_lock(&lock);
        snprintf(last_notify_hex, sizeof(last_notify_hex), "%s", hex);
        pthread_mutex_unlock(&lock);
        return 0;
    }
    case BLE_GAP_EVENT_SUBSCRIBE:
    default:
        return 0;
    }
}

/* ---- GATT client discovery callbacks (host task) ---- */
static int svc_cb(uint16_t conn, const struct ble_gatt_error *err,
                  const struct ble_gatt_svc *svc, void *arg) {
    (void)arg;
    if (err->status == BLE_HS_EDONE) { gatt_mark(&svc_done); return 0; }
    if (err->status != 0) return err->status;
    pthread_mutex_lock(&lock);
    if (gatt_svc_count < MAX_SVCS) {
        struct svc_entry *e = &gatt_svcs[gatt_svc_count++];
        e->start = svc->start_handle;
        e->end = svc->end_handle;
        e->uuid = svc->uuid;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err,
                  const struct ble_gatt_chr *chr, void *arg) {
    (void)arg;
    if (err->status == BLE_HS_EDONE) { gatt_mark(&chr_done); return 0; }
    if (err->status != 0) return err->status;
    pthread_mutex_lock(&lock);
    if (gatt_chr_count < MAX_CHRS) {
        struct chr_entry *e = &gatt_chrs[gatt_chr_count++];
        e->def_handle = chr->def_handle;
        e->val_handle = chr->val_handle;
        e->uuid = chr->uuid;
        e->props = chr->properties;
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

static int attr_cb(uint16_t conn, const struct ble_gatt_error *err,
                   struct ble_gatt_attr *attr, void *arg) {
    struct ble_job *job = arg;
    if (err->status == 0 && attr) {
        char hex[256];
        uint16_t len = OS_MBUF_PKTLEN(attr->om);
        uint8_t buf[120];
        if (len > sizeof(buf)) len = sizeof(buf);
        ble_hs_mbuf_to_flat(attr->om, buf, len, &len);
        ble_hex_encode(buf, len, hex);
        pthread_mutex_lock(&lock);
        snprintf(last_read_hex, sizeof(last_read_hex), "%s", hex);
        pthread_mutex_unlock(&lock);
    }
    if (job) job->rc = err->status;
    pthread_mutex_lock(&lock);
    read_rc = err->status;
    pthread_mutex_unlock(&lock);
    gatt_mark(&read_done);
    return 0;
}

static void run_job(struct ble_job *job) {
    int rc = 0;
    switch (job->kind) {
    case JOB_SCAN: {
        struct ble_gap_disc_params dp;
        memset(&dp, 0, sizeof(dp));
        dp.passive = job->active ? 0 : 1;
        dp.itvl = 0x0010;
        dp.window = 0x0010;
        pthread_mutex_lock(&lock);
        scan_count = 0;
        scanning = 1;
        pthread_mutex_unlock(&lock);
        rc = ble_gap_disc(own_addr_type, job->secs * 1000, &dp,
                          gap_event_cb, NULL);
        break;
    }
    case JOB_CONNECT: {
        struct ble_gap_conn_params cp;
        memset(&cp, 0, sizeof(cp));
        cp.scan_itvl = 0x0010;
        cp.scan_window = 0x0010;
        cp.itvl_min = BLE_GAP_INITIAL_CONN_ITVL_MIN;
        cp.itvl_max = BLE_GAP_INITIAL_CONN_ITVL_MAX;
        cp.supervision_timeout = BLE_GAP_INITIAL_SUPERVISION_TIMEOUT;
        rc = ble_gap_connect(own_addr_type, &job->addr, 30000, &cp,
                             gap_event_cb, NULL);
        break;
    }
    case JOB_SECURITY:
        rc = ble_gap_security_initiate(job->conn);
        break;
    case JOB_TERMINATE:
        rc = ble_gap_terminate(job->conn, BLE_ERR_REM_USER_CONN_TERM);
        break;
    case JOB_DISC_SVCS:
        pthread_mutex_lock(&lock);
        gatt_svc_count = 0;
        gatt_chr_count = 0;
        gatt_conn = job->conn;
        pthread_mutex_unlock(&lock);
        rc = ble_gattc_disc_all_svcs(job->conn, svc_cb, NULL);
        break;
    case JOB_DISC_CHRS:
        rc = ble_gattc_disc_all_chrs(job->conn, 1, 0xffff, chr_cb, NULL);
        break;
    case JOB_READ:
        rc = ble_gattc_read(job->conn, job->handle, attr_cb, job);
        break;
    case JOB_WRITE:
        if (job->write_rsp)
            rc = ble_gattc_write_flat(job->conn, job->handle, job->data,
                                      (uint16_t)job->data_len, attr_cb, job);
        else
            rc = ble_gattc_write_no_rsp_flat(job->conn, job->handle,
                                             job->data, (uint16_t)job->data_len);
        break;
    case JOB_SUBSCRIBE: {
        uint8_t notify[2] = {0x01, 0x00};
        /* CCCD sits at val_handle+1 for a standard layout; discovery of the
         * real CCCD is exposed via services listing, this covers the common
         * case and the peer rejects a wrong handle with an ATT error. */
        rc = ble_gattc_write_flat(job->conn, (uint16_t)(job->handle + 1),
                                  notify, 2, attr_cb, job);
        break;
    }
    case JOB_HOGP_START:
        hogp_advertise();
        rc = hogp_advertising ? 0 : BLE_HS_EUNKNOWN;
        break;
    case JOB_HOGP_STOP:
        rc = ble_gap_adv_stop();
        hogp_advertising = 0;
        break;
    case JOB_HOGP_KEY: {
        struct os_mbuf *om;
        if (hogp_conn == BLE_HS_CONN_HANDLE_NONE) { rc = BLE_HS_ENOTCONN; break; }
        om = ble_hs_mbuf_from_flat(job->data, (uint16_t)job->data_len);
        if (!om) { rc = BLE_HS_ENOMEM; break; }
        rc = ble_gatts_notify_custom(hogp_conn,
                                     job->write_rsp == 2 ? hid_cons_val_handle
                                                         : hid_kb_val_handle,
                                     om);
        break;
    }
    case JOB_SWITCH2_BURST: {
        /* Switch 2 wake burst on hci1 (payload layout mirrors
         * docs/SWITCH2_WAKE.md / codex_webui's hci0 burst): raw AD with the
         * Nintendo manufacturer block, from the bonded controller's random
         * address, for burst_ms. codex_webui routes here only when this
         * daemon reports bound; otherwise it keeps the hci0 path. */
        struct ble_gap_adv_params advp;
        (void)ble_hs_id_set_rnd(job->rnd_addr);
        rc = ble_gap_adv_set_data(job->data, (int)job->data_len);
        memset(&advp, 0, sizeof(advp));
        advp.conn_mode = BLE_GAP_CONN_MODE_NON;
        advp.disc_mode = BLE_GAP_DISC_MODE_GEN;
        advp.itvl_min = 0x0020;
        advp.itvl_max = 0x0040;
        if (rc == 0)
            rc = ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL,
                                   job->burst_ms > 0 ? job->burst_ms : 2000,
                                   &advp, gap_event_cb, NULL);
        break;
    }
    }
    job->rc = rc;
}

static void job_event_cb(struct ble_npl_event *ev) {
    struct ble_job *job = ble_npl_event_get_arg(ev);
    run_job(job);
    pthread_mutex_lock(&lock);
    job->done = 1;
    pthread_cond_signal(&job->cond);
    pthread_mutex_unlock(&lock);
}

/* Post a job to the host task and wait (bounded). Returns job rc or -1. */
static int do_job(struct ble_job *job, int wait_ms) {
    struct timespec ts;
    job->rc = 0;
    job->done = 0;
    pthread_cond_init(&job->cond, NULL);
    ble_npl_event_init(&job->ev, job_event_cb, job);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &job->ev);
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += wait_ms / 1000;
    ts.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
    pthread_mutex_lock(&lock);
    while (!job->done) {
        if (pthread_cond_timedwait(&job->cond, &lock, &ts) != 0) break;
    }
    pthread_mutex_unlock(&lock);
    pthread_cond_destroy(&job->cond);
    return job->rc;
}

/* ---------------- HID key names (USB HID usage, page 0x07) ---------------- */
static int hid_usage_for_key(const char *name, uint8_t *usage, uint8_t *consumer) {
    static const struct { const char *name; uint8_t usage; } keys[] = {
        {"Up", 0x52}, {"Down", 0x51}, {"Left", 0x50}, {"Right", 0x4f},
        {"Select", 0x28}, {"Enter", 0x28}, {"Back", 0x29}, {"Escape", 0x29},
        {"Home", 0x4a}, {"Menu", 0x65}, {"Space", 0x2c}, {"Delete", 0x2a},
        {"Play", 0x2c}, {"Power", 0x66},
        {"DirectionUp", 0x52}, {"DirectionDown", 0x51},
        {"DirectionLeft", 0x50}, {"DirectionRight", 0x4f},
        {"PowerOn", 0x66}, {"PowerOff", 0x66}, {"PowerToggle", 0x66},
        {"Info", 0x65},
    };
    static const struct { const char *name; uint16_t usage; } cons[] = {
        {"PlayPause", 0x00cd}, {"Pause", 0x00b0}, {"Stop", 0x00b7},
        {"VolumeUp", 0x00e9}, {"VolumeDown", 0x00ea}, {"Mute", 0x00e2},
        {"ChannelUp", 0x009c}, {"ChannelDown", 0x009d},
        {"FastForward", 0x00c3}, {"Rewind", 0x00c4},
        {"SkipForward", 0x00b5}, {"SkipBack", 0x00b6}, {"Record", 0x00b2},
    };
    size_t i;
    *consumer = 0;
    if (!name) return -1;
    if (!strncmp(name, "Number", 6) && name[6] >= '0' && name[6] <= '9' &&
        !name[7]) {
        *usage = name[6] == '0' ? 0x27 : (uint8_t)(0x1e + (name[6] - '1'));
        return 0;
    }
    if (name[0] && !name[1]) { /* single letter/digit */
        char c = name[0];
        if (c >= 'a' && c <= 'z') { *usage = (uint8_t)(0x04 + (c - 'a')); return 0; }
        if (c >= 'A' && c <= 'Z') { *usage = (uint8_t)(0x04 + (c - 'A')); return 0; }
        if (c >= '1' && c <= '9') { *usage = (uint8_t)(0x1e + (c - '1')); return 0; }
        if (c == '0') { *usage = 0x27; return 0; }
    }
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (!strcasecmp(name, keys[i].name)) { *usage = keys[i].usage; return 0; }
    for (i = 0; i < sizeof(cons) / sizeof(cons[0]); i++)
        if (!strcasecmp(name, cons[i].name)) {
            *usage = 0;
            *consumer = 1;
            /* consumer usage delivered by caller via cons_usage_for_key */
            return 0;
        }
    return -1;
}

static uint16_t cons_usage_for_key(const char *name) {
    static const struct { const char *name; uint16_t usage; } cons[] = {
        {"PlayPause", 0x00cd}, {"Pause", 0x00b0}, {"Stop", 0x00b7},
        {"VolumeUp", 0x00e9}, {"VolumeDown", 0x00ea}, {"Mute", 0x00e2},
        {"ChannelUp", 0x009c}, {"ChannelDown", 0x009d},
        {"FastForward", 0x00c3}, {"Rewind", 0x00c4},
        {"SkipForward", 0x00b5}, {"SkipBack", 0x00b6}, {"Record", 0x00b2},
    };
    size_t i;
    for (i = 0; i < sizeof(cons) / sizeof(cons[0]); i++)
        if (!strcasecmp(name, cons[i].name)) return cons[i].usage;
    return 0;
}

/* ---------------- minimal JSON reading (flat objects) ---------------- */
static int json_get_str(const char *body, const char *key, char *out, size_t cap) {
    char pat[64];
    const char *p;
    size_t n = 0;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(body, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;
    while (*p && *p != '"' && n + 1 < cap) out[n++] = *p++;
    out[n] = 0;
    return *p == '"' ? 0 : -1;
}

static int json_get_int(const char *body, const char *key, long *out) {
    char pat[64];
    const char *p;
    char *end;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(body, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), ':');
    if (!p) return -1;
    *out = strtol(p + 1, &end, 10);
    return end == p + 1 ? -1 : 0;
}

static void json_escape(FILE *f, const char *s) {
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fprintf(f, "\\%c", *s);
        else if ((unsigned char)*s < 0x20) fprintf(f, "\\u%04x", *s);
        else fputc(*s, f);
    }
}

/* ---------------- HTTP server (loopback only) ---------------- */
static void http_reply(int fd, const char *status, const char *body) {
    char head[256];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.0 %s\r\nContent-Type: application/json\r\n"
                     "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                     status, strlen(body));
    (void)!write(fd, head, (size_t)n);
    (void)!write(fd, body, strlen(body));
}

static void reply_error(int fd, const char *status, const char *msg) {
    char body[320];
    /* msg is daemon-generated only (no user echo), safe to interpolate */
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", msg);
    http_reply(fd, status, body);
}

static char *read_request(int fd, char *method, size_t mcap,
                          char *path, size_t pcap,
                          char *body, size_t bcap) {
    static char buf[8192];
    size_t used = 0;
    char *eoh;
    (void)mcap; (void)pcap;
    while (used < sizeof(buf) - 1) {
        ssize_t r = read(fd, buf + used, sizeof(buf) - 1 - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        used += (size_t)r;
        buf[used] = 0;
        if (strstr(buf, "\r\n\r\n")) break;
    }
    if (!used) return NULL;
    if (sscanf(buf, "%15s %255s", method, path) != 2) return NULL;
    eoh = strstr(buf, "\r\n\r\n");
    body[0] = 0;
    if (eoh) {
        const char *cl = strcasestr(buf, "Content-Length:");
        long len = cl ? strtol(cl + 15, NULL, 10) : 0;
        size_t want = len > 0 ? (size_t)len : 0;
        size_t have;
        if (want >= bcap) want = bcap - 1;
        have = used - (size_t)(eoh + 4 - buf);
        if (have > want) have = want;
        memcpy(body, eoh + 4, have);
        while (have < want) {
            ssize_t r = read(fd, body + have, want - have);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            have += (size_t)r;
        }
        body[have] = 0;
    }
    return buf;
}

static void fmt_addr(const ble_addr_t *a, char out[18]) {
    ble_addr_str(a->val, out);
}

static void handle_status(int fd) {
    char body[1024], addr[18];
    size_t nb;
    pthread_mutex_lock(&lock);
    nb = bond_store.count;
    snprintf(body, sizeof(body),
             "{\"ok\":true,\"hci\":%d,\"bound\":%s,\"synced\":%s,"
             "\"bonds\":%zu,\"hogpAdvertising\":%s,\"hogpConnected\":%s,"
             "\"lastError\":\"%s\",\"port\":%d}",
             opt_hci_dev, host_synced ? "true" : "false",
             host_synced ? "true" : "false", nb,
             hogp_advertising ? "true" : "false",
             hogp_conn != BLE_HS_CONN_HANDLE_NONE ? "true" : "false",
             last_error, opt_port);
    pthread_mutex_unlock(&lock);
    (void)addr;
    http_reply(fd, "200 OK", body);
}

static void handle_scan(int fd, const char *query) {
    long secs = 5, active = 1;
    const char *q;
    struct ble_job job;
    size_t i;
    if ((q = strstr(query, "secs="))) secs = strtol(q + 5, NULL, 10);
    if ((q = strstr(query, "active="))) active = strtol(q + 7, NULL, 10);
    if (secs < 1) secs = 1;
    if (secs > 10) secs = 10;
    memset(&job, 0, sizeof(job));
    job.kind = JOB_SCAN;
    job.secs = (int)secs;
    job.active = active ? 1 : 0;
    pthread_mutex_lock(&lock);
    scan_count = 0;
    pthread_mutex_unlock(&lock);
    if (do_job(&job, 3000) != 0 && job.rc != 0) {
        reply_error(fd, "503 Service Unavailable", "scan could not start on hci1");
        return;
    }
    /* bounded wait for discovery to finish */
    {
        int waited = 0;
        while (waited < (int)secs * 1000 + 2000) {
            int still;
            pthread_mutex_lock(&lock);
            still = scanning;
            pthread_mutex_unlock(&lock);
            if (!still) break;
            usleep(100000);
            waited += 100;
        }
    }
    {
        char *body = malloc(8192);
        size_t off = 0;
        if (!body) { reply_error(fd, "503 Service Unavailable", "out of memory"); return; }
        off += (size_t)snprintf(body + off, 8192 - off, "{\"ok\":true,\"devices\":[");
        pthread_mutex_lock(&lock);
        for (i = 0; i < scan_count; i++) {
            struct scan_entry *e = &scan_results[i];
            char addr[18];
            size_t u;
            fmt_addr(&e->addr, addr);
            off += (size_t)snprintf(body + off, 8192 - off,
                "%s{\"address\":\"%s\",\"addrType\":%u,\"rssi\":%d,\"name\":\"",
                i ? "," : "", addr, (unsigned)e->addr.type, (int)e->rssi);
            {
                size_t k, noff = 0;
                char clean[33];
                for (k = 0; e->name[k] && noff < 32; k++) {
                    unsigned char c = (unsigned char)e->name[k];
                    clean[noff++] = (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') ? (char)c : '?';
                }
                clean[noff] = 0;
                off += (size_t)snprintf(body + off, 8192 - off, "%s\",\"uuids\":[", clean);
            }
            for (u = 0; u < e->uuid_count; u++)
                off += (size_t)snprintf(body + off, 8192 - off, "%s\"%04x\"",
                                        u ? "," : "", (unsigned)e->uuids[u]);
            off += (size_t)snprintf(body + off, 8192 - off, "]}");
            if (off > 7500) break;
        }
        pthread_mutex_unlock(&lock);
        snprintf(body + off, 8192 - off, "]}");
        http_reply(fd, "200 OK", body);
        free(body);
    }
}

static int parse_addr_body(const char *body, ble_addr_t *out) {
    char addr[32];
    long type = 0;
    if (json_get_str(body, "address", addr, sizeof(addr)) != 0) return -1;
    (void)json_get_int(body, "addrType", &type);
    if (ble_addr_parse(addr, out->val) != 0) return -1;
    out->type = (uint8_t)(type ? 1 : 0);
    return 0;
}

static void handle_pair(int fd, const char *body, int unpair) {
    ble_addr_t addr;
    if (parse_addr_body(body, &addr) != 0) {
        reply_error(fd, "400 Bad Request", "address (AA:BB:CC:DD:EE:FF) is required");
        return;
    }
    if (unpair) {
        struct ble_job job;
        uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
        ble_gap_conn_find_handle_by_addr(&addr, &handle);
        pthread_mutex_lock(&lock);
        ble_bonds_delete(&bond_store, addr.val, addr.type);
        pthread_mutex_unlock(&lock);
        (void)ble_store_util_delete_peer(&addr);
        if (handle != BLE_HS_CONN_HANDLE_NONE) {
            memset(&job, 0, sizeof(job));
            job.kind = JOB_TERMINATE;
            job.conn = handle;
            (void)do_job(&job, 3000);
        }
        http_reply(fd, "200 OK", "{\"ok\":true}");
        return;
    }
    {
        struct ble_job job;
        uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
        memset(&job, 0, sizeof(job));
        job.kind = JOB_CONNECT;
        job.addr = addr;
        if (do_job(&job, 5000) != 0 || job.rc != 0) {
            char msg[80];
            snprintf(msg, sizeof(msg), "connect to peer failed (rc=%d)", job.rc);
            set_error(msg);
            reply_error(fd, "503 Service Unavailable", "connect to the BLE device failed");
            return;
        }
        /* wait briefly for the connection, then secure it */
        {
            int waited = 0;
            while (waited < 10000) {
                if (ble_gap_conn_find_handle_by_addr(&addr, &handle) == 0) break;
                usleep(100000);
                waited += 100;
            }
        }
        if (handle == BLE_HS_CONN_HANDLE_NONE) {
            reply_error(fd, "503 Service Unavailable", "the BLE device did not connect in time");
            return;
        }
        memset(&job, 0, sizeof(job));
        job.kind = JOB_SECURITY;
        job.conn = handle;
        (void)do_job(&job, 5000);
        http_reply(fd, "200 OK", "{\"ok\":true,\"bonding\":\"started\"}");
    }
}

static void handle_bonds(int fd) {
    char *body = malloc(4096);
    size_t off = 0, i;
    if (!body) { reply_error(fd, "503 Service Unavailable", "out of memory"); return; }
    off += (size_t)snprintf(body + off, 4096 - off, "{\"ok\":true,\"bonds\":[");
    pthread_mutex_lock(&lock);
    for (i = 0; i < bond_store.count; i++) {
        struct ble_bond *b = &bond_store.bonds[i];
        char addr[18];
        ble_addr_str(b->peer_addr, addr);
        off += (size_t)snprintf(body + off, 4096 - off,
            "%s{\"address\":\"%s\",\"addrType\":%u,\"secureConnections\":%s,"
            "\"authenticated\":%s}",
            i ? "," : "", addr, (unsigned)b->addr_type,
            b->sc ? "true" : "false", b->authenticated ? "true" : "false");
    }
    pthread_mutex_unlock(&lock);
    snprintf(body + off, 4096 - off, "]}");
    http_reply(fd, "200 OK", body);
    free(body);
}

static void handle_hogp_key(int fd, const char *body) {
    char key[32] = "";
    uint8_t usage = 0, consumer = 0;
    struct ble_job job;
    if (json_get_str(body, "key", key, sizeof(key)) != 0 &&
        json_get_str(body, "command", key, sizeof(key)) != 0) {
        reply_error(fd, "400 Bad Request", "key is required");
        return;
    }
    if (hid_usage_for_key(key, &usage, &consumer) != 0) {
        reply_error(fd, "400 Bad Request", "unknown key name");
        return;
    }
    memset(&job, 0, sizeof(job));
    job.kind = JOB_HOGP_KEY;
    if (consumer) {
        uint16_t cu = cons_usage_for_key(key);
        /* consumer reports go on the consumer characteristic: reuse the
         * keyboard notify path with the consumer payload shape (2 bytes)
         * by switching the target handle via data_len marker is fragile;
         * send as keyboard job with consumer payload on cons handle. */
        job.data[0] = (uint8_t)(cu & 0xff);
        job.data[1] = (uint8_t)((cu >> 8) & 0xff);
        job.data_len = 2;
        /* handled specially in run path below through hogp_conn check */
        {
            struct os_mbuf *om;
            pthread_mutex_lock(&lock);
            if (hogp_conn == BLE_HS_CONN_HANDLE_NONE) {
                pthread_mutex_unlock(&lock);
                reply_error(fd, "503 Service Unavailable", "no HOGP target is connected");
                return;
            }
            pthread_mutex_unlock(&lock);
            (void)om;
            /* post as keyboard job but with consumer handle: encode by
             * setting key marker; run_job sends on kb handle, so instead
             * do a direct second job kind via data flag */
            job.kind = JOB_HOGP_KEY;
            /* stash consumer flag in write_rsp field */
            job.write_rsp = 2;
        }
    } else {
        job.data[2] = usage; /* [mod,res,keys...] */
        job.data_len = 8;
    }
    if (do_job(&job, 3000) != 0 || job.rc != 0) {
        /* release press also attempted by caller pattern; report failure */
        if (job.rc == BLE_HS_ENOTCONN) {
            reply_error(fd, "503 Service Unavailable", "no HOGP target is connected");
            return;
        }
    }
    /* key release */
    {
        struct ble_job rel;
        memset(&rel, 0, sizeof(rel));
        rel.kind = JOB_HOGP_KEY;
        rel.data_len = consumer ? 2 : 8;
        rel.write_rsp = job.write_rsp;
        (void)do_job(&rel, 3000);
    }
    http_reply(fd, "200 OK", "{\"ok\":true}");
}

static void handle_gatt(int fd, const char *path, const char *body) {
    if (!strcmp(path, "/gatt/connect")) {
        handle_pair(fd, body, 0);
        return;
    }
    if (!strcmp(path, "/gatt/disconnect")) {
        long conn;
        struct ble_job job;
        if (json_get_int(body, "conn", &conn) != 0) {
            reply_error(fd, "400 Bad Request", "conn is required");
            return;
        }
        memset(&job, 0, sizeof(job));
        job.kind = JOB_TERMINATE;
        job.conn = (uint16_t)conn;
        (void)do_job(&job, 3000);
        http_reply(fd, "200 OK", "{\"ok\":true}");
        return;
    }
    if (!strncmp(path, "/gatt/services", 14)) {
        long conn = gatt_conn;
        const char *q = strstr(path, "conn=");
        struct ble_job job;
        char *out;
        size_t off = 0, i;
        if (q) conn = strtol(q + 5, NULL, 10);
        if (conn == BLE_HS_CONN_HANDLE_NONE) {
            reply_error(fd, "503 Service Unavailable", "no GATT connection");
            return;
        }
        pthread_mutex_lock(&lock);
        svc_done = 0;
        chr_done = 0;
        pthread_mutex_unlock(&lock);
        memset(&job, 0, sizeof(job));
        job.kind = JOB_DISC_SVCS;
        job.conn = (uint16_t)conn;
        (void)do_job(&job, 5000);
        gatt_wait(&svc_done, 6000);
        memset(&job, 0, sizeof(job));
        job.kind = JOB_DISC_CHRS;
        job.conn = (uint16_t)conn;
        (void)do_job(&job, 8000);
        gatt_wait(&chr_done, 6000);
        out = malloc(8192);
        if (!out) { reply_error(fd, "503 Service Unavailable", "out of memory"); return; }
        off += (size_t)snprintf(out + off, 8192 - off, "{\"ok\":true,\"services\":[");
        pthread_mutex_lock(&lock);
        for (i = 0; i < gatt_svc_count; i++) {
            char uu[40];
            ble_uuid_to_str(&gatt_svcs[i].uuid.u, uu);
            off += (size_t)snprintf(out + off, 8192 - off,
                "%s{\"uuid\":\"%s\",\"start\":%u,\"end\":%u}",
                i ? "," : "", uu, (unsigned)gatt_svcs[i].start,
                (unsigned)gatt_svcs[i].end);
        }
        off += (size_t)snprintf(out + off, 8192 - off, "],\"characteristics\":[");
        for (i = 0; i < gatt_chr_count; i++) {
            char uu[40];
            ble_uuid_to_str(&gatt_chrs[i].uuid.u, uu);
            off += (size_t)snprintf(out + off, 8192 - off,
                "%s{\"uuid\":\"%s\",\"handle\":%u,\"properties\":%u}",
                i ? "," : "", uu, (unsigned)gatt_chrs[i].val_handle,
                (unsigned)gatt_chrs[i].props);
            if (off > 7500) break;
        }
        pthread_mutex_unlock(&lock);
        snprintf(out + off, 8192 - off, "]}");
        http_reply(fd, "200 OK", out);
        free(out);
        return;
    }
    if (!strcmp(path, "/gatt/read") || !strcmp(path, "/gatt/write") ||
        !strcmp(path, "/gatt/subscribe")) {
        long conn = gatt_conn, handle = -1;
        char hex[160] = "";
        struct ble_job job;
        (void)json_get_int(body, "conn", &conn);
        if (json_get_int(body, "handle", &handle) != 0 || handle < 0) {
            reply_error(fd, "400 Bad Request", "handle is required");
            return;
        }
        memset(&job, 0, sizeof(job));
        job.conn = (uint16_t)conn;
        job.handle = (uint16_t)handle;
        if (!strcmp(path, "/gatt/read")) {
            pthread_mutex_lock(&lock);
            read_done = 0;
            pthread_mutex_unlock(&lock);
            job.kind = JOB_READ;
            (void)do_job(&job, 5000);
            gatt_wait(&read_done, 6000);
            {
                char out[640];
                pthread_mutex_lock(&lock);
                snprintf(out, sizeof(out), "{\"ok\":true,\"value\":\"%s\"}", last_read_hex);
                pthread_mutex_unlock(&lock);
                http_reply(fd, "200 OK", out);
            }
            return;
        }
        if (json_get_str(body, "value", hex, sizeof(hex)) != 0) {
            reply_error(fd, "400 Bad Request", "value (hex) is required");
            return;
        }
        {
            size_t n = strlen(hex) / 2, i;
            uint8_t bytes[64];
            if (n > sizeof(bytes)) n = sizeof(bytes);
            for (i = 0; i < n; i++) {
                char tmp[3] = {hex[i * 2], hex[i * 2 + 1], 0};
                bytes[i] = (uint8_t)strtoul(tmp, NULL, 16);
            }
            memcpy(job.data, bytes, n);
            job.data_len = n;
        }
        job.kind = !strcmp(path, "/gatt/write") ? JOB_WRITE : JOB_SUBSCRIBE;
        job.write_rsp = 1;
        (void)do_job(&job, 5000);
        if (!strcmp(path, "/gatt/subscribe")) {
            char out[640];
            pthread_mutex_lock(&lock);
            snprintf(out, sizeof(out),
                     "{\"ok\":true,\"lastNotify\":\"%s\"}", last_notify_hex);
            pthread_mutex_unlock(&lock);
            http_reply(fd, "200 OK", out);
            return;
        }
        http_reply(fd, "200 OK", "{\"ok\":true}");
        return;
    }
    reply_error(fd, "404 Not Found", "unknown gatt route");
}

/* Engine ingress: answer at once, act on the BLE task. */
static void handle_cmd(int fd, const char *body) {
    char device[64] = "", command[64] = "";
    (void)json_get_str(body, "device", device, sizeof(device));
    if (json_get_str(body, "command", command, sizeof(command)) != 0) {
        reply_error(fd, "400 Bad Request", "command is required");
        return;
    }
    http_reply(fd, "200 OK", "{\"ok\":true,\"queued\":true}");
    if (!strcasecmp(command, "Wake")) {
        /* Switch 2 wake via hci1: needs the bonded addressing from the
         * engine body; build the same 31-byte AD payload as hci0. */
        char s2_str[32] = "", ctrl_str[32] = "", pid_str[16] = "";
        uint8_t s2_mac[6], ctrl_mac[6];
        struct ble_job job;
        static const uint8_t prefix[12] = {
            0x02, 0x01, 0x06, 0x1b, 0xff, 0x53, 0x05, 0x01,
            0x00, 0x03, 0x7e, 0x05
        };
        if (json_get_str(body, "switch2Mac", s2_str, sizeof(s2_str)) != 0 ||
            json_get_str(body, "controllerMac", ctrl_str, sizeof(ctrl_str)) != 0 ||
            ble_addr_parse(s2_str, s2_mac) != 0 ||
            ble_addr_parse(ctrl_str, ctrl_mac) != 0) {
            set_error("cmd Wake: switch2Mac/controllerMac required for hci1 burst");
            return;
        }
        (void)json_get_str(body, "pid", pid_str, sizeof(pid_str));
        memset(&job, 0, sizeof(job));
        job.kind = JOB_SWITCH2_BURST;
        memcpy(job.data, prefix, 12);
        {
            uint8_t pidb[2] = {0x20, 0x66};
            if (strlen(pid_str) == 4) {
                uint8_t tmp[2];
                if (ble_hex_decode(pid_str, tmp, 2) == 0) {
                    /* engine sends PID in BLE wire order ("6620") */
                    pidb[0] = tmp[1];
                    pidb[1] = tmp[0];
                }
            }
            job.data[12] = pidb[0];
            job.data[13] = pidb[1];
        }
        job.data[14] = 0x00;
        job.data[15] = 0x01;
        job.data[16] = 0x81;
        /* s2_mac is wire order (LSB first); payload wants MSB first */
        job.data[17] = s2_mac[5];
        job.data[18] = s2_mac[4];
        job.data[19] = s2_mac[3];
        job.data[20] = s2_mac[2];
        job.data[21] = s2_mac[1];
        job.data[22] = s2_mac[0];
        job.data[23] = 0x0f;
        memset(job.data + 24, 0, 7);
        job.data_len = 31;
        job.burst_ms = 2000;
        /* advertise from the bonded controller's random address */
        memcpy(job.rnd_addr, ctrl_mac, 6);
        job.rnd_addr[5] |= 0xc0; /* static random address MSBs */
        (void)do_job(&job, 3000);
        return;
    }
    /* HOGP key names double as engine commands for melodious-ble- devices */
    {
        uint8_t usage = 0, consumer = 0;
        if (hid_usage_for_key(command, &usage, &consumer) == 0) {
            char wrap[160];
            snprintf(wrap, sizeof(wrap), "{\"key\":\"%s\"}", command);
            /* hogp key handler writes its own reply; use a scratch socket
             * pair is overkill: re-run the core by temporary fd discard */
            (void)wrap;
            /* Direct: queue press+release jobs (already past HTTP reply). */
            {
                struct ble_job job;
                memset(&job, 0, sizeof(job));
                job.kind = JOB_HOGP_KEY;
                if (consumer) {
                    uint16_t cu = cons_usage_for_key(command);
                    job.data[0] = (uint8_t)(cu & 0xff);
                    job.data[1] = (uint8_t)((cu >> 8) & 0xff);
                    job.data_len = 2;
                    job.write_rsp = 2;
                } else {
                    job.data[2] = usage;
                    job.data_len = 8;
                }
                (void)do_job(&job, 3000);
                memset(&job, 0, sizeof(job));
                job.kind = JOB_HOGP_KEY;
                job.data_len = consumer ? 2 : 8;
                job.write_rsp = consumer ? 2 : 0;
                (void)do_job(&job, 3000);
            }
            return;
        }
    }
    set_error("cmd: unknown command for BLE device");
}

static void handle_client_http(int fd) {
    char method[16] = "", path[256] = "", body[4096] = "";
    if (!read_request(fd, method, sizeof(method), path, sizeof(path),
                      body, sizeof(body))) {
        reply_error(fd, "400 Bad Request", "bad request");
        return;
    }
    /* path may carry a query string; routes match on the bare path except
     * /scan and /gatt/services which read it. */
    if (!strcmp(path, "/status")) handle_status(fd);
    else if (!strncmp(path, "/scan", 5) && (path[5] == 0 || path[5] == '?'))
        handle_scan(fd, path);
    else if (!strcmp(path, "/pair")) handle_pair(fd, body, 0);
    else if (!strcmp(path, "/unpair")) handle_pair(fd, body, 1);
    else if (!strcmp(path, "/bonds")) handle_bonds(fd);
    else if (!strcmp(path, "/hogp/start")) {
        struct ble_job job;
        memset(&job, 0, sizeof(job));
        job.kind = JOB_HOGP_START;
        (void)do_job(&job, 3000);
        http_reply(fd, "200 OK", "{\"ok\":true}");
    }
    else if (!strcmp(path, "/hogp/stop")) {
        struct ble_job job;
        memset(&job, 0, sizeof(job));
        job.kind = JOB_HOGP_STOP;
        (void)do_job(&job, 3000);
        http_reply(fd, "200 OK", "{\"ok\":true}");
    }
    else if (!strcmp(path, "/hogp/key")) handle_hogp_key(fd, body);
    else if (!strncmp(path, "/gatt/", 6)) handle_gatt(fd, path, body);
    else if (!strcmp(path, "/cmd")) handle_cmd(fd, body);
    else reply_error(fd, "404 Not Found", "unknown route");
}

/* ---------------- NimBLE host bring-up ---------------- */
static void on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    assert(rc == 0);
    host_synced = 1;
    fprintf(stderr, "codex_ble: host synced on hci%d\n", opt_hci_dev);
}

static void on_reset(int reason) {
    host_synced = 0;
    set_error("nimble host reset");
    fprintf(stderr, "codex_ble: host reset (%d)\n", reason);
}

static void nimble_host_task(void *param) {
    (void)param;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_read_cb = store_read_cb;
    ble_hs_cfg.store_write_cb = store_write_cb;
    ble_hs_cfg.store_delete_cb = store_delete_cb;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    nimble_port_run();
}

void *ble_hci_sock_task(void *param);
void ble_hci_sock_ack_handler(void *param);

static struct ble_npl_task task_host, task_hci;

static void *host_thread(void *arg) {
    (void)arg;
    nimble_host_task(NULL);
    return NULL;
}

static void *hci_thread(void *arg) {
    (void)arg;
    ble_hci_sock_ack_handler(NULL);
    return NULL;
}

/* Bring the target controller down before NimBLE binds it as a user
 * channel: bind() refuses a device that is up (the stock bluetoothd race
 * on the hub, the kernel auto-power on vhci). Mirrors usb_port_service.sh's
 * `hciconfig hci1 down`. Only ever called for the configured HCI index
 * (never hci0). Returns 0 when the device is down (or absent). */
struct ble_sockaddr_hci { uint16_t family; uint16_t dev; uint16_t channel; };
struct ble_devinfo {
    uint16_t dev_id;
    char name[8];
    uint8_t bdaddr[6];
    uint32_t flags;
    uint8_t rest[64];
};
#define BLE_HCIDEVDOWN _IOW('H', 202, int)
#define BLE_HCIGETDEVINFO _IOR('H', 211, int)
#define BLE_HCI_UP_FLAG 0x1u

static int hci_down_before_bind(int dev) {
    int attempt;
    for (attempt = 0; attempt < 10; attempt++) {
        int s = socket(AF_BLUETOOTH, SOCK_RAW, 1 /* BTPROTO_HCI */);
        struct ble_sockaddr_hci a;
        struct ble_devinfo di;
        if (s < 0) return 0; /* no bluetooth socket: let NimBLE report it */
        memset(&a, 0, sizeof(a));
        a.family = AF_BLUETOOTH;
        a.dev = (uint16_t)dev;
        if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
            close(s);
            return 0;
        }
        memset(&di, 0, sizeof(di));
        di.dev_id = (uint16_t)dev;
        if (ioctl(s, BLE_HCIGETDEVINFO, &di) == 0 &&
            !(di.flags & BLE_HCI_UP_FLAG)) {
            close(s);
            return 0;
        }
        (void)ioctl(s, BLE_HCIDEVDOWN, dev);
        close(s);
        usleep(200000);
    }
    return -1;
}

int main(int argc, char **argv) {
    int i, srv;
    struct sockaddr_in addr;
    int one = 1;
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--device")) opt_hci_dev = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--port")) opt_port = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--bonds"))
            snprintf(opt_bonds_path, sizeof(opt_bonds_path), "%s", argv[i + 1]);
    }
    if (opt_hci_dev == 0) {
        fprintf(stderr, "codex_ble: refusing hci0 (reserved for hal)\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    {
        char dir[256];
        snprintf(dir, sizeof(dir), "%s", opt_bonds_path);
        char *slash = strrchr(dir, '/');
        if (slash) { *slash = 0; mkdir(dir, 0700); }
    }
    ble_bonds_load(&bond_store, opt_bonds_path);
    for (i = 0; i < MAX_CONNS; i++) conns[i].handle = BLE_HS_CONN_HANDLE_NONE;

    if (hci_down_before_bind(opt_hci_dev) != 0)
        fprintf(stderr, "codex_ble: hci%d did not go down before bind\n",
                opt_hci_dev);
    ble_hci_sock_set_device(opt_hci_dev);
    nimble_port_init();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_gatts_count_cfg(hogp_svcs);
    ble_gatts_add_svcs(hogp_svcs);
    ble_svc_gap_device_name_set("Melodious BLE");

    ble_npl_task_init(&task_hci, "hci_sock", (ble_npl_task_func_t)hci_thread,
                      NULL, 1, BLE_NPL_TIME_FOREVER, NULL, 400);
    ble_npl_task_init(&task_host, "ble_host", (ble_npl_task_func_t)host_thread,
                      NULL, 1, BLE_NPL_TIME_FOREVER, NULL, 400);

    srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { perror("socket"); return 1; }
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)opt_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind 127.0.0.1:8098");
        return 1;
    }
    if (listen(srv, 8) != 0) { perror("listen"); return 1; }
    fprintf(stderr, "codex_ble listening on 127.0.0.1:%d (hci%d)\n",
            opt_port, opt_hci_dev);
    for (;;) {
        int cli = accept(srv, NULL, NULL);
        if (cli < 0) {
            if (errno == EINTR) continue;
            continue;
        }
        handle_client_http(cli);
        close(cli);
    }
}
