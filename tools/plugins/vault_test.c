/* Unit tests for the plugin vault and the zero-loss legacy migration.
   Host build: no hub, no network, everything under a temporary directory. */
#define _GNU_SOURCE
#include "../../payload/source/plugins/vault.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures, checks;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { fprintf(stderr, "FAIL: %s\n", msg); failures++; } \
    else printf("ok: %s\n", msg); \
} while (0)

static void put_file(const char *path, const char *text, mode_t mode)
{
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); exit(2); }
    fputs(text, f);
    fclose(f);
    chmod(path, mode);
}

static int read_back(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) return 0;
    n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
    return 1;
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "cannot create %s\n", path);
        exit(2);
    }
}

int main(void)
{
    char tmp[] = "/tmp/plugin-vault-test.XXXXXX";
    char root[320], legacy[320], path[512], buf[4096];
    unsigned char raw[512];
    size_t len = 0;
    int rc;

    if (!mkdtemp(tmp)) { perror("mkdtemp"); return 2; }
    snprintf(root, sizeof(root), "%s/plugins", tmp);
    snprintf(legacy, sizeof(legacy), "%s/legacy", tmp);
    make_dir(root);
    make_dir(legacy);

    /* -- keys ---------------------------------------------------------------- */
    CHECK(plugin_vault_key_valid("tvs.tsv"), "a plain record key is accepted");
    CHECK(plugin_vault_key_valid("tv-androidtv1a2b3c4d.crt.der"), "a dotted record key is accepted");
    CHECK(!plugin_vault_key_valid(""), "an empty key is refused");
    CHECK(!plugin_vault_key_valid("../escape"), "a traversal key is refused");
    CHECK(!plugin_vault_key_valid("has/slash"), "a path key is refused");
    CHECK(!plugin_vault_key_valid(".hidden"), "a key must start alphanumeric");

    /* -- round trip ------------------------------------------------------------ */
    rc = plugin_vault_set(root, "com.example.one", "secret", (const unsigned char *)"hunter2", 7);
    CHECK(rc == 0, "a record is written");
    rc = plugin_vault_get(root, "com.example.one", "secret", raw, sizeof(raw), &len);
    CHECK(rc == 0 && len == 7 && !memcmp(raw, "hunter2", 7), "the record reads back byte for byte");
    snprintf(path, sizeof(path), "%s/state/com.example.one/vault/secret", root);
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 07777) == 0600, "records are 0600");
    snprintf(path, sizeof(path), "%s/state/com.example.one/vault", root);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 07777) == 0700, "the vault directory is 0700");

    rc = plugin_vault_list(root, "com.example.one", "sec", buf, sizeof(buf));
    CHECK(rc == 0 && strstr(buf, "secret") && !strstr(buf, "other"), "listing honours the prefix");
    rc = plugin_vault_delete(root, "com.example.one", "secret");
    CHECK(rc == 0, "a record is deleted");
    rc = plugin_vault_get(root, "com.example.one", "secret", raw, sizeof(raw), &len);
    CHECK(rc == -ENOENT, "a deleted record is gone");

    /* -- quotas and the flash floor -------------------------------------------- */
    char big[4096];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    rc = plugin_vault_set(root, "com.example.one", "big", (const unsigned char *)big, sizeof(big) - 1);
    CHECK(rc == 0, "a bounded record is accepted");
    setenv("MELODIOUS_TEST_FLASH_FREE", "1024", 1);
    rc = plugin_vault_set(root, "com.example.one", "refused", (const unsigned char *)"x", 1);
    CHECK(rc == -ENOSPC, "a hub below the flash floor refuses new records");
    /* At 1,272 KiB free, ordinary writes keep the 1,536 KiB floor. Only the
     * converting migration below uses the legacy vault margin. */
    setenv("MELODIOUS_TEST_FLASH_FREE", "1302528", 1); /* 1,272 KiB */
    rc = plugin_vault_set(root, "com.example.one", "tight", (const unsigned char *)"x", 1);
    CHECK(rc == -ENOSPC, "a third-party plugin still needs the floor at 1,272 KiB free");
    CHECK(!plugin_replaces_legacy_daemon("com.example.one") && plugin_replaces_legacy_daemon("com.melodious.webos") &&
          plugin_replaces_legacy_daemon("com.melodious.androidtv"), "only the two legacy replacements are identified");
    rc = plugin_vault_set(root, "com.melodious.webos", "tvs.tsv", (const unsigned char *)"tv\tdata\n", 8);
    CHECK(rc == -ENOSPC, "a webOS vault write outside conversion keeps the floor");
    setenv("MELODIOUS_TEST_FLASH_FREE", "1576960", 1); /* 1,540 KiB */
    rc = plugin_vault_set(root, "com.melodious.webos", "tvs.tsv", (const unsigned char *)"tv\tdata\n", 8);
    CHECK(rc == 0, "an ordinary vault write passes above the floor");
    setenv("MELODIOUS_TEST_FLASH_FREE", "20000", 1);
    rc = plugin_vault_set(root, "com.melodious.webos", "tvs.tsv", (const unsigned char *)"tv\tdata\n", 8);
    CHECK(rc == -ENOSPC, "an ordinary vault write refuses when almost nothing is left");
    unsetenv("MELODIOUS_TEST_FLASH_FREE");
    plugin_vault_delete(root, "com.melodious.webos", "tvs.tsv");
    plugin_vault_delete(root, "com.example.one", "big");

    /* -- webOS legacy migration -------------------------------------------------- */
    snprintf(path, sizeof(path), "%s/webos", legacy);
    make_dir(path);
    snprintf(path, sizeof(path), "%s/webos/tvs.tsv", legacy);
    put_file(path, "webos1a2b3c4d\t192.168.1.40\taa:bb:cc:dd:ee:ff\t-\tLiving Room LG\n", 0600);

    CHECK(!plugin_migration_committed(root, "com.melodious.webos"), "nothing is committed yet");
    setenv("MELODIOUS_TEST_FLASH_FREE", "1302528", 1); /* 1,272 KiB */
    rc = plugin_migrate_legacy(root, "com.melodious.webos", legacy, 0);
    CHECK(rc == -ENOSPC, "a user-install migration keeps the full floor");
    plugin_migration_abort(root, "com.melodious.webos");
    rc = plugin_migrate_legacy(root, "com.melodious.webos", legacy, 1);
    CHECK(rc == 0, "the converting migration uses the legacy vault margin");
    snprintf(path, sizeof(path), "%s/state/com.melodious.webos/vault/tvs.tsv", root);
    CHECK(read_back(path, buf, sizeof(buf)) &&
          !strcmp(buf, "webos1a2b3c4d\t192.168.1.40\taa:bb:cc:dd:ee:ff\t-\tLiving Room LG\n"),
          "the migrated record is byte exact");
    snprintf(path, sizeof(path), "%s/webos/tvs.tsv", legacy);
    CHECK(read_back(path, buf, sizeof(buf)) && strstr(buf, "webos1a2b3c4d"),
          "the legacy file is left untouched");

    /* An uncommitted migration can be rolled back with no trace. */
    plugin_migration_abort(root, "com.melodious.webos");
    snprintf(path, sizeof(path), "%s/state/com.melodious.webos/vault/tvs.tsv", root);
    CHECK(access(path, F_OK) != 0, "an aborted migration leaves no staged record");
    snprintf(path, sizeof(path), "%s/webos/tvs.tsv", legacy);
    CHECK(read_back(path, buf, sizeof(buf)) && strstr(buf, "webos1a2b3c4d"),
          "an aborted migration still leaves the legacy store alone");

    /* Staged again, then committed once the worker proved healthy. */
    CHECK(plugin_migrate_legacy(root, "com.melodious.webos", legacy, 1) == 0, "migration restages");
    CHECK(plugin_migration_commit(root, "com.melodious.webos") == 0, "the cutover is committed");
    CHECK(plugin_migration_committed(root, "com.melodious.webos"), "the marker is readable");
    snprintf(path, sizeof(path), "%s/webos/tvs.tsv", legacy);
    put_file(path, "changed after cutover\n", 0600);
    CHECK(plugin_migrate_legacy(root, "com.melodious.webos", legacy, 1) == 0, "a committed plugin is skipped");
    snprintf(path, sizeof(path), "%s/state/com.melodious.webos/vault/tvs.tsv", root);
    CHECK(read_back(path, buf, sizeof(buf)) && strstr(buf, "webos1a2b3c4d"),
          "a committed vault is never overwritten by the legacy store");

    /* -- Android TV legacy migration --------------------------------------------- */
    snprintf(path, sizeof(path), "%s/androidtv", legacy);
    make_dir(path);
    snprintf(path, sizeof(path), "%s/androidtv/client.key.der", legacy);
    put_file(path, "hub-private-key", 0600);
    snprintf(path, sizeof(path), "%s/androidtv/client.crt.der", legacy);
    put_file(path, "hub-certificate", 0600);
    snprintf(path, sizeof(path), "%s/androidtv/tvs.tsv", legacy);
    put_file(path, "androidtv1a2b3c4d\t192.168.1.50\t02:00:5e:00:00:01\t-\tDen TV\n", 0600);
    snprintf(path, sizeof(path), "%s/androidtv/tv-androidtv1a2b3c4d.crt.der", legacy);
    put_file(path, "pinned-tv-certificate", 0600);
    snprintf(path, sizeof(path), "%s/androidtv/inputs-androidtv1a2b3c4d.tsv", legacy);
    put_file(path, "method\tkeys\n", 0600);
    snprintf(path, sizeof(path), "%s/androidtv/notes.txt", legacy);
    put_file(path, "not a credential", 0600);

    rc = plugin_migrate_legacy(root, "com.melodious.androidtv", legacy, 1);
    CHECK(rc == 0, "the legacy Android TV store migrates");
    static const char *const expected[] = {
        "client.key.der", "client.crt.der", "tvs.tsv",
        "tv-androidtv1a2b3c4d.crt.der", "inputs-androidtv1a2b3c4d.tsv"
    };
    for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); i++) {
        snprintf(path, sizeof(path), "%s/state/com.melodious.androidtv/vault/%s", root, expected[i]);
        CHECK(access(path, F_OK) == 0, expected[i]);
    }
    snprintf(path, sizeof(path), "%s/state/com.melodious.androidtv/vault/notes.txt", root);
    CHECK(access(path, F_OK) != 0, "an unrelated legacy file is not migrated");
    snprintf(path, sizeof(path), "%s/androidtv/client.key.der", legacy);
    CHECK(read_back(path, buf, sizeof(buf)) && !strcmp(buf, "hub-private-key"),
          "the hub identity stays where it was");

    /* -- an unrelated plugin is a no-op ------------------------------------------ */
    CHECK(plugin_migrate_legacy(root, "com.example.other", legacy, 0) == 0, "other plugins migrate nothing");
    CHECK(plugin_migrate_legacy(root, "com.example.other", "/nonexistent", 0) == 0,
          "a missing legacy store is not an error");
    unsetenv("MELODIOUS_TEST_FLASH_FREE");

    if (failures) {
        printf("FAIL plugin vault (%d of %d)\n", failures, checks);
        return 1;
    }
    printf("PASS plugin vault (%d checks)\n", checks);
    return 0;
}
