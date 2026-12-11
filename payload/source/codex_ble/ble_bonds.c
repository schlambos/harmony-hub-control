#include "ble_bonds.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include "ble_be.h"

static void hex_or_dash(const uint8_t *key, int present, char out[33]) {
    if (!present) {
        out[0] = '-';
        out[1] = 0;
        return;
    }
    ble_hex_encode(key, 16, out);
}

static int dash_or_hex(const char *s, uint8_t *key, uint8_t *present) {
    if (s[0] == '-' && s[1] == 0) {
        memset(key, 0, 16);
        *present = 0;
        return 0;
    }
    if (ble_hex_decode(s, key, 16) != 0) return -1;
    *present = 1;
    return 0;
}

int ble_bond_to_tsv(const struct ble_bond *bond, char *out, size_t cap) {
    char addr[18], ltk[33], irk[33], csrk[33];
    int n;
    ble_addr_str(bond->peer_addr, addr);
    hex_or_dash(bond->ltk, bond->ltk_present, ltk);
    hex_or_dash(bond->irk, bond->irk_present, irk);
    hex_or_dash(bond->csrk, bond->csrk_present, csrk);
    n = snprintf(out, cap, "%s\t%u\t%u\t%u\t%llu\t%s\t%s\t%s\t%u\t%u",
                 addr, (unsigned)bond->addr_type, (unsigned)bond->key_size,
                 (unsigned)bond->ediv, (unsigned long long)bond->rand_num,
                 ltk, irk, csrk, (unsigned)bond->authenticated,
                 (unsigned)bond->sc);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

int ble_bond_from_tsv(const char *line, struct ble_bond *bond) {
    char addr[32], ltk[40], irk[40], csrk[40];
    unsigned addr_type, key_size, ediv, auth, sc;
    unsigned long long rand_num;
    char extra;
    memset(bond, 0, sizeof(*bond));
    if (sscanf(line, "%31s %u %u %u %llu %39s %39s %39s %u %u %c",
               addr, &addr_type, &key_size, &ediv, &rand_num,
               ltk, irk, csrk, &auth, &sc, &extra) != 10)
        return -1;
    /* TSV is tab-separated on disk; sscanf whitespace matching also accepts
     * tabs, and the writer always emits tabs. */
    if (ble_addr_parse(addr, bond->peer_addr) != 0) return -1;
    if (addr_type > 1 || key_size > 16 || ediv > 0xffff || auth > 1 || sc > 1)
        return -1;
    bond->addr_type = (uint8_t)addr_type;
    bond->key_size = (uint8_t)key_size;
    bond->ediv = (uint16_t)ediv;
    bond->rand_num = (uint64_t)rand_num;
    bond->authenticated = (uint8_t)auth;
    bond->sc = (uint8_t)sc;
    if (dash_or_hex(ltk, bond->ltk, &bond->ltk_present) != 0) return -1;
    if (dash_or_hex(irk, bond->irk, &bond->irk_present) != 0) return -1;
    if (dash_or_hex(csrk, bond->csrk, &bond->csrk_present) != 0) return -1;
    return 0;
}

int ble_bonds_load(struct ble_bond_store *store, const char *path) {
    FILE *f;
    char line[512];
    memset(store, 0, sizeof(*store));
    snprintf(store->path, sizeof(store->path), "%s", path);
    f = fopen(path, "r");
    if (!f) return 0; /* no bonds yet */
    while (fgets(line, sizeof(line), f)) {
        struct ble_bond bond;
        if (line[0] == '#' || line[0] == '\n') continue;
        if (ble_bond_from_tsv(line, &bond) != 0) continue; /* skip bad line */
        if (store->count < BLE_BONDS_MAX)
            store->bonds[store->count++] = bond;
    }
    fclose(f);
    return 0;
}

static int ensure_bond_dir(const struct ble_bond_store *store) {
    char dir[sizeof(store->path)];
    char *slash;
    struct stat st;

    snprintf(dir, sizeof(dir), "%s", store->path);
    slash = strrchr(dir, '/');
    if (!slash || slash == dir) return 0; /* current directory or / */
    *slash = '\0';
    if (strcmp(dir, ".") == 0) return 0;
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return -1;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return -1;
    if ((st.st_mode & 07777) != 0700 && chmod(dir, 0700) != 0) return -1;
    return 0;
}

int ble_bonds_save(struct ble_bond_store *store) {
    char tmp[280];
    size_t i;
    int fd;
    FILE *f;
    if (ensure_bond_dir(store) != 0) return -1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", store->path);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    if (fchmod(fd, 0600) != 0 || !(f = fdopen(fd, "w"))) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    fputs("# codex_ble bonds - secret key material, never back this up\n", f);
    for (i = 0; i < store->count; i++) {
        char line[512];
        if (ble_bond_to_tsv(&store->bonds[i], line, sizeof(line)) == 0)
            fprintf(f, "%s\n", line);
    }
    if (fclose(f) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, store->path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

struct ble_bond *ble_bonds_find(struct ble_bond_store *store,
                                const uint8_t peer_addr[6],
                                uint8_t addr_type) {
    size_t i;
    for (i = 0; i < store->count; i++) {
        if (store->bonds[i].addr_type == addr_type &&
            memcmp(store->bonds[i].peer_addr, peer_addr, 6) == 0)
            return &store->bonds[i];
    }
    return NULL;
}

int ble_bonds_upsert(struct ble_bond_store *store,
                     const struct ble_bond *bond) {
    struct ble_bond *old = ble_bonds_find(store, bond->peer_addr,
                                          bond->addr_type);
    if (old) {
        *old = *bond;
    } else {
        if (store->count >= BLE_BONDS_MAX) return -1;
        store->bonds[store->count++] = *bond;
    }
    return ble_bonds_save(store);
}

int ble_bonds_delete(struct ble_bond_store *store,
                     const uint8_t peer_addr[6], uint8_t addr_type) {
    size_t i;
    for (i = 0; i < store->count; i++) {
        if (store->bonds[i].addr_type == addr_type &&
            memcmp(store->bonds[i].peer_addr, peer_addr, 6) == 0) {
            memmove(&store->bonds[i], &store->bonds[i + 1],
                    (store->count - i - 1) * sizeof(struct ble_bond));
            store->count--;
            return ble_bonds_save(store) == 0 ? 0 : -1;
        }
    }
    return 1;
}
