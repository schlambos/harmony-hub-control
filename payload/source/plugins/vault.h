#ifndef PLUGINS_VAULT_H
#define PLUGINS_VAULT_H

#include <stddef.h>
#include <stdint.h>

#define PLUGIN_VAULT_RECORD_MAX 16384
#define PLUGIN_VAULT_QUOTA_MAX (128 * 1024)
#define PLUGIN_FLASH_FLOOR (1536ULL * 1024ULL)
/* A converting first-party plugin that replaces a legacy daemon is a swap, not
 * growth: the daemon's files go once the plugin is installed, and the daemon always
 * wrote its own store with no floor at all. Such a plugin is held to a transient
 * margin instead of PLUGIN_FLASH_FLOOR: its package size plus PLUGIN_SWAP_MARGIN
 * while both exist at install, and PLUGIN_VAULT_SWAP_MARGIN beyond each record
 * migrated during that install. Later writes and every other install keep the floor. */
#define PLUGIN_SWAP_MARGIN (128ULL * 1024ULL)
#define PLUGIN_VAULT_SWAP_MARGIN (32ULL * 1024ULL)

/** 1 for the first-party plugins that replace a legacy daemon (webOS, Android TV). */
int plugin_replaces_legacy_daemon(const char *plugin);

/** Validate a vault record key (`[A-Za-z0-9][A-Za-z0-9_.-]{0,63}`, no `".."`). */
int plugin_vault_key_valid(const char *key);

/** Resolve `<root>/state/<plugin>/vault` path. */
int plugin_vault_dir(const char *root, const char *plugin, char *out, size_t cap);

/** Read a vault record (0600) into `out_buf`. Returns 0, -ENOENT, or negative errno. */
int plugin_vault_get(const char *root, const char *plugin, const char *key,
                     unsigned char *out_buf, size_t cap, size_t *out_len);

/** Atomically write a vault record checking the 1,536 KiB floor and per-plugin quota. */
int plugin_vault_set(const char *root, const char *plugin, const char *key,
                     const unsigned char *data, size_t len);

/** Delete a vault record. Returns 0 or -ENOENT / negative errno. */
int plugin_vault_delete(const char *root, const char *plugin, const char *key);

/** Emit a JSON array string of record keys matching optional `prefix` (`["k1",...]`). */
int plugin_vault_list(const char *root, const char *plugin, const char *prefix,
                      char *json_out, size_t cap);

/** Stage legacy store records read-only into `<root>/state/<plugin>/vault/` without altering legacy files.
 * Only converting --ensure migrations use PLUGIN_VAULT_SWAP_MARGIN; all other writes use PLUGIN_FLASH_FLOOR. */
int plugin_migrate_legacy(const char *root, const char *plugin, const char *legacy_root, int converting);

/** Check whether `<root>/state/<plugin>/migrated.v1` has already been committed. */
int plugin_migration_committed(const char *root, const char *plugin);

/** Commit the migration marker after the worker passes health checks. */
int plugin_migration_commit(const char *root, const char *plugin);

/** Abort an uncommitted initial migration if cutover failed before activation. */
void plugin_migration_abort(const char *root, const char *plugin);

#endif
