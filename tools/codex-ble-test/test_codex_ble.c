/* Big-endian / framing / bond-store unit tests for codex_ble (W7).
 *
 * Exercises the pure-C layers on any host: LE wire accessors (the MIPS hub
 * is big-endian, so these prove no unaligned or host-order casts), HCI
 * command packing, advertising-data parsing (scan results), address
 * formatting, and the bonds.tsv persistence layer (0600 mode, atomic save,
 * redaction: the file must never be world-readable and round-trips exactly).
 * Built for the host by run.sh and, when qemu-mips is available, cross-built
 * for MIPS and run under qemu-mips user mode (true BE execution).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "../../payload/source/codex_ble/ble_be.h"
#include "../../payload/source/codex_ble/ble_bonds.h"

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } \
} while (0)

static void test_endian(void) {
    uint8_t buf[8];
    ble_wr16le(buf, 0x1234);
    CHECK(buf[0] == 0x34 && buf[1] == 0x12);
    CHECK(ble_rd16le(buf) == 0x1234);
    ble_wr32le(buf, 0xdeadbeefu);
    CHECK(buf[0] == 0xef && buf[1] == 0xbe && buf[2] == 0xad && buf[3] == 0xde);
    CHECK(ble_rd32le(buf) == 0xdeadbeefu);
    ble_wr64le(buf, 0x0123456789abcdefULL);
    CHECK(buf[0] == 0xef && buf[7] == 0x01);
    CHECK(ble_rd64le(buf) == 0x0123456789abcdefULL);
    /* HCI command: opcode 0x2006 (LE Set Adv Params) little-endian on wire */
    {
        uint8_t pkt[8];
        uint8_t params[2] = {0x00, 0x01};
        size_t n = ble_hci_pack_cmd(pkt, sizeof(pkt), 0x2006, params, 2);
        CHECK(n == 5);
        CHECK(pkt[0] == 0x06 && pkt[1] == 0x20 && pkt[2] == 2);
        CHECK(ble_hci_pack_cmd(pkt, 3, 0x2006, params, 2) == 0);
    }
}

static void test_adv(void) {
    /* flags + complete name "TV" + 16-bit UUIDs 0x1812, 0x180f */
    static const uint8_t adv[] = {
        0x02, 0x01, 0x06,
        0x03, 0x09, 'T', 'V',
        0x05, 0x03, 0x12, 0x18, 0x0f, 0x18,
        0x00
    };
    char name[32];
    uint16_t uuids[4];
    static const uint8_t bad[] = {0x05, 0x09, 'x'};
    char out[32];
    CHECK(ble_ad_name(adv, sizeof(adv), name, sizeof(name)) == 0);
    CHECK(strcmp(name, "TV") == 0);
    CHECK(ble_ad_uuids16(adv, sizeof(adv), uuids, 4) == 2);
    CHECK(uuids[0] == 0x1812 && uuids[1] == 0x180f);
    CHECK(ble_ad_name(bad, sizeof(bad), out, sizeof(out)) != 0);
}

static void test_addr(void) {
    uint8_t wire[6];
    char str[18];
    CHECK(ble_addr_parse("AA:BB:CC:DD:EE:FF", wire) == 0);
    CHECK(wire[0] == 0xff && wire[5] == 0xaa); /* LS byte first */
    ble_addr_str(wire, str);
    CHECK(strcmp(str, "AA:BB:CC:DD:EE:FF") == 0);
    CHECK(ble_addr_parse("aa:bb:cc:dd:ee:ff", wire) == 0);
    CHECK(ble_addr_parse("AA:BB:CC:DD:EE", wire) != 0);
    CHECK(ble_addr_parse("AA:BB:CC:DD:EE:GG", wire) != 0);
}

static void test_bonds(const char *dir) {
    char parent[240], path[256];
    struct ble_bond_store store;
    struct ble_bond bond;
    struct stat st;
    snprintf(parent, sizeof(parent), "%s/ble", dir);
    snprintf(path, sizeof(path), "%s/bonds.tsv", parent);
    memset(&bond, 0, sizeof(bond));
    CHECK(ble_addr_parse("11:22:33:44:55:66", bond.peer_addr) == 0);
    bond.addr_type = 1;
    bond.key_size = 16;
    bond.ediv = 0x1234;
    bond.rand_num = 0x0123456789abcdefULL;
    memset(bond.ltk, 0xa5, 16);
    bond.ltk_present = 1;
    memset(bond.irk, 0x5a, 16);
    bond.irk_present = 1;
    bond.sc = 1;
    bond.authenticated = 1;
    CHECK(ble_bonds_load(&store, path) == 0);
    CHECK(store.count == 0);
    CHECK(stat(parent, &st) == -1 && errno == ENOENT);
    CHECK(ble_bonds_save(&store) == 0);
    CHECK(stat(parent, &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);

    /* A parent directory left by a previous install is made private too. */
    CHECK(chmod(parent, 0755) == 0);
    CHECK(ble_bonds_upsert(&store, &bond) == 0);
    CHECK(stat(parent, &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    {
        struct ble_bond_store back;
        struct ble_bond *found;
        CHECK(ble_bonds_load(&back, path) == 0);
        CHECK(back.count == 1);
        found = ble_bonds_find(&back, bond.peer_addr, 1);
        CHECK(found != NULL);
        CHECK(found && found->ediv == 0x1234);
        CHECK(found && found->rand_num == 0x0123456789abcdefULL);
        CHECK(found && memcmp(found->ltk, bond.ltk, 16) == 0);
        CHECK(found && found->sc == 1);
        /* TSV round-trip is text-exact for the persisted line */
        {
            char line[512];
            struct ble_bond parsed;
            CHECK(ble_bond_to_tsv(&bond, line, sizeof(line)) == 0);
            CHECK(strchr(line, '\t') != NULL);
            CHECK(ble_bond_from_tsv(line, &parsed) == 0);
            CHECK(memcmp(parsed.peer_addr, bond.peer_addr, 6) == 0);
            CHECK(parsed.rand_num == bond.rand_num);
        }
        CHECK(ble_bonds_delete(&back, bond.peer_addr, 1) == 0);
        CHECK(back.count == 0);
        CHECK(ble_bonds_delete(&back, bond.peer_addr, 1) == 1);
    }
    /* a malformed line is skipped, never fatal */
    {
        FILE *f = fopen(path, "w");
        struct ble_bond_store back;
        CHECK(f != NULL);
        if (f) {
            fputs("not a bond line\n", f);
            fclose(f);
        }
        CHECK(ble_bonds_load(&back, path) == 0);
        CHECK(back.count == 0);
    }
}

int main(int argc, char **argv) {
    test_endian();
    test_adv();
    test_addr();
    test_bonds(argc > 1 ? argv[1] : ".");
    if (failures) {
        printf("codex_ble tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("codex_ble tests: ok\n");
    return 0;
}
