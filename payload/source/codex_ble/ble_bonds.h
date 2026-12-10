/* Bond persistence for codex_ble (W7).
 *
 * Bonds (LTK/IRK/CSRK) live ONLY in /data/codex/ble/bonds.tsv, mode 0600,
 * never in DeviceList.json or ordinary backups (REVIEW_USB_BLUETOOTH_BLE
 * section 2.6). This layer is pure C so it can be unit-tested on any host;
 * ble_store glue in codex_ble.c maps NimBLE store objects onto it.
 *
 * TSV columns (tab-separated, hex lowercase, "-" means absent):
 *   peer_addr(AA:BB:CC:DD:EE:FF) addr_type key_size ediv rand_num
 *   ltk irk csrk authenticated sc
 */
#ifndef CODEX_BLE_BONDS_H
#define CODEX_BLE_BONDS_H

#include <stddef.h>
#include <stdint.h>

#define BLE_BONDS_MAX 16

struct ble_bond {
    uint8_t peer_addr[6]; /* wire order (LS byte first) */
    uint8_t addr_type;    /* 0 public, 1 random */
    uint8_t key_size;
    uint16_t ediv;
    uint64_t rand_num;
    uint8_t ltk[16];
    uint8_t ltk_present;
    uint8_t irk[16];
    uint8_t irk_present;
    uint8_t csrk[16];
    uint8_t csrk_present;
    uint8_t authenticated;
    uint8_t sc;
};

struct ble_bond_store {
    struct ble_bond bonds[BLE_BONDS_MAX];
    size_t count;
    char path[256];
};

/* Load path into store (missing file is an empty store). Returns 0 ok. */
int ble_bonds_load(struct ble_bond_store *store, const char *path);
/* Persist atomically (tmp + rename), file mode 0600. Returns 0 ok. */
int ble_bonds_save(struct ble_bond_store *store);
/* Find by peer identity address; NULL when absent. */
struct ble_bond *ble_bonds_find(struct ble_bond_store *store,
                                const uint8_t peer_addr[6], uint8_t addr_type);
/* Insert or replace; persists. Returns 0 ok, -1 full/io. */
int ble_bonds_upsert(struct ble_bond_store *store, const struct ble_bond *bond);
/* Delete; persists. Returns 0 deleted, 1 absent, -1 io. */
int ble_bonds_delete(struct ble_bond_store *store,
                     const uint8_t peer_addr[6], uint8_t addr_type);
/* Serialize one bond to a TSV line (no trailing newline). 0 ok. */
int ble_bond_to_tsv(const struct ble_bond *bond, char *out, size_t cap);
/* Parse one TSV line. 0 ok. */
int ble_bond_from_tsv(const char *line, struct ble_bond *bond);

#endif /* CODEX_BLE_BONDS_H */
